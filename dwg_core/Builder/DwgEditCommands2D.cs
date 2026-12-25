using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using static System.Math;

namespace AiDwgCore.Builder
{
    /// <summary>Result counters shared by native 2D edit commands (NAT01).</summary>
    internal sealed class EditResult2D
    {
        public int AddedCount;
        public int DeletedCount;
        public int TransformedCount;
        public readonly List<Entity> Created = new List<Entity>();
        public readonly Dictionary<ulong, ulong> HandleRemap = new Dictionary<ulong, ulong>();
        public readonly JObject Details = new JObject();
    }

    /// <summary>
    /// NAT01: classic AutoCAD 2D editing commands on existing DWG entities:
    /// EXPLODE, BURST, JOIN/PEDIT Join, FILLET, CHAMFER, TRIM, EXTEND, ALIGN.
    /// Reuses the analytical CurveEditing2D / PolylineEditing2D kernels.
    /// </summary>
    internal static class DwgEditCommands2D
    {
        private static bool Finite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);
        private static bool Finite(XY p) => Finite(p.X) && Finite(p.Y);

        private static XY P(JToken t, XY fallback = default)
        {
            try
            {
                if (t == null) return fallback;
                return PrimitiveBuilder.ParseXY(t);
            }
            catch
            {
                return fallback;
            }
        }

        private static (BlockRecord block, Entity entity) FindEntityOwner(CadDocument doc, ulong handle)
        {
            if (doc == null || handle == 0) return (null, null);
            foreach (var lay in DwgHelpers.GetLayouts(doc))
            {
                var blk = lay.Block;
                if (blk?.Entities == null) continue;
                foreach (var e in blk.Entities)
                {
                    if (e != null && e.Handle == handle) return (blk, e);
                }
            }
            foreach (var blk in doc.BlockRecords)
            {
                if (blk?.Entities == null) continue;
                foreach (var e in blk.Entities)
                {
                    if (e != null && e.Handle == handle) return (blk, e);
                }
            }
            return (null, null);
        }

        private static List<ulong> ReadHandleList(JToken token)
        {
            var outList = new List<ulong>();
            if (token == null || token.Type == JTokenType.Null) return outList;
            if (token is JArray arr)
            {
                foreach (var a in arr)
                    if (DwgHelpers.TryParseHandle(a?.ToString(), out ulong h) && h != 0 && !outList.Contains(h))
                        outList.Add(h);
            }
            else
            {
                foreach (var part in token.ToString().Split(new[] { ',', ';', ' ' }, StringSplitOptions.RemoveEmptyEntries))
                    if (DwgHelpers.TryParseHandle(part, out ulong h) && h != 0 && !outList.Contains(h))
                        outList.Add(h);
            }
            return outList;
        }

        private static List<CurvePiece2D> ExtractPieces(Entity ent)
        {
            if (ent == null) return new List<CurvePiece2D>();
            var arr = CurvePiece2D.Extract(ent, Xform2D.Identity);
            if (arr != null) return arr.ToList();
            if (CurveEditing2D.FromEntity(ent, out var one)) return new List<CurvePiece2D> { one };
            return new List<CurvePiece2D>();
        }

        private static double PieceDistance(CurvePiece2D a, CurvePiece2D b)
        {
            var contacts = CurveIntersections2D.Find(a, b, 1e-6);
            if (contacts.Count > 0 || contacts.Overlap) return 0.0;
            double d = double.MaxValue;
            void Consider(XY p, CurvePiece2D q)
            {
                if (!Finite(p)) return;
                try { d = Min(d, GeometryMath2D.Distance(p, q.Closest(p))); } catch { }
            }
            Consider(a.A, b); Consider(a.B, b);
            Consider(b.A, a); Consider(b.B, a);
            if (a.IsArc && !a.Full) Consider(a.AtAngle(a.Start + a.Sweep * 0.5), b);
            if (b.IsArc && !b.Full) Consider(b.AtAngle(b.Start + b.Sweep * 0.5), a);
            return d;
        }

        private static XY FarthestKeepPoint(CurvePiece2D target, CurvePiece2D other, XY? explicitPoint)
        {
            if (explicitPoint.HasValue && Finite(explicitPoint.Value)) return explicitPoint.Value;
            var candidates = new List<XY> { target.A, target.B };
            if (target.IsArc)
            {
                if (target.Full) candidates.Add(target.AtAngle(0));
                else candidates.Add(target.AtAngle(target.Start + target.Sweep * 0.5));
            }
            XY best = candidates[0];
            double bestD = -1;
            foreach (var c in candidates)
            {
                double d;
                try { d = GeometryMath2D.Distance(c, other.Closest(c)); } catch { d = 0; }
                if (d > bestD) { bestD = d; best = c; }
            }
            return best;
        }

