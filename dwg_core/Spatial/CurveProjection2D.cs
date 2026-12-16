using System;
using System.Collections.Generic;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Spatial
{
    // Distances, normals and tolerance are in the caller's coordinate system.
    // A perpendicular must land on the finite curve. Nearest may also select an endpoint.
    internal struct CurveProjection2D
    {
        private XY query;
        private bool perpendicular;
        private double tolerance;
        internal List<XY> Points { get; private set; }
        internal double Distance { get; private set; }
        private double? continuumDistance;
        internal bool Continuum => continuumDistance.HasValue &&
            (perpendicular || continuumDistance.Value <= Distance + tolerance);

        private static bool Finite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);

        internal static CurveProjection2D Project(Entity entity, Xform2D transform, XY query,
            bool perpendicular = false, double tolerance = 1e-9)
        {
            var projection = new CurveProjection2D { Points = new List<XY>(), perpendicular = perpendicular };
            if (!projection.Evaluate(entity, transform, query, tolerance))
                throw new NotSupportedException("Нет точной проекции для этой геометрии или преобразования.");
            double best = projection.Distance;
            if (!perpendicular)
                projection.Points.RemoveAll(p => GeometryMath2D.Distance(query, p) > best + tolerance);
            projection.Points.Sort((a, b) =>
            {
                int cmp = GeometryMath2D.Distance(a, query).CompareTo(GeometryMath2D.Distance(b, query));
                if (cmp == 0) cmp = a.X.CompareTo(b.X);
                return cmp == 0 ? a.Y.CompareTo(b.Y) : cmp;
            });
            return projection;
        }

        internal static bool TryDistance(SpatialItem item, XY query, out double distance)
        {
            if (item.VisiblePieces != null)
            {
                distance = double.PositiveInfinity;
                foreach (var piece in item.VisiblePieces)
                    distance = Math.Min(distance, GeometryMath2D.Distance(query, piece.Closest(query)));
                return Finite(distance);
            }
            // The spatial search needs only the minimum, without a list allocation per entity.
            var projection = new CurveProjection2D();
            bool supported = projection.Evaluate(item.Entity, item.WorldTransform, query, 0);
            distance = projection.Distance;
            return supported && Finite(distance);
        }

        private bool Evaluate(Entity entity, Xform2D xf, XY point, double epsilon)
        {
            if (!Finite(point.X) || !Finite(point.Y) || !Finite(epsilon) || epsilon < 0)
                throw new ArgumentException("Для проекции нужны конечные координаты и неотрицательный допуск.");
            query = point;
            tolerance = epsilon;
            Distance = double.PositiveInfinity;
            if (entity is Line line)
            {
                Segment(xf.Apply(line.StartPoint.X, line.StartPoint.Y), xf.Apply(line.EndPoint.X, line.EndPoint.Y));
                return true;
            }
            if (entity is Ellipse ellipse)
                return GeometryMath2D.TryEllipseFrame(ellipse, xf, out var frame, out double t0, out double span)
                    && Circular(frame, XY.Zero, 1, t0, span);
            if (entity is Circle circle)
            {
                var arc = circle as Arc;
                return Circular(xf, new XY(circle.Center.X, circle.Center.Y), circle.Radius,
                    arc?.StartAngle ?? 0, arc == null ? 2 * Math.PI : GeometryMath2D.ArcSweep(arc));
            }
            if (entity is LwPolyline || entity is Polyline2D)
            {
                var path = new PolylinePath2D(entity);
                int count = path.Count, segments = path.Segments;
                if (segments == 0) return false;
                for (int i = 0; i < segments; i++)
                {
                    var a = path.Point(i);
                    var b = path.Point((i + 1) % count);
                    if (GeometryMath2D.TryGetBulgeArcParams(a, b, path.Bulge(i),
                        out var center, out double radius, out double start, out double sweep))
                    {
                        if (!Circular(xf, center, radius, start, sweep)) return false;
                    }
                    else Segment(xf.Apply(a), xf.Apply(b));
                }
                return true;
            }
            return false;
        }

        private void Consider(XY p)
        {
            double d = GeometryMath2D.Distance(query, p);
            if (!Finite(d)) throw new ArgumentException("Неконечное расстояние до кривой.");
            if (Points == null) { Distance = Math.Min(Distance, d); return; }
            if (!perpendicular)
            {
                if (d > Distance + tolerance) return;
                if (d < Distance - tolerance) Points.Clear();
            }
            Distance = Math.Min(Distance, d);
            for (int i = 0; i < Points.Count; i++)
            {
                if (GeometryMath2D.Distance(Points[i], p) > tolerance) continue;
                if (d < GeometryMath2D.Distance(query, Points[i])) Points[i] = p;
                return;
            }
            Points.Add(p);
        }

        private void Segment(XY a, XY b)
        {
            double t = GeometryMath2D.SegmentParameter(query, a, b);
            if (perpendicular && (t < 0 || t > 1 || double.IsNaN(t))) return;
            if (double.IsNaN(t) || t <= 0) Consider(a);
            else if (t >= 1) Consider(b);
            else Consider(new XY(a.X + (b.X - a.X) * t, a.Y + (b.Y - a.Y) * t));
        }

        private bool Circular(Xform2D xf, XY center, double radius, double start, double sweep)
        {
            if (!(radius > 0) || !Finite(radius) || !Finite(start) || !Finite(sweep)) return false;
            var c = xf.Apply(center);
            var u = new XY(radius * xf.M11, radius * xf.M21);
            var v = new XY(radius * xf.M12, radius * xf.M22);
            double uu = u.X * u.X + u.Y * u.Y, vv = v.X * v.X + v.Y * v.Y;
            double uv = u.X * v.X + u.Y * v.Y;
            if (uu == 0 || vv == 0 || !Finite(uu + vv)) return false;
            double dx = query.X - c.X, dy = query.Y - c.Y;
            double pu = dx * u.X + dy * u.Y, pv = dx * v.X + dy * v.Y;
            if (Math.Abs(uu - vv) > 1e-14 * (uu + vv) || Math.Abs(uv) > 1e-14 * (uu + vv))
            {
                if (xf.Determinant == 0) return false;
                if (!perpendicular && Math.Abs(sweep) < 2 * Math.PI)
                {
                    Consider(At(c, u, v, start));
                    Consider(At(c, u, v, start + sweep));
                }
                // For C(t) = c + u cos(t) + v sin(t) solve (C(t)-query) dot C'(t) = 0.
                // Two half-angle charts keep z = tan(t/2) in [-1,1] and include t = pi.
                for (int chart = 0; chart < 2; chart++)
                {
                    double d = vv - uu;
                    var poly = new[] { uv - pv, 2 * (d + pu), -6 * uv, 2 * (pu - d), uv + pv };
                    foreach (double root in Roots(poly))
                    {
                        double t = 2 * Math.Atan(root) + chart * Math.PI;
                        if (GeometryMath2D.OnSweep(t, start, sweep))
                            Consider(At(c, u, v, t));
                    }
                    pu = -pu;
                    pv = -pv;
                }
                return true;
            }

            if (dx == 0 && dy == 0)
            {
                double d = Math.Sqrt(uu);
                if (!perpendicular && d > Distance + tolerance) return true;
                if (!perpendicular && d < Distance - tolerance) Points?.Clear();
                Distance = Math.Min(Distance, d);
                continuumDistance = Math.Min(continuumDistance ?? double.PositiveInfinity, d);
                return true;
            }

            double angle = Math.Atan2(pv, pu);
            if (GeometryMath2D.OnSweep(angle, start, sweep)) Consider(At(c, u, v, angle));
            else if (!perpendicular)
            {
                Consider(At(c, u, v, start));
                Consider(At(c, u, v, start + sweep));
            }
            if (perpendicular && GeometryMath2D.OnSweep(angle + Math.PI, start, sweep))
                Consider(At(c, u, v, angle + Math.PI));
            return true;
        }

        // Degree <= 4. Derivative roots partition [-1,1] into monotone intervals.
        // Test the partitions themselves as well, since even multiplicities do not change sign.
        private static List<double> Roots(double[] coefficients)
        {
            int degree = coefficients.Length - 1;
            var roots = new List<double>(degree);
            while (degree > 0 && coefficients[degree] == 0) degree--;
            if (degree == 0) return roots;
            if (degree == 1)
            {
                double root = -coefficients[0] / coefficients[1];
                if (root >= -1 && root <= 1) roots.Add(root);
                return roots;
            }
            double Value(double x)
            {
                double value = coefficients[degree];
                for (int j = degree - 1; j >= 0; j--) value = value * x + coefficients[j];
                return value;
            }
            double scale = Math.Abs(coefficients[0]);
            var derivative = new double[degree];
            for (int i = 1; i <= degree; i++)
            {
                derivative[i - 1] = i * coefficients[i];
                scale += Math.Abs(coefficients[i]);
            }
            var divisions = Roots(derivative);
            divisions.Add(1);
            double left = -1, fLeft = Value(left);
            double zero = 8e-15 * scale;
            if (Math.Abs(fLeft) <= zero) roots.Add(left);
            foreach (double right in divisions)
            {
                if (right <= left) continue;
                double fRight = Value(right);
                if (Math.Abs(fRight) <= zero) roots.Add(right);
                else if (Math.Abs(fLeft) > zero && (fLeft < 0) != (fRight < 0))
                {
                    double lo = left, hi = right;
                    for (int i = 0; i < 56; i++)
                    {
                        double mid = (lo + hi) * .5;
                        if (lo == mid || hi == mid) break;
                        double f = Value(mid);
                        if (f == 0) { lo = hi = mid; break; }
                        if ((f < 0) == (fLeft < 0)) lo = mid;
                        else hi = mid;
                    }
                    roots.Add((lo + hi) * .5);
                }
                left = right;
                fLeft = fRight;
            }
            return roots;
        }

        private static XY At(XY center, XY u, XY v, double angle)
        {
            double cos = Math.Cos(angle), sin = Math.Sin(angle);
            return new XY(center.X + u.X * cos + v.X * sin, center.Y + u.Y * cos + v.Y * sin);
        }
    }
}
