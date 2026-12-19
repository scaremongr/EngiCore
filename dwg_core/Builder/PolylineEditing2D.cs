using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using static System.Math;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Analytical CAD08 editing engine for polylines & blocks: Break, Join, vertex/bulge editing,
    /// Align, Explode with semantic-loss consent & ByBlock inheritance, boolean contour ops by handle,
    /// provenance mapping, and dependent dimension detection.
    /// </summary>
    internal static class PolylineEditing2D
    {
        internal sealed class BreakResult
        {
            public bool Success;
            public List<Entity> Pieces = new List<Entity>();
            public string Error;
        }

        internal sealed class JoinResult
        {
            public bool Success;
            public LwPolyline Polyline;
            public string Error;
        }

        internal sealed class AlignResult
        {
            public bool Success;
            public List<Entity> Entities = new List<Entity>();
            public string Error;
        }

        internal sealed class ExplodeResult
        {
            public bool Success;
            public bool RequiresSemanticLossConsent;
            public List<string> SemanticLossReasons = new List<string>();
            public List<Entity> Entities = new List<Entity>();
            public string Error;
        }

        internal sealed class ContourBoolResult
        {
            public bool Success;
            public List<LwPolyline> Outers = new List<LwPolyline>();
            public List<LwPolyline> Holes = new List<LwPolyline>();
            public double TotalArea;
            public string Error;
        }

        internal sealed class ProvenanceRecord
        {
            public ulong SourceHandle;
            public string Operation;
            public List<ulong> ResultHandles = new List<ulong>();
        }

        internal sealed class EditProvenanceMap
        {
            private readonly Dictionary<ulong, ProvenanceRecord> _records = new Dictionary<ulong, ProvenanceRecord>();

            public void Record(ulong sourceHandle, string operation, params Entity[] results)
            {
                if (sourceHandle == 0) return;
                if (!_records.TryGetValue(sourceHandle, out var rec))
                {
                    rec = new ProvenanceRecord { SourceHandle = sourceHandle, Operation = operation ?? "" };
                    _records[sourceHandle] = rec;
                }
                else if (!string.IsNullOrEmpty(operation))
                {
                    rec.Operation = operation;
                }
                if (results != null)
                {
                    foreach (var r in results)
                    {
                        if (r != null && r.Handle != 0 && !rec.ResultHandles.Contains(r.Handle))
                            rec.ResultHandles.Add(r.Handle);
                    }
                }
            }

            public bool TryGet(ulong sourceHandle, out ProvenanceRecord record) =>
                _records.TryGetValue(sourceHandle, out record);

            public IReadOnlyCollection<ulong> TrackedSourceHandles => _records.Keys;
        }

        internal sealed class AffectedDimensionRef
        {
            public ulong DimensionHandle;
            public string DimensionType;
            public ulong LinkedEntityHandle;
            public XY MatchedAnchorPoint;
        }

        private static bool Finite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);
        private static bool Finite(XY p) => Finite(p.X) && Finite(p.Y);
        private static double Clamp(double v, double lo, double hi) => v < lo ? lo : (v > hi ? hi : v);

        private static double NormalizeAngle(double angle)
        {
            double a = angle % CurvePiece2D.Turn;
            return a < 0 ? a + CurvePiece2D.Turn : a;
        }

        internal static void CopyEntityVisualTraits(Entity src, Entity dst, Insert parentInsert = null)
        {
            if (dst == null) return;
            if (src != null)
            {
                Layer effLayer = src.Layer;
                if ((effLayer == null || string.Equals(effLayer.Name, "0", StringComparison.OrdinalIgnoreCase)) &&
                    parentInsert?.Layer != null)
                {
                    effLayer = parentInsert.Layer;
                }
                dst.Layer = effLayer ?? src.Layer;

                ACadSharp.Color col = src.Color;
                if (col.IsByBlock && parentInsert != null)
                    col = parentInsert.Color;
                dst.Color = col;

                LineType lt = src.LineType;
                if (lt != null && string.Equals(lt.Name, "ByBlock", StringComparison.OrdinalIgnoreCase) &&
                    parentInsert?.LineType != null)
                {
                    lt = parentInsert.LineType;
                }
                dst.LineType = lt;

                dst.LineWeight = src.LineWeight == ACadSharp.LineWeightType.ByBlock && parentInsert != null
                    ? parentInsert.LineWeight
                    : src.LineWeight;
                dst.LineTypeScale = src.LineTypeScale > 0 ? src.LineTypeScale : 1.0;
            }
        }

        // ==================== BREAK ====================

        internal static BreakResult Break(Entity entity, XY p1, XY? p2 = null, bool removeGap = false, double tol = 1e-6)
        {
            if (entity == null || !Finite(p1) || (p2.HasValue && !Finite(p2.Value)) || !(tol >= 0))
                return new BreakResult { Error = "Некорректные входные данные для break." };

            if (entity is Circle cir && !(entity is Arc))
            {
                if (!p2.HasValue)
                    return new BreakResult { Error = "Для разрыва полной окружности требуются две различные точки." };
                var c = new XY(cir.Center.X, cir.Center.Y);
                if (cir.Radius <= tol)
                    return new BreakResult { Error = "Вырожденная окружность для break." };
                double a1 = Atan2(p1.Y - c.Y, p1.X - c.X);
                double a2 = Atan2(p2.Value.Y - c.Y, p2.Value.X - c.X);
                var pt1 = new XY(c.X + cir.Radius * Cos(a1), c.Y + cir.Radius * Sin(a1));
                var pt2 = new XY(c.X + cir.Radius * Cos(a2), c.Y + cir.Radius * Sin(a2));
                if (GeometryMath2D.Distance(pt1, pt2) <= tol)
                    return new BreakResult { Error = "Точки разрыва окружности совпадают." };

                double s1 = (a2 - a1) % CurvePiece2D.Turn;
                if (s1 <= 0) s1 += CurvePiece2D.Turn;
                double s2 = CurvePiece2D.Turn - s1;

                var res = new BreakResult { Success = true };
                if (!removeGap)
                    res.Pieces.Add(CurveEditing2D.ToEntity(new CurvePiece2D(c, cir.Radius, a1, s1), cir));
                res.Pieces.Add(CurveEditing2D.ToEntity(new CurvePiece2D(c, cir.Radius, a2, s2), cir));
                return res;
            }

            if (entity is Line || entity is Arc)
            {
                if (!CurveEditing2D.FromEntity(entity, out var piece) || piece.Length <= tol)
                    return new BreakResult { Error = "Вырожденная кривая для break." };

                double u1 = CurveEditing2D.PieceParameter(piece, piece.Closest(p1));
                if (!p2.HasValue)
                {
                    double pTol = tol / piece.Length;
                    if (u1 <= pTol || u1 >= 1.0 - pTol)
                        return new BreakResult { Error = "Точка break совпадает с концом кривой." };
                    var first = CurveEditing2D.ToEntity(CurveEditing2D.SubPiece(piece, 0.0, u1), entity);
                    var second = CurveEditing2D.ToEntity(CurveEditing2D.SubPiece(piece, u1, 1.0), entity);
                    var res = new BreakResult { Success = true };
                    res.Pieces.Add(first);
                    res.Pieces.Add(second);
                    return res;
                }

                double u2 = CurveEditing2D.PieceParameter(piece, piece.Closest(p2.Value));
                double lo = Min(u1, u2), hi = Max(u1, u2);
                double endTol = tol / piece.Length;
                if (hi - lo <= endTol)
                    return new BreakResult { Error = "Две точки разрыва совпадают." };

                var r2 = new BreakResult { Success = true };
                if (lo > endTol)
                    r2.Pieces.Add(CurveEditing2D.ToEntity(CurveEditing2D.SubPiece(piece, 0.0, lo), entity));
                if (!removeGap)
                    r2.Pieces.Add(CurveEditing2D.ToEntity(CurveEditing2D.SubPiece(piece, lo, hi), entity));
                if (hi < 1.0 - endTol)
                    r2.Pieces.Add(CurveEditing2D.ToEntity(CurveEditing2D.SubPiece(piece, hi, 1.0), entity));
                if (r2.Pieces.Count == 0)
                    return new BreakResult { Error = "Разрыв удалил всю кривую без остатка." };
                return r2;
            }

            if (entity is LwPolyline lwp)
                return BreakPolyline(lwp, p1, p2, removeGap, tol);

            return new BreakResult { Error = $"Break не поддерживает тип '{entity.ObjectType}'." };
        }

        private static BreakResult BreakPolyline(LwPolyline poly, XY p1, XY? p2, bool removeGap, double tol)
        {
            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segs.Length == 0)
                return new BreakResult { Error = "Вырожденная полилиния для break." };

            int nSeg = segs.Length;
            double MapGlobalT(XY pt)
            {
                double bestDist = double.PositiveInfinity;
                double bestT = 0.0;
                for (int si = 0; si < nSeg; si++)
                {
                    if (segs[si].Length <= tol) continue;
                    var cp = segs[si].Closest(pt);
                    double d = GeometryMath2D.Distance(pt, cp);
                    if (d < bestDist)
                    {
                        bestDist = d;
                        bestT = si + CurveEditing2D.PieceParameter(segs[si], cp);
                    }
                }
                return bestT;
            }

            List<CurvePiece2D> SliceRange(double t0, double t1)
            {
                var list = new List<CurvePiece2D>();
                double cur = t0;
                while (cur < t1 - 1e-12)
                {
                    int rawIdx = (int)Floor(cur + 1e-12);
                    int si = ((rawIdx % nSeg) + nSeg) % nSeg;
                    double u0 = cur - rawIdx;
                    double nextT = Min(t1, rawIdx + 1.0);
                    double u1 = nextT - rawIdx;
                    if (u1 - u0 > 1e-10)
                    {
                        var sp = CurveEditing2D.SubPiece(segs[si], u0, u1);
                        if (sp.Length > tol) list.Add(sp);
                    }
                    cur = rawIdx + 1.0;
                }
                return list;
            }

            double t1Val = MapGlobalT(p1);
            if (!poly.IsClosed)
            {
                double endTol0 = tol / Math.Max(1e-6, segs[0].Length);
                double endTolN = tol / Math.Max(1e-6, segs[nSeg - 1].Length);
                if (!p2.HasValue)
                {
                    if (t1Val <= endTol0 || t1Val >= nSeg - endTolN)
                        return new BreakResult { Error = "Точка разрыва открытой полилинии лежит на её конце." };
                    var aPieces = SliceRange(0.0, t1Val);
                    var bPieces = SliceRange(t1Val, nSeg);
                    var r = new BreakResult { Success = true };
                    if (aPieces.Count > 0) r.Pieces.Add(CurveEditing2D.BuildLwPolyline(aPieces, false, poly));
                    if (bPieces.Count > 0) r.Pieces.Add(CurveEditing2D.BuildLwPolyline(bPieces, false, poly));
                    return r;
                }
                else
                {
                    double t2Val = MapGlobalT(p2.Value);
                    double lo = Min(t1Val, t2Val), hi = Max(t1Val, t2Val);
                    if (Abs(hi - lo) * 1.0 <= 1e-7)
                        return new BreakResult { Error = "Две точки разрыва полилинии совпадают." };
                    var r = new BreakResult { Success = true };
                    var head = SliceRange(0.0, lo);
                    var mid = SliceRange(lo, hi);
                    var tail = SliceRange(hi, nSeg);
                    if (head.Count > 0) r.Pieces.Add(CurveEditing2D.BuildLwPolyline(head, false, poly));
                    if (!removeGap && mid.Count > 0) r.Pieces.Add(CurveEditing2D.BuildLwPolyline(mid, false, poly));
                    if (tail.Count > 0) r.Pieces.Add(CurveEditing2D.BuildLwPolyline(tail, false, poly));
                    if (r.Pieces.Count == 0)
                        return new BreakResult { Error = "Разрыв удалил всю полилинию." };
                    return r;
                }
            }
            else
            {
                if (!p2.HasValue)
                {
                    var opened = SliceRange(t1Val, t1Val + nSeg);
                    var r = new BreakResult { Success = true };
                    r.Pieces.Add(CurveEditing2D.BuildLwPolyline(opened, false, poly));
                    return r;
                }
                else
                {
                    double t2Val = MapGlobalT(p2.Value);
                    double lo = Min(t1Val, t2Val), hi = Max(t1Val, t2Val);
                    if (hi - lo <= 1e-7 || (nSeg - (hi - lo)) <= 1e-7)
                        return new BreakResult { Error = "Точки разрыва замкнутого контура совпадают." };
                    var arc1 = SliceRange(lo, hi);
                    var arc2 = SliceRange(hi, lo + nSeg);
                    var r = new BreakResult { Success = true };
                    if (!removeGap && arc1.Count > 0)
                        r.Pieces.Add(CurveEditing2D.BuildLwPolyline(arc1, false, poly));
                    if (arc2.Count > 0)
                        r.Pieces.Add(CurveEditing2D.BuildLwPolyline(arc2, false, poly));
                    return r;
                }
            }
        }

        // ==================== JOIN ====================

        internal static JoinResult Join(IReadOnlyList<Entity> entities, double tol = 1e-6, bool? closeOverride = null)
        {
            if (entities == null || entities.Count < 1)
                return new JoinResult { Error = "Требуется хотя бы один элемент для join." };

            var chains = new List<List<CurvePiece2D>>();
            foreach (var ent in entities)
            {
                if (ent is Circle && !(ent is Arc))
                    return new JoinResult { Error = "Полную окружность нельзя объединить через join без предварительного разрыва." };
                if (ent is LwPolyline lp && lp.IsClosed)
                    return new JoinResult { Error = "Замкнутая полилиния не может участвовать в открытом join." };
                var extracted = CurvePiece2D.Extract(ent, Xform2D.Identity);
                if (extracted == null || extracted.Length == 0)
                    return new JoinResult { Error = $"Тип '{ent?.ObjectType}' не поддерживается операцией join." };
                chains.Add(extracted.Where(p => p.Length > 1e-9).ToList());
            }

            if (chains.Any(c => c.Count == 0))
                return new JoinResult { Error = "Один из элементов для join вырожден." };

            var assembled = new List<CurvePiece2D>(chains[0]);
            var used = new bool[chains.Count];
            used[0] = true;

            List<CurvePiece2D> ReverseChain(List<CurvePiece2D> src)
            {
                var rev = new List<CurvePiece2D>(src.Count);
                for (int i = src.Count - 1; i >= 0; i--)
                {
                    var p = src[i];
                    if (!p.IsArc)
                        rev.Add(new CurvePiece2D(p.B, p.A));
                    else
                        rev.Add(new CurvePiece2D(p.Center, p.Radius, p.Start + p.Sweep, -p.Sweep));
                }
                return rev;
            }

            for (int step = 1; step < chains.Count; step++)
            {
                XY head = assembled[0].A;
                XY tail = assembled[assembled.Count - 1].B;
                bool matchedAny = false;

                for (int ci = 1; ci < chains.Count; ci++)
                {
                    if (used[ci]) continue;
                    var ch = chains[ci];
                    XY cStart = ch[0].A;
                    XY cEnd = ch[ch.Count - 1].B;

                    if (GeometryMath2D.Distance(tail, cStart) <= tol)
                    {
                        assembled.AddRange(ch);
                        used[ci] = true;
                        matchedAny = true;
                        break;
                    }
                    if (GeometryMath2D.Distance(tail, cEnd) <= tol)
                    {
                        assembled.AddRange(ReverseChain(ch));
                        used[ci] = true;
                        matchedAny = true;
                        break;
                    }
                    if (GeometryMath2D.Distance(cEnd, head) <= tol)
                    {
                        assembled.InsertRange(0, ch);
                        used[ci] = true;
                        matchedAny = true;
                        break;
                    }
                    if (GeometryMath2D.Distance(cStart, head) <= tol)
                    {
                        assembled.InsertRange(0, ReverseChain(ch));
                        used[ci] = true;
                        matchedAny = true;
                        break;
                    }
                }

                if (!matchedAny)
                    return new JoinResult { Error = "Кривые не образуют связную цепочку в пределах допуска join." };
            }

            bool autoClosed = GeometryMath2D.Distance(assembled[0].A, assembled[assembled.Count - 1].B) <= tol &&
                              (assembled.Count >= 3 || assembled.Any(p => p.IsArc) && assembled.Count >= 2);
            bool isClosed = closeOverride ?? autoClosed;
            var joined = CurveEditing2D.BuildLwPolyline(assembled, isClosed, entities[0]);
            return new JoinResult { Success = true, Polyline = joined };
        }

        // ==================== VERTEX & BULGE EDITING ====================

        internal static CurveEditing2D.PolylineEditResult InsertVertex(LwPolyline poly, int segmentIndex, XY point, double tol = 1e-6)
        {
            if (poly == null || poly.Vertices == null || poly.Vertices.Count < 2 || !Finite(point))
                return new CurveEditing2D.PolylineEditResult(false, null, "Некорректная полилиния или точка вставки вершины.");
            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segmentIndex < 0 || segmentIndex >= segs.Length)
                return new CurveEditing2D.PolylineEditResult(false, null, "Индекс сегмента вне допустимого диапазона.");

            var seg = segs[segmentIndex];
            if (GeometryMath2D.Distance(point, seg.A) <= tol || GeometryMath2D.Distance(point, seg.B) <= tol)
                return new CurveEditing2D.PolylineEditResult(false, null, "Точка вставки совпадает с существующей вершиной.");

            var nextSegs = new List<CurvePiece2D>(segs.Length + 1);
            for (int i = 0; i < segs.Length; i++)
            {
                if (i != segmentIndex) { nextSegs.Add(segs[i]); continue; }
                if (seg.IsArc && GeometryMath2D.Distance(point, seg.Closest(point)) <= Math.Max(tol, 1e-4))
                {
                    double u = CurveEditing2D.PieceParameter(seg, seg.Closest(point));
                    nextSegs.Add(CurveEditing2D.SubPiece(seg, 0.0, u));
                    nextSegs.Add(CurveEditing2D.SubPiece(seg, u, 1.0));
                }
                else
                {
                    nextSegs.Add(new CurvePiece2D(seg.A, point));
                    nextSegs.Add(new CurvePiece2D(point, seg.B));
                }
            }
            return new CurveEditing2D.PolylineEditResult(true, CurveEditing2D.BuildLwPolyline(nextSegs, poly.IsClosed, poly), null);
        }

        internal static CurveEditing2D.PolylineEditResult MoveVertex(LwPolyline poly, int vertexIndex, XY newLocation)
        {
            if (poly == null || poly.Vertices == null || vertexIndex < 0 || vertexIndex >= poly.Vertices.Count || !Finite(newLocation))
                return new CurveEditing2D.PolylineEditResult(false, null, "Некорректный индекс вершины или координаты.");
            var copy = CloneLwPolyline(poly);
            copy.Vertices[vertexIndex].Location = newLocation;
            return new CurveEditing2D.PolylineEditResult(true, copy, null);
        }

        internal static CurveEditing2D.PolylineEditResult DeleteVertex(LwPolyline poly, int vertexIndex)
        {
            if (poly == null || poly.Vertices == null || vertexIndex < 0 || vertexIndex >= poly.Vertices.Count)
                return new CurveEditing2D.PolylineEditResult(false, null, "Некорректный индекс вершины для удаления.");
            int minVerts = poly.IsClosed ? 3 : 2;
            if (poly.Vertices.Count <= minVerts)
                return new CurveEditing2D.PolylineEditResult(false, null, $"Нельзя удалить вершину: требуется минимум {minVerts} вершин.");
            var copy = CloneLwPolyline(poly);
            copy.Vertices.RemoveAt(vertexIndex);
            return new CurveEditing2D.PolylineEditResult(true, copy, null);
        }

        internal static CurveEditing2D.PolylineEditResult SetSegmentBulge(LwPolyline poly, int segmentIndex, double bulge)
        {
            if (poly == null || poly.Vertices == null || !Finite(bulge))
                return new CurveEditing2D.PolylineEditResult(false, null, "Некорректная полилиния или значение bulge.");
            int segCount = poly.IsClosed ? poly.Vertices.Count : Max(0, poly.Vertices.Count - 1);
            if (segmentIndex < 0 || segmentIndex >= segCount)
                return new CurveEditing2D.PolylineEditResult(false, null, "Индекс сегмента вне допустимого диапазона.");
            var copy = CloneLwPolyline(poly);
            copy.Vertices[segmentIndex].Bulge = bulge;
            return new CurveEditing2D.PolylineEditResult(true, copy, null);
        }

        private static LwPolyline CloneLwPolyline(LwPolyline src)
        {
            var res = new LwPolyline { IsClosed = src.IsClosed, Elevation = src.Elevation };
            CopyEntityVisualTraits(src, res);
            foreach (var v in src.Vertices)
                res.Vertices.Add(new LwPolyline.Vertex(v.Location) { Bulge = v.Bulge, StartWidth = v.StartWidth, EndWidth = v.EndWidth });
            return res;
        }

        // ==================== ALIGN & EXPLODE ====================

        internal static AlignResult Align(
            IReadOnlyList<Entity> entities,
            XY src1, XY dst1, XY src2, XY dst2,
            bool uniformScale = false,
            double tol = 1e-6)
        {
            if (entities == null || entities.Count == 0)
                return new AlignResult { Error = "Не указаны объекты для align." };
            if (!Finite(src1) || !Finite(dst1) || !Finite(src2) || !Finite(dst2))
                return new AlignResult { Error = "Некорректные опорные точки для align." };

            double dxS = src2.X - src1.X, dyS = src2.Y - src1.Y;
            double dxD = dst2.X - dst1.X, dyD = dst2.Y - dst1.Y;
            double lenS = Sqrt(dxS * dxS + dyS * dyS);
            double lenD = Sqrt(dxD * dxD + dyD * dyD);
            if (lenS <= tol || lenD <= tol)
                return new AlignResult { Error = "Вырожденный опорный вектор для align." };

            double scale = uniformScale ? (lenD / lenS) : 1.0;
            double rot = Atan2(dyD, dxD) - Atan2(dyS, dxS);
            double cos = Cos(rot) * scale;
            double sin = Sin(rot) * scale;
            var xf = new Xform2D
            {
                M11 = cos,
                M12 = -sin,
                M21 = sin,
                M22 = cos,
                Dx = dst1.X - (cos * src1.X - sin * src1.Y),
                Dy = dst1.Y - (sin * src1.X + cos * src1.Y)
            };

            var res = new AlignResult { Success = true };
            foreach (var ent in entities)
            {
                if (!TryTransformEntity(ent, xf, null, out var cloned, out string err))
                    return new AlignResult { Success = false, Error = err };
                res.Entities.Add(cloned);
            }
            return res;
        }

        internal static ExplodeResult ExplodeInsert(Insert insert, bool allowSemanticLoss = false, double tol = 1e-6)
        {
            if (insert == null || insert.Block == null)
                return new ExplodeResult { Error = "Некорректная вставка блока для explode." };

            var reasons = new List<string>();
            if (insert.Attributes != null && insert.Attributes.Count > 0)
                reasons.Add($"вставка содержит {insert.Attributes.Count} атрибутов блока");

            double sx = Xform2D.InsertScale(insert.XScale);
            double sy = Xform2D.InsertScale(insert.YScale);
            bool nonUniform = Abs(Abs(sx) - Abs(sy)) > tol;
            if (nonUniform)
            {
                bool hasCircularOrBulge = insert.Block.Entities.Any(e =>
                    e is Circle || e is LwPolyline lp && lp.Vertices.Any(v => Abs(v.Bulge) > 1e-7));
                if (hasCircularOrBulge)
                    reasons.Add("неравномерное масштабирование преобразует круговые дуги/окружности");
            }

            if (reasons.Count > 0 && !allowSemanticLoss)
            {
                return new ExplodeResult
                {
                    Success = false,
                    RequiresSemanticLossConsent = true,
                    SemanticLossReasons = reasons,
                    Error = "Explode приведёт к потере семантики (" + string.Join("; ", reasons) + "). Укажите allowSemanticLoss=true для подтверждения."
                };
            }

            Xform2D xf = Xform2D.FromInsert(insert);
            var result = new ExplodeResult { Success = true, SemanticLossReasons = reasons };
            foreach (var child in insert.Block.Entities)
            {
                if (child == null || child is AttributeDefinition) continue;
                if (!TryTransformEntity(child, xf, insert, out var exploded, out string err))
                {
                    return new ExplodeResult { Success = false, Error = err };
                }
                result.Entities.Add(exploded);
            }
            return result;
        }

        private static bool TryTransformEntity(Entity ent, Xform2D xf, Insert parentInsert, out Entity created, out string error)
        {
            created = null;
            error = null;
            if (ent == null) { error = "Пустой объект."; return false; }

            bool uniform = xf.PreservesCircles;
            double uniformMag = Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);

            switch (ent)
            {
                case Line ln:
                {
                    var p1 = xf.Apply(ln.StartPoint.X, ln.StartPoint.Y);
                    var p2 = xf.Apply(ln.EndPoint.X, ln.EndPoint.Y);
                    created = new Line(new XYZ(p1.X, p1.Y, ln.StartPoint.Z), new XYZ(p2.X, p2.Y, ln.EndPoint.Z));
                    break;
                }
                case Arc arc:
                {
                    if (uniform)
                    {
                        var c = xf.Apply(arc.Center.X, arc.Center.Y);
                        double r = arc.Radius * uniformMag;
                        double sweep = GeometryMath2D.ArcSweep(arc);
                        double s0 = xf.ApplyAngle(arc.StartAngle);
                        double s1 = xf.ApplyAngle(arc.StartAngle + sweep);
                        double startOut = xf.IsMirrored ? s1 : s0;
                        double endOut = xf.IsMirrored ? s0 : s1;
                        created = new Arc
                        {
                            Center = new XYZ(c.X, c.Y, arc.Center.Z),
                            Radius = r,
                            StartAngle = NormalizeAngle(startOut),
                            EndAngle = NormalizeAngle(endOut)
                        };
                    }
                    else
                    {
                        created = TransformCircleOrArcToEllipse(
                            new XY(arc.Center.X, arc.Center.Y), arc.Center.Z, arc.Radius,
                            arc.StartAngle, arc.StartAngle + GeometryMath2D.ArcSweep(arc), isFull: false, xf);
                    }
                    break;
                }
                case Circle cir:
                {
                    if (uniform)
                    {
                        var c = xf.Apply(cir.Center.X, cir.Center.Y);
                        created = new Circle { Center = new XYZ(c.X, c.Y, cir.Center.Z), Radius = cir.Radius * uniformMag };
                    }
                    else
                    {
                        created = TransformCircleOrArcToEllipse(
                            new XY(cir.Center.X, cir.Center.Y), cir.Center.Z, cir.Radius,
                            0.0, CurvePiece2D.Turn, isFull: true, xf);
                    }
                    break;
                }
                case LwPolyline lp:
                {
                    if (!uniform && lp.Vertices.Any(v => Abs(v.Bulge) > 1e-7))
                    {
                        error = "Нельзя точно преобразовать LwPolyline с bulge при неравномерном масштабировании без дискретизации.";
                        return false;
                    }
                    var nl = new LwPolyline { IsClosed = lp.IsClosed, Elevation = lp.Elevation };
                    foreach (var v in lp.Vertices)
                    {
                        double b = xf.IsMirrored ? -v.Bulge : v.Bulge;
                        nl.Vertices.Add(new LwPolyline.Vertex(xf.Apply(v.Location)) { Bulge = b });
                    }
                    created = nl;
                    break;
                }
                case Ellipse ell:
                {
                    var c = xf.Apply(ell.Center.X, ell.Center.Y);
                    var majEnd = xf.Apply(ell.Center.X + ell.MajorAxisEndPoint.X, ell.Center.Y + ell.MajorAxisEndPoint.Y);
                    var majVec = new XYZ(majEnd.X - c.X, majEnd.Y - c.Y, 0);
                    double origA = Sqrt(ell.MajorAxisEndPoint.X * ell.MajorAxisEndPoint.X + ell.MajorAxisEndPoint.Y * ell.MajorAxisEndPoint.Y);
                    var minLocal = new XY(-ell.MajorAxisEndPoint.Y * ell.RadiusRatio, ell.MajorAxisEndPoint.X * ell.RadiusRatio);
                    var minWorld = new XY(xf.M11 * minLocal.X + xf.M12 * minLocal.Y, xf.M21 * minLocal.X + xf.M22 * minLocal.Y);
                    double lenMaj = Sqrt(majVec.X * majVec.X + majVec.Y * majVec.Y);
                    double lenMin = Sqrt(minWorld.X * minWorld.X + minWorld.Y * minWorld.Y);
                    double ratio = lenMaj > 1e-9 && origA > 1e-9 ? Clamp(lenMin / lenMaj, 1e-5, 1.0) : ell.RadiusRatio;
                    created = new Ellipse
                    {
                        Center = new XYZ(c.X, c.Y, ell.Center.Z),
                        MajorAxisEndPoint = majVec,
                        RadiusRatio = ratio,
                        StartParameter = ell.StartParameter,
                        EndParameter = ell.EndParameter
                    };
                    break;
                }
                case TextEntity te:
                {
                    var p = xf.Apply(te.InsertPoint.X, te.InsertPoint.Y);
                    created = new TextEntity
                    {
                        Value = te.Value,
                        InsertPoint = new XYZ(p.X, p.Y, te.InsertPoint.Z),
                        Height = te.Height * uniformMag,
                        Rotation = NormalizeAngle(xf.ApplyAngle(te.Rotation)),
                        Style = te.Style
                    };
                    break;
                }
                case MText mt:
                {
                    var p = xf.Apply(mt.InsertPoint.X, mt.InsertPoint.Y);
                    double rotOut = NormalizeAngle(xf.ApplyAngle(mt.Rotation));
                    created = new MText
                    {
                        Value = mt.Value,
                        InsertPoint = new XYZ(p.X, p.Y, mt.InsertPoint.Z),
                        Height = mt.Height * uniformMag,
                        AlignmentPoint = new XYZ(Cos(rotOut), Sin(rotOut), 0),
                        RectangleWidth = mt.RectangleWidth * uniformMag,
                        AttachmentPoint = mt.AttachmentPoint,
                        Style = mt.Style
                    };
                    break;
                }
                case Insert childIns:
                {
                    var p = xf.Apply(childIns.InsertPoint.X, childIns.InsertPoint.Y);
                    var ci = new Insert(childIns.Block)
                    {
                        InsertPoint = new XYZ(p.X, p.Y, childIns.InsertPoint.Z),
                        Rotation = NormalizeAngle(xf.ApplyAngle(childIns.Rotation)),
                        XScale = childIns.XScale * uniformMag,
                        YScale = childIns.YScale * (xf.IsMirrored ? -uniformMag : uniformMag),
                        ZScale = childIns.ZScale
                    };
                    created = ci;
                    break;
                }
                default:
                    error = $"Тип '{ent.ObjectType}' не поддерживается при преобразовании.";
                    return false;
            }

            CopyEntityVisualTraits(ent, created, parentInsert);
            return true;
        }

        private static Ellipse TransformCircleOrArcToEllipse(
            XY center, double z, double radius, double startAng, double endAng, bool isFull, Xform2D xf)
        {
            // Unit circle mapped through M = [M11 M12; M21 M22] * r -> compute SVD/orthogonal ellipse axes
            double ax = xf.M11 * radius, ay = xf.M21 * radius;
            double bx = xf.M12 * radius, by = xf.M22 * radius;
            double c2 = ax * ax + ay * ay - bx * bx - by * by;
            double s2 = 2.0 * (ax * bx + ay * by);
            double phi = 0.5 * Atan2(s2, c2);
            XY EvalVec(double ang)
            {
                double cp = Cos(ang), sp = Sin(ang);
                return new XY(ax * cp + bx * sp, ay * cp + by * sp);
            }
            XY v1 = EvalVec(phi);
            XY v2 = EvalVec(phi + 0.5 * PI);
            if (v2.X * v2.X + v2.Y * v2.Y > v1.X * v1.X + v1.Y * v1.Y)
            {
                phi += 0.5 * PI;
                v1 = EvalVec(phi);
                v2 = EvalVec(phi + 0.5 * PI);
            }
            double majLen = Sqrt(v1.X * v1.X + v1.Y * v1.Y);
            double minLen = Sqrt(v2.X * v2.X + v2.Y * v2.Y);
            double ratio = majLen > 1e-9 ? Clamp(minLen / majLen, 1e-6, 1.0) : 1.0;
            bool flipNormal = (v1.X * v2.Y - v1.Y * v2.X) < 0;

            var wc = xf.Apply(center);
            return new Ellipse
            {
                Center = new XYZ(wc.X, wc.Y, z),
                MajorAxisEndPoint = new XYZ(v1.X, v1.Y, 0),
                RadiusRatio = ratio,
                Normal = flipNormal ? new XYZ(0, 0, -1) : XYZ.AxisZ,
                StartParameter = isFull ? 0.0 : (startAng - phi),
                EndParameter = isFull ? CurvePiece2D.Turn : (endAng - phi)
            };
        }

        // ==================== CONTOUR BOOLEAN BY HANDLE & DIMENSION REFS ====================

        internal static ContourBoolResult BooleanContoursByHandle(BlockRecord block, ulong handleA, ulong handleB, PolyBoolOp op)
        {
            if (block?.Entities == null)
                return new ContourBoolResult { Error = "Некорректный блок для операции над контурами." };

            var entA = block.Entities.FirstOrDefault(e => e != null && e.Handle == handleA) as LwPolyline;
            var entB = block.Entities.FirstOrDefault(e => e != null && e.Handle == handleB) as LwPolyline;
            if (entA == null || entB == null)
                return new ContourBoolResult { Error = "Один или оба контура LwPolyline не найдены по handle." };
            if (!entA.IsClosed || !entB.IsClosed)
                return new ContourBoolResult { Error = "Для булевой операции оба контура должны быть замкнуты." };
            if (entA.Vertices.Any(v => Abs(v.Bulge) > 1e-7) || entB.Vertices.Any(v => Abs(v.Bulge) > 1e-7))
                return new ContourBoolResult { Error = "Булева операция контуров по handle поддерживает прямолинейные полигоны." };

            var ringA = entA.Vertices.Select(v => v.Location).ToList();
            var ringB = entB.Vertices.Select(v => v.Location).ToList();
            if (!PolygonBoolean2D.IsSimpleRing(ringA) || !PolygonBoolean2D.IsSimpleRing(ringB))
                return new ContourBoolResult { Error = "Один из исходных контуров самопересекающийся или вырожден." };

            var raw = PolygonBoolean2D.Execute(new List<List<XY>> { ringA }, new List<List<XY>> { ringB }, op);
            var res = new ContourBoolResult { Success = true, TotalArea = raw.TotalArea };

            LwPolyline RingToPoly(List<XY> pts)
            {
                var lp = new LwPolyline { IsClosed = true, Elevation = entA.Elevation };
                CopyEntityVisualTraits(entA, lp);
                foreach (var p in pts) lp.Vertices.Add(new LwPolyline.Vertex(p));
                return lp;
            }

            foreach (var o in raw.Outers) res.Outers.Add(RingToPoly(o));
            foreach (var h in raw.Holes) res.Holes.Add(RingToPoly(h));
            return res;
        }

        internal static List<AffectedDimensionRef> FindAffectedDimensions(
            BlockRecord block,
            IReadOnlyCollection<ulong> modifiedHandles,
            double tol = 1e-2)
        {
            var hits = new List<AffectedDimensionRef>();
            if (block?.Entities == null || modifiedHandles == null || modifiedHandles.Count == 0)
                return hits;

            var handleSet = new HashSet<ulong>(modifiedHandles);
            var modifiedEnts = block.Entities.Where(e => e != null && handleSet.Contains(e.Handle)).ToList();
            if (modifiedEnts.Count == 0) return hits;

            var anchorPairs = new List<(ulong handle, List<XY> pts)>();
            foreach (var e in modifiedEnts)
            {
                var pts = new List<XY>();
                switch (e)
                {
                    case Line ln:
                        pts.Add(new XY(ln.StartPoint.X, ln.StartPoint.Y));
                        pts.Add(new XY(ln.EndPoint.X, ln.EndPoint.Y));
                        break;
                    case Arc arc:
                        pts.Add(new XY(arc.Center.X, arc.Center.Y));
                        var pcs = CurvePiece2D.Extract(arc, Xform2D.Identity);
                        if (pcs != null && pcs.Length == 1) { pts.Add(pcs[0].A); pts.Add(pcs[0].B); }
                        break;
                    case Circle cir:
                        pts.Add(new XY(cir.Center.X, cir.Center.Y));
                        break;
                    case LwPolyline lp:
                        foreach (var v in lp.Vertices) pts.Add(v.Location);
                        break;
                }
                if (pts.Count > 0) anchorPairs.Add((e.Handle, pts));
            }

            foreach (var dim in block.Entities.OfType<Dimension>())
            {
                var dimPts = new List<XY>();
                if (dim is DimensionAligned da)
                {
                    dimPts.Add(new XY(da.FirstPoint.X, da.FirstPoint.Y));
                    dimPts.Add(new XY(da.SecondPoint.X, da.SecondPoint.Y));
                }
                else if (dim is DimensionRadius dr)
                {
                    dimPts.Add(new XY(dr.DefinitionPoint.X, dr.DefinitionPoint.Y));
                    dimPts.Add(new XY(dr.AngleVertex.X, dr.AngleVertex.Y));
                }
                else if (dim is DimensionDiameter dd)
                {
                    dimPts.Add(new XY(dd.DefinitionPoint.X, dd.DefinitionPoint.Y));
                    dimPts.Add(new XY(dd.AngleVertex.X, dd.AngleVertex.Y));
                }

                foreach (var src in anchorPairs)
                {
                    bool matched = false;
                    foreach (var dp in dimPts)
                    {
                        foreach (var sp in src.pts)
                        {
                            if (GeometryMath2D.Distance(dp, sp) <= tol)
                            {
                                hits.Add(new AffectedDimensionRef
                                {
                                    DimensionHandle = dim.Handle,
                                    DimensionType = dim.ObjectType.ToString(),
                                    LinkedEntityHandle = src.handle,
                                    MatchedAnchorPoint = dp
                                });
                                matched = true;
                                break;
                            }
                        }
                        if (matched) break;
                    }
                    if (matched) break;
                }
            }

            return hits;
        }
    }
}