        private static CurvePiece2D OrientLike(CurvePiece2D piece, CurvePiece2D original)
        {
            if (GeometryMath2D.Distance(piece.A, original.A) <= GeometryMath2D.Distance(piece.B, original.A)) return piece;
            return piece.IsArc
                ? new CurvePiece2D(piece.Center, piece.Radius, piece.Start + piece.Sweep, -piece.Sweep)
                : new CurvePiece2D(piece.B, piece.A);
        }

        private static bool PieceEquivalent(CurvePiece2D a, CurvePiece2D b, double tol)
        {
            if (a.IsArc != b.IsArc) return false;
            if (GeometryMath2D.Distance(a.A, b.A) > tol || GeometryMath2D.Distance(a.B, b.B) > tol) return false;
            if (!a.IsArc) return true;
            return GeometryMath2D.Distance(a.Center, b.Center) <= tol && Abs(a.Radius - b.Radius) <= tol &&
                   Abs(a.Sweep - b.Sweep) <= Max(tol, 1e-6);
        }

        private static void ReplaceWholeEntity(BlockRecord owner, Entity oldEntity, Entity newEntity, EditResult2D res)
        {
            if (owner?.Entities == null || newEntity == null) return;
            ulong oldHandle = oldEntity != null ? oldEntity.Handle : 0;
            if (!owner.Entities.Remove(oldEntity)) return;
            owner.Entities.Add(newEntity);
            if (oldHandle != 0 && newEntity.Handle != 0 && oldHandle != newEntity.Handle)
                res.HandleRemap[oldHandle] = newEntity.Handle;
            res.TransformedCount++;
            res.Created.Add(newEntity);
        }

        /// <summary>Replace one segment of a polyline (or a whole line/arc/circle) with a trimmed/extended/filleted piece.</summary>
        private static bool ReplacePiece(CadDocument doc, BlockRecord owner, Entity oldEntity, int segIndex,
            CurvePiece2D newPiece, EditResult2D res, List<string> warnings)
        {
            if (oldEntity == null || owner?.Entities == null) return false;
            if (oldEntity is LwPolyline || oldEntity is Polyline2D)
            {
                var oldPieces = CurvePiece2D.Extract(oldEntity, Xform2D.Identity);
                if (oldPieces == null || oldPieces.Length == 0)
                {
                    warnings.Add($"Не удалось извлечь сегменты полилинии #{DwgHelpers.FormatHandle(oldEntity.Handle)}.");
                    return false;
                }
                int idx = segIndex;
                if (idx < 0 || idx >= oldPieces.Length) idx = FindClosestSegmentIndex(oldPieces, newPiece.A);
                var updated = oldPieces.ToArray();
                updated[idx] = OrientLike(newPiece, oldPieces[idx]);
                bool closed = oldEntity is LwPolyline lpOld ? lpOld.IsClosed : ((Polyline2D)oldEntity).IsClosed;
                var np = CurveEditing2D.BuildLwPolyline(updated, closed, oldEntity);
                if (np == null) return false;
                ReplaceWholeEntity(owner, oldEntity, np, res);
                return true;
            }
            var replacement = CurveEditing2D.ToEntity(newPiece, oldEntity);
            ReplaceWholeEntity(owner, oldEntity, replacement, res);
            return true;
        }

        private static int FindClosestSegmentIndex(CurvePiece2D[] pieces, XY point)
        {
            int best = 0;
            double bestD = double.MaxValue;
            for (int i = 0; i < pieces.Length; i++)
            {
                try
                {
                    double d = GeometryMath2D.Distance(point, pieces[i].Closest(point));
                    if (d < bestD) { bestD = d; best = i; }
                }
                catch { }
            }
            return best;
        }

        // ==================== EXPLODE / BURST ====================

        private static Entity AttributeToText(AttributeEntity attr, Insert parent)
        {
            if (attr == null) return null;
            var t = new TextEntity
            {
                Value = attr.Value ?? "",
                InsertPoint = attr.InsertPoint,
                AlignmentPoint = attr.AlignmentPoint,
                Height = attr.Height > 1e-9 ? attr.Height : 2.5,
                Rotation = attr.Rotation,
                HorizontalAlignment = attr.HorizontalAlignment,
                VerticalAlignment = attr.VerticalAlignment,
                ObliqueAngle = attr.ObliqueAngle,
                WidthFactor = attr.WidthFactor > 1e-9 ? attr.WidthFactor : 1.0,
                Style = attr.Style,
                Mirror = attr.Mirror,
                Normal = attr.Normal,
                Thickness = attr.Thickness,
                LineTypeScale = attr.LineTypeScale > 0 ? attr.LineTypeScale : 1.0,
                Layer = attr.Layer,
                Color = attr.Color,
                LineType = attr.LineType,
                LineWeight = attr.LineWeight
            };
            // ByBlock/ByLayer and layer 0 inherit from the insert (same rule as EXPLODE/BURST).
            if (parent != null)
            {
                if (t.Layer == null || string.Equals(t.Layer.Name, "0", StringComparison.OrdinalIgnoreCase))
                    t.Layer = parent.Layer;
                if (t.Color.IsByBlock) t.Color = parent.Color;
                if (t.LineType != null && string.Equals(t.LineType.Name, "ByBlock", StringComparison.OrdinalIgnoreCase))
                    t.LineType = parent.LineType;
                if (t.LineWeight == LineWeightType.ByBlock) t.LineWeight = parent.LineWeight;
            }
            return t;
        }

