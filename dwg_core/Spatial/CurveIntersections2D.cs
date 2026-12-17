using System;
using System.Collections.Generic;
using ACadSharp.Entities;
using CSMath;
using static System.Math;

namespace AiDwgCore.Spatial
{
    // A finite line segment or a signed circular arc in the coordinate system of the query.
    internal readonly struct CurvePiece2D
    {
        internal const double Turn = 2 * PI;
        internal readonly XY A, B, Center;
        internal readonly double Radius, Start, Sweep;
        internal bool IsArc => Radius > 0;
        internal bool Full => Abs(Sweep) >= Turn;
        internal double Length => IsArc ? Radius * Abs(Sweep) : GeometryMath2D.Distance(A, B);

        internal CurvePiece2D(XY a, XY b)
        {
            if (!Finite(a.X) || !Finite(a.Y) || !Finite(b.X) || !Finite(b.Y))
                throw new ArgumentException("Неконечные координаты отрезка.");
            A = a;
            B = b;
            Center = XY.Zero;
            Radius = Start = Sweep = 0;
        }

        internal CurvePiece2D(XY center, double radius, double start, double sweep)
        {
            if (!Finite(center.X) || !Finite(center.Y) || !(radius > 0) || double.IsInfinity(radius) || !Finite(start) ||
                !(Abs(sweep) > 0 && Abs(sweep) <= Turn))
                throw new ArgumentException("Некорректные параметры круговой дуги.");
            Center = center;
            Radius = radius;
            Start = start;
            Sweep = sweep;
            A = Polar(center, radius, start);
            B = Abs(sweep) >= Turn ? A : Polar(center, radius, start + sweep);
        }

        private static bool Finite(double x) => !double.IsNaN(x) && !double.IsInfinity(x);
        private static XY Polar(XY c, double r, double t) => new XY(c.X + r * Cos(t), c.Y + r * Sin(t));
        internal XY AtAngle(double t) => Polar(Center, Radius, t);
        internal bool ContainsAngle(double t) => Full || GeometryMath2D.OnSweep(t, Start, Sweep);

        internal bool Interior(XY point, double endpointTolerance)
        {
            if (Full) return true;
            if (IsArc)
            {
                double angle = Atan2(point.Y - Center.Y, point.X - Center.X);
                double delta = (Sweep > 0 ? angle - Start : Start - angle) % Turn;
                if (delta < 0) delta += Turn;
                if (delta <= Abs(Sweep) * .02 || delta >= Abs(Sweep) * .98) return false;
                return GeometryMath2D.Distance(point, A) > endpointTolerance &&
                    GeometryMath2D.Distance(point, B) > endpointTolerance;
            }
            double minimum = Max(endpointTolerance, Length * .02);
            return GeometryMath2D.Distance(point, A) > minimum && GeometryMath2D.Distance(point, B) > minimum;
        }

        internal bool IntersectsRectangle(Box2D box)
        {
            if (box.Contains(A.X, A.Y) || box.Contains(B.X, B.Y)) return true;
            var p = new XY(box.MinX, box.MinY);
            var q = new XY(box.MaxX, box.MinY);
            var r = new XY(box.MaxX, box.MaxY);
            var s = new XY(box.MinX, box.MaxY);
            return Touches(p, q) || Touches(q, r) || Touches(r, s) || Touches(s, p);
        }

        private bool Touches(XY a, XY b)
        {
            var contacts = CurveIntersections2D.Find(this, new CurvePiece2D(a, b));
            return contacts.Count > 0 || contacts.Overlap;
        }

        internal Box2D Bounds
        {
            get
            {
                var box = Box2D.Empty;
                box.Include(A);
                box.Include(B);
                if (IsArc)
                    GeometryMath2D.IncludeArcExtrema(ref box, Xform2D.Identity, Center, Radius, Start, Sweep);
                return box;
            }
        }

        internal XY Closest(XY p)
        {
            if (!IsArc)
            {
                GeometryMath2D.DistancePointToSegment(p, A, B, out XY closest);
                return closest;
            }
            double t = Atan2(p.Y - Center.Y, p.X - Center.X);
            if (ContainsAngle(t)) return AtAngle(t);
            return GeometryMath2D.Distance(p, A) <= GeometryMath2D.Distance(p, B) ? A : B;
        }

        // Null means that this entity cannot be represented by lines and circular arcs.
        // In particular unequal scales turn a circular arc into an elliptic one.
        internal static CurvePiece2D[] Extract(Entity entity, Xform2D xf)
        {
            if (entity is Line line)
                return new[] { new CurvePiece2D(xf.Apply(line.StartPoint.X, line.StartPoint.Y),
                    xf.Apply(line.EndPoint.X, line.EndPoint.Y)) };

            bool MapArc(XY center, double radius, double start, double sweep, out CurvePiece2D piece)
            {
                piece = default;
                double xx = xf.M11 * xf.M11 + xf.M21 * xf.M21;
                if (!xf.PreservesCircles ||
                    !(radius > 0) || !Finite(radius + start + sweep)) return false;
                piece = new CurvePiece2D(xf.Apply(center), radius * Sqrt(xx),
                    xf.ApplyAngle(start), xf.IsMirrored ? -sweep : sweep);
                return true;
            }

            if (entity is Circle circle)
            {
                var arc = circle as Arc;
                return MapArc(new XY(circle.Center.X, circle.Center.Y), circle.Radius,
                    arc?.StartAngle ?? 0, arc == null ? Turn : GeometryMath2D.ArcSweep(arc), out var piece)
                    ? new[] { piece } : null;
            }
            if (!(entity is LwPolyline || entity is Polyline2D)) return null;
            var path = new PolylinePath2D(entity);
            var pieces = new CurvePiece2D[path.Segments];
            for (int i = 0; i < pieces.Length; i++)
            {
                var a = path.Point(i);
                var b = path.Point((i + 1) % path.Count);
                if (GeometryMath2D.TryGetBulgeArcParams(a, b, path.Bulge(i), out var center,
                    out double radius, out double start, out double sweep))
                {
                    if (!MapArc(center, radius, start, sweep, out pieces[i])) return null;
                }
                else pieces[i] = new CurvePiece2D(xf.Apply(a), xf.Apply(b));
            }
            return pieces;
        }
    }

