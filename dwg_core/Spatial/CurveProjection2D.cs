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
        internal bool Continuum { get; private set; }

        private static bool Finite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);

        internal static CurveProjection2D Project(Entity entity, Xform2D transform, XY query,
            bool perpendicular = false, double tolerance = 1e-9)
        {
            var projection = new CurveProjection2D { Points = new List<XY>(), perpendicular = perpendicular };
            if (!projection.Evaluate(entity, transform, query, tolerance))
                throw new NotSupportedException("Нет точной проекции для этой геометрии или преобразования.");
            return projection;
        }

        internal static bool TryDistance(SpatialItem item, XY query, out double distance)
        {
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
                if (d < Distance - tolerance)
                {
                    Points.Clear();
                    Continuum = false;
                }
            }
            Distance = Math.Min(Distance, d);
            foreach (var previous in Points)
                if (GeometryMath2D.Distance(previous, p) <= tolerance) return;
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
                return false;

            if (dx == 0 && dy == 0)
            {
                double d = Math.Sqrt(uu);
                if (!perpendicular && d > Distance + tolerance) return true;
                if (!perpendicular && d < Distance - tolerance) Points?.Clear();
                Distance = Math.Min(Distance, d);
                Continuum = true;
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

        private static XY At(XY center, XY u, XY v, double angle)
        {
            double cos = Math.Cos(angle), sin = Math.Sin(angle);
            return new XY(center.X + u.X * cos + v.X * sin, center.Y + u.Y * cos + v.Y * sin);
        }
    }
}
