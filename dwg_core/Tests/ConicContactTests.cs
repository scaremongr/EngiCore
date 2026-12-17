using System;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class ConicContactTests
    {
        private static SpatialItem Oval(double a, double b, double cx = 0, double cy = 0,
            double start = 0, double sweep = 2 * PI, double rotation = 0)
        {
            Entity entity = Abs(sweep) == 2 * PI ? new Circle { Radius = 1 } :
                new Arc { Radius = 1, StartAngle = start, EndAngle = start + sweep };
            var xf = new Xform2D { M11 = a * Cos(rotation), M12 = -b * Sin(rotation),
                M21 = a * Sin(rotation), M22 = b * Cos(rotation), Dx = cx, Dy = cy };
            return new SpatialItem { Entity = entity, WorldTransform = xf,
                WorldBounds = GeometryMath2D.ComputeEntityBounds(entity, xf) };
        }

        private static EntitySnaps.IntersectionResult Search(SpatialItem a, SpatialItem b, XY center, double radius)
        {
            var tree = new RTree2D<SpatialItem>();
            tree.Insert(a.WorldBounds, a);
            tree.Insert(b.WorldBounds, b);
            return EntitySnaps.Intersections(tree, center, radius);
        }

        internal static void CheckContacts(Action<bool, string> check)
        {
            void Expect(SpatialItem a, SpatialItem b, int count, int tangents, string name)
            {
                foreach (bool reverse in new[] { false, true })
                {
                    var result = Search(reverse ? b : a, reverse ? a : b, XY.Zero, 20);
                    check(result.Points.Count == count && result.Points.Count(p => p.Tangent) == tangents &&
                        !result.Truncated && result.Unsupported == 0 && result.Overlaps.Count == 0,
                        $"{name}: {result.Points.Count} contacts, {result.Points.Count(p => p.Tangent)} tangents, {result.Unsupported} unsupported");
                    foreach (var hit in result.Points)
                    foreach (var item in new[] { a, b })
                    {
                        check(item.WorldTransform.TryInvert(out var inv), "Invalid test frame");
                        var p = inv.Apply(hit.Point);
                        check(Abs(p.X * p.X + p.Y * p.Y - 1) < 1e-9, $"{name}: root off curve");
                    }
                }
            }
            var oval = Oval(5, 2);
            Expect(oval, Oval(4, 4), 4, 0, "Ellipse and circle");
            Expect(oval, Oval(2, 5), 4, 0, "Perpendicular ellipses");
            Expect(oval, Oval(5, 2, rotation: .37), 4, 0, "Rotated ellipse");
            Expect(oval, Oval(2, 2), 2, 2, "Two internal tangencies");
            Expect(oval, Oval(5, 5), 2, 2, "Two external extrema");
            Expect(oval, Oval(1, 1, 6), 1, 1, "External tangency");
            Expect(oval, Oval(3, 3, 2), 3, 1, "Tangent and two crossings");
            Expect(oval, Oval(1, 1, 6 - 1e-8), 2, 0, "Close crossings");
            Expect(oval, Oval(1, 1, 6 + 1e-8), 0, 0, "Separated curves");
            Expect(oval, Oval(1, .5), 0, 0, "Contained ellipse");
            Expect(oval, Oval(4, 4, start: 0, sweep: PI / 2), 1, 0, "Circle quadrant");
            Expect(Oval(-5, 2, start: PI * 1.5, sweep: PI), Oval(4, 4), 2, 0, "Mirrored arc crossing seam");
            Expect(Oval(5, 2, sweep: PI / 2), Oval(-5, 2, sweep: PI / 2), 1, 0, "Reflected common endpoint");
            var same = Oval(2, 5, rotation: PI / 2);
            var full = Search(oval, same, new XY(0, 2), .001);
            check(full.Overlaps.Count == 1 && full.Points.Count == 0 &&
                Search(oval, same, XY.Zero, 1.99).Overlaps.Count == 0, "Coincident reparameterized ellipses");
            var longArc = Oval(5, 2, sweep: PI * 1.5);
            var other = Oval(5, -2, start: -PI / 2, sweep: PI * 1.5);
            foreach (int s in new[] { -1, 1 })
                check(Search(longArc, other, new XY(s * 5, 0), .01).Overlaps.Count == 1 &&
                    Search(other, longArc, new XY(s * 3, -s * 1.6), .01).Overlaps.Count == 0,
                    "Two disjoint shared intervals on reflected arcs");

            var random = new Random(398);
            for (int i = 0; i < 100; i++)
            {
                var frame = new Xform2D { M11 = (i % 2 == 0 ? -1 : 1) * (1 + random.NextDouble()),
                    M12 = random.NextDouble() - .5, M21 = random.NextDouble() - .5,
                    M22 = 1 + random.NextDouble(), Dx = 123456.78, Dy = -456789.01 };
                SpatialItem Map(double x, double y)
                {
                    var item = Oval(x, y);
                    item.WorldTransform = Xform2D.Multiply(frame, item.WorldTransform);
                    item.WorldBounds = GeometryMath2D.ComputeEntityBounds(item.Entity, item.WorldTransform);
                    return item;
                }
                var hits = Search(Map(5, 2), Map(4, 4), frame.Apply(0, 0), 20);
                check(hits.Points.Count == 4 && hits.Unsupported == 0, "Affine intersection count " + i);
                foreach (int sx in new[] { -1, 1 })
                foreach (int sy in new[] { -1, 1 })
                {
                    var expected = frame.Apply(sx * Sqrt(100.0 / 7), sy * Sqrt(12.0 / 7));
                    check(hits.Points.Any(h => !h.Tangent && GeometryMath2D.Distance(h.Point, expected) < 1e-9),
                        "Wrong affine root " + i);
                }
                var touch = Search(Map(5, 2), Map(2, 2), frame.Apply(0, 0), 20);
                check(touch.Points.Count == 2 && touch.Points.All(h => h.Tangent), "Affine double tangency " + i);
            }
        }

        internal static void CheckClearance(Action<bool, string> check)
        {
            void Gap(SpatialItem a, SpatialItem b, double expected, string name)
            {
                foreach (bool reverse in new[] { false, true })
                {
                    var first = reverse ? b : a;
                    var second = reverse ? a : b;
                    bool clash = CurveIntersections2D.TryClash(first, second, expected + 1e-7, out _,
                        out double distance, out bool hard);
                    check(clash && !hard && Abs(distance - expected) < 1e-8 &&
                        !CurveIntersections2D.TryClash(first, second, expected - 1e-7, out _, out _, out _),
                        $"{name}: gap {distance:R}, expected {expected:R}");
                }
            }
            Gap(Oval(5, 2), Oval(1, 1), 1, "Nested circle");
            Gap(Oval(5, 2), Oval(4, 1.75), .25, "Nested ellipse");
            Gap(Oval(5, 2, sweep: PI / 2), Oval(1, 1, 6, -1), Sqrt(2) - 1, "Endpoint minimum");
            foreach (double r in new[] { .123, .723, 1.778, 3.045 })
            {
                double x = Cos(r), y = Sin(r);
                Gap(Oval(5, 2, rotation: r), Oval(3, 1, 8.25 * x, 8.25 * y, rotation: r), .25, "Rotated separation");
            }
        }
    }
}