        private static void ApplyParentTraits(Entity clone, Entity parent)
        {
            if (clone == null || parent == null) return;
            if (clone.Layer == null || string.Equals(clone.Layer.Name, "0", StringComparison.OrdinalIgnoreCase))
                clone.Layer = parent.Layer;
            if (clone.Color.IsByBlock) clone.Color = parent.Color;
            if (clone.LineType != null && string.Equals(clone.LineType.Name, "ByBlock", StringComparison.OrdinalIgnoreCase))
                clone.LineType = parent.LineType;
            if (clone.LineWeight == LineWeightType.ByBlock) clone.LineWeight = parent.LineWeight;
        }

        private static List<Entity> ExplodeSingle(Entity ent, bool burst, bool recursive, double tol,
            List<string> warnings, int depth, HashSet<string> blockStack, out int textConversions)
        {
            textConversions = 0;
            var outList = new List<Entity>();
            if (ent == null) return outList;

            if (ent is Insert ins)
            {
                if (ins.Block == null)
                {
                    warnings.Add($"explode: вставка #{DwgHelpers.FormatHandle(ins.Handle)} не ссылается на определение блока.");
                    return outList;
                }
                string key = string.IsNullOrEmpty(ins.Block.Name) ? ins.Block.Handle.ToString() : ins.Block.Name;
                if (depth > 12)
                {
                    warnings.Add("explode: достигнут предел глубины рекурсии (12) — вложенная вставка оставлена как есть.");
                    outList.Add(ins);
                    return outList;
                }
                if (blockStack.Contains(key))
                {
                    warnings.Add($"explode: обнаружен цикл вхождения блока '{key}' — рекурсия остановлена.");
                    return outList;
                }
                blockStack.Add(key);
                try
                {
                    var exp = PolylineEditing2D.ExplodeInsert(ins, allowSemanticLoss: true, tol: tol);
                    if (!exp.Success)
                    {
                        warnings.Add($"explode: {exp.Error}");
                        return outList;
                    }
                    foreach (var e in exp.Entities)
                    {
                        if (e == null) continue;
                        if (recursive && e is Insert child && child.Block != null)
                        {
                            var sub = ExplodeSingle(child, burst, true, tol, warnings, depth + 1, blockStack, out int subTexts);
                            textConversions += subTexts;
                            outList.AddRange(sub);
                        }
                        else outList.Add(e);
                    }
                    if (burst && ins.Attributes != null)
                    {
                        foreach (var attr in ins.Attributes)
                        {
                            if (attr == null || attr.IsInvisible) continue;
                            var tx = AttributeToText(attr, ins);
                            if (tx != null)
                            {
                                outList.Add(tx);
                                textConversions++;
                            }
                        }
                    }
                }
                finally { blockStack.Remove(key); }
                return outList;
            }

            if (ent is LwPolyline || ent is Polyline2D)
            {
                var pieces = CurvePiece2D.Extract(ent, Xform2D.Identity);
                if (pieces == null)
                {
                    warnings.Add($"explode: не удалось разобрать полилинию #{DwgHelpers.FormatHandle(ent.Handle)}.");
                    return outList;
                }
                foreach (var piece in pieces)
                {
                    if (piece.Length <= 1e-9) continue;
                    var e = CurveEditing2D.ToEntity(piece, ent);
                    if (e != null) outList.Add(e);
                }
                return outList;
            }

            if (ent is Dimension dim)
            {
                if (dim.Block?.Entities == null || !dim.Block.Entities.Any())
                {
                    warnings.Add($"explode: размер #{DwgHelpers.FormatHandle(dim.Handle)} не содержит анонимного блока геометрии.");
                    return outList;
                }
                foreach (var child in dim.Block.Entities)
                {
                    if (child == null) continue;
                    if (child.Clone() is Entity cl)
                    {
                        ApplyParentTraits(cl, dim);
                        outList.Add(cl);
                    }
                }
                return outList;
            }

            warnings.Add($"explode: тип '{ent.GetType().Name}' не поддерживается (поддерживаются Insert, LwPolyline, Polyline2D, Dimension).");
            return outList;
        }

