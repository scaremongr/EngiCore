using System;
using System.Collections.Generic;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;
using static System.Math;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Analytical 2D curve editing primitives (CAD07): Trim, Extend, Fillet, and Chamfer
    /// for finite lines, circular arcs, and circles with explicit ambiguity and limit rejection.
    /// </summary>
    internal static class CurveEditing2D
    {
        internal readonly struct TrimResult
        {
            internal readonly bool Success;
            internal readonly CurvePiece2D Piece;
            internal readonly string Error;

            internal TrimResult(bool success, CurvePiece2D piece, string error)
            {
                Success = success;
                Piece = piece;
                Error = error;
            }
        }

        internal readonly struct ExtendResult
        {
            internal readonly bool Success;
            internal readonly CurvePiece2D Piece;
            internal readonly XY HitPoint;
            internal readonly string Error;

            internal ExtendResult(bool success, CurvePiece2D piece, XY hitPoint, string error)
            {
                Success = success;
                Piece = piece;
                HitPoint = hitPoint;
                Error = error;
            }
        }

        internal readonly struct FilletResult
        {
            internal readonly bool Success;
            internal readonly CurvePiece2D First;
            internal readonly CurvePiece2D Second;
            internal readonly CurvePiece2D? FilletArc;
            internal readonly XY TangentA;
            internal readonly XY TangentB;
            internal readonly string Error;

            internal FilletResult(bool success, CurvePiece2D first, CurvePiece2D second,
                CurvePiece2D? filletArc, XY tangentA, XY tangentB, string error)
            {
                Success = success;
                First = first;
                Second = second;
                FilletArc = filletArc;
                TangentA = tangentA;
                TangentB = tangentB;
                Error = error;
            }
        }

        internal readonly struct ChamferResult
        {
            internal readonly bool Success;
            internal readonly CurvePiece2D First;
            internal readonly CurvePiece2D Second;
            internal readonly CurvePiece2D? ChamferLine;
            internal readonly XY PointA;
            internal readonly XY PointB;
            internal readonly string Error;

            internal ChamferResult(bool success, CurvePiece2D first, CurvePiece2D second,
                CurvePiece2D? chamferLine, XY pointA, XY pointB, string error)
            {
                Success = success;
                First = first;
                Second = second;
                ChamferLine = chamferLine;
                PointA = pointA;
                PointB = pointB;
                Error = error;
            }
        }

        private static bool Finite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);
        private static bool Finite(XY p) => Finite(p.X) && Finite(p.Y);
        private static double Cross(XY a, XY b) => a.X * b.Y - a.Y * b.X;
        private static double Dot(XY a, XY b) => a.X * b.X + a.Y * b.Y;
        private static double Clamp(double v, double lo, double hi) => v < lo ? lo : (v > hi ? hi : v);

        private static double NormalizeAngle(double angle)
        {
            double a = angle % CurvePiece2D.Turn;
            return a < 0 ? a + CurvePiece2D.Turn : a;
        }

        private static double SignedShortAngle(double from, double to)
        {
            double d = (to - from) % CurvePiece2D.Turn;
            if (d > PI) d -= CurvePiece2D.Turn;
            else if (d <= -PI) d += CurvePiece2D.Turn;
            return d;
        }

        internal static bool FromEntity(Entity entity, out CurvePiece2D piece)
        {
            piece = default;
            if (entity is Line ln)
            {
                var a = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                var b = new XY(ln.EndPoint.X, ln.EndPoint.Y);
                if (!Finite(a) || !Finite(b)) return false;
                piece = new CurvePiece2D(a, b);
                return true;
            }
            if (entity is Arc arc)
            {
                var c = new XY(arc.Center.X, arc.Center.Y);
                double sweep = GeometryMath2D.ArcSweep(arc);
                if (!Finite(c) || !(arc.Radius > 0) || !Finite(arc.Radius) || !Finite(arc.StartAngle) || !(sweep > 0))
                    return false;
                piece = new CurvePiece2D(c, arc.Radius, arc.StartAngle, sweep);
                return true;
            }
            if (entity is Circle cir)
            {
                var c = new XY(cir.Center.X, cir.Center.Y);
                if (!Finite(c) || !(cir.Radius > 0) || !Finite(cir.Radius)) return false;
                piece = new CurvePiece2D(c, cir.Radius, 0, CurvePiece2D.Turn);
                return true;
            }
            return false;
        }

        internal static void CopyTraits(Entity template, Entity created)
        {
            if (template == null || created == null) return;
            created.Layer = template.Layer;
            created.Color = template.Color;
            created.LineWeight = template.LineWeight;
            created.LineType = template.LineType;
            created.LineTypeScale = template.LineTypeScale;
        }

        internal static Entity ToEntity(CurvePiece2D piece, Entity template = null)
        {
            double z = template is Line ln ? ln.StartPoint.Z
                : (template is Circle cir ? cir.Center.Z
                : (template is LwPolyline lp ? lp.Elevation : 0.0));
            Entity created;
            if (!piece.IsArc)
            {
                created = new Line(new XYZ(piece.A.X, piece.A.Y, z), new XYZ(piece.B.X, piece.B.Y, z));
            }
            else if (piece.Full)
            {
                created = new Circle { Center = new XYZ(piece.Center.X, piece.Center.Y, z), Radius = piece.Radius };
            }
            else
            {
                double start = piece.Sweep >= 0 ? piece.Start : piece.Start + piece.Sweep;
                double end = piece.Sweep >= 0 ? piece.Start + piece.Sweep : piece.Start;
                created = new Arc
                {
                    Center = new XYZ(piece.Center.X, piece.Center.Y, z),
                    Radius = piece.Radius,
                    StartAngle = NormalizeAngle(start),
                    EndAngle = NormalizeAngle(end)
                };
            }
            CopyTraits(template, created);
            return created;
        }

        internal static TrimResult Trim(CurvePiece2D target, IList<CurvePiece2D> cutters, XY keepPoint, double tolerance = 1e-9)
        {
            if (!Finite(keepPoint) || !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new TrimResult(false, default, "Некорректная точка выбора или допуск trim.");
            if (cutters == null || cutters.Count == 0)
                return new TrimResult(false, default, "Требуется хотя бы одна режущая кривая для trim.");
            double totalLen = target.Length;
            if (!(totalLen > tolerance))
                return new TrimResult(false, default, "Вырожденная целевая кривая для trim.");

            var cuts = new List<double>();
            bool sawOverlap = false;
            double paramTol = tolerance / totalLen;

            foreach (var cutter in cutters)
            {
                var contacts = CurveIntersections2D.Find(target, cutter, tolerance);
                if (contacts.Overlap) sawOverlap = true;
                for (int k = 0; k < contacts.Count; k++)
                {
                    var p = contacts.PointAt(k);
                    if (!target.IsArc)
                    {
                        double u = GeometryMath2D.SegmentParameter(p, target.A, target.B);
                        if (u > paramTol && u < 1.0 - paramTol) cuts.Add(u);
                    }
                    else
                    {
                        double angle = Atan2(p.Y - target.Center.Y, p.X - target.Center.X);
                        double delta = ((angle - target.Start) * Sign(target.Sweep)) % CurvePiece2D.Turn;
                        if (delta < 0) delta += CurvePiece2D.Turn;
                        double u = delta / Abs(target.Sweep);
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
                if (distinct.Count == 0 || (u - distinct[distinct.Count - 1]) > paramTol)
                    distinct.Add(u);
            }
            if (target.Full && distinct.Count > 1 && (1.0 - distinct[distinct.Count - 1] + distinct[0]) <= paramTol)
                distinct.RemoveAt(distinct.Count - 1);

            if (target.Full ? distinct.Count < 2 : distinct.Count < 1)
                return new TrimResult(false, default,
                    sawOverlap
                        ? "Невозможно выполнить trim: режущая кривая совпадает с целевой без достаточных пересечений."
                        : "Не найдено достаточного числа пересечений для trim.");

            var pieces = new List<CurvePiece2D>();
            CurvePiece2D Sub(double u0, double u1)
            {
                if (!target.IsArc)
                {
                    var p0 = u0 == 0 ? target.A : new XY(target.A.X + u0 * (target.B.X - target.A.X), target.A.Y + u0 * (target.B.Y - target.A.Y));
                    var p1 = u1 == 1 ? target.B : new XY(target.A.X + u1 * (target.B.X - target.A.X), target.A.Y + u1 * (target.B.Y - target.A.Y));
                    return new CurvePiece2D(p0, p1);
                }
                return new CurvePiece2D(target.Center, target.Radius, target.Start + u0 * target.Sweep, (u1 - u0) * target.Sweep);
            }

            if (target.Full)
            {
                for (int i = 0; i < distinct.Count; i++)
                {
                    double u0 = distinct[i];
                    double u1 = i + 1 < distinct.Count ? distinct[i + 1] : distinct[0] + 1.0;
                    pieces.Add(Sub(u0, u1));
                }
            }
            else
            {
                double prev = 0.0;
                foreach (double u in distinct)
                {
                    pieces.Add(Sub(prev, u));
                    prev = u;
                }
                pieces.Add(Sub(prev, 1.0));
            }

            double bestDist = double.PositiveInfinity;
            var dists = new double[pieces.Count];
            for (int i = 0; i < pieces.Count; i++)
            {
                double d = GeometryMath2D.Distance(keepPoint, pieces[i].Closest(keepPoint));
                dists[i] = d;
                if (d < bestDist) bestDist = d;
            }

            int bestIdx = -1;
            int ties = 0;
            for (int i = 0; i < pieces.Count; i++)
            {
                if (dists[i] <= bestDist + tolerance)
                {
                    bestIdx = i;
                    ties++;
                }
            }
            if (ties != 1)
                return new TrimResult(false, default, "Неоднозначная точка выбора сохраняемого участка при trim.");

            return new TrimResult(true, pieces[bestIdx], null);
        }

        internal static ExtendResult Extend(CurvePiece2D target, IList<CurvePiece2D> boundaries, XY extendEndPoint, double tolerance = 1e-9)
        {
            if (!Finite(extendEndPoint) || !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new ExtendResult(false, default, default, "Некорректная точка стороны или допуск extend.");
            if (boundaries == null || boundaries.Count == 0)
                return new ExtendResult(false, default, default, "Требуется хотя бы одна ограничивающая кривая для extend.");
            if (target.Full)
                return new ExtendResult(false, default, default, "Полная окружность не может быть удлинена через extend.");
            double len = target.Length;
            if (!(len > tolerance))
                return new ExtendResult(false, default, default, "Вырожденная кривая для extend.");

            double dA = GeometryMath2D.Distance(extendEndPoint, target.A);
            double dB = GeometryMath2D.Distance(extendEndPoint, target.B);
            if (Abs(dA - dB) <= tolerance)
                return new ExtendResult(false, default, default, "Неоднозначный выбор удлиняемого конца кривой.");
            bool extendStart = dA < dB;

            if (!target.IsArc)
            {
                var fixedEnd = extendStart ? target.B : target.A;
                var movingEnd = extendStart ? target.A : target.B;
                var dir = new XY((movingEnd.X - fixedEnd.X) / len, (movingEnd.Y - fixedEnd.Y) / len);
                double bestS = double.PositiveInfinity;
                XY bestHit = default;

                void ConsiderRayHit(double s, XY pt)
                {
                    if (s > tolerance && s < bestS)
                    {
                        bestS = s;
                        bestHit = pt;
                    }
                }

                foreach (var boundary in boundaries)
                {
                    if (!boundary.IsArc)
                    {
                        double bLen = boundary.Length;
                        if (!(bLen > tolerance)) continue;
                        var v = new XY(boundary.B.X - boundary.A.X, boundary.B.Y - boundary.A.Y);
                        double det = Cross(dir, v);
                        if (Abs(det) <= 1e-12 * bLen) continue;
                        var diff = new XY(boundary.A.X - movingEnd.X, boundary.A.Y - movingEnd.Y);
                        double s = Cross(diff, v) / det;
                        double t = Cross(diff, dir) / det;
                        double tTol = tolerance / bLen;
                        if (t >= -tTol && t <= 1.0 + tTol)
                        {
                            double tc = Clamp(t, 0.0, 1.0);
                            ConsiderRayHit(s, new XY(boundary.A.X + tc * v.X, boundary.A.Y + tc * v.Y));
                        }
                    }
                    else
                    {
                        var offset = new XY(boundary.Center.X - movingEnd.X, boundary.Center.Y - movingEnd.Y);
                        double d = Abs(Cross(offset, dir));
                        double proj = Dot(offset, dir);
                        if (d > boundary.Radius + tolerance) continue;
                        const double roundoff = 8 * 2.2204460492503131e-16;
                        bool tangent = boundary.Radius - d <= roundoff * (boundary.Radius + Abs(offset.X) + Abs(offset.Y));
                        double h = tangent ? 0.0 : Sqrt(Max(0.0, (boundary.Radius - d) * (boundary.Radius + d)));
                        void TryS(double sVal)
                        {
                            if (sVal <= tolerance) return;
                            var pt = new XY(movingEnd.X + dir.X * sVal, movingEnd.Y + dir.Y * sVal);
                            if (boundary.ContainsAngle(Atan2(pt.Y - boundary.Center.Y, pt.X - boundary.Center.X)))
                                ConsiderRayHit(sVal, pt);
                        }
                        TryS(proj - h);
                        if (!tangent) TryS(proj + h);
                    }
                }

                if (double.IsInfinity(bestS))
                    return new ExtendResult(false, default, default, "Продолжение отрезка не пересекает ни одной границы.");

                var extended = extendStart ? new CurvePiece2D(bestHit, fixedEnd) : new CurvePiece2D(fixedEnd, bestHit);
                return new ExtendResult(true, extended, bestHit, null);
            }
            else
            {
                double absSweep = Abs(target.Sweep);
                double maxExtra = CurvePiece2D.Turn - absSweep;
                double angTol = tolerance / target.Radius;
                if (maxExtra <= angTol)
                    return new ExtendResult(false, default, default, "Дуга не имеет свободного угла для удлинения.");

                int sweepSign = Sign(target.Sweep);
                double extStart = extendStart ? target.Start : target.Start + target.Sweep;
                double extSweep = (extendStart ? -sweepSign : sweepSign) * maxExtra;
                var extArc = new CurvePiece2D(target.Center, target.Radius, extStart, extSweep);
                double bestDelta = double.PositiveInfinity;
                XY bestHit = default;

                foreach (var boundary in boundaries)
                {
                    var contacts = CurveIntersections2D.Find(extArc, boundary, tolerance);
                    for (int k = 0; k < contacts.Count; k++)
                    {
                        var p = contacts.PointAt(k);
                        double angle = Atan2(p.Y - target.Center.Y, p.X - target.Center.X);
                        double delta = ((angle - extStart) * Sign(extSweep)) % CurvePiece2D.Turn;
                        if (delta < 0) delta += CurvePiece2D.Turn;
                        if (delta > angTol && delta <= maxExtra + angTol && delta < bestDelta)
                        {
                            bestDelta = Min(delta, maxExtra);
                            bestHit = p;
                        }
                    }
                }

                if (double.IsInfinity(bestDelta))
                    return new ExtendResult(false, default, default, "Продолжение дуги не пересекает ни одной границы.");

                double newSweepAbs = Min(CurvePiece2D.Turn, absSweep + bestDelta);
                double newStart = extendStart ? target.Start - sweepSign * bestDelta : target.Start;
                var extended = new CurvePiece2D(target.Center, target.Radius, newStart, sweepSign * newSweepAbs);
                return new ExtendResult(true, extended, bestHit, null);
            }
        }

        internal static FilletResult Fillet(CurvePiece2D a, CurvePiece2D b, double radius, XY keepA, XY keepB, double tolerance = 1e-9)
        {
            if (!(radius >= 0) || double.IsInfinity(radius) || !Finite(keepA) || !Finite(keepB) ||
                !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new FilletResult(false, default, default, null, default, default, "Некорректные параметры fillet.");
            if (a.Length <= tolerance || b.Length <= tolerance)
                return new FilletResult(false, default, default, null, default, default, "Вырожденная кривая для fillet.");

            if (!a.IsArc && !b.IsArc)
                return FilletLines(a, b, radius, keepA, keepB, tolerance);

            if (radius <= tolerance)
                return FilletZeroCorner(a, b, keepA, keepB, tolerance);

            return FilletWithArcs(a, b, radius, keepA, keepB, tolerance);
        }

        private static FilletResult FilletLines(CurvePiece2D a, CurvePiece2D b, double radius, XY keepA, XY keepB, double tolerance)
        {
            if (!TryIntersectLines(a.A, a.B, b.A, b.B, out var corner))
                return new FilletResult(false, default, default, null, default, default, "Параллельные или коллинеарные отрезки для fillet.");

            var dirA = new XY((a.B.X - a.A.X) / a.Length, (a.B.Y - a.A.Y) / a.Length);
            var dirB = new XY((b.B.X - b.A.X) / b.Length, (b.B.Y - b.A.Y) / b.Length);

            double projA = Dot(new XY(keepA.X - corner.X, keepA.Y - corner.Y), dirA);
            double projB = Dot(new XY(keepB.X - corner.X, keepB.Y - corner.Y), dirB);
            if (Abs(projA) <= tolerance || Abs(projB) <= tolerance)
                return new FilletResult(false, default, default, null, default, default, "Неоднозначный выбор стороны угла для fillet.");

            var uA = projA > 0 ? dirA : new XY(-dirA.X, -dirA.Y);
            var uB = projB > 0 ? dirB : new XY(-dirB.X, -dirB.Y);

            double farADist = Max(Dot(new XY(a.A.X - corner.X, a.A.Y - corner.Y), uA),
                                  Dot(new XY(a.B.X - corner.X, a.B.Y - corner.Y), uA));
            double farBDist = Max(Dot(new XY(b.A.X - corner.X, b.A.Y - corner.Y), uB),
                                  Dot(new XY(b.B.X - corner.X, b.B.Y - corner.Y), uB));
            var farA = Dot(new XY(a.A.X - corner.X, a.A.Y - corner.Y), uA) >= Dot(new XY(a.B.X - corner.X, a.B.Y - corner.Y), uA) ? a.A : a.B;
            var farB = Dot(new XY(b.A.X - corner.X, b.A.Y - corner.Y), uB) >= Dot(new XY(b.B.X - corner.X, b.B.Y - corner.Y), uB) ? b.A : b.B;

            if (radius <= tolerance)
            {
                if (farADist <= tolerance || farBDist <= tolerance)
                    return new FilletResult(false, default, default, null, default, default, "Отрезок целиком лежит за вершиной угла.");
                return new FilletResult(true, new CurvePiece2D(farA, corner), new CurvePiece2D(farB, corner), null, corner, corner, null);
            }

            double halfTheta = 0.5 * Acos(Clamp(Dot(uA, uB), -1.0, 1.0));
            if (halfTheta <= 1e-9 || halfTheta >= 0.5 * PI - 1e-9)
                return new FilletResult(false, default, default, null, default, default, "Вырожденный угол для fillet.");

            double tanDist = radius / Tan(halfTheta);
            double centerDist = radius / Sin(halfTheta);
            if (farADist <= tanDist + tolerance || farBDist <= tanDist + tolerance)
                return new FilletResult(false, default, default, null, default, default, "Радиус скругления превышает предельно допустимый для отрезка.");

            var ta = new XY(corner.X + tanDist * uA.X, corner.Y + tanDist * uA.Y);
            var tb = new XY(corner.X + tanDist * uB.X, corner.Y + tanDist * uB.Y);
            var bis = new XY(uA.X + uB.X, uA.Y + uB.Y);
            double bisLen = Sqrt(bis.X * bis.X + bis.Y * bis.Y);
            var center = new XY(corner.X + centerDist * bis.X / bisLen, corner.Y + centerDist * bis.Y / bisLen);
            double angA = Atan2(ta.Y - center.Y, ta.X - center.X);
            double angB = Atan2(tb.Y - center.Y, tb.X - center.X);
            double sweep = SignedShortAngle(angA, angB);
            var arc = new CurvePiece2D(center, radius, angA, sweep);

            return new FilletResult(true, new CurvePiece2D(farA, ta), new CurvePiece2D(farB, tb), arc, ta, tb, null);
        }

        private static FilletResult FilletZeroCorner(CurvePiece2D a, CurvePiece2D b, XY keepA, XY keepB, double tolerance)
        {
            var contacts = CurveIntersections2D.Find(a, b, tolerance);
            if (contacts.Count == 0)
                return new FilletResult(false, default, default, null, default, default, "Кривые не пересекаются для сопряжения нулевым радиусом.");

            var mid = new XY((keepA.X + keepB.X) * 0.5, (keepA.Y + keepB.Y) * 0.5);
            double bestD = double.PositiveInfinity;
            int bestIdx = -1;
            int ties = 0;
            for (int i = 0; i < contacts.Count; i++)
            {
                double d = GeometryMath2D.Distance(mid, contacts.PointAt(i));
                if (d < bestD - tolerance) { bestD = d; bestIdx = i; ties = 1; }
                else if (Abs(d - bestD) <= tolerance) ties++;
            }
            if (ties != 1)
                return new FilletResult(false, default, default, null, default, default, "Неоднозначная точка сопряжения нулевым радиусом.");

            var pt = contacts.PointAt(bestIdx);
            if (!TryTrimToPoint(a, pt, keepA, tolerance, out var first) ||
                !TryTrimToPoint(b, pt, keepB, tolerance, out var second))
                return new FilletResult(false, default, default, null, default, default, "Не удалось обрезать кривую до точки сопряжения.");

            return new FilletResult(true, first, second, null, pt, pt, null);
        }

        private static FilletResult FilletWithArcs(CurvePiece2D a, CurvePiece2D b, double radius, XY keepA, XY keepB, double tolerance)
        {
            var centers = CollectOffsetIntersections(a, b, radius, tolerance);
            if (centers.Count == 0)
                return new FilletResult(false, default, default, null, default, default, "Нет сопрягающей дуги заданного радиуса.");

            double bestSideDist = double.PositiveInfinity;
            double bestCornerDist = double.PositiveInfinity;
            FilletResult best = default;
            int ties = 0;

            foreach (var o in centers)
            {
                if (!TryTangentPointOnCurve(a, o, radius, tolerance, out var ta)) continue;
                if (!TryTangentPointOnCurve(b, o, radius, tolerance, out var tb)) continue;
                if (GeometryMath2D.Distance(ta, tb) <= tolerance) continue;
                if (!TryTrimToPoint(a, ta, keepA, tolerance, out var trimA)) continue;
                if (!TryTrimToPoint(b, tb, keepB, tolerance, out var trimB)) continue;

                double angA = Atan2(ta.Y - o.Y, ta.X - o.X);
                double angB = Atan2(tb.Y - o.Y, tb.X - o.X);
                double sweep = SignedShortAngle(angA, angB);
                if (Abs(sweep) <= 1e-9 || Abs(sweep) >= PI - 1e-9) continue;

                var filletArc = new CurvePiece2D(o, radius, angA, sweep);
                double sideDist = GeometryMath2D.Distance(keepA, trimA.Closest(keepA)) +
                                  GeometryMath2D.Distance(keepB, trimB.Closest(keepB));
                double cornerDist = GeometryMath2D.Distance(keepA, ta) + GeometryMath2D.Distance(keepB, tb);

                if (sideDist < bestSideDist - tolerance ||
                    (Abs(sideDist - bestSideDist) <= tolerance && cornerDist < bestCornerDist - tolerance))
                {
                    bestSideDist = sideDist;
                    bestCornerDist = cornerDist;
                    best = new FilletResult(true, trimA, trimB, filletArc, ta, tb, null);
                    ties = 1;
                }
                else if (Abs(sideDist - bestSideDist) <= tolerance && Abs(cornerDist - bestCornerDist) <= tolerance)
                {
                    ties++;
                }
            }

            if (ties == 0)
                return new FilletResult(false, default, default, null, default, default, "Радиус скругления несовместим с границами дуги и отрезка.");
            if (ties > 1)
                return new FilletResult(false, default, default, null, default, default, "Неоднозначное скругление дуги и кривой.");
            return best;
        }

        private static List<XY> CollectOffsetIntersections(CurvePiece2D a, CurvePiece2D b, double radius, double tolerance)
        {
            var centers = new List<XY>();
            void AddCenter(XY p)
            {
                foreach (var ex in centers)
                    if (GeometryMath2D.Distance(ex, p) <= tolerance) return;
                centers.Add(p);
            }

            if (!a.IsArc || !b.IsArc)
            {
                var line = a.IsArc ? b : a;
                var arc = a.IsArc ? a : b;
                var u = new XY((line.B.X - line.A.X) / line.Length, (line.B.Y - line.A.Y) / line.Length);
                var n = new XY(-u.Y, u.X);

                foreach (int sgn in new[] { -1, 1 })
                {
                    var origin = new XY(line.A.X + sgn * radius * n.X, line.A.Y + sgn * radius * n.Y);
                    var offset = new XY(arc.Center.X - origin.X, arc.Center.Y - origin.Y);
                    double d = Abs(Cross(offset, u));
                    double proj = Dot(offset, u);

                    foreach (double rOff in new[] { arc.Radius + radius, arc.Radius - radius })
                    {
                        if (rOff <= tolerance) continue;
                        if (d > rOff + tolerance) continue;
                        const double roundoff = 8 * 2.2204460492503131e-16;
                        bool tangent = rOff - d <= roundoff * (rOff + Abs(offset.X) + Abs(offset.Y));
                        double h = tangent ? 0.0 : Sqrt(Max(0.0, (rOff - d) * (rOff + d)));
                        AddCenter(new XY(origin.X + (proj - h) * u.X, origin.Y + (proj - h) * u.Y));
                        if (!tangent)
                            AddCenter(new XY(origin.X + (proj + h) * u.X, origin.Y + (proj + h) * u.Y));
                    }
                }
                return centers;
            }

            double dist = GeometryMath2D.Distance(a.Center, b.Center);
            if (dist <= tolerance) return centers;
            var axis = new XY((b.Center.X - a.Center.X) / dist, (b.Center.Y - a.Center.Y) / dist);
            var perp = new XY(-axis.Y, axis.X);

            foreach (double rA in new[] { a.Radius + radius, a.Radius - radius })
            {
                if (rA <= tolerance) continue;
                foreach (double rB in new[] { b.Radius + radius, b.Radius - radius })
                {
                    if (rB <= tolerance) continue;
                    double sum = rA + rB, diff = Abs(rA - rB);
                    if (dist > sum + tolerance || dist < diff - tolerance) continue;
                    const double roundoff = 8 * 2.2204460492503131e-16;
                    bool tangent = Min(sum - dist, dist - diff) <= roundoff * sum;
                    double along = (dist + (rA - rB) * sum / dist) * 0.5;
                    double h = tangent ? 0.0 : 0.5 * Sqrt(Max(0.0, (sum - dist) * (sum + dist) * (dist - diff) * (dist + diff))) / dist;
                    var foot = new XY(a.Center.X + along * axis.X, a.Center.Y + along * axis.Y);
                    AddCenter(new XY(foot.X + h * perp.X, foot.Y + h * perp.Y));
                    if (!tangent)
                        AddCenter(new XY(foot.X - h * perp.X, foot.Y - h * perp.Y));
                }
            }
            return centers;
        }

        private static bool TryTangentPointOnCurve(CurvePiece2D curve, XY center, double radius, double tolerance, out XY pt)
        {
            pt = default;
            if (!curve.IsArc)
            {
                double t = GeometryMath2D.SegmentParameter(center, curve.A, curve.B);
                double tolT = tolerance / curve.Length;
                if (t < -tolT || t > 1.0 + tolT) return false;
                double tc = Clamp(t, 0.0, 1.0);
                pt = new XY(curve.A.X + tc * (curve.B.X - curve.A.X), curve.A.Y + tc * (curve.B.Y - curve.A.Y));
                return Abs(GeometryMath2D.Distance(center, pt) - radius) <= Max(tolerance, 1e-6 * Max(1.0, radius));
            }
            double d = GeometryMath2D.Distance(curve.Center, center);
            if (d <= tolerance) return false;
            var u = new XY((center.X - curve.Center.X) / d, (center.Y - curve.Center.Y) / d);
            pt = new XY(curve.Center.X + curve.Radius * u.X, curve.Center.Y + curve.Radius * u.Y);
            double ang = Atan2(u.Y, u.X);
            if (!curve.ContainsAngle(ang))
            {
                if (GeometryMath2D.Distance(pt, curve.A) <= tolerance) pt = curve.A;
                else if (GeometryMath2D.Distance(pt, curve.B) <= tolerance) pt = curve.B;
                else return false;
            }
            return Abs(GeometryMath2D.Distance(center, pt) - radius) <= Max(tolerance, 1e-6 * Max(1.0, radius));
        }

        private static bool TryTrimToPoint(CurvePiece2D curve, XY pt, XY keepPoint, double tolerance, out CurvePiece2D trimmed)
        {
            trimmed = default;
            if (!curve.IsArc)
            {
                double dA = GeometryMath2D.Distance(pt, curve.A);
                double dB = GeometryMath2D.Distance(pt, curve.B);
                if (dA <= tolerance && dB <= tolerance) return false;
                if (dA <= tolerance) { trimmed = new CurvePiece2D(pt, curve.B); return trimmed.Length > tolerance; }
                if (dB <= tolerance) { trimmed = new CurvePiece2D(curve.A, pt); return trimmed.Length > tolerance; }
                var p1 = new CurvePiece2D(curve.A, pt);
                var p2 = new CurvePiece2D(pt, curve.B);
                double k1 = GeometryMath2D.Distance(keepPoint, p1.Closest(keepPoint));
                double k2 = GeometryMath2D.Distance(keepPoint, p2.Closest(keepPoint));
                if (Abs(k1 - k2) <= tolerance) return false;
                trimmed = k1 < k2 ? p1 : p2;
                return trimmed.Length > tolerance;
            }
            if (curve.Full)
            {
                trimmed = curve;
                return true;
            }
            double ang = Atan2(pt.Y - curve.Center.Y, pt.X - curve.Center.X);
            double delta = ((ang - curve.Start) * Sign(curve.Sweep)) % CurvePiece2D.Turn;
            if (delta < 0) delta += CurvePiece2D.Turn;
            double absSweep = Abs(curve.Sweep);
            double angTol = tolerance / curve.Radius;
            if (delta <= angTol || absSweep - delta <= angTol)
            {
                trimmed = curve;
                return true;
            }
            int sgn = Sign(curve.Sweep);
            var a1 = new CurvePiece2D(curve.Center, curve.Radius, curve.Start, sgn * delta);
            var a2 = new CurvePiece2D(curve.Center, curve.Radius, curve.Start + sgn * delta, sgn * (absSweep - delta));
            double c1 = GeometryMath2D.Distance(keepPoint, a1.Closest(keepPoint));
            double c2 = GeometryMath2D.Distance(keepPoint, a2.Closest(keepPoint));
            if (Abs(c1 - c2) <= tolerance) return false;
            trimmed = c1 < c2 ? a1 : a2;
            return trimmed.Length > tolerance;
        }

        internal static ChamferResult Chamfer(CurvePiece2D a, CurvePiece2D b, double distA, double distB,
            XY keepA, XY keepB, double tolerance = 1e-9)
        {
            if (a.IsArc || b.IsArc)
                return new ChamferResult(false, default, default, null, default, default, "Chamfer поддерживается только для отрезков.");
            if (!(distA >= 0) || double.IsInfinity(distA) || !(distB >= 0) || double.IsInfinity(distB) ||
                !Finite(keepA) || !Finite(keepB) || !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new ChamferResult(false, default, default, null, default, default, "Некорректные параметры chamfer.");
            if (a.Length <= tolerance || b.Length <= tolerance)
                return new ChamferResult(false, default, default, null, default, default, "Вырожденный отрезок для chamfer.");

            if (!TryIntersectLines(a.A, a.B, b.A, b.B, out var corner))
                return new ChamferResult(false, default, default, null, default, default, "Параллельные или коллинеарные отрезки для chamfer.");

            var dirA = new XY((a.B.X - a.A.X) / a.Length, (a.B.Y - a.A.Y) / a.Length);
            var dirB = new XY((b.B.X - b.A.X) / b.Length, (b.B.Y - b.A.Y) / b.Length);

            double projA = Dot(new XY(keepA.X - corner.X, keepA.Y - corner.Y), dirA);
            double projB = Dot(new XY(keepB.X - corner.X, keepB.Y - corner.Y), dirB);
            if (Abs(projA) <= tolerance || Abs(projB) <= tolerance)
                return new ChamferResult(false, default, default, null, default, default, "Неоднозначный выбор стороны угла для chamfer.");

            var uA = projA > 0 ? dirA : new XY(-dirA.X, -dirA.Y);
            var uB = projB > 0 ? dirB : new XY(-dirB.X, -dirB.Y);

            double dA1 = Dot(new XY(a.A.X - corner.X, a.A.Y - corner.Y), uA);
            double dA2 = Dot(new XY(a.B.X - corner.X, a.B.Y - corner.Y), uA);
            double dB1 = Dot(new XY(b.A.X - corner.X, b.A.Y - corner.Y), uB);
            double dB2 = Dot(new XY(b.B.X - corner.X, b.B.Y - corner.Y), uB);

            var farA = dA1 >= dA2 ? a.A : a.B;
            var farB = dB1 >= dB2 ? b.A : b.B;
            double maxLenA = Max(dA1, dA2);
            double maxLenB = Max(dB1, dB2);

            if (maxLenA <= distA + tolerance || maxLenB <= distB + tolerance)
                return new ChamferResult(false, default, default, null, default, default, "Длина фаски превышает допустимую длину отрезка.");

            if (distA <= tolerance && distB <= tolerance)
                return new ChamferResult(true, new CurvePiece2D(farA, corner), new CurvePiece2D(farB, corner), null, corner, corner, null);

            var pa = new XY(corner.X + distA * uA.X, corner.Y + distA * uA.Y);
            var pb = new XY(corner.X + distB * uB.X, corner.Y + distB * uB.Y);
            var chamfer = new CurvePiece2D(pa, pb);
            return new ChamferResult(true, new CurvePiece2D(farA, pa), new CurvePiece2D(farB, pb), chamfer, pa, pb, null);
        }

        private static bool TryIntersectLines(XY a1, XY a2, XY b1, XY b2, out XY intersection)
        {
            intersection = default;
            double dxA = a2.X - a1.X, dyA = a2.Y - a1.Y;
            double dxB = b2.X - b1.X, dyB = b2.Y - b1.Y;
            double lenA = Sqrt(dxA * dxA + dyA * dyA);
            double lenB = Sqrt(dxB * dxB + dyB * dyB);
            if (lenA == 0 || lenB == 0) return false;
            double det = dxA * dyB - dyA * dxB;
            if (Abs(det) <= 1e-12 * lenA * lenB) return false;
            double qx = b1.X - a1.X, qy = b1.Y - a1.Y;
            double t = (qx * dyB - qy * dxB) / det;
            intersection = new XY(a1.X + t * dxA, a1.Y + t * dyA);
            return Finite(intersection);
        }

        // ==================== CAD07 POLYLINE SUPPORT (WITH BULGE) ====================

        internal readonly struct PolylineEditResult
        {
            internal readonly bool Success;
            internal readonly LwPolyline Polyline;
            internal readonly string Error;

            internal PolylineEditResult(bool success, LwPolyline polyline, string error)
            {
                Success = success;
                Polyline = polyline;
                Error = error;
            }
        }

        internal static double PieceParameter(CurvePiece2D piece, XY pt)
        {
            if (!piece.IsArc)
                return Clamp(GeometryMath2D.SegmentParameter(pt, piece.A, piece.B), 0.0, 1.0);

            double angle = Atan2(pt.Y - piece.Center.Y, pt.X - piece.Center.X);
            double delta = ((angle - piece.Start) * Sign(piece.Sweep)) % CurvePiece2D.Turn;
            if (delta < 0) delta += CurvePiece2D.Turn;
            double u = delta / Abs(piece.Sweep);
            if (u > 1.0)
            {
                // Snap slight floating overshoot past endpoint vs wrap past start
                double distA = GeometryMath2D.Distance(pt, piece.A);
                double distB = GeometryMath2D.Distance(pt, piece.B);
                return distA < distB ? 0.0 : 1.0;
            }
            return Clamp(u, 0.0, 1.0);
        }

        internal static CurvePiece2D SubPiece(CurvePiece2D piece, double u0, double u1)
        {
            if (!piece.IsArc)
            {
                var p0 = u0 <= 0.0 ? piece.A : new XY(piece.A.X + u0 * (piece.B.X - piece.A.X), piece.A.Y + u0 * (piece.B.Y - piece.A.Y));
                var p1 = u1 >= 1.0 ? piece.B : new XY(piece.A.X + u1 * (piece.B.X - piece.A.X), piece.A.Y + u1 * (piece.B.Y - piece.A.Y));
                return new CurvePiece2D(p0, p1);
            }
            return new CurvePiece2D(piece.Center, piece.Radius, piece.Start + u0 * piece.Sweep, (u1 - u0) * piece.Sweep);
        }

        internal static double PieceBulge(CurvePiece2D piece)
        {
            if (!piece.IsArc) return 0.0;
            return Tan(piece.Sweep * 0.25);
        }

        internal static LwPolyline BuildLwPolyline(IReadOnlyList<CurvePiece2D> rawPieces, bool closed, Entity template = null)
        {
            var pieces = new List<CurvePiece2D>();
            foreach (var p in rawPieces)
            {
                if (p.Length <= 1e-9) continue;
                if (p.IsArc && Abs(p.Sweep) >= CurvePiece2D.Turn - 1e-3)
                {
                    pieces.Add(SubPiece(p, 0.0, 0.5));
                    pieces.Add(SubPiece(p, 0.5, 1.0));
                }
                else
                {
                    pieces.Add(p);
                }
            }

            var res = new LwPolyline
            {
                IsClosed = closed,
                Elevation = template is LwPolyline lp ? lp.Elevation : 0.0
            };
            CopyTraits(template, res);

            if (pieces.Count == 0) return res;
            for (int i = 0; i < pieces.Count; i++)
                res.Vertices.Add(new LwPolyline.Vertex(pieces[i].A) { Bulge = PieceBulge(pieces[i]) });
            if (!closed)
                res.Vertices.Add(new LwPolyline.Vertex(pieces[pieces.Count - 1].B) { Bulge = 0.0 });
            return res;
        }

        private static List<CurvePiece2D> ExtractCutters(IReadOnlyList<Entity> entities)
        {
            var list = new List<CurvePiece2D>();
            if (entities == null) return list;
            foreach (var ent in entities)
            {
                var pieces = CurvePiece2D.Extract(ent, Xform2D.Identity);
                if (pieces != null) list.AddRange(pieces);
            }
            return list;
        }

        internal static PolylineEditResult TrimPolyline(LwPolyline poly, IReadOnlyList<Entity> cutters, XY keepPoint, double tolerance = 1e-6)
        {
            if (poly == null || poly.Vertices == null || poly.Vertices.Count < 2)
                return new PolylineEditResult(false, null, "Вырожденная полилиния для trim.");
            if (!Finite(keepPoint) || !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new PolylineEditResult(false, null, "Некорректная точка выбора или допуск trim.");
            var cutterPieces = ExtractCutters(cutters);
            if (cutterPieces.Count == 0)
                return new PolylineEditResult(false, null, "Требуется хотя бы одна корректная режущая кривая для trim.");

            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segs.Length == 0)
                return new PolylineEditResult(false, null, "Не удалось извлечь сегменты полилинии.");

            int nSeg = segs.Length;
            var cuts = new List<double>();
            bool sawOverlap = false;

            for (int si = 0; si < nSeg; si++)
            {
                var seg = segs[si];
                if (seg.Length <= tolerance) continue;
                double paramTol = tolerance / seg.Length;
                foreach (var cutter in cutterPieces)
                {
                    var contacts = CurveIntersections2D.Find(seg, cutter, tolerance);
                    if (contacts.Overlap) sawOverlap = true;
                    for (int k = 0; k < contacts.Count; k++)
                    {
                        var pt = contacts.PointAt(k);
                        double u = PieceParameter(seg, pt);
                        double globalT = si + u;
                        if (poly.IsClosed)
                        {
                            if (globalT >= nSeg - paramTol) globalT = 0.0;
                            cuts.Add(globalT);
                        }
                        else
                        {
                            if (globalT > paramTol && globalT < nSeg - paramTol)
                                cuts.Add(globalT);
                        }
                    }
                }
            }

            cuts.Sort();
            var distinct = new List<double>();
            foreach (double t in cuts)
            {
                if (distinct.Count == 0) { distinct.Add(t); continue; }
                int idx = Min(nSeg - 1, Math.Max(0, (int)Floor(t)));
                double segLen = Math.Max(1e-6, segs[idx].Length);
                if (t - distinct[distinct.Count - 1] > tolerance / segLen)
                    distinct.Add(t);
            }
            if (poly.IsClosed && distinct.Count > 1)
            {
                double segLen = Math.Max(1e-6, segs[0].Length);
                if ((nSeg - distinct[distinct.Count - 1] + distinct[0]) <= tolerance / segLen)
                    distinct.RemoveAt(distinct.Count - 1);
            }

            if (poly.IsClosed ? distinct.Count < 2 : distinct.Count < 1)
                return new PolylineEditResult(false, null,
                    sawOverlap
                        ? "Невозможно выполнить trim полилинии: режущая кривая совпадает с сегментом без достаточных пересечений."
                        : "Не найдено достаточного числа пересечений для trim полилинии.");

            List<CurvePiece2D> ExtractRange(double tStart, double tEnd)
            {
                var list = new List<CurvePiece2D>();
                double cur = tStart;
                while (cur < tEnd - 1e-12)
                {
                    int rawIdx = (int)Floor(cur + 1e-12);
                    int si = ((rawIdx % nSeg) + nSeg) % nSeg;
                    double u0 = cur - rawIdx;
                    double segEnd = rawIdx + 1.0;
                    double nextT = Min(tEnd, segEnd);
                    double u1 = nextT - rawIdx;
                    if (u1 - u0 > 1e-10)
                    {
                        var sp = SubPiece(segs[si], u0, u1);
                        if (sp.Length > tolerance) list.Add(sp);
                    }
                    cur = segEnd;
                }
                return list;
            }

            var spans = new List<List<CurvePiece2D>>();
            if (poly.IsClosed)
            {
                for (int i = 0; i < distinct.Count; i++)
                {
                    double t0 = distinct[i];
                    double t1 = i + 1 < distinct.Count ? distinct[i + 1] : distinct[0] + nSeg;
                    var sp = ExtractRange(t0, t1);
                    if (sp.Count > 0) spans.Add(sp);
                }
            }
            else
            {
                double prev = 0.0;
                foreach (double t in distinct)
                {
                    var sp = ExtractRange(prev, t);
                    if (sp.Count > 0) spans.Add(sp);
                    prev = t;
                }
                var tail = ExtractRange(prev, nSeg);
                if (tail.Count > 0) spans.Add(tail);
            }

            if (spans.Count == 0)
                return new PolylineEditResult(false, null, "После trim не осталось допустимых участков полилинии.");

            double bestDist = double.PositiveInfinity;
            var dists = new double[spans.Count];
            for (int i = 0; i < spans.Count; i++)
            {
                double d = double.PositiveInfinity;
                foreach (var pc in spans[i])
                    d = Min(d, GeometryMath2D.Distance(keepPoint, pc.Closest(keepPoint)));
                dists[i] = d;
                if (d < bestDist) bestDist = d;
            }

            int bestIdx = -1;
            int ties = 0;
            for (int i = 0; i < spans.Count; i++)
            {
                if (dists[i] <= bestDist + tolerance) { bestIdx = i; ties++; }
            }
            if (ties != 1)
                return new PolylineEditResult(false, null, "Неоднозначная точка выбора сохраняемого участка полилинии при trim.");

            return new PolylineEditResult(true, BuildLwPolyline(spans[bestIdx], closed: false, poly), null);
        }

        internal static PolylineEditResult ExtendPolyline(LwPolyline poly, IReadOnlyList<Entity> boundaries, XY extendEndPoint, double tolerance = 1e-6)
        {
            if (poly == null || poly.Vertices == null || poly.Vertices.Count < 2)
                return new PolylineEditResult(false, null, "Вырожденная полилиния для extend.");
            if (poly.IsClosed)
                return new PolylineEditResult(false, null, "Замкнутая полилиния не может быть удлинена через extend.");
            if (!Finite(extendEndPoint) || !(tolerance >= 0) || double.IsInfinity(tolerance))
                return new PolylineEditResult(false, null, "Некорректная точка выбора стороны или допуск extend.");

            var boundaryPieces = ExtractCutters(boundaries);
            if (boundaryPieces.Count == 0)
                return new PolylineEditResult(false, null, "Требуется хотя бы одна корректная ограничивающая кривая для extend.");

            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segs.Length == 0)
                return new PolylineEditResult(false, null, "Не удалось извлечь сегменты полилинии.");

            var firstStart = segs[0].A;
            var lastEnd = segs[segs.Length - 1].B;
            double dStart = GeometryMath2D.Distance(extendEndPoint, firstStart);
            double dEnd = GeometryMath2D.Distance(extendEndPoint, lastEnd);
            if (Abs(dStart - dEnd) <= tolerance)
                return new PolylineEditResult(false, null, "Неоднозначный выбор удлиняемого конца полилинии.");

            bool extendFirst = dStart < dEnd;
            int targetIdx = extendFirst ? 0 : segs.Length - 1;
            var anchor = extendFirst ? segs[0].A : segs[segs.Length - 1].B;
            var ext = Extend(segs[targetIdx], boundaryPieces, anchor, tolerance);
            if (!ext.Success)
                return new PolylineEditResult(false, null, ext.Error);

            var updated = new CurvePiece2D[segs.Length];
            Array.Copy(segs, updated, segs.Length);
            updated[targetIdx] = ext.Piece;
            return new PolylineEditResult(true, BuildLwPolyline(updated, closed: false, poly), null);
        }

        internal static PolylineEditResult FilletPolylineVertex(LwPolyline poly, int vertexIndex, double radius, double tolerance = 1e-6)
        {
            if (poly == null || poly.Vertices == null || poly.Vertices.Count < 3)
                return new PolylineEditResult(false, null, "Полилиния должна содержать не менее 3 вершин для fillet.");
            int nVerts = poly.Vertices.Count;
            if (poly.IsClosed ? (vertexIndex < 0 || vertexIndex >= nVerts) : (vertexIndex <= 0 || vertexIndex >= nVerts - 1))
                return new PolylineEditResult(false, null, "Некорректный индекс вершины полилинии для fillet.");

            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segs.Length < 2)
                return new PolylineEditResult(false, null, "Не удалось извлечь сегменты полилинии.");
            int nSeg = segs.Length;
            int inIdx = (vertexIndex - 1 + nSeg) % nSeg;
            int outIdx = vertexIndex % nSeg;

            var segIn = segs[inIdx];
            var segOut = segs[outIdx];
            var fillet = Fillet(segIn, segOut, radius, segIn.A, segOut.B, tolerance);
            if (!fillet.Success)
                return new PolylineEditResult(false, null, fillet.Error);

            return new PolylineEditResult(true, SpliceCornerPieces(segs, inIdx, outIdx, poly.IsClosed, fillet.First, fillet.FilletArc, fillet.Second, poly), null);
        }

        internal static PolylineEditResult ChamferPolylineVertex(LwPolyline poly, int vertexIndex, double dist1, double dist2, double tolerance = 1e-6)
        {
            if (poly == null || poly.Vertices == null || poly.Vertices.Count < 3)
                return new PolylineEditResult(false, null, "Полилиния должна содержать не менее 3 вершин для chamfer.");
            int nVerts = poly.Vertices.Count;
            if (poly.IsClosed ? (vertexIndex < 0 || vertexIndex >= nVerts) : (vertexIndex <= 0 || vertexIndex >= nVerts - 1))
                return new PolylineEditResult(false, null, "Некорректный индекс вершины полилинии для chamfer.");

            var segs = CurvePiece2D.Extract(poly, Xform2D.Identity);
            if (segs == null || segs.Length < 2)
                return new PolylineEditResult(false, null, "Не удалось извлечь сегменты полилинии.");
            int nSeg = segs.Length;
            int inIdx = (vertexIndex - 1 + nSeg) % nSeg;
            int outIdx = vertexIndex % nSeg;

            var segIn = segs[inIdx];
            var segOut = segs[outIdx];
            var ch = Chamfer(segIn, segOut, dist1, dist2, segIn.A, segOut.B, tolerance);
            if (!ch.Success)
                return new PolylineEditResult(false, null, ch.Error);

            return new PolylineEditResult(true, SpliceCornerPieces(segs, inIdx, outIdx, poly.IsClosed, ch.First, ch.ChamferLine, ch.Second, poly), null);
        }

        private static CurvePiece2D OrientPiece(CurvePiece2D piece, XY expectedStart)
        {
            if (GeometryMath2D.Distance(piece.A, expectedStart) <= GeometryMath2D.Distance(piece.B, expectedStart))
                return piece;
            return piece.IsArc
                ? new CurvePiece2D(piece.Center, piece.Radius, piece.Start + piece.Sweep, -piece.Sweep)
                : new CurvePiece2D(piece.B, piece.A);
        }

        private static LwPolyline SpliceCornerPieces(
            CurvePiece2D[] segs,
            int inIdx,
            int outIdx,
            bool closed,
            CurvePiece2D first,
            CurvePiece2D? bridge,
            CurvePiece2D second,
            LwPolyline template)
        {
            first = OrientPiece(first, segs[inIdx].A);
            if (bridge.HasValue)
                bridge = OrientPiece(bridge.Value, first.B);
            second = OrientPiece(second, bridge.HasValue ? bridge.Value.B : first.B);

            var resultPieces = new List<CurvePiece2D>(segs.Length + 1);
            int nSeg = segs.Length;
            if (inIdx < outIdx)
            {
                for (int i = 0; i < inIdx; i++) resultPieces.Add(segs[i]);
                resultPieces.Add(first);
                if (bridge.HasValue) resultPieces.Add(bridge.Value);
                resultPieces.Add(second);
                for (int i = outIdx + 1; i < nSeg; i++) resultPieces.Add(segs[i]);
            }
            else
            {
                // Wrapped vertex 0 on closed polyline (inIdx == nSeg - 1, outIdx == 0)
                resultPieces.Add(second);
                for (int i = outIdx + 1; i < inIdx; i++) resultPieces.Add(segs[i]);
                resultPieces.Add(first);
                if (bridge.HasValue) resultPieces.Add(bridge.Value);
            }
            return BuildLwPolyline(resultPieces, closed, template);
        }
    }
}
