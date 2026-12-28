using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Deterministic 2D anti-collision layout solver for CAD annotations (TEXT, MTEXT, MultiLeader, GOST Leaders).
    /// - Uses exact TextMetrics.ComputeTextObb + RTree2D candidate scoring.
    /// - Keeps BuildGostLeader callout clusters (shelf Line + leader leg LwPolyline + top/under MText) coupled
    ///   so shifting a callout moves its shelf & landing cleanly without EVER detaching text from its shelf!
    /// - Registers symbols, tables, viewports, and dimensions as obstacles.
    /// </summary>
    internal sealed class AnnotationOverlapIssue
    {
        public string HandleA;
        public string HandleB;
        public string LabelA;
        public string LabelB;
        public Box2D OverlapBox;
        public string Reason;
        public XY SuggestedOffset;
    }

    internal sealed class AnnotationLayoutReport
    {
        public int MovedCount;
        public int ResolvedCount;
        public int TotalLabels;
        public List<AnnotationOverlapIssue> UnresolvedOverlaps = new List<AnnotationOverlapIssue>();
        public bool Complete => UnresolvedOverlaps.Count == 0;

        public JArray ToUnresolvedJson()
        {
            var arr = new JArray();
            foreach (var u in UnresolvedOverlaps)
            {
                if (u == null) continue;
                arr.Add(new JObject
                {
                    ["handle_a"] = u.HandleA ?? "",
                    ["handle_b"] = u.HandleB ?? "",
                    ["label_a"] = u.LabelA ?? "",
                    ["label_b"] = u.LabelB ?? "",
                    ["reason"] = u.Reason ?? "",
                    ["overlap_bbox"] = u.OverlapBox.IsValid
                        ? new JArray(
                            Math.Round(u.OverlapBox.MinX, 2), Math.Round(u.OverlapBox.MinY, 2),
                            Math.Round(u.OverlapBox.MaxX, 2), Math.Round(u.OverlapBox.MaxY, 2))
                        : new JArray(),
                    ["suggested_offset"] = new JArray(
                        Math.Round(u.SuggestedOffset.X, 2), Math.Round(u.SuggestedOffset.Y, 2))
                });
            }
            return arr;
        }
    }

    internal static class AnnotationLayoutSolver
    {
        private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<Entity, object> Pinned =
            new System.Runtime.CompilerServices.ConditionalWeakTable<Entity, object>();

        /// <summary>Keeps a label where its generator put it.</summary>
        internal static void Pin(Entity label) => Pinned.GetValue(label, _ => new object());

        private sealed class LabelSlot
        {
            public Entity Entity;
            public XY OriginalAnchor;
            public double CapHeight;
            public double RotationRad;
            public double WidthFactor;
            public double WrapWidth;
            public AttachmentPointType Attachment;
            public string PlainText;
            public Obb2D CurrentObb;
            public bool IsFixed;
            // Coupled GOST leader geometry moved together with the primary MText
            public Line CoupledShelf;
            public MText CoupledSubText;
            public List<LwPolyline> CoupledLegs = new List<LwPolyline>();
        }

        public static int ResolveOverlaps(BlockRecord block, double paddingFactor = 0.22) =>
            ResolveOverlapsDetailed(block, null, paddingFactor).MovedCount;

        public static AnnotationLayoutReport ResolveOverlapsDetailed(BlockRecord block, ISet<Entity> keep = null, double paddingFactor = 0.22)
        {
            var report = new AnnotationLayoutReport();
            if (block?.Entities == null || block.Entities.Count < 2)
                return report;

            double mmPerUnit = (block.Layout?.IsPaperSpace == true || block.Document == null)
                ? 1.0
                : DwgHelpers.GetUnitToMetersFromHeader(block.Document) * 1000.0;
            double unitsPerMm = 1.0 / mmPerUnit;

            var slots = new List<LabelSlot>();
            var obstacleTree = new RTree2D<Entity>();
            var lineSegs = new List<(XY a, XY b)>();
            var lineEntries = new List<RTreeEntry<int>>();
            var shelfLines = new List<Line>();
            var leaderLegs = new List<LwPolyline>();

            // Pre-scan horizontal leader shelves & 2-vertex leader legs so GOST callouts stay coupled!
            foreach (var ent in block.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                string lyr = ent.Layer?.Name ?? "0";
                bool isCalloutLayer = Core.DrawingStandardProfile.IsLeaderOrCalloutLayer(lyr) ||
                                      lyr.IndexOf("Расчёт", StringComparison.OrdinalIgnoreCase) >= 0;
                if (isCalloutLayer && ent is Line ln && Math.Abs(ln.StartPoint.Y - ln.EndPoint.Y) < 1e-3 * unitsPerMm &&
                    Math.Abs(ln.EndPoint.X - ln.StartPoint.X) > 1.0 * unitsPerMm)
                {
                    shelfLines.Add(ln);
                }
                else if (isCalloutLayer && ent is LwPolyline lwp && !lwp.IsClosed && lwp.Vertices != null && lwp.Vertices.Count == 2)
                {
                    leaderLegs.Add(lwp);
                }
            }

            var subTextConsumed = new HashSet<Entity>();
            var mtexts = block.Entities.OfType<MText>().Where(m => m != null && !m.IsInvisible).ToList();

            foreach (var ent in block.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                string layerName = ent.Layer?.Name ?? "0";
                bool isStampOrTable = Core.DrawingStandardProfile.IsStampOrFrameLayer(layerName);

                if (ent is TextEntity te)
                {
                    string txt = (te.Value ?? "").Trim();
                    if (string.IsNullOrEmpty(txt) || te.Height <= 1e-5 * unitsPerMm) continue;

                    TextMetrics.ResolveTextEntityPlacement(te, Xform2D.Identity,
                        out XY anchor, out var att, out double h, out double wf, out double rot);

                    slots.Add(new LabelSlot
                    {
                        Entity = te,
                        OriginalAnchor = anchor,
                        CapHeight = h,
                        RotationRad = rot,
                        WidthFactor = wf,
                        Attachment = att,
                        PlainText = txt,
                        CurrentObb = TextMetrics.ComputeTextObb(txt, anchor, h, wf, rot, att),
                        IsFixed = isStampOrTable || keep?.Contains(ent) == true || Pinned.TryGetValue(ent, out _)
                    });
                }
                else if (ent is MText mt)
                {
                    if (subTextConsumed.Contains(mt)) continue;
                    string txt = DwgHelpers.GetMTextPlain(mt);
                    if (string.IsNullOrEmpty(txt) || mt.Height <= 1e-5 * unitsPerMm) continue;
                    XY anchor = new XY(mt.InsertPoint.X, mt.InsertPoint.Y);
                    double wf = TextMetrics.ExtractMTextWidthFactor(mt);

                    var slot = new LabelSlot
                    {
                        Entity = mt,
                        OriginalAnchor = anchor,
                        CapHeight = mt.Height,
                        RotationRad = mt.Rotation,
                        WidthFactor = wf,
                        WrapWidth = mt.RectangleWidth,
                        Attachment = mt.AttachmentPoint,
                        PlainText = txt,
                        CurrentObb = TextMetrics.ComputeTextObb(txt, anchor, mt.Height, wf, mt.Rotation, mt.AttachmentPoint, mt.RectangleWidth),
                        IsFixed = isStampOrTable || keep?.Contains(ent) == true || Pinned.TryGetValue(ent, out _)
                    };

                    // Detect if this MText sits on a BuildGostLeader horizontal shelf — couple shelf, leg(s), and subtext!
                    if (mt.AttachmentPoint == AttachmentPointType.BottomLeft && shelfLines.Count > 0)
                    {
                        double tolY = Math.Max(1.0 * unitsPerMm, mt.Height * 1.2);
                        var shelf = shelfLines.FirstOrDefault(sl =>
                        {
                            double sy = sl.StartPoint.Y;
                            double minX = Math.Min(sl.StartPoint.X, sl.EndPoint.X);
                            double maxX = Math.Max(sl.StartPoint.X, sl.EndPoint.X);
                            return anchor.Y >= sy - 0.2 * unitsPerMm && anchor.Y <= sy + tolY &&
                                   anchor.X >= minX - mt.Height && anchor.X <= maxX + mt.Height;
                        });
                        if (shelf != null)
                        {
                            slot.CoupledShelf = shelf;
                            double legTol = Math.Max(0.5 * unitsPerMm, mt.Height * 0.5);
                            foreach (var leg in leaderLegs)
                            {
                                var vEnd = leg.Vertices[1].Location;
                                if (GeometryMath2D.Distance(vEnd, new XY(shelf.StartPoint.X, shelf.StartPoint.Y)) <= legTol ||
                                    GeometryMath2D.Distance(vEnd, new XY(shelf.EndPoint.X, shelf.EndPoint.Y)) <= legTol)
                                {
                                    slot.CoupledLegs.Add(leg);
                                }
                            }
                            var subMt = mtexts.FirstOrDefault(other =>
                                !ReferenceEquals(other, mt) &&
                                other.AttachmentPoint == AttachmentPointType.TopLeft &&
                                Math.Abs(other.InsertPoint.X - mt.InsertPoint.X) <= mt.Height * 0.8 &&
                                other.InsertPoint.Y <= shelf.StartPoint.Y + 0.2 * unitsPerMm &&
                                other.InsertPoint.Y >= shelf.StartPoint.Y - mt.Height * 1.4);
                            if (subMt != null)
                            {
                                slot.CoupledSubText = subMt;
                                subTextConsumed.Add(subMt);
                            }
                        }
                    }

                    slots.Add(slot);
                }
                else if (ent is MultiLeader ml && ml.ContextData != null)
                {
                    string txt = DwgHelpers.CleanMText(ml.ContextData.TextLabel ?? "");
                    if (string.IsNullOrEmpty(txt)) continue;
                    double th = ml.ContextData.TextHeight > 0 ? ml.ContextData.TextHeight : 2.5 * unitsPerMm;
                    XY anchor = new XY(ml.ContextData.TextLocation.X, ml.ContextData.TextLocation.Y);

                    slots.Add(new LabelSlot
                    {
                        Entity = ml,
                        OriginalAnchor = anchor,
                        CapHeight = th,
                        RotationRad = ml.ContextData.TextRotation,
                        WidthFactor = 0.85,
                        Attachment = AttachmentPointType.BottomLeft,
                        PlainText = txt,
                        CurrentObb = TextMetrics.ComputeTextObb(txt, anchor, th, 0.85, ml.ContextData.TextRotation, AttachmentPointType.BottomLeft),
                        IsFixed = keep?.Contains(ent) == true || Pinned.TryGetValue(ent, out _)
                    });
                }
                else if (ent is TableEntity || ent is Dimension || (ent is Viewport vp && !vp.RepresentsPaper))
                {
                    var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                    if (b.IsValid) obstacleTree.Insert(b, ent);
                }
                else if (ent is Insert ins)
                {
                    // Treat equipment symbols & axis bubbles as obstacles that free labels shouldn't cover
                    var b = GeometryMath2D.ComputeEntityBounds(ins, Xform2D.Identity);
                    if (b.IsValid && b.Width < 15000 * unitsPerMm && b.Height < 15000 * unitsPerMm)
                        obstacleTree.Insert(b, ins);
                }
                else if (ent is Line obsLn && !isStampOrTable && lineSegs.Count < 3000)
                {
                    if (layerName.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) < 0 &&
                        layerName.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) < 0 &&
                        !Core.DrawingStandardProfile.IsLeaderOrCalloutLayer(layerName) &&
                        !shelfLines.Contains(obsLn))
                    {
                        var pa = new XY(obsLn.StartPoint.X, obsLn.StartPoint.Y);
                        var pb = new XY(obsLn.EndPoint.X, obsLn.EndPoint.Y);
                        var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                        if (sb.IsValid)
                        {
                            lineEntries.Add(new RTreeEntry<int>(sb, lineSegs.Count));
                            lineSegs.Add((pa, pb));
                        }
                    }
                }
                else if (ent is LwPolyline obsPl && !isStampOrTable && obsPl.Vertices != null && obsPl.Vertices.Count >= 2 && lineSegs.Count < 6000)
                {
                    if (layerName.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) < 0 &&
                        layerName.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) < 0 &&
                        !Core.DrawingStandardProfile.IsLeaderOrCalloutLayer(layerName) &&
                        !leaderLegs.Contains(obsPl))
                    {
                        int vc = obsPl.Vertices.Count;
                        int segCount = obsPl.IsClosed ? vc : (vc - 1);
                        for (int vi = 0; vi < segCount && lineSegs.Count < 6000; vi++)
                        {
                            var pa = obsPl.Vertices[vi].Location;
                            var pb = obsPl.Vertices[(vi + 1) % vc].Location;
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            if (sb.IsValid)
                            {
                                lineEntries.Add(new RTreeEntry<int>(sb, lineSegs.Count));
                                lineSegs.Add((pa, pb));
                            }
                        }
                    }
                }
                else if (ent is Circle obsCir && !isStampOrTable && obsCir.Radius > 1e-3 * unitsPerMm && lineSegs.Count < 6000)
                {
                    if (layerName.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) < 0 &&
                        layerName.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) < 0 &&
                        !Core.DrawingStandardProfile.IsLeaderOrCalloutLayer(layerName))
                    {
                        const int steps = 24;
                        for (int ci = 0; ci < steps && lineSegs.Count < 6000; ci++)
                        {
                            double a0 = 2.0 * Math.PI * ci / steps;
                            double a1 = 2.0 * Math.PI * ((ci + 1) % steps) / steps;
                            var pa = new XY(obsCir.Center.X + obsCir.Radius * Math.Cos(a0), obsCir.Center.Y + obsCir.Radius * Math.Sin(a0));
                            var pb = new XY(obsCir.Center.X + obsCir.Radius * Math.Cos(a1), obsCir.Center.Y + obsCir.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            lineEntries.Add(new RTreeEntry<int>(sb, lineSegs.Count));
                            lineSegs.Add((pa, pb));
                        }
                    }
                }
                else if (ent is Arc obsArc && !isStampOrTable && obsArc.Radius > 1e-3 * unitsPerMm && lineSegs.Count < 6000)
                {
                    if (layerName.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) < 0 &&
                        layerName.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) < 0 &&
                        !Core.DrawingStandardProfile.IsLeaderOrCalloutLayer(layerName))
                    {
                        double sweep = obsArc.EndAngle - obsArc.StartAngle;
                        while (sweep <= 0) sweep += 2.0 * Math.PI;
                        int steps = Math.Max(4, Math.Min(18, (int)Math.Ceiling(sweep / (Math.PI / 9.0))));
                        for (int ai = 0; ai < steps && lineSegs.Count < 6000; ai++)
                        {
                            double a0 = obsArc.StartAngle + sweep * ((double)ai / steps);
                            double a1 = obsArc.StartAngle + sweep * ((double)(ai + 1) / steps);
                            var pa = new XY(obsArc.Center.X + obsArc.Radius * Math.Cos(a0), obsArc.Center.Y + obsArc.Radius * Math.Sin(a0));
                            var pb = new XY(obsArc.Center.X + obsArc.Radius * Math.Cos(a1), obsArc.Center.Y + obsArc.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            lineEntries.Add(new RTreeEntry<int>(sb, lineSegs.Count));
                            lineSegs.Add((pa, pb));
                        }
                    }
                }
            }

            if (slots.Count == 0) return report;
            report.TotalLabels = slots.Count;
            var lineTree = lineEntries.Count > 0 ? RTree2D<int>.BuildFrom(lineEntries) : null;

            // Fixed & larger headers stay anchored; smaller movable labels yield way
            var ordered = slots
                .OrderByDescending(s => s.IsFixed)
                .ThenByDescending(s => s.CapHeight)
                .ToList();

            var placedTree = new RTree2D<LabelSlot>();
            int nudgedCount = 0;

            (double dx, double dy)[] dirs =
            {
                (0, 1), (0, -1), (1, 1), (-1, 1),
                (1, -1), (-1, -1), (1, 0), (-1, 0)
            };
            double[] radiiMult = { 1.15, 2.1, 3.2, 4.5, 6.0 };

            foreach (var slot in ordered)
            {
                if (slot.IsFixed)
                {
                    placedTree.Insert(slot.CurrentObb.ToAabb(), slot);
                    continue;
                }

                double pad = slot.CapHeight * paddingFactor;
                bool checkLines = lineTree != null && slot.CoupledShelf == null &&
                                  !(slot.Entity is MText mtMasked && mtMasked.BackgroundFillFlags != BackgroundFillFlags.None);
                if (!HasCollision(slot.CurrentObb, pad, slot.CapHeight, unitsPerMm, placedTree, obstacleTree, checkLines ? lineSegs : null, checkLines ? lineTree : null))
                {
                    placedTree.Insert(slot.CurrentObb.ToAabb(), slot);
                    continue;
                }

                XY bestAnchor = slot.OriginalAnchor;
                Obb2D bestObb = slot.CurrentObb;
                bool foundClean = false;

                double cos = Math.Cos(slot.RotationRad);
                double sin = Math.Sin(slot.RotationRad);

                foreach (double rMult in radiiMult)
                {
                    double stepH = (slot.CurrentObb.HalfHeight * 2.0 + slot.CapHeight * 0.4) * (rMult / 1.15);
                    double stepW = (slot.CurrentObb.HalfWidth + slot.CapHeight) * rMult * 0.65;

                    foreach (var (lx, ly) in dirs)
                    {
                        double localDx = lx * stepW;
                        double localDy = ly * stepH;
                        var candAnchor = new XY(
                            slot.OriginalAnchor.X + localDx * cos - localDy * sin,
                            slot.OriginalAnchor.Y + localDx * sin + localDy * cos);

                        var candObb = TextMetrics.ComputeTextObb(
                            slot.PlainText, candAnchor, slot.CapHeight,
                            slot.WidthFactor, slot.RotationRad, slot.Attachment, slot.WrapWidth);

                        if (!HasCollision(candObb, pad, slot.CapHeight, unitsPerMm, placedTree, obstacleTree, checkLines ? lineSegs : null, checkLines ? lineTree : null))
                        {
                            bestAnchor = candAnchor;
                            bestObb = candObb;
                            foundClean = true;
                            break;
                        }
                    }
                    if (foundClean) break;
                }

                if (foundClean && GeometryMath2D.Distance(bestAnchor, slot.OriginalAnchor) > 1e-4 * unitsPerMm)
                {
                    ApplyNewAnchor(slot, bestAnchor);
                    slot.CurrentObb = bestObb;
                    nudgedCount++;
                }

                placedTree.Insert(slot.CurrentObb.ToAabb(), slot);
            }

            XY ComputeSuggestedOffset(LabelSlot sa, Box2D boxA, Box2D obstacleBox, double sepDx, double sepDy)
            {
                double h = Math.Max(sa.CapHeight, 1.5 * unitsPerMm);
                double pad = Math.Max(0.25 * unitsPerMm, h * paddingFactor);
                var dirs = new[]
                {
                    new XY(0, 1), new XY(0, -1), new XY(1, 0), new XY(-1, 0),
                    new XY(0.707, 0.707), new XY(-0.707, 0.707), new XY(0.707, -0.707), new XY(-0.707, -0.707)
                };
                foreach (double mult in new[] { 1.5, 2.5, 4.0, 6.0 })
                {
                    double step = h * mult + Math.Max(0.0, Math.Min(obstacleBox.Width, obstacleBox.Height) * 0.35);
                    foreach (var d in dirs)
                    {
                        var offset = new XY(d.X * step, d.Y * step);
                        var cand = new Obb2D(new XY(sa.CurrentObb.Center.X + offset.X, sa.CurrentObb.Center.Y + offset.Y),
                            sa.CurrentObb.HalfWidth, sa.CurrentObb.HalfHeight, sa.CurrentObb.AngleRad);
                        if (!HasCollision(cand, pad, h, unitsPerMm, placedTree, obstacleTree, lineSegs, lineTree))
                            return offset;
                    }
                }
                double sLen = Math.Sqrt(sepDx * sepDx + sepDy * sepDy);
                if (sLen < 1e-6) { sepDx = 0.0; sepDy = 1.0; sLen = 1.0; }
                double fb = h * 2.5;
                return new XY(sepDx / sLen * fb, sepDy / sLen * fb);
            }

            // Final pass: verify residual collisions between placed labels and fixed obstacles
            for (int i = 0; i < ordered.Count; i++)
            {
                var sa = ordered[i];
                var boxA = sa.CurrentObb.ToAabb();
                for (int j = i + 1; j < ordered.Count; j++)
                {
                    var sb = ordered[j];
                    if (sa.IsFixed && sb.IsFixed) continue;
                    if (!sa.CurrentObb.Intersects(sb.CurrentObb)) continue;

                    var boxB = sb.CurrentObb.ToAabb();
                    var ovBox = new Box2D(
                        Math.Max(boxA.MinX, boxB.MinX),
                        Math.Max(boxA.MinY, boxB.MinY),
                        Math.Min(boxA.MaxX, boxB.MaxX),
                        Math.Min(boxA.MaxY, boxB.MaxY));
                    var mover = sa.IsFixed ? sb : sa;
                    var anchorBox = sa.IsFixed ? boxA : boxB;
                    var moverBox = sa.IsFixed ? boxB : boxA;
                    var sug = ComputeSuggestedOffset(mover, moverBox, anchorBox,
                        moverBox.Center.X - anchorBox.Center.X, moverBox.Center.Y - anchorBox.Center.Y);
                    report.UnresolvedOverlaps.Add(new AnnotationOverlapIssue
                    {
                        HandleA = DwgHelpers.FormatHandle(sa.Entity.Handle),
                        HandleB = DwgHelpers.FormatHandle(sb.Entity.Handle),
                        LabelA = sa.PlainText,
                        LabelB = sb.PlainText,
                        OverlapBox = ovBox,
                        Reason = "label_overlap",
                        SuggestedOffset = sug
                    });
                }

                if (!sa.IsFixed)
                {
                    foreach (var obs in obstacleTree.Query(boxA))
                    {
                        if (obs.Bounds.OverlapArea(boxA) > boxA.Area * 0.20)
                        {
                            var ovBox = new Box2D(
                                Math.Max(boxA.MinX, obs.Bounds.MinX),
                                Math.Max(boxA.MinY, obs.Bounds.MinY),
                                Math.Min(boxA.MaxX, obs.Bounds.MaxX),
                                Math.Min(boxA.MaxY, obs.Bounds.MaxY));
                            var sug = ComputeSuggestedOffset(sa, boxA, obs.Bounds,
                                boxA.Center.X - obs.Bounds.Center.X, boxA.Center.Y - obs.Bounds.Center.Y);
                            report.UnresolvedOverlaps.Add(new AnnotationOverlapIssue
                            {
                                HandleA = DwgHelpers.FormatHandle(sa.Entity.Handle),
                                HandleB = DwgHelpers.FormatHandle(obs.Value.Handle),
                                LabelA = sa.PlainText,
                                LabelB = obs.Value.ObjectType.ToString(),
                                OverlapBox = ovBox,
                                Reason = "obstacle_overlap",
                                SuggestedOffset = sug
                            });
                        }
                    }
                }
            }

            report.MovedCount = nudgedCount;
            report.ResolvedCount = nudgedCount;
            return report;
        }

        private static bool HasCollision(
            Obb2D candidate,
            double pad,
            double capHeight,
            double unitsPerMm,
            RTree2D<LabelSlot> placedLabels,
            RTree2D<Entity> symbolObstacles,
            List<(XY a, XY b)> lineSegs,
            RTree2D<int> lineTree)
        {
            var inflated = new Obb2D(candidate.Center, candidate.HalfWidth + pad, candidate.HalfHeight + pad, candidate.AngleRad);
            var queryBox = inflated.ToAabb();

            foreach (var hit in placedLabels.Query(queryBox))
            {
                if (inflated.Intersects(hit.Value.CurrentObb))
                    return true;
            }

            foreach (var obs in symbolObstacles.Query(queryBox))
            {
                if (obs.Bounds.OverlapArea(queryBox) > queryBox.Area * 0.20)
                    return true;
            }

            // Phase 2 Geometry-Aware Check: avoid placing unmasked free labels directly across walls/wires/detail contours/circles!
            if (lineTree != null && lineSegs != null)
            {
                var aabb = candidate.ToAabb();
                var core = new Box2D(
                    aabb.MinX + capHeight * 0.16,
                    aabb.MinY + capHeight * 0.22,
                    aabb.MaxX - capHeight * 0.16,
                    aabb.MaxY - capHeight * 0.22);
                if (core.IsValid && core.Width > 1e-3 * unitsPerMm && core.Height > 1e-3 * unitsPerMm)
                {
                    foreach (var hit in lineTree.Query(core))
                    {
                        var seg = lineSegs[hit.Value];
                        double segLen = GeometryMath2D.Distance(seg.a, seg.b);
                        if (segLen < capHeight * 0.25) continue;
                        if (SegmentCrossesBoxInterior(seg.a, seg.b, core, capHeight * 0.20, unitsPerMm))
                            return true;
                    }
                }
            }

            return false;
        }

        private static bool SegmentCrossesBoxInterior(XY a, XY b, Box2D box, double minClipLen = 0.0, double unitsPerMm = 1.0)
        {
            double dx = b.X - a.X, dy = b.Y - a.Y;
            double segLen = Math.Sqrt(dx * dx + dy * dy);
            if (segLen < 1e-7 * unitsPerMm) return false;
            double t0 = 0.0, t1 = 1.0;
            bool Clip(double p, double q)
            {
                if (Math.Abs(p) < 1e-9 * unitsPerMm) return q >= 0.0;
                double r = q / p;
                if (p < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
                else { if (r < t0) return false; if (r < t1) t1 = r; }
                return true;
            }
            if (!Clip(-dx, a.X - box.MinX)) return false;
            if (!Clip(dx, box.MaxX - a.X)) return false;
            if (!Clip(-dy, a.Y - box.MinY)) return false;
            if (!Clip(dy, box.MaxY - a.Y)) return false;
            double clippedLen = (t1 - t0) * segLen;
            if (minClipLen > 1e-6 * unitsPerMm)
                return clippedLen > minClipLen;
            return (t1 - t0) > 0.02 && t0 > 0.01 && t1 < 0.99;
        }

        private static void ApplyNewAnchor(LabelSlot slot, XY newAnchor)
        {
            var ent = slot.Entity;
            double dx = newAnchor.X - slot.OriginalAnchor.X;
            double dy = newAnchor.Y - slot.OriginalAnchor.Y;

            if (ent is TextEntity te)
            {
                te.InsertPoint = new XYZ(newAnchor.X, newAnchor.Y, te.InsertPoint.Z);
                te.AlignmentPoint = new XYZ(newAnchor.X, newAnchor.Y, te.AlignmentPoint.Z);
            }
            else if (ent is MText mt)
            {
                mt.InsertPoint = new XYZ(newAnchor.X, newAnchor.Y, mt.InsertPoint.Z);
                // Keep GOST leader shelf, subtext, and leg landing vertex tethered together!
                if (slot.CoupledShelf != null)
                {
                    slot.CoupledShelf.StartPoint = new XYZ(slot.CoupledShelf.StartPoint.X + dx, slot.CoupledShelf.StartPoint.Y + dy, slot.CoupledShelf.StartPoint.Z);
                    slot.CoupledShelf.EndPoint = new XYZ(slot.CoupledShelf.EndPoint.X + dx, slot.CoupledShelf.EndPoint.Y + dy, slot.CoupledShelf.EndPoint.Z);
                }
                if (slot.CoupledSubText != null)
                {
                    slot.CoupledSubText.InsertPoint = new XYZ(slot.CoupledSubText.InsertPoint.X + dx, slot.CoupledSubText.InsertPoint.Y + dy, slot.CoupledSubText.InsertPoint.Z);
                }
                foreach (var leg in slot.CoupledLegs)
                {
                    if (leg?.Vertices != null && leg.Vertices.Count >= 2)
                    {
                        var v = leg.Vertices[1].Location;
                        leg.Vertices[1].Location = new XY(v.X + dx, v.Y + dy);
                    }
                }
            }
            else if (ent is MultiLeader ml && ml.ContextData != null)
            {
                ml.ContextData.TextLocation = new XYZ(newAnchor.X, newAnchor.Y, ml.ContextData.TextLocation.Z);
                if (ml.ContextData.LeaderRoots != null)
                {
                    foreach (var r in ml.ContextData.LeaderRoots)
                    {
                        if (r != null)
                            r.ConnectionPoint = new XYZ(r.ConnectionPoint.X + dx, r.ConnectionPoint.Y + dy, r.ConnectionPoint.Z);
                    }
                }
            }
        }
    }
}