        internal static EditResult2D ExplodeTargets(IList<(BlockRecord block, Entity entity)> targets,
            bool burst, bool recursive, double tol, List<string> warnings)
        {
            var res = new EditResult2D();
            int totalTexts = 0;
            int exploded = 0;
            foreach (var (owner, ent) in targets.ToList())
            {
                if (owner?.Entities == null || ent == null) continue;
                var created = ExplodeSingle(ent, burst, recursive, tol, warnings, 0,
                    new HashSet<string>(StringComparer.OrdinalIgnoreCase), out int texts);
                if (created.Count == 0) continue;
                if (!owner.Entities.Remove(ent)) continue;
                foreach (var ce in created)
                {
                    owner.Entities.Add(ce);
                    res.Created.Add(ce);
                    res.AddedCount++;
                }
                res.DeletedCount++;
                exploded++;
                totalTexts += texts;
            }
            res.Details[burst ? "burst_handles_count" : "exploded_handles_count"] = exploded;
            res.Details["text_conversions"] = totalTexts;
            return res;
        }

        // ==================== JOIN ====================

        internal static EditResult2D JoinTargets(IList<(BlockRecord block, Entity entity)> targets,
            double tol, bool? closeOverride, List<string> warnings)
        {
            var res = new EditResult2D();
            if (targets == null || targets.Count < 2)
            {
                warnings.Add("join: требуется минимум два объекта (handles / фильтр).");
                return res;
            }
            var join = PolylineEditing2D.Join(targets.Select(t => t.entity).ToList(), tol, closeOverride);
            if (!join.Success)
            {
                warnings.Add("join: " + join.Error);
                return res;
            }
            var destOwner = targets[0].block;
            foreach (var (owner, ent) in targets.ToList())
            {
                if (owner?.Entities != null && owner.Entities.Remove(ent)) res.DeletedCount++;
            }
            if (join.Polyline != null && destOwner?.Entities != null)
            {
                destOwner.Entities.Add(join.Polyline);
                res.AddedCount++;
                res.Created.Add(join.Polyline);
                res.Details["joined_handle"] = DwgHelpers.FormatHandle(join.Polyline.Handle);
                res.Details["joined_vertex_count"] = join.Polyline.Vertices.Count;
                res.Details["joined_is_closed"] = join.Polyline.IsClosed;
                res.Details["joined_length"] = Math.Round(GeometryMath2D.ComputeExactLwPolylineLength(join.Polyline), 6);
            }
            return res;
        }

        // ==================== FILLET / CHAMFER ====================

        private static XY PickExplicitPoint(JObject spec, string key)
        {
            var tok = spec[key];
            if (tok is JArray arr && arr.Count >= 2 && arr[0] is JArray) return P(arr[0]);
            if (tok != null) return P(tok);
            return default;
        }