    // Only isolated points are snap candidates. A witness is for highlighting a shared interval.
    internal struct CurveContacts
    {
        internal int Count { get; private set; }
        internal XY First { get; private set; }
        internal XY Second { get; private set; }
        private XY third, fourth;
        private int tangentMask;
        private List<VisibleCurve2D> shared;
        internal bool Tangent => tangentMask != 0;
        internal bool IsTangent(int index) => (tangentMask & (1 << index)) != 0;
        internal XY PointAt(int index)
        {
            if (index < 0 || index >= Count) throw new ArgumentOutOfRangeException(nameof(index));
            return index == 0 ? First : index == 1 ? Second : index == 2 ? third : fourth;
        }

        internal bool Overlap => shared != null;
        internal XY Witness
        {
            get
            {
                var part = shared[0];
                return part.IsArc ? part.AtAngle(part.Start + .5 * part.Sweep) :
                    new XY((part.A.X + part.B.X) * .5, (part.A.Y + part.B.Y) * .5);
            }
        }

        internal bool OverlapsRegion(XY center, double radius)
        {
            if (!Overlap) return false;
            foreach (var part in shared)
            {
                var p = part.Frame.HasValue ? CurveProjection2D.ClosestOnEllipse(part, center) : part.Simple.Closest(center);
                if (GeometryMath2D.Distance(p, center) <= radius) return true;
            }
            return false;
        }

        internal void Add(XY point, double eps, bool tangent = false)
        {
            for (int i = 0; i < Count; i++)
            {
                if (GeometryMath2D.Distance(point, PointAt(i)) > eps) continue;
                if (tangent) tangentMask |= 1 << i;
                return;
            }
            switch (Count)
            {
                case 0: First = point; break;
                case 1: Second = point; break;
                case 2: third = point; break;
                case 3: fourth = point; break;
                default: throw new InvalidOperationException("Получено более четырёх изолированных пересечений двух коник.");
            }
            if (tangent) tangentMask |= 1 << Count;
            Count++;
        }

