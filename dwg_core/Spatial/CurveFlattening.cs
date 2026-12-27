using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// Curves as chains of chords with a given largest distance from the true curve. Drawing asks for a distance on
    /// paper (<see cref="Rendering.ICanvas2D.CurveTolerance"/>), measuring uses the exact lengths and areas below.
    /// </summary>
    internal static class CurveFlattening
    {
        private const double MaxStep = Math.PI / 4;
        private const int MaxSteps = 20000;

        /// <summary>Chords for an arc: at least 8 per full turn, a tolerance of zero means 0.0001 of the radius.</summary>
        internal static int ArcSteps(double radius, double sweep, double tolerance)
        {
            sweep = Math.Abs(sweep);
            if (!(sweep > 0) || double.IsInfinity(sweep)) return 2;
            double rel = tolerance > 0 && radius > 0 ? tolerance / radius : 1e-4;
            // The sagitta of a chord is R (1 - cos(step / 2)) = 2 R sin^2(step / 4).
            double step = rel >= 1 ? MaxStep : Math.Min(MaxStep, 4 * Math.Asin(Math.Sqrt(rel / 2)));
            return (int)Math.Max(2, Math.Min(MaxSteps, Math.Ceiling(sweep / step - 1e-9)));
        }

        /// <summary>Tolerance in the coordinates before <paramref name="xf"/>.</summary>
        internal static double Local(double tolerance, Xform2D xf) => tolerance / Math.Max(1e-300, xf.MaxScale);

        /// <summary>The next power of two below: curves drawn at close scales share cached points.</summary>
        internal static int Level(double tolerance) =>
            tolerance > 1e-300 && tolerance < 1e300 ? (int)Math.Floor(Math.Log(tolerance, 2)) : -1000;

        internal static List<XY> Arc(XY center, double radius, double start, double end, bool ccw, double tolerance)
        {
            double sweep = GeometryMath2D.PositiveSweep(ccw ? end - start : start - end);
            return radius > 1e-9 && !double.IsNaN(sweep)
                ? Sweep(center, radius, start, ccw ? sweep : -sweep, tolerance)
                : new List<XY>();
        }

        internal static List<XY> Sweep(XY center, double radius, double start, double sweep, double tolerance)
        {
            int n = ArcSteps(radius, sweep, tolerance);
            var pts = new List<XY>(n + 1);
            for (int i = 0; i <= n; i++)
            {
                double a = start + sweep * i / n;
                pts.Add(new XY(center.X + radius * Math.Cos(a), center.Y + radius * Math.Sin(a)));
            }
            return pts;
        }

        internal static List<XY> Bulge(XY a, XY b, double bulge, double tolerance)
        {
            if (Math.Abs(bulge) <= 1e-7 || !GeometryMath2D.TryGetBulgeArcParams(a, b, bulge, out var c, out double r, out double start, out double sweep))
                return new List<XY> { a, b };
            var pts = Sweep(c, r, start, sweep, tolerance);
            pts[0] = a;
            pts[pts.Count - 1] = b;
            return pts;
        }

        /// <summary>Points of an ellipse after <paramref name="xf"/>; the tolerance applies to the result.</summary>
        internal static List<XY> Ellipse(Ellipse el, Xform2D xf, double tolerance)
        {
            var u = el.MajorAxisEndPoint;
            double major = Math.Sqrt(u.X * u.X + u.Y * u.Y + u.Z * u.Z) * xf.MaxScale;
            return GeometryMath2D.ProjectEllipse(el, xf, ArcSteps(major, 2 * Math.PI, tolerance));
        }

        /// <summary>Appends the curve after its first point, which the caller has added.</summary>
        internal static void Curve(Func<double, XY> at, double t0, double t1, double tolerance, List<XY> res, int pieces = 1)
        {
            XY p0 = at(t0);
            for (int i = 1; i <= pieces; i++)
            {
                double a = t0 + (t1 - t0) * (i - 1) / pieces, b = t0 + (t1 - t0) * i / pieces;
                XY p1 = at(b);
                Split(a, p0, b, p1, 0);
                p0 = p1;
            }

            void Split(double a, XY pa, double b, XY pb, int depth)
            {
                // Three inner points: the middle alone is on the chord of an S-shaped piece.
                double m = (a + b) / 2;
                XY pm = at(m);
                if (depth < 14 && (Off(pm, pa, pb) > tolerance || Off(at((a + m) / 2), pa, pb) > tolerance || Off(at((m + b) / 2), pa, pb) > tolerance))
                {
                    Split(a, pa, m, pm, depth + 1);
                    Split(m, pm, b, pb, depth + 1);
                }
                else res.Add(pb);
            }
        }

        private static double Off(XY p, XY a, XY b)
        {
            double dx = b.X - a.X, dy = b.Y - a.Y, l2 = dx * dx + dy * dy;
            double t = l2 > 0 ? Math.Max(0, Math.Min(1, ((p.X - a.X) * dx + (p.Y - a.Y) * dy) / l2)) : 0;
            return GeometryMath2D.Distance(p, new XY(a.X + t * dx, a.Y + t * dy));
        }

        internal static List<XY> CatmullRom(IList<XY> p, double tolerance)
        {
            var res = new List<XY>();
            if (p == null || p.Count == 0) return res;
            res.Add(p[0]);
            for (int i = 0; i + 1 < p.Count; i++)
            {
                XY p0 = p[Math.Max(0, i - 1)], p1 = p[i], p2 = p[i + 1], p3 = p[Math.Min(p.Count - 1, i + 2)];
                double Mix(double a, double b, double c, double d, double t) =>
                    0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t * t * t);
                Curve(t => new XY(Mix(p0.X, p1.X, p2.X, p3.X, t), Mix(p0.Y, p1.Y, p2.Y, p3.Y, t)), 0, 1, tolerance, res);
            }
            return res;
        }

        /// <summary>Tolerance of zero: 1e-6 of the size of the curve.</summary>
        internal static List<XY> Spline(Spline spl, double tolerance)
        {
            if (spl == null) return new List<XY>();
            var ctrl = spl.ControlPoints;
            bool byControl = ctrl != null && ctrl.Count >= 2;
            var frame = byControl ? ctrl : spl.FitPoints;
            if (frame == null || frame.Count < 2) return new List<XY>();
            var box = Box2D.Empty;
            foreach (var p in frame) box.Include(p.X, p.Y);
            double size = Math.Max(box.Width, box.Height);
            if (!(size > 0) || double.IsInfinity(size)) return GeometryMath2D.SampleSpline(spl);
            tolerance = Math.Max(tolerance > 0 ? tolerance : size * 1e-6, size * 1e-9);

            if (!byControl) return CatmullRom(frame.Select(p => new XY(p.X, p.Y)).ToList(), tolerance);

            int n = ctrl.Count, degree = Math.Max(1, Math.Min(spl.Degree > 0 ? spl.Degree : 3, n - 1));
            var knots = spl.Knots != null && spl.Knots.Count == n + degree + 1 ? spl.Knots.ToList() : null;
            for (int i = 1; knots != null && i < knots.Count; i++)
                if (!(knots[i] >= knots[i - 1])) knots = null;
            if (knots == null || !(knots[n] > knots[degree])) return GeometryMath2D.SampleSpline(spl);
            var weights = spl.Weights != null && spl.Weights.Count == n ? spl.Weights : null;

            // Each span between two knots is a smooth piece; corners lie on knots.
            var res = new List<XY>();
            for (int k = degree; k < n; k++)
            {
                double u0 = knots[k], u1 = knots[k + 1];
                if (!(u1 - u0 > 1e-12 * (knots[n] - knots[degree]))) continue;
                int span = k;
                Func<double, XY> at = u => GeometryMath2D.EvaluateDeBoor2D(u, degree, knots, ctrl, weights, span);
                if (res.Count == 0) res.Add(at(u0));
                Curve(at, u0, u1, tolerance, res, Math.Max(1, (degree + 1) / 2));
            }
            foreach (var p in res)
                if (double.IsNaN(p.X) || double.IsInfinity(p.X) || double.IsNaN(p.Y) || double.IsInfinity(p.Y)) return GeometryMath2D.SampleSpline(spl);
            return res;
        }

        // ---------- exact measures ----------

        /// <summary>Vertices on the curve with their bulges: the control frame of a splined polyline is left out.</summary>
        internal static List<(XY P, double Bulge)> PathVertices(Entity ent) =>
            ent is LwPolyline lw && lw.Vertices != null ? lw.Vertices.Select(v => (v.Location, v.Bulge)).ToList()
            : ent is Polyline2D p2 && p2.Vertices != null
                ? p2.Vertices.Where(v => (v.Flags & VertexFlags.SplineFrameControlPoint) == 0)
                    .Select(v => (new XY(v.Location.X, v.Location.Y), v.Bulge)).ToList()
                : new List<(XY, double)>();

        internal static List<XY> PathPoints(Entity ent, bool closed, double tolerance)
        {
            var v = PathVertices(ent);
            var res = new List<XY>();
            if (v.Count > 0) res.Add(v[0].P);
            for (int i = 0; i < (closed ? v.Count : v.Count - 1); i++)
                res.AddRange(Bulge(v[i].P, v[(i + 1) % v.Count].P, v[i].Bulge, tolerance).Skip(1));
            return res;
        }

        internal static double PathLength(List<(XY P, double Bulge)> v, bool closed)
        {
            double sum = 0;
            if (v.Count >= 2)
                for (int i = 0; i < (closed ? v.Count : v.Count - 1); i++)
                    sum += GeometryMath2D.ComputeBulgeSegmentLength(v[i].P, v[(i + 1) % v.Count].P, v[i].Bulge);
            return sum;
        }

        /// <summary>Area enclosed by the path and, if it is open, by the line between its ends.</summary>
        internal static double PathArea(List<(XY P, double Bulge)> v, bool closed)
        {
            if (v.Count < 2) return 0;
            double sum = GeometryMath2D.ComputePolygonSignedArea(v.Select(q => q.P).ToList());
            for (int i = 0; i < (closed ? v.Count : v.Count - 1); i++)
                if (Math.Abs(v[i].Bulge) > 1e-7 && GeometryMath2D.TryGetBulgeArcParams(v[i].P, v[(i + 1) % v.Count].P, v[i].Bulge, out _, out double r, out _, out double sweep))
                    sum += SegmentArea(r, sweep, 1);
            return Math.Abs(sum);
        }

        /// <summary>Signed area between an arc and its <paramref name="chords"/> equal chords.</summary>
        internal static double SegmentArea(double radius, double sweep, int chords)
        {
            double s = sweep / chords;
            // The difference loses digits for short chords.
            double seg = Math.Abs(s) < 1e-2 ? s * s * s / 6 * (1 - s * s / 20) : s - Math.Sin(s);
            return 0.5 * radius * radius * seg * chords;
        }

        /// <summary>Length after <paramref name="xf"/>: exact for circles under a uniform scale, else within 1e-5. NaN: not a curve.</summary>
        internal static double Length(Entity ent, Xform2D xf)
        {
            double k = Math.Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);
            if (ent is LwPolyline || ent is Polyline2D)
            {
                bool closed = ent is LwPolyline lw ? lw.IsClosed : ((Polyline2D)ent).IsClosed;
                return xf.PreservesCircles ? k * PathLength(PathVertices(ent), closed) : Chain(PathPoints(ent, closed, 0));
            }
            if (ent is Circle c)
            {
                double start = ent is Arc a ? a.StartAngle : 0, sweep = ent is Arc a2 ? GeometryMath2D.ArcSweep(a2) : 2 * Math.PI;
                return xf.PreservesCircles ? k * c.Radius * sweep : Chain(Sweep(new XY(c.Center.X, c.Center.Y), c.Radius, start, sweep, 0));
            }
            if (ent is Ellipse el) return ChainOf(GeometryMath2D.ProjectEllipse(el, xf, 720));
            if (ent is Spline s) return Chain(Spline(s, 0));
            return double.NaN;

            double Chain(List<XY> pts) => ChainOf(pts.Select(p => xf.Apply(p)).ToList());
            double ChainOf(List<XY> pts)
            {
                double sum = 0;
                for (int i = 1; i < pts.Count; i++) sum += GeometryMath2D.Distance(pts[i - 1], pts[i]);
                return sum;
            }
        }

        /// <summary>Area of an ellipse; an elliptical arc is closed by its chord.</summary>
        internal static double EllipseArea(Ellipse el)
        {
            var u = el.MajorAxisEndPoint;
            double ab = (u.X * u.X + u.Y * u.Y + u.Z * u.Z) * el.RadiusRatio;
            double sweep = el.IsFullEllipse ? 2 * Math.PI : GeometryMath2D.PositiveSweep(el.EndParameter - el.StartParameter);
            return Math.Abs(ab) * 0.5 * (sweep - Math.Sin(sweep));
        }

        /// <summary>Area of a circle; an arc is closed by its chord, as AutoCAD reports it.</summary>
        internal static double CircleArea(Circle c)
        {
            double sweep = c is Arc a ? GeometryMath2D.ArcSweep(a) : 2 * Math.PI;
            return 0.5 * c.Radius * c.Radius * (sweep - Math.Sin(sweep));
        }
    }
}