        internal static EditResult2D FilletChamfer(CadDocument doc, JObject spec, bool chamfer, List<string> warnings)
        {
            var res = new EditResult2D();
            var hs = ReadHandleList(spec["handles"] ?? spec["target_handles"]);
            if (hs.Count == 0)
            {
                if (spec["handle1"] != null) hs.AddRange(ReadHandleList(spec["handle1"]));
                if (spec["handle2"] != null) hs.AddRange(ReadHandleList(spec["handle2"]));
                if (spec["handle_a"] != null) hs.AddRange(ReadHandleList(spec["handle_a"]));
                if (spec["handle_b"] != null) hs.AddRange(ReadHandleList(spec["handle_b"]));
            }
            double tol = spec["tolerance_mm"] != null ? PrimitiveBuilder.ToDouble(spec["tolerance_mm"], 1e-4) : 1e-4;
            if (tol <= 0) tol = 1e-6;

            // Single polyline corner: same handle (or one handle) + vertex_index / pick_point.
            if (hs.Count == 1 || (hs.Count == 2 && hs[0] == hs[1]))
            {
                var (blk, ent) = FindEntityOwner(doc, hs[0]);
                if (ent is LwPolyline poly)
                {
                    int vi = spec["vertex_index"] != null ? (int)PrimitiveBuilder.ToDouble(spec["vertex_index"], -1) : -1;
                    var pickTok = spec["pick_point"] ?? spec["pick"];
                    if (vi < 0 && pickTok != null)
                    {
                        XY pick = P(pickTok);
                        double best = double.MaxValue;
                        for (int i = 0; i < poly.Vertices.Count; i++)
                        {
                            double d = GeometryMath2D.Distance(pick, poly.Vertices[i].Location);
                            if (d < best) { best = d; vi = i; }
                        }
                    }
                    if (vi < 0) { warnings.Add("fillet/chamfer полилинии: укажите vertex_index или pick_point у вершины."); return res; }
                    CurveEditing2D.PolylineEditResult pr = chamfer
                        ? CurveEditing2D.ChamferPolylineVertex(poly, vi,
                            spec["dist1"] != null ? PrimitiveBuilder.ToDouble(spec["dist1"], 1.0) : PrimitiveBuilder.ToDouble(spec["distance"], 1.0),
                            spec["dist2"] != null ? PrimitiveBuilder.ToDouble(spec["dist2"], 1.0) : PrimitiveBuilder.ToDouble(spec["dist1"] ?? spec["distance"], 1.0), tol)
                        : CurveEditing2D.FilletPolylineVertex(poly, vi, PrimitiveBuilder.ToDouble(spec["radius"], 0.0), tol);
                    if (!pr.Success) { warnings.Add("fillet/chamfer: " + pr.Error); return res; }
                    ReplaceWholeEntity(blk, poly, pr.Polyline, res);
                    return res;
                }
                warnings.Add("fillet/chamfer: для одиночного handle поддерживается только LwPolyline (vertex_index / pick_point).");
                return res;
            }
            if (hs.Count != 2 || hs[0] == hs[1])
            {
                warnings.Add("fillet/chamfer: требуется массив handles: [h1, h2] двух кривых.");
                return res;
            }

            var (blk1, e1) = FindEntityOwner(doc, hs[0]);
            var (blk2, e2) = FindEntityOwner(doc, hs[1]);
            if (e1 == null || e2 == null)
            {
                warnings.Add($"fillet/chamfer: объект не найден (handles {DwgHelpers.FormatHandle(hs[0])}, {DwgHelpers.FormatHandle(hs[1])}).");
                return res;
            }
            if (ReferenceEquals(e1, e2))
            {
                warnings.Add("fillet/chamfer: handles должны указывать на два разных объекта.");
                return res;
            }

            var pieces1 = ExtractPieces(e1);
            var pieces2 = ExtractPieces(e2);
            if (pieces1.Count == 0 || pieces2.Count == 0)
            {
                warnings.Add("fillet/chamfer: один из объектов не является кривой (Line/Arc/Circle/LwPolyline).");
                return res;
            }

            int seg1 = -1, seg2 = -1;
            if (e1 is LwPolyline || e1 is Polyline2D)
            {
                var tok = spec["pick_points"] as JArray;
                XY? pick = tok != null && tok.Count > 0 ? P(tok[0]) : (spec["pick_point"] != null ? P(spec["pick_point"]) : (XY?)null);
                if (pick.HasValue) seg1 = FindClosestSegmentIndex(pieces1.ToArray(), pick.Value);
            }
            if (e2 is LwPolyline || e2 is Polyline2D)
            {
                var tok = spec["pick_points"] as JArray;
                XY? pick = tok != null && tok.Count > 1 ? P(tok[1]) : (spec["pick_point2"] != null ? P(spec["pick_point2"]) : (XY?)null);
                if (pick.HasValue) seg2 = FindClosestSegmentIndex(pieces2.ToArray(), pick.Value);
            }
            if (seg1 < 0 || seg2 < 0)
            {
                // pick closest pair of segments
                double best = double.MaxValue;
                for (int i = 0; i < pieces1.Count; i++)
                {
                    if (seg1 >= 0 && i != seg1) continue;
                    for (int j = 0; j < pieces2.Count; j++)
                    {
                        if (seg2 >= 0 && j != seg2) continue;
                        double d = PieceDistance(pieces1[i], pieces2[j]);
                        if (d < best) { best = d; seg1 = i; seg2 = j; }
                    }
                }
            }
            if (seg1 < 0 || seg2 < 0) { warnings.Add("fillet/chamfer: не удалось выбрать сегменты."); return res; }
            CurvePiece2D p1 = pieces1[seg1], p2 = pieces2[seg2];

            var pickPointsTok = spec["pick_points"] as JArray;
            XY? explicitA = pickPointsTok != null && pickPointsTok.Count > 0 ? P(pickPointsTok[0])
                : (spec["keep_point1"] != null ? P(spec["keep_point1"]) : (XY?)null);
            XY? explicitB = pickPointsTok != null && pickPointsTok.Count > 1 ? P(pickPointsTok[1])
                : (spec["keep_point2"] != null ? P(spec["keep_point2"]) : (XY?)null);
            XY keepA = FarthestKeepPoint(p1, p2, explicitA);
            XY keepB = FarthestKeepPoint(p2, p1, explicitB);

            CurvePiece2D result1, result2;
            CurvePiece2D? connector = null;
            if (chamfer)
            {
                double d1 = PrimitiveBuilder.ToDouble(spec["dist1"] ?? spec["distance"] ?? spec["dist"], 0.0);
                double d2 = spec["dist2"] != null ? PrimitiveBuilder.ToDouble(spec["dist2"], d1) : d1;
                if (!(d1 >= 0) || !(d2 >= 0)) { warnings.Add("chamfer: dist1/dist2 должны быть неотрицательными."); return res; }
                var ch = CurveEditing2D.Chamfer(p1, p2, d1, d2, keepA, keepB, tol);
                if (!ch.Success) { warnings.Add("chamfer: " + ch.Error); return res; }
                result1 = ch.First; result2 = ch.Second; connector = ch.ChamferLine;
            }
            else
            {
                double radius = PrimitiveBuilder.ToDouble(spec["radius"] ?? spec["distance"], 0.0);
                if (!(radius >= 0)) { warnings.Add("fillet: radius должен быть неотрицательным."); return res; }
                var fl = CurveEditing2D.Fillet(p1, p2, radius, keepA, keepB, tol);
                if (!fl.Success) { warnings.Add("fillet: " + fl.Error); return res; }
                result1 = fl.First; result2 = fl.Second; connector = fl.FilletArc;
            }

            if (!ReplacePiece(doc, blk1, e1, seg1, result1, res, warnings) ||
                !ReplacePiece(doc, blk2, e2, seg2, result2, res, warnings))
            {
                warnings.Add("fillet/chamfer: не удалось заменить исходные объекты результатом.");
                return res;
            }
            if (connector.HasValue && connector.Value.Length > 1e-9)
            {
                var ce = CurveEditing2D.ToEntity(connector.Value, e1);
                if (ce != null && blk1?.Entities != null)
                {
                    blk1.Entities.Add(ce);
                    res.Created.Add(ce);
                    res.AddedCount++;
                }
            }
            res.Details[chamfer ? "chamfered" : "filleted"] = true;
            res.Details["connector_created"] = connector.HasValue;
            return res;
        }