        internal void Shared(CurvePiece2D interval) => Shared(new VisibleCurve2D(interval));

        internal void Shared(VisibleCurve2D interval)
        {
            if (shared == null) shared = new List<VisibleCurve2D>(2);
            shared.Add(interval);
        }
    }

    internal static class CurveIntersections2D
    {
        private const double Roundoff = 8 * 2.2204460492503131e-16;
        private static double Cross(XY a, XY b) => a.X * b.Y - a.Y * b.X;
        private static double Dot(XY a, XY b) => a.X * b.X + a.Y * b.Y;
        private static XY Delta(XY a, XY b) => new XY(a.X - b.X, a.Y - b.Y);
        private static XY Along(XY a, XY dir, double t) => new XY(a.X + dir.X * t, a.Y + dir.Y * t);
        private static XY Unit(XY a, XY b, double length) => new XY((b.X - a.X) / length, (b.Y - a.Y) / length);

        internal static CurveContacts Find(CurvePiece2D a, CurvePiece2D b, double tolerance = 1e-9)
        {
            if (!(tolerance >= 0) || double.IsInfinity(tolerance))
                throw new ArgumentOutOfRangeException(nameof(tolerance));
            if (!a.IsArc && a.Length == 0) return Point(a.A, b, tolerance);
            if (!b.IsArc && b.Length == 0) return Point(b.A, a, tolerance);
            if (a.IsArc && b.IsArc) return Arcs(a, b, tolerance);
            if (a.IsArc) return LineArc(b, a, tolerance);
            return b.IsArc ? LineArc(a, b, tolerance) : Lines(a, b, tolerance);
        }

        private static CurveContacts Point(XY p, CurvePiece2D b, double eps)
        {
            var result = new CurveContacts();
            if (GeometryMath2D.Distance(p, b.Closest(p)) <= eps) result.Add(p, eps);
            return result;
        }

        private static CurveContacts Lines(CurvePiece2D a, CurvePiece2D b, double eps)
        {
            var result = new CurveContacts();
            double la = a.Length, lb = b.Length;
            var u = Unit(a.A, a.B, la);
            var v = Unit(b.A, b.B, lb);
            var offset = Delta(b.A, a.A);
            double det = Cross(u, v);
            if (Abs(Cross(offset, u)) <= eps && Abs(Cross(Delta(b.B, a.A), u)) <= eps &&
                Abs(Cross(Delta(a.A, b.A), v)) <= eps && Abs(Cross(Delta(a.B, b.A), v)) <= eps)
            {
                double p = Dot(offset, u), q = Dot(Delta(b.B, a.A), u);
                double lo = Max(0, Min(p, q)), hi = Min(la, Max(p, q));
                if (hi < lo - eps) return result;
                if (hi - lo > eps)
                    result.Shared(new CurvePiece2D(Along(a.A, u, lo), Along(a.A, u, hi)));
                else result.Add(Along(a.A, u, (lo + hi) * .5), eps);
            }
            else if (det != 0)
            {
                double t = Cross(offset, v) / det, s = Cross(offset, u) / det;
                if (t >= -eps && t <= la + eps && s >= -eps && s <= lb + eps)
                    result.Add(Along(a.A, u, Max(0, Min(la, t))), eps);
            }
            return result;
        }

