using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Audit
{
    /// <summary>
    /// Built-in deterministic Geometric Quality Gate (op: "evaluate_drawing_quality",
    /// also attached automatically to build_drawing results as "quality_report").
    /// Gives an AI agent instant mathematical self-critique (< 15 ms):
    /// - Viewport fill ratio (detects tiny drawings or clipped viewports);
    /// - Paper Space collisions (Viewport overlapping tables or title blocks);
    /// - Table cell text overflow check (via TextMetrics);
    /// - Overlapping text/annotation OBBs & microscopic paper text (< 1.4 mm);
    /// - Actionable 1-line fix recommendations for the agent.
    /// </summary>
    internal static class DrawingQualityScorer
    {
        private static DrawingStandardProfile InferProfileForLayout(BlockRecord block, DrawingStandardProfile explicitProfile)
        {
            if (explicitProfile != null)
                return explicitProfile;
            if (block?.Entities != null)
            {
                foreach (var ins in block.Entities.OfType<Insert>())
                {
                    string bn = ins.Block?.Name ?? "";
                    if (bn.IndexOf("ISO7200", StringComparison.OrdinalIgnoreCase) >= 0)
                        return DrawingStandardProfile.CreateIso5457Default();
                    if (bn.IndexOf("ASME_Y14", StringComparison.OrdinalIgnoreCase) >= 0)
                        return DrawingStandardProfile.CreateAsmeY14Default();
                    if (bn.IndexOf("UNIV_Title", StringComparison.OrdinalIgnoreCase) >= 0)
                        return DrawingStandardProfile.CreateUniversalDefault();
                }
            }
            return DrawingStandardProfile.CreateGostSpdsDefault();
        }

        public static JObject EvaluateFile(JObject req)
        {
            DrawingStandardProfile profile = null;
            if (req["standard_profile"] != null && req["standard_profile"].Type != JTokenType.Null)
                profile = DrawingStandardProfile.ResolveFromToken(req["standard_profile"], strictString: true);

            string filePath = (req.Value<string>("file_path") ?? "").Trim();
            if (string.IsNullOrEmpty(filePath) || !File.Exists(filePath))
                throw new FileNotFoundException("Файл DWG не найден.", filePath);

            var warnings = new List<string>();
            using (XrefResolver.BeginScope(filePath, req))
            {
                var doc = DwgHelpers.LoadDocument(filePath, warnings);
                var rep = EvaluateDocument(doc, profile);
                rep["parser_warnings"] = new JArray(warnings);
                return rep;
            }
        }

        public static JObject EvaluateDocument(CadDocument doc, DrawingStandardProfile profile = null)
        {
            int score = 100;
            var fixes = new List<string>();
            var vpReports = new JArray();
            double modelMmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double unitsPerMm = 1.0 / Math.Max(1e-6, modelMmPerUnit);

            int tableOverflows = 0;
            int paperCollisions = 0;
            int textOverlaps = 0;
            int tinyPaperTexts = 0;
            int oversizedPaperTexts = 0;
            int scaleMismatches = 0;
            int geometryTextCrossings = 0;
            int overlappingDimensions = 0;
            int orphanRoomTags = 0;
            int interiorDimChains = 0;
            int unclosedHatches = 0;
            int clearanceArcConflicts = 0;
            int offCenterViewports = 0;
            int emptyViews = 0;
            var crossedLabelSamples = new List<string>();
            var tinyTextSamples = new List<string>();
            var oversizedTextSamples = new List<string>();
            var orphanRoomSamples = new List<string>();
            var dimStyleScales = new List<double>();
            var issues = new List<(int rank, string kind, string severity, string layout, string space, List<string> handles, Box2D bbox, string summary, string fixHint)>();

            void AddIssue(string kind, string severity, string layout, IEnumerable<string> handles, Box2D bbox, string summary, string fixHint, string spaceOverride = null)
            {
                int rank = severity == "critical" ? 0 : (severity == "high" ? 1 : (severity == "medium" ? 2 : 3));
                var hList = handles != null
                    ? handles.Where(h => !string.IsNullOrWhiteSpace(h) && h != "0").Distinct(StringComparer.OrdinalIgnoreCase).Take(4).ToList()
                    : new List<string>();
                string effLayout = string.IsNullOrWhiteSpace(layout) ? "Model" : layout.Trim();
                string effSpace = !string.IsNullOrWhiteSpace(spaceOverride)
                    ? spaceOverride.Trim().ToLowerInvariant()
                    : (effLayout.Equals("Model", StringComparison.OrdinalIgnoreCase) ? "model" : "paper");
                issues.Add((rank, kind, severity, effLayout, effSpace, hList, bbox, summary ?? "", fixHint ?? ""));
            }

            Box2D UnionBoxes(Box2D a, Box2D b)
            {
                var u = Box2D.Empty;
                if (a.IsValid) u.Include(a);
                if (b.IsValid) u.Include(b);
                return u;
            }

            // 1. ModelSpace bounds, texts, block attributes, walls, dimensions, hatches, clearance arcs, and line obstacles
            var modelBounds = Box2D.Empty;
            var modelGeomBoxes = new List<Box2D>();
            var wallEnvelope = Box2D.Empty;
            var wallBoxes = new List<Box2D>();
            var modelTexts = new List<(Obb2D obb, Box2D aabb, double height, string text, string layer, string handle, bool masked, bool isDim)>();
            var linearDimByHandle = new Dictionary<string, DimensionLinear>(StringComparer.OrdinalIgnoreCase);
            var modelAttrBoxes = new List<(Box2D box, string ownerBlock, XY insertPt, string label, string handle)>();
            var modelLineSegs = new List<(XY a, XY b, Box2D box, string layer, string handle)>();
            var clearanceArcs = new List<(XY center, double radius, double startRad, double sweepRad, Box2D box, string layer, string handle)>();
            var modelTables = new List<Box2D>();
            var linearDims = new List<DimensionLinear>();
            var modelDimsWithScale = new List<(Box2D box, double scaleFactor)>();

            foreach (var ent in doc.ModelSpace.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                if (b.IsValid)
                {
                    modelBounds.Include(b);
                    if (!(ent is TextEntity || ent is MText || ent is MultiLeader || ent is Hatch))
                        modelGeomBoxes.Add(b);
                }

                string lyr = ent.Layer?.Name ?? "0";
                string hStr = DwgHelpers.FormatHandle(ent.Handle);
                if (b.IsValid && DrawingStandardProfile.IsWallLayer(lyr))
                {
                    wallEnvelope.Include(b);
                    wallBoxes.Add(b);
                }

                if (ent is TextEntity te && !string.IsNullOrWhiteSpace(te.Value))
                {
                    TextMetrics.ResolveTextEntityPlacement(te, Xform2D.Identity, out XY a, out var att, out double h, out double wf, out double rot);
                    var obb = TextMetrics.ComputeTextObb(te.Value, a, h, wf, rot, att);
                    modelTexts.Add((obb, obb.ToAabb(), h, te.Value.Trim(), lyr, hStr, false, false));
                }
                else if (ent is MText mt)
                {
                    string pl = DwgHelpers.GetMTextPlain(mt);
                    if (!string.IsNullOrWhiteSpace(pl))
                    {
                        double wf = TextMetrics.ExtractMTextWidthFactor(mt);
                        var obb = TextMetrics.ComputeTextObb(pl, new XY(mt.InsertPoint.X, mt.InsertPoint.Y), mt.Height, wf, mt.Rotation, mt.AttachmentPoint, mt.RectangleWidth);
                        bool hasBgMask = mt.BackgroundFillFlags != BackgroundFillFlags.None;
                        modelTexts.Add((obb, obb.ToAabb(), mt.Height, pl, lyr, hStr, hasBgMask, false));
                    }
                }
                else if (ent is MultiLeader ml && ml.ContextData != null)
                {
                    string mlText = DwgHelpers.CleanMText(ml.ContextData.TextLabel ?? "");
                    if (!string.IsNullOrWhiteSpace(mlText))
                    {
                        double mlH = ml.ContextData.TextHeight > 1e-4 ? ml.ContextData.TextHeight : 2.5 * unitsPerMm;
                        var anchor = new XY(ml.ContextData.TextLocation.X, ml.ContextData.TextLocation.Y);
                        var obb = TextMetrics.ComputeTextObb(mlText, anchor, mlH, TextMetrics.DefaultWidthFactor, 0.0, AttachmentPointType.MiddleLeft);
                        modelTexts.Add((obb, obb.ToAabb(), mlH, mlText, lyr, hStr, false, false));
                    }
                }
                else if (ent is TableEntity tbl)
                {
                    tableOverflows += CountTableCellOverflows(tbl);
                    if (b.IsValid) modelTables.Add(b);
                }
                else if (ent is Dimension dAny)
                {
                    double dRot = 0.0;
                    if (dAny is DimensionLinear dLin)
                    {
                        linearDims.Add(dLin);
                        if (hStr != "0") linearDimByHandle[hStr] = dLin;
                        dRot = dLin.Rotation;
                        while (dRot <= -Math.PI * 0.5) dRot += Math.PI;
                        while (dRot > Math.PI * 0.5) dRot -= Math.PI;
                    }
                    double ds = dAny.Style?.ScaleFactor ?? 0.0;
                    if (ds > 1e-4)
                    {
                        dimStyleScales.Add(ds);
                        if (b.IsValid) modelDimsWithScale.Add((b, ds));
                    }
                    double dTextH = (dAny.Style?.TextHeight > 0 ? dAny.Style.TextHeight : 2.5) * Math.Max(0.1, ds > 1e-4 ? ds : 1.0);
                    string dLabel = !string.IsNullOrWhiteSpace(dAny.Text) && dAny.Text.Trim() != "<>"
                        ? DwgHelpers.CleanMText(dAny.Text)
                        : (dAny.Measurement > 1e-4 ? dAny.Measurement.ToString("0.#", System.Globalization.CultureInfo.InvariantCulture) : "");
                    if (!string.IsNullOrWhiteSpace(dLabel))
                    {
                        var tp = new XY(dAny.TextMiddlePoint.X, dAny.TextMiddlePoint.Y);
                        if (Math.Abs(tp.X) < 1e-6 && Math.Abs(tp.Y) < 1e-6 && b.IsValid)
                            tp = b.Center;
                        var dObb = TextMetrics.ComputeTextObb(dLabel, tp, dTextH, TextMetrics.DefaultWidthFactor, dRot, AttachmentPointType.MiddleCenter);
                        modelTexts.Add((dObb, dObb.ToAabb(), dTextH, dLabel, lyr, hStr, true, true));
                    }
                }
                else if (ent is Hatch hatch)
                {
                    if (!IsHatchClosed(hatch, unitsPerMm, out string hatchReason))
                    {
                        unclosedHatches++;
                        if (unclosedHatches <= 8)
                        {
                            AddIssue("unclosed_hatch", "high", "Model",
                                new[] { hStr }, b,
                                $"Незамкнутая штриховка (#{hStr}, слой {lyr}): {hatchReason}",
                                "Замкните граничный контур штриховки (IsClosed=true или стык вершин <= 2 мм).");
                        }
                    }
                }
                else if (ent is Insert ins)
                {
                    string bn = ins.Block?.Name ?? "";
                    if (ins.Attributes != null && ins.Attributes.Count > 0 && b.IsValid)
                    {
                        string lbl = string.Join(" ", ins.Attributes.Where(a => !string.IsNullOrWhiteSpace(a?.Value)).Select(a => a.Value.Trim()).Take(2));
                        modelAttrBoxes.Add((b, bn, new XY(ins.InsertPoint.X, ins.InsertPoint.Y), lbl, hStr));
                        foreach (var att in ins.Attributes)
                        {
                            if (att == null || att.IsInvisible || string.IsNullOrWhiteSpace(att.Value)) continue;
                            double ah = att.Height > 1e-4 ? att.Height : 2.5 * unitsPerMm;
                            var aPos = new XY(att.InsertPoint.X, att.InsertPoint.Y);
                            var aObb = TextMetrics.ComputeTextObb(att.Value.Trim(), aPos, ah, att.WidthFactor > 0.1 ? att.WidthFactor : TextMetrics.DefaultWidthFactor, att.Rotation, AttachmentPointType.BottomLeft);
                            modelTexts.Add((aObb, aObb.ToAabb(), ah, att.Value.Trim(), att.Layer?.Name ?? lyr, hStr, false, false));
                        }
                    }
                    if (ins.Block?.Entities != null && Math.Abs(ins.XScale) > 1e-4 && Math.Abs(ins.YScale) > 1e-4)
                    {
                        double ratio = Math.Abs(ins.XScale) / Math.Abs(ins.YScale);
                        if (ratio >= 0.8 && ratio <= 1.25)
                        {
                            var xf = Xform2D.FromInsert(ins);
                            double scaleMag = (Math.Abs(ins.XScale) + Math.Abs(ins.YScale)) * 0.5;
                            foreach (var blkEnt in ins.Block.Entities)
                            {
                                if (blkEnt is Arc bArc && bArc.Radius > 1e-3 && !bArc.IsInvisible)
                                {
                                    string effLyr = (bArc.Layer == null || string.Equals(bArc.Layer.Name, "0", StringComparison.Ordinal))
                                        ? lyr
                                        : bArc.Layer.Name;
                                    if (IsAuxLayerSkippedForClearanceArc(effLyr)) continue;
                                    double effR = bArc.Radius * scaleMag;
                                    double bSweep = bArc.EndAngle - bArc.StartAngle;
                                    while (bSweep <= 0) bSweep += 2.0 * Math.PI;
                                    if (!IsClearanceCandidateArc(effR, bSweep, unitsPerMm)) continue;
                                    var wCenter = xf.Apply(bArc.Center.X, bArc.Center.Y);
                                    double bMid = bArc.StartAngle + bSweep * 0.5;
                                    var wStart = xf.Apply(bArc.Center.X + bArc.Radius * Math.Cos(bArc.StartAngle), bArc.Center.Y + bArc.Radius * Math.Sin(bArc.StartAngle));
                                    var wMid = xf.Apply(bArc.Center.X + bArc.Radius * Math.Cos(bMid), bArc.Center.Y + bArc.Radius * Math.Sin(bMid));
                                    var wEnd = xf.Apply(bArc.Center.X + bArc.Radius * Math.Cos(bArc.EndAngle), bArc.Center.Y + bArc.Radius * Math.Sin(bArc.EndAngle));
                                    ComputeCcwArcFromThreePoints(wCenter, wStart, wMid, wEnd, out double wStartRad, out double wSweepRad);
                                    if (IsClearanceCandidateArc(effR, wSweepRad, unitsPerMm))
                                    {
                                        var arcBox = new Box2D(wCenter.X - effR, wCenter.Y - effR, wCenter.X + effR, wCenter.Y + effR);
                                        clearanceArcs.Add((wCenter, effR, wStartRad, wSweepRad, arcBox, effLyr, hStr));
                                    }
                                }
                            }
                        }
                    }
                }
                else if (ent is Line ln && modelLineSegs.Count <= 8000)
                {
                    if (!IsNonObstacleLayerForTextCrossing(lyr) && b.IsValid)
                    {
                        modelLineSegs.Add((new XY(ln.StartPoint.X, ln.StartPoint.Y), new XY(ln.EndPoint.X, ln.EndPoint.Y), b, lyr, hStr));
                    }
                }
                else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                {
                    // Include BOTH open AND closed detail contours (rects, polygons, CSG cutouts, doubleLine)!
                    if (!IsNonObstacleLayerForTextCrossing(lyr) &&
                        modelLineSegs.Count < 8000)
                    {
                        int vc = lwp.Vertices.Count;
                        int segCount = lwp.IsClosed ? vc : (vc - 1);
                        for (int vi = 0; vi < segCount && modelLineSegs.Count < 8000; vi++)
                        {
                            var pa = lwp.Vertices[vi].Location;
                            var pb = lwp.Vertices[(vi + 1) % vc].Location;
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            if (sb.IsValid) modelLineSegs.Add((pa, pb, sb, lyr, hStr));
                        }
                    }
                }
                else if (ent is Arc arc && arc.Radius > 1e-3)
                {
                    double sweep = arc.EndAngle - arc.StartAngle;
                    while (sweep <= 0) sweep += 2.0 * Math.PI;
                    if (IsClearanceCandidateArc(arc.Radius, sweep, unitsPerMm) && !IsAuxLayerSkippedForClearanceArc(lyr))
                    {
                        var acBox = b.IsValid ? b : new Box2D(arc.Center.X - arc.Radius, arc.Center.Y - arc.Radius, arc.Center.X + arc.Radius, arc.Center.Y + arc.Radius);
                        clearanceArcs.Add((new XY(arc.Center.X, arc.Center.Y), arc.Radius, Wrap0To2Pi(arc.StartAngle), sweep, acBox, lyr, hStr));
                    }
                    if (modelLineSegs.Count < 8000 && !IsNonObstacleLayerForTextCrossing(lyr))
                    {
                        int steps = Math.Max(4, Math.Min(18, (int)Math.Ceiling(sweep / (Math.PI / 9.0))));
                        for (int ai = 0; ai < steps; ai++)
                        {
                            double a0 = arc.StartAngle + sweep * ((double)ai / steps);
                            double a1 = arc.StartAngle + sweep * ((double)(ai + 1) / steps);
                            var pa = new XY(arc.Center.X + arc.Radius * Math.Cos(a0), arc.Center.Y + arc.Radius * Math.Sin(a0));
                            var pb = new XY(arc.Center.X + arc.Radius * Math.Cos(a1), arc.Center.Y + arc.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            modelLineSegs.Add((pa, pb, sb, lyr, hStr));
                        }
                    }
                }
                else if (ent is Circle cir && cir.Radius > 1e-3 && modelLineSegs.Count < 8000)
                {
                    if (!IsNonObstacleLayerForTextCrossing(lyr))
                    {
                        const int steps = 24;
                        for (int ci = 0; ci < steps; ci++)
                        {
                            double a0 = 2.0 * Math.PI * ci / steps;
                            double a1 = 2.0 * Math.PI * ((ci + 1) % steps) / steps;
                            var pa = new XY(cir.Center.X + cir.Radius * Math.Cos(a0), cir.Center.Y + cir.Radius * Math.Sin(a0));
                            var pb = new XY(cir.Center.X + cir.Radius * Math.Cos(a1), cir.Center.Y + cir.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            modelLineSegs.Add((pa, pb, sb, lyr, hStr));
                        }
                    }
                }
            }

            double partExtentMm = modelBounds.IsValid ? Math.Max(modelBounds.Width, modelBounds.Height) * modelMmPerUnit : 10000.0;
            bool isSmallPart = partExtentMm > 0.0 && partExtentMm < 800.0;
            double dimMinSpan = (isSmallPart ? Math.Max(0.5, partExtentMm * 0.02) : 10.0) * unitsPerMm;
            double dimClearFloor = (isSmallPart ? Math.Max(0.5, partExtentMm * 0.015) : 3.5) * unitsPerMm;
            double tableAttrMargin = (isSmallPart ? Math.Max(0.5, partExtentMm * 0.01) : 5.0) * unitsPerMm;
            double wallEnvMin = 500.0 * unitsPerMm;
            double wallEnvPad = 350.0 * unitsPerMm;
            double clusterGap = (isSmallPart ? Math.Max(5.0, partExtentMm * 0.35) : 4500.0) * unitsPerMm;
            double solidEnvMin = (isSmallPart ? Math.Max(10.0, partExtentMm * 0.25) : 800.0) * unitsPerMm;
            double interiorDimMinSpan = (isSmallPart ? Math.Max(2.0, partExtentMm * 0.05) : 100.0) * unitsPerMm;
            double interiorInsetMax = (isSmallPart ? Math.Max(2.0, partExtentMm * 0.10) : 350.0) * unitsPerMm;
            double innerZoneMin = (isSmallPart ? Math.Max(5.0, partExtentMm * 0.15) : 400.0) * unitsPerMm;
            double spanPad = (isSmallPart ? Math.Max(1.0, partExtentMm * 0.02) : 50.0) * unitsPerMm;

            // R-Tree pairwise text overlap check in ModelSpace (scales cleanly up to 1500 texts, not capped at 120!)
            int textCheckCap = Math.Min(modelTexts.Count, 1500);
            if (textCheckCap >= 2)
            {
                var txtEntries = new List<RTreeEntry<int>>(textCheckCap);
                for (int i = 0; i < textCheckCap; i++)
                    txtEntries.Add(new RTreeEntry<int>(modelTexts[i].aabb, i));
                var txtTree = RTree2D<int>.BuildFrom(txtEntries);
                for (int i = 0; i < textCheckCap; i++)
                {
                    foreach (var hit in txtTree.Query(modelTexts[i].aabb))
                    {
                        int j = hit.Value;
                        if (j <= i) continue;
                        if (modelTexts[i].handle != "0" && modelTexts[i].handle == modelTexts[j].handle) continue;
                        if (modelTexts[i].isDim && modelTexts[j].isDim &&
                            linearDimByHandle.TryGetValue(modelTexts[i].handle, out var dA) &&
                            linearDimByHandle.TryGetValue(modelTexts[j].handle, out var dB))
                        {
                            bool aHoriz = Math.Abs(Math.Sin(dA.Rotation)) < 0.5;
                            bool bHoriz = Math.Abs(Math.Sin(dB.Rotation)) < 0.5;
                            if (aHoriz == bHoriz)
                            {
                                double aLine = aHoriz ? dA.DefinitionPoint.Y : dA.DefinitionPoint.X;
                                double bLine = bHoriz ? dB.DefinitionPoint.Y : dB.DefinitionPoint.X;
                                double dimClear = Math.Max(dimClearFloor, Math.Max(modelTexts[i].height, modelTexts[j].height) * 1.4);
                                double aMin = aHoriz ? Math.Min(dA.FirstPoint.X, dA.SecondPoint.X) : Math.Min(dA.FirstPoint.Y, dA.SecondPoint.Y);
                                double aMax = aHoriz ? Math.Max(dA.FirstPoint.X, dA.SecondPoint.X) : Math.Max(dA.FirstPoint.Y, dA.SecondPoint.Y);
                                double bMin = bHoriz ? Math.Min(dB.FirstPoint.X, dB.SecondPoint.X) : Math.Min(dB.FirstPoint.Y, dB.SecondPoint.Y);
                                double bMax = bHoriz ? Math.Max(dB.FirstPoint.X, dB.SecondPoint.X) : Math.Max(dB.FirstPoint.Y, dB.SecondPoint.Y);
                                double overlap = Math.Min(aMax, bMax) - Math.Max(aMin, bMin);
                                double minSpan = Math.Min(aMax - aMin, bMax - bMin);
                                if (Math.Abs(aLine - bLine) <= dimClear && overlap <= Math.Max(0.0, minSpan * 0.25))
                                    continue;
                            }
                        }
                        if (modelTexts[i].obb.Intersects(modelTexts[j].obb, Math.Min(modelTexts[i].height, modelTexts[j].height) * 0.05))
                        {
                            textOverlaps++;
                            if (textOverlaps <= 12)
                            {
                                string s1 = modelTexts[i].text.Length > 20 ? modelTexts[i].text.Substring(0, 19) + "…" : modelTexts[i].text;
                                string s2 = modelTexts[j].text.Length > 20 ? modelTexts[j].text.Substring(0, 19) + "…" : modelTexts[j].text;
                                AddIssue("text_overlap", "medium", "Model",
                                    new[] { modelTexts[i].handle, modelTexts[j].handle },
                                    UnionBoxes(modelTexts[i].aabb, modelTexts[j].aabb),
                                    $"Наложение подписей «{s1}» и «{s2}» в ModelSpace",
                                    "Сместите одну из подписей через modify_dwg_geometry(move) или уменьшите высоту текста.");
                            }
                        }
                    }
                }
            }

            // Check ModelSpace Insert blocks (axis bubbles, room tags, symbols) colliding with ModelSpace tables
            foreach (var tb in modelTables)
            {
                foreach (var ab in modelAttrBoxes)
                {
                    if (BoxesOverlapWithMargin(tb, ab.box, tableAttrMargin))
                    {
                        textOverlaps++;
                        AddIssue("text_overlap", "high", "Model",
                            new[] { ab.handle },
                            UnionBoxes(tb, ab.box),
                            $"Блок «{ab.label}» (#{ab.handle}) перекрывает таблицу в ModelSpace",
                            "Сместите таблицу или блок через modify_dwg_geometry(move) либо вынесите таблицу на лист Paper Space.");
                    }
                }
            }

            // Check ModelSpace texts crossed by lines, closed detail contours, circles, or arcs (ignore masked MText!)
            if (modelTexts.Count > 0 && modelLineSegs.Count > 0 && modelLineSegs.Count <= 8000)
            {
                var segTree = RTree2D<int>.BuildFrom(
                    modelLineSegs.Select((s, idx) => new RTreeEntry<int>(s.box, idx)).ToList());
                for (int i = 0; i < Math.Min(modelTexts.Count, 400); i++)
                {
                    var mt = modelTexts[i];
                    if (mt.masked || IsNonObstacleLayerForTextCrossing(mt.layer)) continue; // BackgroundFill or auxiliary axis/dim annotation
                    // Shrink box slightly so touching a baseline/shelf/frame border doesn't trigger a false positive
                    var core = new Box2D(
                        mt.aabb.MinX + mt.height * 0.16,
                        mt.aabb.MinY + mt.height * 0.22,
                        mt.aabb.MaxX - mt.height * 0.16,
                        mt.aabb.MaxY - mt.height * 0.22);
                    if (!core.IsValid || core.Width <= 1e-3 * unitsPerMm || core.Height <= 1e-3 * unitsPerMm) continue;

                    bool crossed = false;
                    string crossedByHandle = "";
                    foreach (var hit in segTree.Query(core))
                    {
                        var seg = modelLineSegs[hit.Value];
                        if (mt.handle != "0" && seg.handle == mt.handle) continue;
                        double segLen = GeometryMath2D.Distance(seg.a, seg.b);
                        if (segLen < mt.height * 0.25) continue;
                        if (SegmentCrossesBoxInterior(seg.a, seg.b, core, mt.height * 0.20))
                        {
                            crossed = true;
                            crossedByHandle = seg.handle;
                            break;
                        }
                    }
                    if (crossed)
                    {
                        geometryTextCrossings++;
                        string snippet = mt.text.Length > 26 ? mt.text.Substring(0, 25) + "…" : mt.text;
                        if (crossedLabelSamples.Count < 4)
                            crossedLabelSamples.Add($"«{snippet}» (#{mt.handle}, слой {mt.layer})");
                        if (geometryTextCrossings <= 12)
                        {
                            AddIssue("geometry_text_crossing", "medium", "Model",
                                new[] { mt.handle, crossedByHandle },
                                mt.aabb,
                                $"Подпись «{snippet}» (#{mt.handle}, слой {mt.layer}) перечеркнута геометрией",
                                "Сместите подпись (modify_dwg_geometry move) или включите background_mask.");
                        }
                    }
                }
            }

            // Check overlapping parallel DimensionLinear chains (e.g. auto_dimension colliding with spds_grid!)
            if (linearDims.Count >= 2 && linearDims.Count <= 400)
            {
                for (int i = 0; i < linearDims.Count; i++)
                {
                    var a = linearDims[i];
                    bool aHoriz = Math.Abs(Math.Sin(a.Rotation)) < 0.5;
                    double aLine = aHoriz ? a.DefinitionPoint.Y : a.DefinitionPoint.X;
                    double aMin = aHoriz ? Math.Min(a.FirstPoint.X, a.SecondPoint.X) : Math.Min(a.FirstPoint.Y, a.SecondPoint.Y);
                    double aMax = aHoriz ? Math.Max(a.FirstPoint.X, a.SecondPoint.X) : Math.Max(a.FirstPoint.Y, a.SecondPoint.Y);
                    double aSpan = aMax - aMin;
                    if (aSpan < dimMinSpan) continue;
                    double aTextH = (a.Style?.TextHeight > 0 ? a.Style.TextHeight : 2.5) * Math.Max(1.0, a.Style?.ScaleFactor ?? 1.0);

                    for (int j = i + 1; j < linearDims.Count; j++)
                    {
                        var b = linearDims[j];
                        bool bHoriz = Math.Abs(Math.Sin(b.Rotation)) < 0.5;
                        if (aHoriz != bHoriz) continue;
                        double bLine = bHoriz ? b.DefinitionPoint.Y : b.DefinitionPoint.X;
                        double bTextH = (b.Style?.TextHeight > 0 ? b.Style.TextHeight : 2.5) * Math.Max(1.0, b.Style?.ScaleFactor ?? 1.0);
                        double dimClear = Math.Max(dimClearFloor, Math.Max(aTextH, bTextH) * 1.4);
                        if (Math.Abs(aLine - bLine) > dimClear) continue;
                        double bMin = bHoriz ? Math.Min(b.FirstPoint.X, b.SecondPoint.X) : Math.Min(b.FirstPoint.Y, b.SecondPoint.Y);
                        double bMax = bHoriz ? Math.Max(b.FirstPoint.X, b.SecondPoint.X) : Math.Max(b.FirstPoint.Y, b.SecondPoint.Y);
                        double overlap = Math.Min(aMax, bMax) - Math.Max(aMin, bMin);
                        double minSpan = Math.Min(aSpan, bMax - bMin);
                        if (minSpan > dimMinSpan && overlap > minSpan * 0.25)
                        {
                            overlappingDimensions++;
                            if (overlappingDimensions <= 8)
                            {
                                var dimBox = Box2D.Empty;
                                dimBox.Include(new XY(a.FirstPoint.X, a.FirstPoint.Y));
                                dimBox.Include(new XY(a.DefinitionPoint.X, a.DefinitionPoint.Y));
                                dimBox.Include(new XY(b.FirstPoint.X, b.FirstPoint.Y));
                                dimBox.Include(new XY(b.DefinitionPoint.X, b.DefinitionPoint.Y));
                                AddIssue("overlapping_dimensions", "medium", "Model",
                                    new[] { DwgHelpers.FormatHandle(a.Handle), DwgHelpers.FormatHandle(b.Handle) },
                                    dimBox,
                                    "Наложение параллельных размерных цепочек в ModelSpace",
                                    "Разнесите размерные линии на шаг >= 8–10 мм (в бумагах) или удалите дубликат через modify_dwg_geometry.");
                            }
                        }
                    }
                }
            }

            // Check SPDS room tags stranded strictly outside the building wall envelope (catches [x,y,w,h] vs [x1,y1,x2,y2] mistakes!)
            if (wallEnvelope.IsValid && wallEnvelope.Width > wallEnvMin && wallEnvelope.Height > wallEnvMin)
            {
                var safeEnv = wallEnvelope.Inflate(wallEnvPad);
                foreach (var ab in modelAttrBoxes)
                {
                    if (ab.ownerBlock.IndexOf("ROOM_TAG", StringComparison.OrdinalIgnoreCase) < 0) continue;
                    if (ab.insertPt.X < safeEnv.MinX || ab.insertPt.X > safeEnv.MaxX ||
                        ab.insertPt.Y < safeEnv.MinY || ab.insertPt.Y > safeEnv.MaxY)
                    {
                        orphanRoomTags++;
                        if (orphanRoomSamples.Count < 4)
                            orphanRoomSamples.Add($"«{ab.label}» (#{ab.handle})");
                        AddIssue("orphan_room_tag", "high", "Model",
                            new[] { ab.handle },
                            ab.box,
                            $"Марка помещения «{ab.label}» (#{ab.handle}) за пределами контура стен",
                            "Сместите марку внутрь помещения (modify_dwg_geometry move) или проверьте координаты rooms[].");
                    }
                }
            }

            // Check interior dimension chains placed strictly inside a dense contour/wall envelope when exterior space is available
            var rawClusters = new List<Box2D>();
            if (wallBoxes.Count > 0)
                rawClusters.AddRange(wallBoxes);
            else if (modelLineSegs.Count >= 8)
                rawClusters.AddRange(modelLineSegs.Select(s => s.box));

            var solidEnvs = new List<Box2D>();
            foreach (var rc in rawClusters)
            {
                if (!rc.IsValid) continue;
                Box2D merged = rc;
                bool changed;
                do
                {
                    changed = false;
                    var padded = merged.Inflate(clusterGap);
                    for (int ci = solidEnvs.Count - 1; ci >= 0; ci--)
                    {
                        if (padded.Intersects(solidEnvs[ci]))
                        {
                            merged.Include(solidEnvs[ci]);
                            solidEnvs.RemoveAt(ci);
                            changed = true;
                        }
                    }
                } while (changed);
                solidEnvs.Add(merged);
            }
            solidEnvs = solidEnvs.Where(se => se.IsValid && se.Width > solidEnvMin && se.Height > solidEnvMin).ToList();

            if (solidEnvs.Count > 0 && linearDims.Count > 0 && linearDims.Count <= 400)
            {
                foreach (var d in linearDims)
                {
                    bool isHoriz = Math.Abs(Math.Sin(d.Rotation)) < 0.5;
                    double dMin = isHoriz ? Math.Min(d.FirstPoint.X, d.SecondPoint.X) : Math.Min(d.FirstPoint.Y, d.SecondPoint.Y);
                    double dMax = isHoriz ? Math.Max(d.FirstPoint.X, d.SecondPoint.X) : Math.Max(d.FirstPoint.Y, d.SecondPoint.Y);
                    if (dMax - dMin < interiorDimMinSpan) continue;
                    var dimMid = isHoriz
                        ? new XY((d.FirstPoint.X + d.SecondPoint.X) * 0.5, d.DefinitionPoint.Y)
                        : new XY(d.DefinitionPoint.X, (d.FirstPoint.Y + d.SecondPoint.Y) * 0.5);

                    foreach (var solidEnv in solidEnvs)
                    {
                        double insetX = Math.Min(interiorInsetMax, solidEnv.Width * 0.14);
                        double insetY = Math.Min(interiorInsetMax, solidEnv.Height * 0.14);
                        var innerZone = new Box2D(
                            solidEnv.MinX + insetX, solidEnv.MinY + insetY,
                            solidEnv.MaxX - insetX, solidEnv.MaxY - insetY);
                        if (!innerZone.IsValid || innerZone.Width <= innerZoneMin || innerZone.Height <= innerZoneMin)
                            continue;
                        bool spanInside = isHoriz
                            ? (dMin >= solidEnv.MinX - spanPad && dMax <= solidEnv.MaxX + spanPad)
                            : (dMin >= solidEnv.MinY - spanPad && dMax <= solidEnv.MaxY + spanPad);
                        if (spanInside && innerZone.Contains(dimMid.X, dimMid.Y))
                        {
                            interiorDimChains++;
                            if (interiorDimChains <= 8)
                            {
                                string dHdl = DwgHelpers.FormatHandle(d.Handle);
                                var dBox = Box2D.Empty;
                                dBox.Include(new XY(d.FirstPoint.X, d.FirstPoint.Y));
                                dBox.Include(new XY(d.SecondPoint.X, d.SecondPoint.Y));
                                dBox.Include(new XY(d.DefinitionPoint.X, d.DefinitionPoint.Y));
                                AddIssue("interior_dimension_chain", "medium", "Model",
                                    new[] { dHdl }, dBox,
                                    $"Внутренняя размерная цепочка (#{dHdl}) внутри плотного контура",
                                    "Вынесите размерную цепь ярусами за внешний габарит контура/осей.");
                            }
                            break;
                        }
                    }
                }
            }

            // Check 90-degree clearance/door swing arcs (R=400..1500 mm) vs solid segments and pairwise overlaps
            if (clearanceArcs.Count > 0)
            {
                if (modelLineSegs.Count > 0 && modelLineSegs.Count <= 8000)
                {
                    var clearanceSegTree = RTree2D<int>.BuildFrom(
                        modelLineSegs.Select((s, idx) => new RTreeEntry<int>(s.box, idx)).ToList());
                    foreach (var ca in clearanceArcs)
                    {
                        bool hitSeg = false;
                        Box2D hitBox = ca.box;
                        string hitHdl = "";
                        foreach (var hit in clearanceSegTree.Query(ca.box.Inflate(10.0 * unitsPerMm)))
                        {
                            var seg = modelLineSegs[hit.Value];
                            if (IsDoorOrClearanceLayer(seg.layer)) continue;
                            if (ca.handle != "0" && seg.handle == ca.handle) continue;
                            if (SegmentEntersArcSectorInterior(seg.a, seg.b, ca.center, ca.radius, ca.startRad, ca.sweepRad, unitsPerMm))
                            {
                                hitSeg = true;
                                hitBox = UnionBoxes(ca.box, seg.box);
                                hitHdl = seg.handle;
                                break;
                            }
                        }
                        if (hitSeg)
                        {
                            clearanceArcConflicts++;
                            if (clearanceArcConflicts <= 8)
                            {
                                AddIssue("clearance_arc_conflict", "high", "Model",
                                    new[] { ca.handle, hitHdl }, hitBox,
                                    $"Зона открывания/зазора (R={Math.Round(ca.radius * modelMmPerUnit)} мм, #{ca.handle}) пересекает стену/препятствие",
                                    "Измените направление/ширину открывания двери или сместите препятствие.");
                            }
                        }
                    }
                }

                for (int i = 0; i < clearanceArcs.Count; i++)
                {
                    for (int j = i + 1; j < clearanceArcs.Count; j++)
                    {
                        var a = clearanceArcs[i];
                        var bArc = clearanceArcs[j];
                        if (!a.box.Intersects(bArc.box)) continue;
                        if (a.handle != "0" && a.handle == bArc.handle) continue;
                        if (ArcSectorsOverlapInterior(a.center, a.radius, a.startRad, a.sweepRad,
                                                      bArc.center, bArc.radius, bArc.startRad, bArc.sweepRad, unitsPerMm))
                        {
                            clearanceArcConflicts++;
                            if (clearanceArcConflicts <= 8)
                            {
                                AddIssue("clearance_arc_conflict", "high", "Model",
                                    new[] { a.handle, bArc.handle }, UnionBoxes(a.box, bArc.box),
                                    $"Пересечение дуговых зон открывания (#{a.handle} и #{bArc.handle})",
                                    "Разнесите полотна или измените сторону открывания одной из дверей.");
                            }
                        }
                    }
                }
            }

            // 2. Paper Space sheets: Viewport framing, Paper Space table/notes/stamp/border collisions, & accurate tiny text
            var allPaperLayouts = DwgHelpers.GetLayouts(doc).Where(l => l.IsPaperSpace).ToList();
            int totalPaperViewports = allPaperLayouts.Sum(l => l.Block.Entities.OfType<Viewport>().Count(v => !v.RepresentsPaper && v.Width > 5 && v.Height > 5));
            var multiVpClusters = new List<Box2D>();
            if (totalPaperViewports > 1 && modelGeomBoxes.Count > 0)
            {
                double vpClusterGap = (isSmallPart ? Math.Max(5.0, partExtentMm * 0.15) : 1200.0) * unitsPerMm;
                var cEntries = new List<Box2D>(modelGeomBoxes);
                foreach (var rc in cEntries)
                {
                    if (!rc.IsValid) continue;
                    Box2D merged = rc;
                    bool changed;
                    do
                    {
                        changed = false;
                        var padded = merged.Inflate(vpClusterGap);
                        for (int ci = multiVpClusters.Count - 1; ci >= 0; ci--)
                        {
                            if (padded.Intersects(multiVpClusters[ci]))
                            {
                                merged.Include(multiVpClusters[ci]);
                                multiVpClusters.RemoveAt(ci);
                                changed = true;
                            }
                        }
                    } while (changed);
                    multiVpClusters.Add(merged);
                }
            }
            foreach (var lay in allPaperLayouts)
            {
                var layProfile = InferProfileForLayout(lay.Block, profile);
                var ents = lay.Block.Entities.Where(e => e != null && !e.IsInvisible).ToList();
                var vps = ents.OfType<Viewport>().Where(v => !v.RepresentsPaper && v.Width > 5 && v.Height > 5).ToList();
                Viewport largestVp = vps.OrderByDescending(v => v.Width * v.Height).FirstOrDefault();
                var paperTables = ents.OfType<TableEntity>().ToList();
                var paperStamps = ents.OfType<Insert>()
                    .Where(ins => DrawingStandardProfile.IsTitleBlockName(ins.Block?.Name))
                    .ToList();
                var paperNotes = ents.OfType<MText>()
                    .Where(m => !string.IsNullOrWhiteSpace(DwgHelpers.GetMTextPlain(m)))
                    .ToList();

                // Estimate sheet inner frame bounds from layout limits and active profile margins
                var sheetInnerFrame = (lay.LayoutObj?.MaxLimits.X > 100 && lay.LayoutObj?.MaxLimits.Y > 100)
                    ? new Box2D(
                        Math.Max(0.0, layProfile.MarginLeftMm - 1.0),
                        Math.Max(0.0, layProfile.MarginBottomMm - 1.0),
                        lay.LayoutObj.MaxLimits.X - Math.Max(0.0, layProfile.MarginRightMm - 1.0),
                        lay.LayoutObj.MaxLimits.Y - Math.Max(0.0, layProfile.MarginTopMm - 1.0))
                    : Box2D.Empty;

                var tableBoxes = new List<(Box2D box, string handle)>();
                foreach (var tbl in paperTables)
                {
                    int tblOv = CountTableCellOverflows(tbl);
                    tableOverflows += tblOv;
                    double tw = tbl.Columns.Sum(c => c.Width);
                    double th = tbl.Rows.Sum(r => r.Height);
                    var tb = new Box2D(tbl.InsertPoint.X, tbl.InsertPoint.Y - th, tbl.InsertPoint.X + tw, tbl.InsertPoint.Y);
                    string tblH = DwgHelpers.FormatHandle(tbl.Handle);
                    tableBoxes.Add((tb, tblH));
                    if (tblOv > 0)
                    {
                        AddIssue("table_overflow", "high", lay.Name, new[] { tblH }, tb,
                            $"Выход текста за границы в {tblOv} яч. таблицы на листе «{lay.Name}»",
                            "Увеличьте ширину столбцов col_widths таблицы.");
                    }

                    // Table crashing into Title Block or overflowing outside the sheet frame!
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(tb, sb, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { tblH, DwgHelpers.FormatHandle(st.Handle) },
                                UnionBoxes(tb, sb),
                                $"Таблица (#{tblH}) перекрывает штамп на листе «{lay.Name}»",
                                "Переместите таблицу выше/левее через modify_dwg_geometry(move) или dock='top_right'.");
                        }
                    }
                    if (sheetInnerFrame.IsValid &&
                        (tb.MinX < sheetInnerFrame.MinX - 1.0 || tb.MaxX > sheetInnerFrame.MaxX + 1.0 ||
                         tb.MinY < sheetInnerFrame.MinY - 1.0 || tb.MaxY > sheetInnerFrame.MaxY + 1.0))
                    {
                        paperCollisions++;
                        AddIssue("paper_space_collision", "critical", lay.Name,
                            new[] { tblH },
                            tb,
                            $"Таблица (#{tblH}) выходит за внутреннюю рамку листа «{lay.Name}»",
                            "Сдвиньте таблицу внутрь рамки или увеличьте формат листа.");
                    }
                }

                // Check Paper Space notes (MText like "Общие указания") vs Tables, Stamps, and Viewports
                var noteBoxes = new List<(Box2D box, string handle)>();
                foreach (var nm in paperNotes)
                {
                    string pl = DwgHelpers.GetMTextPlain(nm);
                    double wf = TextMetrics.ExtractMTextWidthFactor(nm);
                    var nb = TextMetrics.ComputeTextObb(pl, new XY(nm.InsertPoint.X, nm.InsertPoint.Y), nm.Height, wf, nm.Rotation, nm.AttachmentPoint, nm.RectangleWidth).ToAabb();
                    if (!nb.IsValid) continue;
                    string nmH = DwgHelpers.FormatHandle(nm.Handle);
                    noteBoxes.Add((nb, nmH));
                    foreach (var tb in tableBoxes)
                        if (BoxesOverlapWithMargin(nb, tb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { nmH, tb.handle }, UnionBoxes(nb, tb.box),
                                $"Примечание (#{nmH}) наезжает на таблицу (#{tb.handle}) на листе «{lay.Name}»",
                                "Сместите текст или таблицу в свободное поле листа.");
                        }
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(nb, sb, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { nmH, DwgHelpers.FormatHandle(st.Handle) }, UnionBoxes(nb, sb),
                                $"Примечание (#{nmH}) перекрывает штамп на листе «{lay.Name}»",
                                "Переместите примечание выше основной надписи.");
                        }
                    }
                }

                foreach (var vp in vps)
                {
                    double vpW = vp.Width, vpH = vp.Height;
                    double vpMinX = vp.Center.X - vpW * 0.5, vpMaxX = vp.Center.X + vpW * 0.5;
                    double vpMinY = vp.Center.Y - vpH * 0.5, vpMaxY = vp.Center.Y + vpH * 0.5;
                    var vpBox = new Box2D(vpMinX, vpMinY, vpMaxX, vpMaxY);
                    string vpHdl = DwgHelpers.FormatHandle(vp.Handle);

                    double scaleDenom = vp.ViewHeight > 1e-4 ? (vp.ViewHeight / vpH) : 1.0;
                    double viewW = vpW * scaleDenom;
                    double viewH = vpH * scaleDenom;
                    var vpModelBox = new Box2D(
                        vp.ViewCenter.X - viewW * 0.5, vp.ViewCenter.Y - viewH * 0.5,
                        vp.ViewCenter.X + viewW * 0.5, vp.ViewCenter.Y + viewH * 0.5);

                    double fillRatio = 0.0;
                    bool clipped = false;
                    Box2D targetClusterBox = Box2D.Empty;
                    int matchedClustersCount = 0;
                    if (modelBounds.IsValid && viewW > 1e-4 && viewH > 1e-4)
                    {
                        double ix = Math.Max(0.0, Math.Min(vpModelBox.MaxX, modelBounds.MaxX) - Math.Max(vpModelBox.MinX, modelBounds.MinX));
                        double iy = Math.Max(0.0, Math.Min(vpModelBox.MaxY, modelBounds.MaxY) - Math.Max(vpModelBox.MinY, modelBounds.MinY));
                        double visibleW = ix / viewW;
                        double visibleH = iy / viewH;
                        fillRatio = Math.Max(visibleW, visibleH);
                        if (totalPaperViewports == 1)
                        {
                            targetClusterBox = modelBounds;
                            matchedClustersCount = 1;
                            if (modelBounds.Width > viewW * 1.05 || modelBounds.Height > viewH * 1.05)
                                clipped = true;
                        }
                        else if (multiVpClusters.Count > 0)
                        {
                            foreach (var cl in multiVpClusters)
                            {
                                if (!cl.Intersects(vpModelBox)) continue;
                                double cix = Math.Max(0.0, Math.Min(vpModelBox.MaxX, cl.MaxX) - Math.Max(vpModelBox.MinX, cl.MinX));
                                double ciy = Math.Max(0.0, Math.Min(vpModelBox.MaxY, cl.MaxY) - Math.Max(vpModelBox.MinY, cl.MinY));
                                double ovArea = cix * ciy;
                                double clArea = Math.Max(1e-6, cl.Area);
                                bool centerInside = vpModelBox.Contains(cl.Center.X, cl.Center.Y);
                                if (centerInside || ovArea / clArea > 0.35)
                                {
                                    matchedClustersCount++;
                                    targetClusterBox = UnionBoxes(targetClusterBox, cl);
                                    if (cl.Width > viewW * 1.05 || cl.Height > viewH * 1.05 ||
                                        cl.MinX < vpModelBox.MinX - viewW * 0.03 || cl.MaxX > vpModelBox.MaxX + viewW * 0.03 ||
                                        cl.MinY < vpModelBox.MinY - viewH * 0.03 || cl.MaxY > vpModelBox.MaxY + viewH * 0.03)
                                    {
                                        clipped = true;
                                    }
                                }
                            }
                        }
                    }

                    // Check collisions between this Viewport and Paper Space tables / notes / stamps
                    foreach (var tb in tableBoxes)
                        if (BoxesOverlapWithMargin(vpBox, tb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { vpHdl, tb.handle }, UnionBoxes(vpBox, tb.box),
                                $"Видовой экран (#{vpHdl}) перекрывает таблицу (#{tb.handle}) на листе «{lay.Name}»",
                                "Уменьшите видовой экран (viewport_rect) или перенесите таблицу (dock='top_right').");
                        }
                    foreach (var nb in noteBoxes)
                        if (BoxesOverlapWithMargin(vpBox, nb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { vpHdl, nb.handle }, UnionBoxes(vpBox, nb.box),
                                $"Видовой экран (#{vpHdl}) перекрывает примечания (#{nb.handle}) на листе «{lay.Name}»",
                                "Сдвиньте примечания или подрежьте область видового экрана.");
                        }
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(vpBox, sb, 2.0))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { vpHdl, DwgHelpers.FormatHandle(st.Handle) }, UnionBoxes(vpBox, sb),
                                $"Видовой экран (#{vpHdl}) заходит на штамп на листе «{lay.Name}»",
                                "Уменьшите высоту видового экрана выше зоны штампа.");
                        }
                    }

                    // Check tiny (< 1.35 mm) AND oversized (> 14.5 mm) text on paper for texts visible inside this Viewport!
                    if (scaleDenom > 0.05 && viewW > 1e-4 && viewH > 1e-4)
                    {
                        foreach (var mt in modelTexts)
                        {
                            if (!mt.aabb.IsValid || !vpModelBox.Intersects(mt.aabb)) continue;
                            double paperMm = mt.height / scaleDenom;
                            if (paperMm > 0.05 && paperMm < 1.35)
                            {
                                tinyPaperTexts++;
                                if (tinyTextSamples.Count < 3)
                                    tinyTextSamples.Add($"#{mt.handle} ({paperMm:0.0} мм)");
                                if (tinyPaperTexts <= 4)
                                {
                                    AddIssue("tiny_paper_text", "low", "Model", new[] { mt.handle }, mt.aabb,
                                        $"Мелкий текст #{mt.handle} ({paperMm:0.0} мм на листе «{lay.Name}»)",
                                        "Увеличьте высоту текста (height) или укрупните масштаб видового экрана.",
                                        "model");
                                }
                            }
                            else if (paperMm > 14.5)
                            {
                                oversizedPaperTexts++;
                                string sn = mt.text.Length > 20 ? mt.text.Substring(0, 19) + "…" : mt.text;
                                if (oversizedTextSamples.Count < 3)
                                    oversizedTextSamples.Add($"«{sn}» (#{mt.handle}, {paperMm:0.0} мм на листе)");
                                if (oversizedPaperTexts <= 4)
                                {
                                    AddIssue("oversized_paper_text", "medium", "Model", new[] { mt.handle }, mt.aabb,
                                        $"Слишком крупный текст «{sn}» (#{mt.handle}, {paperMm:0.0} мм на листе «{lay.Name}»)",
                                        "Уменьшите высоту текста или согласуйте scale.",
                                        "model");
                                }
                            }
                        }
                    }

                    // Check scale consistency:
                    // (a) largest viewport on each layout vs explicit title-block МАСШТАБ/SCALE attribute;
                    // (b) ModelSpace Dimension annotation scales visible inside THIS viewport vs actual Viewport scale
                    double trueScaleDenom = scaleDenom * modelMmPerUnit;
                    if (trueScaleDenom > 0.05)
                    {
                        bool reportedStampMismatch = false;
                        if (ReferenceEquals(vp, largestVp))
                        {
                            foreach (var st in paperStamps)
                            {
                                var scAtt = st.Attributes?.FirstOrDefault(a =>
                                    a != null && DrawingStandardProfile.IsScaleAttributeTag(a.Tag) &&
                                    !string.IsNullOrWhiteSpace(a.Value));
                                if (scAtt != null)
                                {
                                    double stampDenom = GostStandards.ParseScaleDenominator(scAtt.Value, 0.0);
                                    if (stampDenom > 0.05 && Math.Abs(trueScaleDenom - stampDenom) / Math.Max(trueScaleDenom, stampDenom) > 0.15)
                                    {
                                        scaleMismatches++;
                                        reportedStampMismatch = true;
                                        string fixMsg = $"Лист «{lay.Name}»: в штампе указан масштаб {GostStandards.FormatScaleLabel(stampDenom)}, но фактический масштаб ВЭ {GostStandards.FormatScaleLabel(trueScaleDenom)} — согласуйте scale модели и штампа или проверьте единицы детали (мм 1:1).";
                                        fixes.Add(fixMsg);
                                        AddIssue("scale_mismatch", "high", lay.Name,
                                            new[] { vpHdl, DwgHelpers.FormatHandle(st.Handle) }, vpBox,
                                            $"Несовпадение масштаба штампа ({GostStandards.FormatScaleLabel(stampDenom)}) и ВЭ ({GostStandards.FormatScaleLabel(trueScaleDenom)})",
                                            fixMsg);
                                        break;
                                    }
                                }
                            }
                        }
                        if (!reportedStampMismatch)
                        {
                            var vpDimScales = vps.Count == 1
                                ? dimStyleScales
                                : modelDimsWithScale.Where(d => vpModelBox.Intersects(d.box)).Select(d => d.scaleFactor).ToList();
                            if (vpDimScales.Count > 0)
                            {
                                vpDimScales.Sort();
                                double medDimScale = vpDimScales[vpDimScales.Count / 2];
                                double ratio = medDimScale / scaleDenom;
                                if (ratio > 2.8 || ratio < 0.35)
                                {
                                    scaleMismatches++;
                                    string fixMsg = $"Лист «{lay.Name}»: масштаб размеров/аннотаций ({GostStandards.FormatScaleLabel(medDimScale * modelMmPerUnit)}) резко не совпадает с масштабом видового экрана ({GostStandards.FormatScaleLabel(trueScaleDenom)}) — задайте scale='{GostStandards.FormatScaleLabel(trueScaleDenom)}' (или проверьте единицы координат детали в мм 1:1).";
                                    fixes.Add(fixMsg);
                                    AddIssue("scale_mismatch", "high", lay.Name,
                                        new[] { vpHdl }, vpBox,
                                        $"Масштаб размеров ({GostStandards.FormatScaleLabel(medDimScale * modelMmPerUnit)}) не совпадает с ВЭ ({GostStandards.FormatScaleLabel(trueScaleDenom)})",
                                        fixMsg);
                                }
                            }
                        }
                    }

                    vpReports.Add(new JObject
                    {
                        ["layout"] = lay.Name,
                        ["handle"] = vpHdl,
                        ["scale"] = GostStandards.FormatScaleLabel(trueScaleDenom),
                        ["fill_ratio"] = Math.Round(fillRatio, 2),
                        ["clipped"] = clipped
                    });

                    if (modelBounds.IsValid && fillRatio <= 0.0)
                    {
                        emptyViews++;
                        string fixMsg = $"Лист «{lay.Name}»: в видовом экране нет ни одного объекта модели — проверьте model_bbox или центр вида.";
                        fixes.Add(fixMsg);
                        AddIssue("empty_viewport", "critical", lay.Name, new[] { vpHdl }, vpBox, $"Пустой видовой экран на листе «{lay.Name}»", fixMsg);
                    }

                    if (fillRatio > 0.0 && fillRatio < 0.14)
                    {
                        score -= 18;
                        string fixMsg = $"Лист «{lay.Name}»: чертёж занимает лишь {Math.Round(fillRatio * 100)}% видового экрана (слишком мелко). Проверьте масштаб scale или вынесите крупную таблицу на лист Paper Space (dock='top_right').";
                        fixes.Add(fixMsg);
                        AddIssue("viewport_underfill", "medium", lay.Name, new[] { vpHdl }, vpBox,
                            $"Мелкое заполнение ВЭ ({Math.Round(fillRatio * 100)}%) на листе «{lay.Name}»",
                            fixMsg);
                    }
                    else if (clipped)
                    {
                        score -= 15;
                        string fixMsg = $"Лист «{lay.Name}»: модель частично обрезается границами видового экрана — увеличьте знаменатель scale или используйте формат листа покрупнее.";
                        fixes.Add(fixMsg);
                        AddIssue("viewport_clipped", "high", lay.Name, new[] { vpHdl }, vpBox,
                            $"Модель обрезается видовым экраном на листе «{lay.Name}»",
                            fixMsg);
                    }

                    if (!clipped && fillRatio >= 0.14 &&
                        matchedClustersCount == 1 && targetClusterBox.IsValid &&
                        vpModelBox.IsValid && viewW > 1e-4 && viewH > 1e-4)
                    {
                        double relDx = Math.Abs(targetClusterBox.Center.X - vpModelBox.Center.X) / viewW;
                        double relDy = Math.Abs(targetClusterBox.Center.Y - vpModelBox.Center.Y) / viewH;
                        if (relDx > 0.25 || relDy > 0.25)
                        {
                            offCenterViewports++;
                            string fixMsg = $"Лист «{lay.Name}»: вид существенно смещён от центра видового экрана (Δx={Math.Round(relDx * 100)}%, Δy={Math.Round(relDy * 100)}%) — отцентрируйте ViewCenter на модели.";
                            fixes.Add(fixMsg);
                            AddIssue("off_center_viewport", "medium", lay.Name, new[] { vpHdl }, vpBox,
                                $"Смещение вида к краю рамки на листе «{lay.Name}»",
                                fixMsg);
                        }
                    }
                }
            }

            if (tableOverflows > 0)
            {
                score -= Math.Min(30, tableOverflows * 8);
                fixes.Add($"Обнаружено {tableOverflows} ячеек таблиц с выходом текста за границы — расширьте col_widths.");
            }
            if (paperCollisions > 0)
            {
                score -= Math.Min(35, paperCollisions * 15);
                fixes.Add($"Коллизия компоновки Paper Space ({paperCollisions} совпадений: ВЭ/таблица/примечания/штамп/рамка) — используйте dock='top_right', скорректируйте viewport_rect или перенесите таблицу на лист продолжения.");
            }
            if (textOverlaps > 0)
            {
                score -= Math.Min(25, textOverlaps * 4);
                fixes.Add($"Найдено {textOverlaps} пересечений подписей/блоков в ModelSpace — включите auto_resolve_overlaps=true или вынесите таблицу на лист.");
            }
            if (geometryTextCrossings > 0)
            {
                score -= Math.Min(20, geometryTextCrossings * 3);
                string samplesStr = crossedLabelSamples.Count > 0 ? $" ({string.Join(", ", crossedLabelSamples)})" : "";
                fixes.Add($"Найдено {geometryTextCrossings} подписей, перечёркнутых линиями{samplesStr} — сместите эти подписи (modify_dwg_geometry move) или включите background_mask.");
            }
            if (overlappingDimensions > 0)
            {
                score -= Math.Min(20, overlappingDimensions * 5);
                fixes.Add($"Найдено {overlappingDimensions} накладывающихся размерных цепочек — уберите дублирующиеся размеры или отключите auto_dimension при наличии spds_grid.");
            }
            if (interiorDimChains > 0)
            {
                score -= Math.Min(18, interiorDimChains * 5);
                fixes.Add($"Найдено {interiorDimChains} размерных цепочек внутри плотного контура — вынесите их ярусами за внешний габарит.");
            }
            if (unclosedHatches > 0)
            {
                score -= Math.Min(25, unclosedHatches * 10);
                fixes.Add($"Найдено {unclosedHatches} незамкнутых штриховок в ModelSpace — замкните граничные полилинии/цепочки (IsClosed=true).");
            }
            if (clearanceArcConflicts > 0)
            {
                score -= Math.Min(30, clearanceArcConflicts * 12);
                fixes.Add($"Найдено {clearanceArcConflicts} пересечений дуг открывания/зазоров со стенами или другими дверями — проверьте направление swing.");
            }
            if (offCenterViewports > 0)
            {
                score -= Math.Min(16, offCenterViewports * 8);
            }
            if (orphanRoomTags > 0)
            {
                score -= Math.Min(25, orphanRoomTags * 10);
                string rStr = orphanRoomSamples.Count > 0 ? $" ({string.Join(", ", orphanRoomSamples)})" : "";
                fixes.Add($"Марки помещений за пределами контура стен: {orphanRoomTags} шт.{rStr} — проверьте координаты rooms[].rect ([x,y,w,h] vs [x1,y1,x2,y2]).");
            }
            if (tinyPaperTexts > 0)
            {
                score -= Math.Min(15, tinyPaperTexts * 2);
                string tStr = tinyTextSamples.Count > 0 ? $" ({string.Join(", ", tinyTextSamples)})" : "";
                fixes.Add($"Найдено {tinyPaperTexts} подписей мельче 1.35 мм на листе{tStr} (нечитаемы при печати) — увеличьте height или масштаб.");
            }
            if (oversizedPaperTexts > 0)
            {
                score -= Math.Min(15, oversizedPaperTexts * 4);
                string oStr = oversizedTextSamples.Count > 0 ? $" ({string.Join(", ", oversizedTextSamples)})" : "";
                fixes.Add($"Найдено {oversizedPaperTexts} гигантских подписей крупнее 14.5 мм на листе{oStr} (норма 2.5–7 мм) — уменьшите height или согласуйте scale.");
            }
            if (scaleMismatches > 0)
            {
                score -= Math.Min(20, scaleMismatches * 12);
            }

            score -= Math.Min(80, emptyViews * 40);

            var falseDims = DimensionsWithForeignValue(doc, modelMmPerUnit);
            foreach (var (dim, said, measured) in falseDims.Take(8))
            {
                string text = FormattableString.Invariant($"Размер подписан «{said}», а измерено {measured:0.##}.");
                AddIssue("false_dimension", "critical", "Model", new[] { DwgHelpers.FormatHandle(dim.Handle) },
                    GeometryMath2D.ComputeEntityBounds(dim, Xform2D.Identity), text, "Уберите текст размера, чтобы показывалось измеренное значение, или исправьте геометрию.");
            }
            if (falseDims.Count > 0)
            {
                score -= Math.Min(60, falseDims.Count * 20);
                fixes.Add($"Размеров, у которых число на чертеже не равно измеренному: {falseDims.Count}.");
            }

            int duplicates = CountDuplicates(doc, out var duplicateHandles);
            if (duplicates > 0)
            {
                score -= Math.Min(30, duplicates * 2);
                string fixMsg = $"Одинаковых объектов, лежащих друг на друге: {duplicates}. Удалите повторы.";
                fixes.Add(fixMsg);
                AddIssue("duplicate_entities", "medium", "Model", duplicateHandles, Box2D.Empty, fixMsg, fixMsg);
            }

            bool nothingDrawn = !modelBounds.IsValid && !doc.Layouts.Where(l => l.IsPaperSpace && l.AssociatedBlock != null)
                .SelectMany(l => l.AssociatedBlock.Entities)
                .Any(e => e is TableEntity || e is MText || e is Dimension || e is Circle || e is Hatch || (e is Viewport vp && !vp.RepresentsPaper) ||
                          (e is Insert ins && !DrawingStandardProfile.IsTitleBlockName(ins.Block?.Name)));
            if (nothingDrawn)
            {
                score -= 60;
                const string fixMsg = "В чертеже нет содержимого: модель пуста, на листах только рамка и основная надпись.";
                fixes.Add(fixMsg);
                AddIssue("empty_drawing", "critical", "Model", null, Box2D.Empty, fixMsg, "Постройте чертёж или проверьте, почему объекты не созданы.");
            }

            score = Math.Max(0, Math.Min(100, score));
            string grade = score >= 90 ? "A" : (score >= 75 ? "B" : (score >= 55 ? "C" : "D"));

            var topIssuesArr = new JArray();
            foreach (var iss in issues.OrderBy(i => i.rank).Take(8))
            {
                var effBox = iss.bbox;
                bool validBox = effBox.IsValid &&
                                !double.IsInfinity(effBox.MinX) && !double.IsNaN(effBox.MinX) &&
                                !double.IsInfinity(effBox.MinY) && !double.IsNaN(effBox.MinY) &&
                                !double.IsInfinity(effBox.MaxX) && !double.IsNaN(effBox.MaxX) &&
                                !double.IsInfinity(effBox.MaxY) && !double.IsNaN(effBox.MaxY);
                if (!validBox && modelBounds.IsValid)
                {
                    effBox = modelBounds;
                    validBox = true;
                }
                if (!validBox)
                {
                    effBox = new Box2D(0.0, 0.0, 1.0, 1.0);
                }
                if (Math.Abs(effBox.MaxX - effBox.MinX) < 1e-6 && Math.Abs(effBox.MaxY - effBox.MinY) < 1e-6)
                {
                    effBox = effBox.Inflate(1.0);
                }

                var io = new JObject
                {
                    ["kind"] = iss.kind,
                    ["severity"] = iss.severity,
                    ["layout"] = iss.layout,
                    ["space"] = iss.space,
                    ["handles"] = new JArray(iss.handles),
                    ["bbox"] = new JArray(
                        Math.Round(effBox.MinX, 2),
                        Math.Round(effBox.MinY, 2),
                        Math.Round(effBox.MaxX, 2),
                        Math.Round(effBox.MaxY, 2)),
                    ["summary"] = iss.summary,
                    ["fix_hint"] = iss.fixHint
                };
                topIssuesArr.Add(io);
            }

            return new JObject
            {
                ["score"] = score,
                ["grade"] = grade,
                ["viewports"] = vpReports,
                ["table_cell_overflows"] = tableOverflows,
                ["paper_space_collisions"] = paperCollisions,
                ["text_overlaps"] = textOverlaps,
                ["geometry_text_crossings"] = geometryTextCrossings,
                ["overlapping_dimensions"] = overlappingDimensions,
                ["interior_dimension_chains"] = interiorDimChains,
                ["unclosed_hatches"] = unclosedHatches,
                ["clearance_arc_conflicts"] = clearanceArcConflicts,
                ["off_center_viewports"] = offCenterViewports,
                ["orphan_room_tags"] = orphanRoomTags,
                ["tiny_paper_texts"] = tinyPaperTexts,
                ["oversized_paper_texts"] = oversizedPaperTexts,
                ["scale_mismatches"] = scaleMismatches,
                ["false_dimensions"] = falseDims.Count,
                ["duplicate_entities"] = duplicates,
                ["empty_viewports"] = emptyViews,
                ["top_issues"] = topIssuesArr,
                ["actionable_fixes"] = new JArray(fixes)
            };
        }

        private static readonly System.Text.RegularExpressions.Regex PlainNumber = new System.Text.RegularExpressions.Regex(
            @"^[ØR⌀□\s]*(\d[\d\s]*(?:[.,]\d+)?)\s*(?:мм|mm)?$", System.Text.RegularExpressions.RegexOptions.CultureInvariant);

        /// <summary>Dimensions whose typed number is not the measured one, in drawing units, millimetres or metres.</summary>
        private static List<(Dimension dim, string said, double measured)> DimensionsWithForeignValue(CadDocument doc, double mmPerUnit)
        {
            var res = new List<(Dimension, string, double)>();
            foreach (var dim in doc.ModelSpace.Entities.OfType<Dimension>())
            {
                if (dim is DimensionAngular2Line || dim is DimensionAngular3Pt || string.IsNullOrWhiteSpace(dim.Text)) continue;
                var m = PlainNumber.Match(dim.Text.Replace("%%c", "Ø").Replace("%%C", "Ø").Trim());
                if (!m.Success) continue;
                string raw = m.Groups[1].Value;
                string digits = System.Text.RegularExpressions.Regex.Replace(raw, @"\s", "").Replace(',', '.');
                if (!double.TryParse(digits, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double said)) continue;
                double measured = Math.Abs(dim.Measurement);
                if (measured < 1e-9 || said <= 0) continue;
                int point = digits.IndexOf('.');
                double rounding = 0.6 * Math.Pow(10, point < 0 ? 0 : -(digits.Length - point - 1));
                bool same = false;
                double factor = dim.Style?.LinearScaleFactor ?? 1.0;
                foreach (double k in new[] { 1.0, factor, 1000.0, 0.001, mmPerUnit, mmPerUnit * 0.001 })
                    same = same || Math.Abs(measured * k - said) <= Math.Max(rounding, said * 0.002);
                if (!same && !HasBreak(doc, dim)) res.Add((dim, dim.Text.Trim(), measured));
            }
            return res;
        }

        /// <summary>A break line across the measured length: such a dimension states the real length (GOST 2.307).</summary>
        private static bool HasBreak(CadDocument doc, Dimension dim)
        {
            if (!(dim is DimensionAligned d)) return false;
            bool horizontal = Math.Abs(d.SecondPoint.X - d.FirstPoint.X) >= Math.Abs(d.SecondPoint.Y - d.FirstPoint.Y);
            double lo = horizontal ? Math.Min(d.FirstPoint.X, d.SecondPoint.X) : Math.Min(d.FirstPoint.Y, d.SecondPoint.Y);
            double hi = horizontal ? Math.Max(d.FirstPoint.X, d.SecondPoint.X) : Math.Max(d.FirstPoint.Y, d.SecondPoint.Y);
            return doc.ModelSpace.Entities.OfType<LwPolyline>().Any(pl =>
            {
                if (pl.IsClosed || pl.Vertices.Count < 4 || pl.Vertices.Count > 8) return false;
                var b = GeometryMath2D.ComputeEntityBounds(pl, Xform2D.Identity);
                double from = horizontal ? b.MinX : b.MinY, to = horizontal ? b.MaxX : b.MaxY;
                return from > lo && to < hi && to - from < 0.25 * (hi - lo) && to - from < (horizontal ? b.Height : b.Width);
            });
        }

        private static int CountDuplicates(CadDocument doc, out List<string> handles)
        {
            var seen = new HashSet<string>(StringComparer.Ordinal);
            handles = new List<string>();
            int n = 0;
            string P(double x, double y, double z = 0) => FormattableString.Invariant($"{Math.Round(x, 4)};{Math.Round(y, 4)};{Math.Round(z, 4)}|");
            foreach (var e in doc.ModelSpace.Entities)
            {
                if (e == null) continue;
                string key;
                if (e is Line ln)
                {
                    string a = P(ln.StartPoint.X, ln.StartPoint.Y, ln.StartPoint.Z), b = P(ln.EndPoint.X, ln.EndPoint.Y, ln.EndPoint.Z);
                    key = "L" + (string.CompareOrdinal(a, b) < 0 ? a + b : b + a);
                }
                else if (e is Arc arc) key = "A" + P(arc.Center.X, arc.Center.Y, arc.Radius) + P(arc.StartAngle, arc.EndAngle);
                else if (e is Circle c) key = "C" + P(c.Center.X, c.Center.Y, c.Radius) + P(c.Center.Z, c.Normal.Z);
                else if (e is LwPolyline pl) key = "P" + (pl.IsClosed ? "1" : "0") + pl.Elevation + "|" + string.Concat(pl.Vertices.Select(v => P(v.Location.X, v.Location.Y, v.Bulge)));
                else if (e is TextEntity t) key = "T" + P(t.InsertPoint.X, t.InsertPoint.Y, t.Rotation) + t.Value;
                else if (e is Insert i && !(e is TableEntity)) key = "I" + P(i.InsertPoint.X, i.InsertPoint.Y, i.Rotation) + P(i.XScale, i.YScale, i.InsertPoint.Z) + i.Block?.Name;
                else continue;
                if (seen.Add((e.Layer?.Name ?? "0") + "|" + key)) continue;
                n++;
                if (handles.Count < 4) handles.Add(DwgHelpers.FormatHandle(e.Handle));
            }
            return n;
        }

        private static bool IsNonObstacleLayerForTextCrossing(string lyr)
        {
            if (string.IsNullOrWhiteSpace(lyr)) return false;
            return DrawingStandardProfile.IsLeaderOrCalloutLayer(lyr) ||
                   DrawingStandardProfile.IsAxisLayer(lyr) ||
                   DrawingStandardProfile.IsStampOrFrameLayer(lyr) ||
                   lyr.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Ось", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("AXES", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Сетк", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Размер", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Помещен", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("ROOM", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DEFPOINTS", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool SegmentCrossesBoxInterior(XY a, XY b, Box2D box, double minClipLen = 0.0)
        {
            // Liang-Barsky parametric clipping against box
            double dx = b.X - a.X, dy = b.Y - a.Y;
            double segLen = Math.Sqrt(dx * dx + dy * dy);
            if (segLen < 1e-7) return false;
            double t0 = 0.0, t1 = 1.0;
            bool Clip(double p, double q)
            {
                if (Math.Abs(p) < 1e-9) return q >= 0.0;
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
            if (minClipLen > 1e-6)
                return clippedLen > minClipLen;
            // Require strictly crossing through the interior (not merely touching an endpoint on the border)
            return (t1 - t0) > 0.02 && t0 > 0.01 && t1 < 0.99;
        }

        private static bool BoxesOverlapWithMargin(Box2D a, Box2D b, double margin)
        {
            double ox = Math.Min(a.MaxX, b.MaxX) - Math.Max(a.MinX, b.MinX);
            double oy = Math.Min(a.MaxY, b.MaxY) - Math.Max(a.MinY, b.MinY);
            return ox > margin && oy > margin;
        }

        private static int CountTableCellOverflows(TableEntity tbl)
        {
            if (tbl?.Block?.Entities == null || tbl.Columns == null || tbl.Rows == null) return 0;
            var colW = tbl.Columns.Select(c => c.Width).ToArray();
            var rowH = tbl.Rows.Select(r => r.Height).ToArray();
            if (colW.Length == 0 || rowH.Length == 0) return 0;

            var cells = new List<Box2D>();
            double y = 0.0;
            for (int r = 0; r < rowH.Length; r++)
            {
                double x = 0.0;
                for (int c = 0; c < colW.Length; c++)
                {
                    cells.Add(new Box2D(x, y - rowH[r], x + colW[c], y));
                    x += colW[c];
                }
                y -= rowH[r];
            }

            int overflows = 0;
            foreach (var ent in tbl.Block.Entities.OfType<MText>())
            {
                string pl = DwgHelpers.GetMTextPlain(ent);
                if (string.IsNullOrWhiteSpace(pl)) continue;
                var a = new XY(ent.InsertPoint.X, ent.InsertPoint.Y);
                var cell = cells.FirstOrDefault(b => a.X >= b.MinX - 0.1 && a.X <= b.MaxX + 0.1 && a.Y >= b.MinY - 0.1 && a.Y <= b.MaxY + 0.1);
                if (!cell.IsValid) continue;

                double wf = TextMetrics.ExtractMTextWidthFactor(ent);
                var box = TextMetrics.ComputeTextObb(pl, a, ent.Height, wf, ent.Rotation, ent.AttachmentPoint, ent.RectangleWidth).ToAabb();
                if (box.MinX < cell.MinX - 0.1 || box.MaxX > cell.MaxX + 0.1 ||
                    box.MinY < cell.MinY - 0.1 || box.MaxY > cell.MaxY + 0.1)
                {
                    overflows++;
                }
            }
            return overflows;
        }

        private static bool IsAuxLayerSkippedForClearanceArc(string lyr)
        {
            if (string.IsNullOrWhiteSpace(lyr)) return false;
            return DrawingStandardProfile.IsAxisLayer(lyr) ||
                   DrawingStandardProfile.IsStampOrFrameLayer(lyr) ||
                   lyr.IndexOf("Ось", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("AXES", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Сетк", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Размер", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DIM", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DEFPOINTS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Облак", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Помещен", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("ROOM", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool IsDoorOrClearanceLayer(string lyr)
        {
            if (string.IsNullOrWhiteSpace(lyr)) return false;
            return lyr.IndexOf("Двер", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DOOR", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Зазор", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("CLEAR", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Окн", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("WINDOW", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool IsClearanceCandidateArc(double radius, double sweepRad, double unitsPerMm = 1.0)
        {
            return radius >= 400.0 * unitsPerMm && radius <= 1500.0 * unitsPerMm &&
                   sweepRad >= (60.0 * Math.PI / 180.0) &&
                   sweepRad <= (120.0 * Math.PI / 180.0);
        }

        private static double Wrap0To2Pi(double rad)
        {
            double twoPi = 2.0 * Math.PI;
            double a = rad % twoPi;
            if (a < 0.0) a += twoPi;
            return a;
        }

        private static void ComputeCcwArcFromThreePoints(
            XY center, XY pStart, XY pMid, XY pEnd,
            out double startRad, out double sweepRad)
        {
            double a0 = Wrap0To2Pi(Math.Atan2(pStart.Y - center.Y, pStart.X - center.X));
            double am = Wrap0To2Pi(Math.Atan2(pMid.Y - center.Y, pMid.X - center.X));
            double a1 = Wrap0To2Pi(Math.Atan2(pEnd.Y - center.Y, pEnd.X - center.X));
            double ccwEnd = Wrap0To2Pi(a1 - a0);
            double ccwMid = Wrap0To2Pi(am - a0);
            if (ccwMid <= ccwEnd + 1e-4)
            {
                startRad = a0;
                sweepRad = ccwEnd;
            }
            else
            {
                startRad = a1;
                sweepRad = Wrap0To2Pi(a0 - a1);
            }
        }

        private static bool PointInArcSectorInterior(XY p, XY center, double radius, double startRad, double sweepRad, double unitsPerMm = 1.0)
        {
            double dx = p.X - center.X, dy = p.Y - center.Y;
            double r = Math.Sqrt(dx * dx + dy * dy);
            if (r < 85.0 * unitsPerMm || r > radius - 45.0 * unitsPerMm) return false;
            double rel = Wrap0To2Pi(Math.Atan2(dy, dx) - startRad);
            double angPad = Math.Min(sweepRad * 0.2, 8.0 * Math.PI / 180.0);
            return rel >= angPad && rel <= sweepRad - angPad;
        }

        private static bool SegmentEntersArcSectorInterior(XY a, XY b, XY center, double radius, double startRad, double sweepRad, double unitsPerMm = 1.0)
        {
            double len = GeometryMath2D.Distance(a, b);
            if (len < 20.0 * unitsPerMm) return false;
            int steps = Math.Max(6, Math.Min(32, (int)Math.Ceiling(len / Math.Max(1e-6, 35.0 * unitsPerMm))));
            for (int i = 1; i < steps; i++)
            {
                double t = (double)i / steps;
                var pt = new XY(a.X + (b.X - a.X) * t, a.Y + (b.Y - a.Y) * t);
                if (PointInArcSectorInterior(pt, center, radius, startRad, sweepRad, unitsPerMm))
                    return true;
            }
            return false;
        }

        private static bool ArcSectorsOverlapInterior(
            XY cA, double rA, double sA, double swA,
            XY cB, double rB, double sB, double swB,
            double unitsPerMm = 1.0)
        {
            double[] rFracs = new[] { 0.30, 0.52, 0.72, 0.88 };
            double[] aFracs = new[] { 0.16, 0.38, 0.62, 0.84 };
            int hits = 0;
            for (int ri = 0; ri < rFracs.Length; ri++)
            {
                double rr = rA * rFracs[ri];
                for (int ai = 0; ai < aFracs.Length; ai++)
                {
                    double ang = sA + swA * aFracs[ai];
                    var pt = new XY(cA.X + rr * Math.Cos(ang), cA.Y + rr * Math.Sin(ang));
                    if (PointInArcSectorInterior(pt, cB, rB, sB, swB, unitsPerMm))
                    {
                        hits++;
                        if (hits >= 2) return true;
                    }
                }
            }
            hits = 0;
            for (int ri = 0; ri < rFracs.Length; ri++)
            {
                double rr = rB * rFracs[ri];
                for (int ai = 0; ai < aFracs.Length; ai++)
                {
                    double ang = sB + swB * aFracs[ai];
                    var pt = new XY(cB.X + rr * Math.Cos(ang), cB.Y + rr * Math.Sin(ang));
                    if (PointInArcSectorInterior(pt, cA, rA, sA, swA, unitsPerMm))
                    {
                        hits++;
                        if (hits >= 2) return true;
                    }
                }
            }
            return false;
        }

        private static bool IsHatchClosed(Hatch hatch, double unitsPerMm, out string reason)
        {
            reason = "";
            if (hatch == null || hatch.Paths == null || hatch.Paths.Count == 0)
            {
                reason = "отсутствуют контуры границы";
                return false;
            }
            double closeTol2 = 2.0 * unitsPerMm;
            double closeTolChain = 2.5 * unitsPerMm;
            foreach (var bp in hatch.Paths)
            {
                if (bp == null || bp.Edges == null || bp.Edges.Count == 0)
                {
                    reason = "пустой граничный контур";
                    return false;
                }
                if (bp.Edges.Count == 1 && bp.Edges[0] is Hatch.BoundaryPath.Polyline plEdge)
                {
                    // Two vertices with arcs are a full circle.
                    if (plEdge.Vertices == null || plEdge.Vertices.Count < (plEdge.HasBulge ? 2 : 3))
                    {
                        reason = "менее 3 вершин полилинии";
                        return false;
                    }
                    if (!plEdge.IsClosed)
                    {
                        var p0 = new XY(plEdge.Vertices[0].X, plEdge.Vertices[0].Y);
                        var pLast = new XY(plEdge.Vertices[plEdge.Vertices.Count - 1].X, plEdge.Vertices[plEdge.Vertices.Count - 1].Y);
                        if (GeometryMath2D.Distance(p0, pLast) > closeTol2)
                        {
                            reason = $"разрыв полилинии границы ({Math.Round(GeometryMath2D.Distance(p0, pLast) / unitsPerMm, 1)} мм)";
                            return false;
                        }
                    }
                    continue;
                }

                var openEndpoints = new List<XY>();
                int openSegCount = 0;
                bool hasUnknownEdge = false;
                foreach (var edge in bp.Edges)
                {
                    if (edge is Hatch.BoundaryPath.Line ln)
                    {
                        openEndpoints.Add(ln.Start);
                        openEndpoints.Add(ln.End);
                        openSegCount++;
                    }
                    else if (edge is Hatch.BoundaryPath.Arc arc)
                    {
                        double sw = Math.Abs(arc.EndAngle - arc.StartAngle);
                        if (sw >= 2.0 * Math.PI - 0.05) continue;
                        var pts = GeometryMath2D.SampleArc(arc.Center, arc.Radius, arc.StartAngle, arc.EndAngle, arc.CounterClockWise, 16);
                        if (pts != null && pts.Count >= 2)
                        {
                            openEndpoints.Add(pts[0]);
                            openEndpoints.Add(pts[pts.Count - 1]);
                            openSegCount++;
                        }
                    }
                    else if (edge is Hatch.BoundaryPath.Polyline pl && pl.Vertices != null && pl.Vertices.Count >= 2)
                    {
                        if (!pl.IsClosed)
                        {
                            var p0 = new XY(pl.Vertices[0].X, pl.Vertices[0].Y);
                            var pLast = new XY(pl.Vertices[pl.Vertices.Count - 1].X, pl.Vertices[pl.Vertices.Count - 1].Y);
                            if (GeometryMath2D.Distance(p0, pLast) > closeTol2)
                            {
                                openEndpoints.Add(p0);
                                openEndpoints.Add(pLast);
                                openSegCount++;
                            }
                        }
                    }
                    else
                    {
                        hasUnknownEdge = true;
                    }
                }

                if (hasUnknownEdge) continue;
                if (openSegCount == 1)
                {
                    reason = "одиночный незамкнутый сегмент границы";
                    return false;
                }
                for (int i = 0; i < openEndpoints.Count; i++)
                {
                    bool matched = false;
                    for (int j = 0; j < openEndpoints.Count; j++)
                    {
                        if (i == j) continue;
                        if (GeometryMath2D.Distance(openEndpoints[i], openEndpoints[j]) <= closeTolChain)
                        {
                            matched = true;
                            break;
                        }
                    }
                    if (!matched)
                    {
                        reason = "разрыв цепочки рёбер границы > 2.5 мм";
                        return false;
                    }
                }
            }
            return true;
        }
    }
}