        // ==================== TRIM / EXTEND ====================

        internal static EditResult2D TrimExtend(CadDocument doc, IList<(BlockRecord block, Entity entity)> targets,
            JObject spec, bool extend, List<string> warnings)
        {
            var res = new EditResult2D();
            var boundaryHandles = ReadHandleList(spec["boundary_handles"] ?? spec["cutting_handles"] ?? spec["boundary"] ?? spec["edges"]);
            if (boundaryHandles.Count == 0)
            {
                warnings.Add((extend ? "extend" : "trim") + ": требуется непустой boundary_handles[] (режущие/граничные объекты).");
                return res;
            }
            var boundaryEntities = new List<Entity>();
            var cutterPieces = new List<CurvePiece2D>();
            foreach (var bh in boundaryHandles)
            {
                var (_, be) = FindEntityOwner(doc, bh);
                if (be == null) continue;
                boundaryEntities.Add(be);
                cutterPieces.AddRange(ExtractPieces(be));
            }
            if (boundaryEntities.Count == 0 || cutterPieces.Count == 0)
            {
                warnings.Add((extend ? "extend" : "trim") + ": граничные объекты не найдены или не являются кривыми.");
                return res;
            }
            double tol = spec["tolerance_mm"] != null ? PrimitiveBuilder.ToDouble(spec["tolerance_mm"], 1e-4) : 1e-4;
            if (tol <= 0) tol = 1e-6;
            string trimMode = (spec.Value<string>("trim_mode") ?? "cut_picked").Trim().ToLowerInvariant();
            bool cutPicked = !extend && trimMode != "keep_picked" && trimMode != "keep";
            if (!extend) res.Details["trim_mode"] = cutPicked ? "cut_picked" : "keep_picked";

            XY? pickSingle = spec["pick_point"] != null ? P(spec["pick_point"]) : (XY?)null;
            var pickArray = spec["pick_points"] as JArray;
            int ti = 0;
            foreach (var (owner, ent) in targets.ToList())
            {
                if (owner?.Entities == null || ent == null) { ti++; continue; }
                XY? pick = pickSingle;
                if (pickArray != null && ti < pickArray.Count) pick = P(pickArray[ti]);
                ti++;

                if (ent is LwPolyline || ent is Polyline2D)
                {
                    LwPolyline poly = ent as LwPolyline;
                    if (poly == null)
                    {
                        var pp = CurvePiece2D.Extract(ent, Xform2D.Identity);
                        if (pp == null) { warnings.Add("trim/extend: не удалось разобрать Polyline2D."); continue; }
                        poly = CurveEditing2D.BuildLwPolyline(pp, ((Polyline2D)ent).IsClosed, ent);
                    }
                    if (poly == null) continue;
                    XY fallback = extend ? poly.Vertices.Last().Location : poly.Vertices.First().Location;
                    XY usePick = pick ?? fallback;
                    if (cutPicked && poly.Vertices.Count >= 2)
                    {
                        XY vFirst = poly.Vertices.First().Location;
                        XY vLast = poly.Vertices.Last().Location;
                        usePick = (GeometryMath2D.Distance(usePick, vFirst) <= GeometryMath2D.Distance(usePick, vLast))
                            ? vLast
                            : vFirst;
                    }
                    CurveEditing2D.PolylineEditResult pr = extend
                        ? CurveEditing2D.ExtendPolyline(poly, boundaryEntities, usePick, tol)
                        : CurveEditing2D.TrimPolyline(poly, boundaryEntities, usePick, tol);
                    if (!pr.Success) { warnings.Add((extend ? "extend: " : "trim: ") + pr.Error); continue; }
                    var newPoly = pr.Polyline;
                    if (newPoly == null || (newPoly.Vertices.Count == poly.Vertices.Count && VerticesClose(newPoly, poly, 1e-9)))
                        continue;
                    ReplaceWholeEntity(owner, ent, newPoly, res);
                    continue;
                }

                var pieces = ExtractPieces(ent);
                if (pieces.Count == 0) { warnings.Add($"trim/extend: тип '{ent.GetType().Name}' не поддерживается."); continue; }
                var piece = pieces[0];
                if (extend)
                {
                    XY extendPoint = pick ?? piece.B;
                    var ex = CurveEditing2D.Extend(piece, cutterPieces, extendPoint, tol);
                    if (!ex.Success) { warnings.Add("extend: " + ex.Error); continue; }
                    if (PieceEquivalent(piece, ex.Piece, tol)) continue;
                    ReplacePiece(doc, owner, ent, 0, ex.Piece, res, warnings);
                }
                else if (!cutPicked)
                {
                    XY keepPoint = pick ?? piece.A;
                    var tr = CurveEditing2D.Trim(piece, cutterPieces, keepPoint, tol);
                    if (!tr.Success) { warnings.Add("trim: " + tr.Error); continue; }
                    if (PieceEquivalent(piece, tr.Piece, tol)) continue;
                    ReplacePiece(doc, owner, ent, 0, tr.Piece, res, warnings);
                }
                else
                {
                    XY cutPt = pick ?? piece.B;
                    var kept = TrimCutPickedPiece(piece, cutterPieces, cutPt, tol, out string trimErr);
                    if (kept == null || kept.Count == 0)
                    {
                        warnings.Add("trim: " + (trimErr ?? "не удалось отрезать выбранный участок."));
                        continue;
                    }
                    if (kept.Count == 1 && PieceEquivalent(piece, kept[0], tol)) continue;
                    if (!ReplacePiece(doc, owner, ent, 0, kept[0], res, warnings)) continue;
                    for (int ki = 1; ki < kept.Count; ki++)
                    {
                        Entity extraEnt = CurveEditing2D.ToEntity(kept[ki], ent);
                        if (extraEnt != null)
                        {
                            owner.Entities.Add(extraEnt);
                            res.AddedCount++;
                            res.Created.Add(extraEnt);
                        }
                    }
                }
            }
            return res;
        }