        private static CurveContacts LineArc(CurvePiece2D line, CurvePiece2D arc, double eps)
        {
            var result = new CurveContacts();
            double length = line.Length;
            var u = Unit(line.A, line.B, length);
            var offset = Delta(arc.Center, line.A);
            double d = Abs(Cross(offset, u)), t = Dot(offset, u);
            if (d > arc.Radius + eps) return result;
            // The length tolerance applies to the separation of the roots. Using it on
            // penetration depth would collapse two resolvable intersections into a tangent.
            double coordScale = Abs(line.A.X) + Abs(line.A.Y) + Abs(line.B.X) + Abs(line.B.Y) +
                Abs(arc.Center.X) + Abs(arc.Center.Y);
            bool tangent = arc.Radius - d <= Roundoff * (arc.Radius + coordScale);
            double h = tangent ? 0 : Sqrt((arc.Radius - d) * (arc.Radius + d));
            if (2 * h <= eps) { tangent = true; h = 0; }
            void Add(double s)
            {
                if (s < -eps || s > length + eps) return;
                var p = Along(line.A, u, Max(0, Min(length, s)));
                if (arc.ContainsAngle(Atan2(p.Y - arc.Center.Y, p.X - arc.Center.X)) ||
                    GeometryMath2D.Distance(p, arc.A) <= eps ||
                    GeometryMath2D.Distance(p, arc.B) <= eps)
                    result.Add(p, eps, tangent);
            }
            Add(t - h);
            if (!tangent) Add(t + h);
            return result;
        }

        private static CurveContacts Arcs(CurvePiece2D a, CurvePiece2D b, double eps)
        {
            double d = GeometryMath2D.Distance(a.Center, b.Center);
            double sum = a.Radius + b.Radius, diff = Abs(a.Radius - b.Radius);
            if (d <= eps && diff <= eps) return Coincident(new VisibleCurve2D(a), b.Start, b.Sweep, eps);
            var result = new CurveContacts();
            if (d > sum + eps || d < diff - eps || d == 0) return result;
            double coordScale = Abs(a.Center.X) + Abs(a.Center.Y) + Abs(b.Center.X) + Abs(b.Center.Y);
            bool tangent = Min(sum - d, d - diff) <= Roundoff * (sum + coordScale);
            double along = (d + (a.Radius - b.Radius) * sum / d) * .5;
            // Factored circle intersection height avoids cancellation near either tangency.
            double h = tangent ? 0 : .5 * Sqrt((sum - d) * (sum + d) * (d - diff) * (d + diff)) / d;
            if (2 * h <= eps) { tangent = true; h = 0; }
            var u = Unit(a.Center, b.Center, d);
            var foot = Along(a.Center, u, along);
            var normal = new XY(-u.Y, u.X);
            void Add(XY p)
            {
                if ((a.ContainsAngle(Atan2(p.Y - a.Center.Y, p.X - a.Center.X)) ||
                        GeometryMath2D.Distance(p, a.A) <= eps || GeometryMath2D.Distance(p, a.B) <= eps) &&
                    (b.ContainsAngle(Atan2(p.Y - b.Center.Y, p.X - b.Center.X)) ||
                        GeometryMath2D.Distance(p, b.A) <= eps || GeometryMath2D.Distance(p, b.B) <= eps))
                    result.Add(p, eps, tangent);
            }
            Add(Along(foot, normal, h));
            if (!tangent) Add(Along(foot, normal, -h));
            return result;
        }

