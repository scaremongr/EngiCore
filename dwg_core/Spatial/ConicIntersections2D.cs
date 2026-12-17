using System;
using CSMath;
using static System.Math;

namespace AiDwgCore.Spatial
{
    internal static class ConicIntersections2D
    {
        private const double Eps = 1e-9;
        private static double Dot(XY a, XY b) => a.X * b.X + a.Y * b.Y;

        // Lower bound on the minor semiaxis. Prefer the smaller inverse norm.
        private static double Scale(Xform2D f) => Abs(f.Determinant) /
            Sqrt(f.M11 * f.M11 + f.M12 * f.M12 + f.M21 * f.M21 + f.M22 * f.M22);

        internal static bool TryFind(VisibleCurve2D a, VisibleCurve2D b, out CurveContacts contacts)
        {
            contacts = default;
            if (Scale(a.ArcFrame) > Scale(b.ArcFrame)) (a, b) = (b, a);
            var p = a.ArcFrame;
            var q = b.ArcFrame;
            // Subtract centers before applying the inverse linear part, also at large WCS offsets.
            XY Local(double x, double y) => new XY((q.M22 * x - q.M12 * y) / q.Determinant,
                (q.M11 * y - q.M21 * x) / q.Determinant);
            var o = Local(p.Dx - q.Dx, p.Dy - q.Dy);
            var u = Local(p.M11, p.M21);
            var v = Local(p.M12, p.M22);
            double uu = Dot(u, u), vv = Dot(v, v), uv = Dot(u, v);
            double oo = Dot(o, o);
            if (!(oo + uu + vv < double.MaxValue / 32)) return false;

            // Equal supports may differ by a rotation or a reflection of the unit circle.
            if (Max(Abs(uu - 1), Max(Abs(vv - 1), Abs(uv))) <= 2e-14 &&
                GeometryMath2D.Distance(new XY(p.Dx, p.Dy), new XY(q.Dx, q.Dy)) <= Eps)
            {
                int direction = Sign(p.Determinant) * Sign(q.Determinant);
                contacts = CurveIntersections2D.Coincident(a, direction * (b.Start - Atan2(u.Y, u.X)),
                    direction * b.Sweep, Eps);
                return true;
            }

            // Split F(t) = |o + u cos(t) + v sin(t)|² - 1 at its extrema, not at
            // the extrema of F times the half-angle denominator. Only F has a
            // geometric residual that can be compared to the precision of WCS coordinates.
            var extrema = new System.Collections.Generic.List<(double angle, double cos, double sin)>(
                PolynomialRoots.StationaryAngles(vv - uu, uv, Dot(o, u), Dot(o, v)));
            if (extrema.Count == 0) return true; // constant residual, concentric similar curves
            var result = new CurveContacts();
            XY Map(double c, double h) => new XY(o.X + u.X * c + v.X * h, o.Y + u.Y * c + v.Y * h);
            void Add(double c, double h, bool tangent)
            {
                var w = Map(c, h);
                if (GeometryMath2D.OnSweep(Atan2(h, c), a.Start, a.Sweep) &&
                    GeometryMath2D.OnSweep(Atan2(w.Y, w.X), b.Start, b.Sweep))
                    result.Add(p.Apply(c, h), Eps, tangent);
            }

            int Side(double c, double h)
            {
                var w = Map(c, h);
                double value = Dot(w, w) - 1;
                // Propagate rounding of the two independently stored centers along
                // the world gradient 2 Q^(-T) w. Do not use the OSNAP search radius.
                const double ulp = 2.2204460492503131e-16;
                double nx = (q.M22 * w.X - q.M21 * w.Y) / q.Determinant;
                double ny = (q.M11 * w.Y - q.M12 * w.X) / q.Determinant;
                double dx = p.Dx == q.Dx ? 0 : Abs(p.Dx) + Abs(q.Dx);
                double dy = p.Dy == q.Dy ? 0 : Abs(p.Dy) + Abs(q.Dy);
                double error = 2 * ulp * (Abs(nx) * dx + Abs(ny) * dy + 8 * (1 + Sqrt(oo) + Sqrt(uu + vv)));
                return Abs(value) <= error ? 0 : Sign(value);
            }

            var previous = extrema[extrema.Count - 1];
            double start = previous.angle - CurvePiece2D.Turn;
            int side = Side(previous.cos, previous.sin);
            foreach (var current in extrema)
            {
                int next = Side(current.cos, current.sin);
                if (next == 0) Add(current.cos, current.sin, true);
                else if (side * next < 0)
                {
                    double lo = start, hi = current.angle;
                    for (int i = 0; i < 56; i++)
                    {
                        double mid = (lo + hi) * .5;
                        if (mid == lo || mid == hi) break;
                        var w = Map(Cos(mid), Sin(mid));
                        double value = Dot(w, w) - 1;
                        if (value == 0) { lo = hi = mid; break; }
                        if (Sign(value) == side) lo = mid;
                        else hi = mid;
                    }
                    double t = (lo + hi) * .5;
                    Add(Cos(t), Sin(t), false);
                }
                start = current.angle;
                side = next;
            }
            contacts = result;
            return true;
        }
    }
}