        private static List<CurvePiece2D> TrimCutPickedPiece(CurvePiece2D target, IList<CurvePiece2D> cutters,
            XY cutPoint, double tol, out string error)
        {
            error = null;
            double totalLen = target.Length;
            if (!(totalLen > tol)) { error = "Вырожденная кривая."; return null; }
            double paramTol = tol / totalLen;

            var cuts = new List<double>();
            foreach (var cutter in cutters)
            {
                var contacts = CurveIntersections2D.Find(target, cutter, tol);
                for (int k = 0; k < contacts.Count; k++)
                {
                    var p = contacts.PointAt(k);
                    double u;
                    if (!target.IsArc)
                    {
                        u = GeometryMath2D.SegmentParameter(p, target.A, target.B);
                        if (u > paramTol && u < 1.0 - paramTol) cuts.Add(u);
                    }
                    else
                    {
                        double angle = Atan2(p.Y - target.Center.Y, p.X - target.Center.X);
                        double delta = ((angle - target.Start) * Sign(target.Sweep)) % CurvePiece2D.Turn;
                        if (delta < 0) delta += CurvePiece2D.Turn;
                        u = delta / Abs(target.Sweep);
                        if (target.Full)
                        {
                            if (u >= 1.0 - paramTol) u = 0.0;
                            cuts.Add(u);
                        }
                        else if (u > paramTol && u < 1.0 - paramTol)
                        {
                            cuts.Add(u);
                        }
                    }
                }
            }
            cuts.Sort();
            var distinct = new List<double>();
            foreach (double u in cuts)
            {
                if (distinct.Count == 0 || Abs(u - distinct[distinct.Count - 1]) > paramTol)
                    distinct.Add(u);
            }
            if (distinct.Count == 0)
            {
                error = "Режущие объекты не пересекают выбранную кривую.";
                return null;
            }

            XY PiecePointAt(double u)
            {
                if (!target.IsArc)
                    return new XY(target.A.X + (target.B.X - target.A.X) * u, target.A.Y + (target.B.Y - target.A.Y) * u);
                double ang = target.Start + target.Sweep * u;
                return new XY(target.Center.X + target.Radius * Cos(ang), target.Center.Y + target.Radius * Sin(ang));
            }
            CurvePiece2D SubPiece(double u0, double u1)
            {
                if (!target.IsArc) return new CurvePiece2D(PiecePointAt(u0), PiecePointAt(u1));
                double s0 = target.Start + target.Sweep * u0;
                double sw = target.Sweep * (u1 - u0);
                return new CurvePiece2D(target.Center, target.Radius, s0, sw);
            }

            // Build contiguous spans [u0, u1]
            var spans = new List<Tuple<double, double>>();
            if (target.IsArc && target.Full)
            {
                if (distinct.Count < 2) { error = "Для замкнутой окружности нужно >= 2 точек пересечения."; return null; }
                for (int i = 0; i < distinct.Count - 1; i++)
                    spans.Add(Tuple.Create(distinct[i], distinct[i + 1]));
                spans.Add(Tuple.Create(distinct[distinct.Count - 1], distinct[0] + 1.0));
            }
            else
            {
                double prev = 0.0;
                foreach (double u in distinct)
                {
                    if (u - prev > paramTol) spans.Add(Tuple.Create(prev, u));
                    prev = u;
                }
                if (1.0 - prev > paramTol) spans.Add(Tuple.Create(prev, 1.0));
            }

            // Find span closest to cutPoint and remove it
            int cutSpanIdx = 0;
            double bestDist = double.MaxValue;
            for (int i = 0; i < spans.Count; i++)
            {
                double midU = 0.5 * (spans[i].Item1 + spans[i].Item2);
                double d = GeometryMath2D.Distance(cutPoint, PiecePointAt(midU));
                if (!target.IsArc)
                {
                    XY pa = PiecePointAt(spans[i].Item1);
                    XY pb = PiecePointAt(spans[i].Item2);
                    double t = Math.Max(0.0, Math.Min(1.0, GeometryMath2D.SegmentParameter(cutPoint, pa, pb)));
                    XY proj = new XY(pa.X + (pb.X - pa.X) * t, pa.Y + (pb.Y - pa.Y) * t);
                    d = GeometryMath2D.Distance(cutPoint, proj);
                }
                if (d < bestDist) { bestDist = d; cutSpanIdx = i; }
            }

            var resultPieces = new List<CurvePiece2D>();
            for (int i = 0; i < spans.Count; i++)
            {
                if (i == cutSpanIdx) continue;
                var sp = spans[i];
                if (resultPieces.Count > 0 && i - 1 != cutSpanIdx)
                {
                    // Merge adjacent kept spans into one continuous piece
                    var prevSp = spans[i - 1];
                    resultPieces[resultPieces.Count - 1] = SubPiece(prevSp.Item1, sp.Item2);
                    spans[i] = Tuple.Create(prevSp.Item1, sp.Item2);
                }
                else
                {
                    resultPieces.Add(SubPiece(sp.Item1, sp.Item2));
                }
            }
            return resultPieces;
        }