        internal static bool TryClash(SpatialItem a, SpatialItem b, double clearance,
            out XY point, out double distance, out bool hard, List<string> warnings = null)
        {
            var best = new Separation { Distance = double.PositiveInfinity };
            bool boundaryHit = false;
            var piecesA = a.ClashPieces();
            var piecesB = b.ClashPieces();
            for (int i = 0; i < piecesA.Length; i++)
            {
                var first = piecesA[i];
                var region = first.Bounds.Inflate(clearance + 1e-9);
                for (int j = 0; j < piecesB.Length; j++)
                {
                    var second = piecesB[j];
                    if (!region.Intersects(second.Bounds)) continue;
                    if (!VisibleCurve2D.TryContacts(first, second, out var contacts))
                    {
                        const string warning = "Коллизии: для пары эллиптической и другой кривой использована аппроксимация дуги отрезками.";
                        if (warnings != null && !warnings.Contains(warning)) warnings.Add(warning);
                        foreach (var pa in a.ApproximateForClash(i))
                        foreach (var pb in b.ApproximateForClash(j))
                        {
                            var approx = Find(pa, pb);
                            if (approx.Overlap || approx.Count > 0)
                            {
                                point = approx.Overlap ? approx.Witness : approx.First;
                                distance = 0;
                                hard = true;
                                return true;
                            }
                            if (clearance > 0) best.Include(pa, pb);
                        }
                        continue;
                    }
                    if (contacts.Overlap || contacts.Count != 0)
                    {
                        point = contacts.Overlap ? contacts.Witness : contacts.First;
                        distance = 0;
                        hard = true;
                        return true;
                    }
                    if (clearance <= 0) continue;
                    if (first.IsArc && second.IsArc && (first.Frame.HasValue || second.Frame.HasValue))
                    {
                        var pair = new Separation { Distance = double.PositiveInfinity };
                        double tolerance = ConicTolerance(first, second);
                        if (!pair.IncludeConics(first, second, clearance + tolerance, tolerance))
                        {
                            const string warning = "Коллизии: достигнут предел уточнения зазора между дугами. Возможен пропуск нарушения зазора.";
                            if (warnings == null) throw new InvalidOperationException(warning);
                            if (!warnings.Contains(warning)) warnings.Add(warning);
                        }
                        if (pair.Distance <= clearance + tolerance) boundaryHit = true;
                        if (pair.Distance < best.Distance) best = pair;
                    }
                    else if (first.Frame.HasValue) best.IncludeEllipse(first, second.Simple);
                    else if (second.Frame.HasValue) best.IncludeEllipse(second, first.Simple);
                    else best.Include(first.Simple, second.Simple);
                }
            }
            point = best.Midpoint;
            distance = best.Distance;
            hard = false;
            return boundaryHit || distance <= clearance;
        }

        // Apply the same uncertainty to the inclusive clearance threshold and to
        // subdivision. This can never turn a clearance violation into a hard contact.
        private static double ConicTolerance(VisibleCurve2D a, VisibleCurve2D b)
        {
            double Scale(VisibleCurve2D arc)
            {
                var f = arc.ArcFrame;
                return Max(Abs(f.Dx), Abs(f.Dy)) + arc.ParameterScale / Abs(arc.Sweep);
            }
            return 1e-10 + Roundoff * Max(Scale(a), Scale(b));
        }

        private struct Separation
        {
            internal double Distance;
            internal XY Midpoint;

            private void Test(XY a, XY b)
            {
                double d = GeometryMath2D.Distance(a, b);
                if (d >= Distance) return;
                Distance = d;
                Midpoint = new XY((a.X + b.X) * .5, (a.Y + b.Y) * .5);
            }

            private void Project(XY p, VisibleCurve2D other)
            {
                Test(p, other.Frame.HasValue ? CurveProjection2D.ClosestOnEllipse(other, p) : other.Simple.Closest(p));
            }

            internal bool IncludeConics(VisibleCurve2D a, VisibleCurve2D b, double clearance, double tolerance)
            {
                // Keep circle projections cheap. Otherwise split the arc with the smaller error bound.
                if (!a.Frame.HasValue || b.Frame.HasValue &&
                    b.ParameterScale * Abs(b.Sweep) < a.ParameterScale * Abs(a.Sweep)) (a, b) = (b, a);
                Project(a.A, b);
                if (!a.Full) Project(a.B, b);
                Project(b.A, a);
                if (!b.Full) Project(b.B, a);
                int remaining = 8192;
                return Refine(a, b, clearance, tolerance, ref remaining);
            }

