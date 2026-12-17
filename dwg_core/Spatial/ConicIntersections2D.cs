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

            // |o + u cos(t) + v sin(t)|² = 1. Two bounded half-angle charts avoid a
            // pole at pi. The positive chart owns both endpoints on the shared seam.
            double middle = 2 * (oo - uu - 1) + 4 * vv;
            for (int s = 1; s >= -1; s -= 2)
            {
                var left = new XY(o.X + s * u.X, o.Y + s * u.Y);
                var right = new XY(o.X - s * u.X, o.Y - s * u.Y);
                var poly = new[] { Dot(left, left) - 1, 4 * s * Dot(left, v), middle,
                    4 * s * Dot(right, v), Dot(right, right) - 1 };
                foreach (double z in PolynomialRoots.InUnitInterval(poly))
                {
                    if (s < 0 && Abs(z) == 1) continue;
                    double c = s * (1 - z * z) / (1 + z * z), h = s * 2 * z / (1 + z * z);
                    if (!GeometryMath2D.OnSweep(Atan2(h, c), a.Start, a.Sweep)) continue;
                    var w = new XY(o.X + u.X * c + v.X * h, o.Y + u.Y * c + v.Y * h);
                    if (!GeometryMath2D.OnSweep(Atan2(w.Y, w.X), b.Start, b.Sweep)) continue;
                    var velocity = new XY(v.X * c - u.X * h, v.Y * c - u.Y * h);
                    bool tangent = Abs(Dot(w, velocity)) <= 1e-12 * Sqrt(Dot(velocity, velocity));
                    contacts.Add(p.Apply(c, h), Eps, tangent);
                }
            }
            return true;
        }
    }
}