        private static bool VerticesClose(LwPolyline a, LwPolyline b, double tol)
        {
            if (a == null || b == null || a.Vertices.Count != b.Vertices.Count || a.IsClosed != b.IsClosed) return false;
            for (int i = 0; i < a.Vertices.Count; i++)
            {
                if (GeometryMath2D.Distance(a.Vertices[i].Location, b.Vertices[i].Location) > tol) return false;
                if (Abs(a.Vertices[i].Bulge - b.Vertices[i].Bulge) > tol) return false;
            }
            return true;
        }

        // ==================== ALIGN ====================

        internal static EditResult2D AlignTargets(IList<(BlockRecord block, Entity entity)> targets,
            XY src1, XY dst1, XY src2, XY dst2, bool scale, List<string> warnings)
        {
            var res = new EditResult2D();
            if (targets == null || targets.Count == 0)
            {
                warnings.Add("align: не найдено целевых объектов (handles / фильтр).");
                return res;
            }
            foreach (var (owner, ent) in targets.ToList())
            {
                if (owner?.Entities == null || ent == null) continue;
                var aligned = PolylineEditing2D.Align(new[] { ent }, src1, dst1, src2, dst2, scale);
                if (!aligned.Success || aligned.Entities == null || aligned.Entities.Count == 0)
                {
                    warnings.Add($"align: объект #{DwgHelpers.FormatHandle(ent.Handle)}: {aligned.Error}");
                    continue;
                }
                ReplaceWholeEntity(owner, ent, aligned.Entities[0], res);
            }
            res.Details["scale_enabled"] = scale;
            return res;
        }
    }
}