            private bool Refine(VisibleCurve2D a, VisibleCurve2D b, double clearance, double tolerance, ref int remaining)
            {
                // The linear interpolation error on [t,t+h] is <= max |p''| h²/8.
                // Only the lower bound uses a chord. Every accepted witness lies on both true curves.
                double error = a.ParameterScale * Abs(a.Sweep) / 8;
                double half = .5 * a.Sweep;
                if (remaining-- <= 0 || half == 0) return false;
                double t = a.Start + half;
                Project(a.AtAngle(t), b);
                if (Distance <= tolerance) return true;
                if (Abs(a.Sweep) <= PI / 2)
                {
                    var chord = new CurvePiece2D(a.A, a.B);
                    if (!VisibleCurve2D.TryContacts(new VisibleCurve2D(chord), b, out var hits)) return false;
                    double lower = 0;
                    if (!hits.Overlap && hits.Count == 0)
                    {
                        var bound = new Separation { Distance = double.PositiveInfinity };
                        if (b.Frame.HasValue) bound.IncludeEllipse(b, chord);
                        else bound.Include(b.Simple, chord);
                        lower = bound.Distance - error;
                    }
                    if (lower > clearance || lower >= Distance - tolerance) return true;
                    if (error <= 1e-12 || t == a.Start || t == a.Start + a.Sweep) return false;
                }
                return Refine(a.SubArc(a.Start, half), b, clearance, tolerance, ref remaining) &&
                    Refine(a.SubArc(t, half), b, clearance, tolerance, ref remaining);
            }

            internal void IncludeEllipse(VisibleCurve2D arc, CurvePiece2D line)
            {
                Test(arc.A, line.Closest(arc.A));
                Test(arc.B, line.Closest(arc.B));
                Test(line.A, CurveProjection2D.ClosestOnEllipse(arc, line.A));
                if (line.Length == 0) return;
                Test(line.B, CurveProjection2D.ClosestOnEllipse(arc, line.B));
                // Interior minima occur where the ellipse tangent is parallel to the line.
                var f = arc.Frame.Value;
                double nx = line.A.Y - line.B.Y, ny = line.B.X - line.A.X;
                double t = Atan2(nx * f.M12 + ny * f.M22, nx * f.M11 + ny * f.M21);
                for (int i = 0; i < 2; i++, t += PI)
                {
                    if (!GeometryMath2D.OnSweep(t, arc.Start, arc.Sweep)) continue;
                    var p = arc.AtAngle(t);
                    Test(p, line.Closest(p));
                }
            }

            internal void Include(CurvePiece2D a, CurvePiece2D b)
            {
                // A minimum lies at an endpoint or on a common normal of the two interiors.
                Test(a.A, b.Closest(a.A));
                Test(a.B, b.Closest(a.B));
                Test(b.A, a.Closest(b.A));
                Test(b.B, a.Closest(b.B));
                if (a.IsArc && b.IsArc)
                {
                    double angle = Atan2(b.Center.Y - a.Center.Y, b.Center.X - a.Center.X);
                    for (int i = 0; i < 2; i++, angle += PI)
                        if (a.ContainsAngle(angle))
                        {
                            var p = a.AtAngle(angle);
                            Test(p, b.Closest(p));
                        }
                }
                else if (a.IsArc || b.IsArc)
                {
                    var arc = a.IsArc ? a : b;
                    var line = a.IsArc ? b : a;
                    var foot = line.Closest(arc.Center);
                    Test(foot, arc.Closest(foot));
                }
            }
        }

        // The second arc has already been mapped into the first arc's parameter space.
        internal static CurveContacts Coincident(VisibleCurve2D a, double bStart, double bSweep, double eps)
        {
            var result = new CurveContacts();
            double start = a.Start + Min(0, a.Sweep);
            double delta = (bStart + Min(0, bSweep) - start) % CurvePiece2D.Turn;
            if (delta < 0) delta += CurvePiece2D.Turn;
            if (a.Full || Abs(bSweep) >= CurvePiece2D.Turn)
            {
                result.Shared(a.Full ? a.SubArc(bStart, bSweep) : a);
                return result;
            }
            for (int k = -1; k <= 0; k++)
            {
                double offset = delta + k * CurvePiece2D.Turn;
                double lo = Max(0, offset), hi = Min(Abs(a.Sweep), offset + Abs(bSweep));
                double length = (hi - lo) * a.ParameterScale / Abs(a.Sweep);
                if (length < -eps) continue;
                if (length > eps) result.Shared(a.SubArc(start + lo, hi - lo));
                else result.Add(a.AtAngle(start + (lo + hi) * .5), eps);
            }
            return result;
        }
    }
}
