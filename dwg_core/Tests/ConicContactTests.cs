using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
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

                double angle = i * .27;
                double x = frame.Dx, y = frame.Dy;
                var support = Oval(5, 2, x, y, rotation: angle);
                foreach (int side in new[] { -1, 0, 1 })
                {
                    double shift = 6 + side * 1e-8;
                    var circle = Oval(1, 1, x + shift * Cos(angle), y + shift * Sin(angle));
                    var pair = Search(circle, support, new XY(x, y), 10);
                    check(pair.Points.Count == 1 - side && pair.Points.All(h => h.Tangent == (side == 0)),
                        $"Shifted tangency {i}/{side}: {pair.Points.Count} hits");
                }
            }
        }

        internal static void CheckAffinePairs(Action<bool, string> check)
        {
            // Independent oracle: intersect circles in their original plane, then apply the
            // same nonsingular transform to the known solutions and to each input curve.
            var random = new Random(7123);
            for (int i = 0; i < 1024; i++)
            {
                double r = 3 + random.NextDouble(), s = 1 + random.NextDouble();
                double angle = i % 8 == 0 ? PI / 2 : random.NextDouble() * 2 * PI;
                double c = Cos(angle), h = Sin(angle);
                double d = i % 5 == 0 ? r + s : i % 5 == 1 ? r - s : i % 5 == 2 ? r + s + .25 : r;
                var f = new Xform2D { M11 = (i % 2 == 0 ? -1 : 1) * (1 + 10 * random.NextDouble()),
                    M21 = .3, M12 = random.NextDouble() - .5, M22 = .5 + random.NextDouble(),
                    Dx = 123456.78, Dy = -456789.01 };
                VisibleCurve2D Map(SpatialItem item) => VisibleCurve2D.Extract(item.Entity,
                    Xform2D.Multiply(f, item.WorldTransform))[0];
                var a = Map(Oval(r, r));
                var b = Map(Oval(s, s, d * c, d * h, rotation: random.NextDouble() * PI));
                int expected = i % 5 < 2 ? 1 : i % 5 == 2 ? 0 : 2;
                bool solved = VisibleCurve2D.TryContacts(a, b, out var hits);
                check(solved && !hits.Overlap && hits.Count == expected && hits.Tangent == (expected == 1),
                    $"Transformed pair {i}: expected {expected}, got {hits.Count}, tangent {hits.Tangent}");
                if (expected == 0) continue;
                double along = (r * r - s * s + d * d) / (2 * d);
                double normal = expected == 1 ? 0 : Sqrt(r * r - along * along);
                foreach (int sign in new[] { -1, 1 })
                {
                    var point = f.Apply(c * along - sign * h * normal, h * along + sign * c * normal);
                    check(GeometryMath2D.Distance(point, hits.First) < 1e-7 ||
                        expected == 2 && GeometryMath2D.Distance(point, hits.Second) < 1e-7,
                        "Transformed contact position " + i);
                }
            }
        }

        internal static void CheckEdits(string root, Action<bool, string> check)
        {
            var dir = Directory.CreateDirectory(Path.Combine(root, "conic_edit_" + Guid.NewGuid().ToString("N")));
            string source = Path.Combine(dir.FullName, "before.dwg"), target = Path.Combine(dir.FullName, "after.dwg");
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(2, 0, 0), Radius = 3 });
            foreach (int x in new[] { 40, 80, 120, 200 })
                doc.ModelSpace.Entities.Add(new Ellipse { Center = new XYZ(x, 0, 0),
                    MajorAxisEndPoint = new XYZ(5, 0, 0), RadiusRatio = .4, EndParameter = 2 * PI });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(160, -4, 0), new XYZ(160, 4, 0)));
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            var original = File.ReadAllBytes(source);
            var edits = JArray.Parse(@"[
                {'type':'ellipse','center':[0,0],'rx':5,'ry':2},
                {'type':'line','p1':[43,-5],'p2':[43,5]},
                {'type':'circle','center':[80,0],'radius':2},
                {'type':'ellipse','center':[120,0],'rx':5,'ry':2},
                {'type':'ellipse','center':[160,0],'rx':5,'ry':2,'start_angle_deg':270,'end_angle_deg':90},
                {'type':'ellipse','center':[200,0],'rx':2,'ry':5}]");
            var reply = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = source, ["output_path"] = target, ["overwrite_existing"] = false,
                ["operations"] = new JArray(new JObject { ["action"] = "add", ["layout"] = "Model", ["entities"] = edits })
            });
            var hits = reply["new_intersections"] as JArray ?? new JArray();
            bool Has(double x, double y) => hits.Any(h => (string)h["kind"] == "crossing" &&
                (double)h["point"][0] == x && Abs((double)h["point"][1]) == y);
            double d = Round(10 / Sqrt(29), 3);
            check(hits.Count == 3 && Has(-.238, 1.998) && Has(43, 1.6) && (Has(200 + d, d) || Has(200 - d, d)),
                $"Expected three strict conic crossings, got {hits}");
            var edited = DwgHelpers.LoadDocumentFromDisk(target, null);
            check(edited.ModelSpace.Entities.OfType<Ellipse>().Count() == 8 &&
                original.SequenceEqual(File.ReadAllBytes(source)), "Edited ellipse missing or input changed");
        }

        internal static void CheckDocument(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var first = new Layer("CONIC_A");
            var second = new Layer("CONIC_B");
            doc.Layers.Add(first);
            doc.Layers.Add(second);
            const double x = 123456.78, y = -456789.01;
            void Add(double offset, double a, double b, Layer layer, double angle = 0, double shift = 0)
            {
                var center = new XYZ(x + offset + shift * Cos(angle), y + shift * Sin(angle), 0);
                Entity entity = a == b ? new Circle { Center = center, Radius = a } :
                    new Ellipse { Center = center, MajorAxisEndPoint = new XYZ(a * Cos(angle), a * Sin(angle), 0),
                        RadiusRatio = b / a, StartParameter = 0, EndParameter = 2 * PI };
                entity.Layer = layer;
                doc.ModelSpace.Entities.Add(entity);
            }
            Add(0, 5, 2, first);
            Add(0, 4, 4, second);
            Add(400, 5, 2, first, .723);
            Add(400, 1, 1, second, .723, 6);
            Add(800, 5, 2, first, .217);
            Add(800, 3, 1, second, .217, 8.25);
            Add(1200, 5, 2, first);
            Add(1200, 3, 3, second, 0, 2);
            string path = Path.Combine(root, "conic_pairs_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var data = File.ReadAllBytes(path);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var index = SpatialIndexer.BuildIndex(new LayoutSlice { Block = reopened.ModelSpace, Name = "Model" },
                true, false, out _);
            var all = EntitySnaps.Intersections(index, new XY(x + 600, y), 650);
            check(!all.Truncated && all.Unsupported == 0 && all.Points.Count == 8 &&
                all.Points.Count(p => p.Tangent) == 2 && all.Points.All(p => p.A.Item.Entity.Layer != p.B.Item.Entity.Layer),
                $"DWG contacts {all.Points.Count}, tangencies {all.Points.Count(p => p.Tangent)}, unsupported {all.Unsupported}");
            var single = EntitySnaps.Intersections(index, new XY(x + 400 + 5 * Cos(.723), y + 5 * Sin(.723)), 1e-7);
            check(single.Points.Count == 1 && single.Points.Single().Tangent, "Shifted tangent lost");
            bool rejected = false, cancelled = false;
            try { EntitySnaps.Intersections(index, XY.Zero, double.NaN); }
            catch (ArgumentException) { rejected = true; }
            try { EntitySnaps.Intersections(index, XY.Zero, 1e6, cancellation: new System.Threading.CancellationToken(true)); }
            catch (OperationCanceledException) { cancelled = true; }
            check(rejected && cancelled && EntitySnaps.Intersections(index, XY.Zero, 1e6, maxPairs: 1).Truncated,
                "Invalid or incomplete query went unreported");

            var report = TopologyEngine.DetectClashes(new JObject { ["file_path"] = path, ["clearance_mm"] = .25,
                ["layers_a"] = new JArray(first.Name), ["layers_b"] = new JArray(second.Name) });
            var hits = (JArray)report["clashes"];
            check(hits.Count == 4 && (int)report["hard_clashes_count"] == 3 &&
                hits.Count(p => (double)p["distance_mm"] == .25) == 1 &&
                !report["parser_warnings"].Any(w => w.ToString().Contains("Коллизии")),
                $"Conic clashes {hits.Count}/{report["hard_clashes_count"]}, {report["parser_warnings"]}");
            string copy = Path.ChangeExtension(path, "copy.dwg");
            File.Copy(path, copy);
            JObject Part(string file, string name) => new JObject
            {
                ["file_path"] = file, ["discipline"] = name, ["include_layers"] = new JArray(name),
                ["rotation_deg"] = 37, ["scale"] = 2, ["offset"] = new JArray(1200, -500)
            };
            var merged = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray(Part(path, first.Name), Part(copy, second.Name)),
                ["clearance_mm"] = .5, ["render_composite_png"] = false, ["render_top_clashes"] = 0, ["output_dir"] = root
            });
            check((int)merged["total_clashes"] == 4 && (int)merged["hard_clashes"] == 3 &&
                !merged["parser_warnings"].Any(w => w.ToString().Contains("Коллизии")),
                $"Combined conics {merged["total_clashes"]}/{merged["hard_clashes"]}, {merged["parser_warnings"]}");
            check(data.SequenceEqual(File.ReadAllBytes(path)) && data.SequenceEqual(File.ReadAllBytes(copy)),
                "Conic clash detection changed DWG content");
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
                    check(CurveIntersections2D.TryClash(first, second, expected, out _, out var actual, out bool contact)
                        && !contact && Abs(actual - expected) < 1e-8, $"{name}: exact clearance excluded ({actual:R})");
                }
            }
            Gap(Oval(5, 2), Oval(1, 1), 1, "Nested circle");
            Gap(Oval(5, 2), Oval(4, 1.75), .25, "Nested ellipse");
            Gap(Oval(5, 2, sweep: PI / 2), Oval(1, 1, 6, -1), Sqrt(2) - 1, "Endpoint minimum");
            foreach (double r in new[] { .123, .723, 1.778, 3.045 })
            {
                double x = Cos(r), y = Sin(r);
                Gap(Oval(5, 2, rotation: r), Oval(3, 1, 8.25 * x, 8.25 * y, rotation: r), .25, "Rotated separation");
                // The parallel support lines with normal (x,y) are exactly .25 apart.
                double d1 = Sqrt(25 * x * x + 4 * y * y), d2 = Sqrt(x * x + 9 * y * y);
                var offset = Oval(1, 3, 25 * x / d1 + x / d2 + .25 * x, 4 * y / d1 + 9 * y / d2 + .25 * y);
                Gap(Oval(5, 2), offset, .25, "Common normal away from both axes");
            }
        }
    }
}
