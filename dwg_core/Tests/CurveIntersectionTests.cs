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

namespace AiDwgCore.Tests
{
    internal static class CurveIntersectionTests
    {
        internal static void CheckAnalytic(Action<bool, string> check)
        {
            CurvePiece2D LinePiece(double x, double y, double x2, double y2) =>
                new CurvePiece2D(new XY(x, y), new XY(x2, y2));
            CurvePiece2D ArcPiece(double x, double r, double start = 0, double sweep = 360) =>
                new CurvePiece2D(new XY(x, 0), r, start * (Math.PI / 180), sweep * (Math.PI / 180));
            void Expect(CurvePiece2D a, CurvePiece2D b, bool tangent, bool overlap, params XY[] expected)
            {
                foreach (var contact in new[] { CurveIntersections2D.Find(a, b), CurveIntersections2D.Find(b, a) })
                {
                    check(contact.Count == expected.Length && contact.Overlap == overlap && contact.Tangent == tangent,
                        $"Expected count={expected.Length}, tangent={tangent}, overlap={overlap}, got " +
                        $"{contact.Count}/{contact.Tangent}/{contact.Overlap} for {a.A} and {b.A}");
                    foreach (var p in expected)
                        check(GeometryMath2D.Distance(p, contact.First) < 1e-8 ||
                            (contact.Count == 2 && GeometryMath2D.Distance(p, contact.Second) < 1e-8),
                            $"Missing contact {p}");
                    if (overlap)
                        check(GeometryMath2D.Distance(a.Closest(contact.Witness), contact.Witness) < 1e-8 &&
                            GeometryMath2D.Distance(b.Closest(contact.Witness), contact.Witness) < 1e-8,
                            "Overlap marker not on both curves");
                }
            }
            var horizontal = LinePiece(-10, 0, 10, 0);
            Expect(horizontal, LinePiece(2, -1, 2, 2), false, false, new XY(2, 0));
            Expect(horizontal, LinePiece(10, 0, 12, 0), false, false, new XY(10, 0));
            Expect(horizontal, LinePiece(12, 0, 4, 0), false, true);
            Expect(horizontal, LinePiece(0, 1, 1, 1), false, false);
            Expect(horizontal, LinePiece(0, 0, 0, 0), false, false, XY.Zero);
            Expect(LinePiece(0, 0, 2e-7, 0), LinePiece(1e-7, -1e-7, 1e-7, 1e-7), false, false, new XY(1e-7, 0));
            Expect(LinePiece(0, 0, 1e7, 0), LinePiece(1e7 + .1, -1, 1e7 + .1, 1), false, false);
            var circle = ArcPiece(0, 5);
            Expect(horizontal, circle, false, false, new XY(-5, 0), new XY(5, 0));
            Expect(horizontal, ArcPiece(0, 5, 315, 90), false, false, new XY(5, 0));
            Expect(horizontal, ArcPiece(0, 5, 45, -90), false, false, new XY(5, 0));
            Expect(LinePiece(6, 0, 10, 0), circle, false, false);
            Expect(LinePiece(-10, 5, 10, 5), circle, true, false, new XY(0, 5));
            Expect(circle, ArcPiece(6, 5), false, false, new XY(3, 4), new XY(3, -4));
            Expect(ArcPiece(0, 5, 0, 180), ArcPiece(6, 5), false, false, new XY(3, 4));
            Expect(circle, ArcPiece(9, 4), true, false, new XY(5, 0));
            Expect(circle, ArcPiece(3, 2), true, false, new XY(5, 0));
            Expect(circle, ArcPiece(0, 2), false, false);
            Expect(circle, circle, false, true);
            Expect(ArcPiece(0, 5, 350, 30), ArcPiece(0, 5, 12, -30), false, true);
            Expect(ArcPiece(0, 5, 0, 180), ArcPiece(0, 5, 180, 180), false, false, new XY(-5, 0), new XY(5, 0));
            Expect(ArcPiece(0, 5, 0, 270), ArcPiece(0, 5, 180, 180), false, true, new XY(5, 0));
            Expect(ArcPiece(8e8, 5), ArcPiece(8e8 + 6, 5), false, false, new XY(8e8 + 3, 4), new XY(8e8 + 3, -4));
            bool threw = false;
            try { CurveIntersections2D.Find(circle, circle, double.NaN); }
            catch (ArgumentOutOfRangeException) { threw = true; }
            check(threw, "Invalid tolerance accepted");
            // Small penetration relative to radius can still produce widely separated snap points.
            double y = 100 - 1e-10;
            double h = Math.Sqrt((100 - y) * (100 + y));
            Expect(ArcPiece(0, 100), LinePiece(-1, y, 1, y), false, false, new XY(-h, y), new XY(h, y));
            Expect(ArcPiece(0, 100), ArcPiece(2 * y, 100), false, false, new XY(y, h), new XY(y, -h));
            threw = false;
            try { LinePiece(0, double.PositiveInfinity, 1, 2); }
            catch (ArgumentException) { threw = true; }
            check(threw, "Invalid line accepted");
        }

        internal static void CheckRegion(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var symbol = new BlockRecord("CROSS");
            doc.BlockRecords.Add(symbol);
            var path = new LwPolyline();
            path.Vertices.Add(new LwPolyline.Vertex(new XY(-5, 0)) { Bulge = 1 });
            path.Vertices.Add(new LwPolyline.Vertex(new XY(5, 0)));
            symbol.Entities.Add(path);
            doc.ModelSpace.Entities.Add(new Insert(symbol)
            {
                InsertPoint = new XYZ(100, 200, 0), XScale = -2, YScale = 2, Rotation = Math.PI / 2
            });
            // The mirrored arc is the right semicircle of radius 10.
            doc.ModelSpace.Entities.Add(new Line(new XYZ(108, 180, 0), new XYZ(108, 220, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(108, 160, 0), new XYZ(108, 240, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(110, 180, 0), new XYZ(110, 220, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(90, 180, 0), new XYZ(90, 220, 0)));
            for (int i = 0; i < 10000; i++)
                doc.ModelSpace.Entities.Add(new Line(new XYZ(i, 600, 0), new XYZ(i, 601, 0)));
            var file = Path.Combine(root, "region_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, file, overwriteExisting: false);
            var model = DwgHelpers.LoadDocumentFromDisk(file, null);
            var index = SpatialIndexer.BuildIndex(new LayoutSlice { Block = model.ModelSpace, Name = "Model" },
                true, false, out _);
            var center = new XY(108, 195);
            var hits = EntitySnaps.Intersections(index, center, 12);
            check(!hits.Truncated && hits.Unsupported == 0 && hits.TestedPairs <= 6 &&
                hits.Points.Count == 5 && hits.Overlaps.Count == 1 && hits.Points.Count(p => p.Tangent) == 1,
                $"Unexpected intersection window: {hits.Points.Count}/{hits.Overlaps.Count}, {hits.TestedPairs} tests");
            check(hits.Points[0].Distance <= 1.00000001 && hits.Points[1].Distance <= 1.00000001 &&
                hits.Points[2].Tangent && Math.Abs(hits.Points[4].Distance - 11) < 1e-8 &&
                hits.Points.All(p => p.A.Item.RootInsert != null || p.B.Item.RootInsert != null),
                "Lost order, coincident candidates or nested source identity");
            var adjacent = EntitySnaps.Intersections(index, new XY(108, 217), 1);
            check(adjacent.Overlaps.Count == 1 && adjacent.Points.Count == 0,
                "An overlap near its end must not emit a midpoint snap");
            check(EntitySnaps.Intersections(index, center, 12, maxPairs: 1).Truncated &&
                EntitySnaps.Intersections(index, center, 12, maxPieces: 1).Truncated, "Limits hidden");
            bool cancelled = false;
            try { EntitySnaps.Intersections(index, center, 12, cancellation: new System.Threading.CancellationToken(true)); }
            catch (OperationCanceledException) { cancelled = true; }
            check(cancelled && EntitySnaps.Intersections(index, center, 2).Points.Count == 2,
                "Cancelled search corrupted index");
            var ambiguous = CurveIntersections2D.Find(
                new CurvePiece2D(XY.Zero, 5, 0, Math.PI * 1.5),
                new CurvePiece2D(XY.Zero, 5, Math.PI, Math.PI * 1.5));
            check(ambiguous.OverlapsRegion(new XY(0, 5), .01) && ambiguous.OverlapsRegion(new XY(0, -5), .01) &&
                !ambiguous.OverlapsRegion(XY.Zero, .01), "Two disconnected coincident intervals");
            var grid = new RTree2D<SpatialItem>();
            void InsertCurve(Entity e, Xform2D xf)
            {
                var box = GeometryMath2D.ComputeEntityBounds(e, xf);
                grid.Insert(box, new SpatialItem { Entity = e, WorldTransform = xf, WorldBounds = box });
            }
            for (int i = -20; i <= 20; i++)
            {
                InsertCurve(new Line(new XYZ(i, -20, 0), new XYZ(i, 20, 0)), Xform2D.Identity);
                InsertCurve(new Line(new XYZ(-20, i, 0), new XYZ(20, i, 0)), Xform2D.Identity);
            }
            InsertCurve(new Circle { Radius = 3 }, new Xform2D { M11 = 2, M22 = 1 });
            var window = EntitySnaps.Intersections(grid, XY.Zero, 20);
            // 1257 grid crossings plus 24 vertical and 12 horizontal contacts on the ellipse.
            check(window.Unsupported == 0 && !window.Truncated && window.Points.Count == 1293 &&
                window.Points.Count(p => p.Tangent) == 4 &&
                window.Points.Where(p => p.A.Item.Entity is Line && p.B.Item.Entity is Line)
                    .Select(p => p.Point).Distinct().Count() == 1257 &&
                window.Points.All(p => p.Distance <= 20), $"R-tree or elliptic contact count: {window.Points.Count}");
        }

        internal static void CheckEditFeedback(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "cross_" + Guid.NewGuid().ToString("N"))).FullName;
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, -1, 0), new XYZ(0, 1, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(20, 2, 0), new XYZ(20, 8, 0)));
            doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(40, 0, 0), Radius = 5 });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(60, -5, 0), new XYZ(60, 5, 0)));
            var path = Path.Combine(dir, "input.dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var original = File.ReadAllBytes(path);
            JObject Add(string output, string layout, JArray entities) => DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = path, ["output_path"] = Path.Combine(dir, output), ["overwrite_existing"] = false,
                ["operations"] = new JArray(new JObject { ["action"] = "add", ["layout"] = layout, ["entities"] = entities })
            });
            var edits = JArray.Parse(@"[
                {'type':'polyline','points':[[-5,0,1],[5,0]]},
                {'type':'arc','center':[20,0],'radius':5,'start_angle_deg':0,'end_angle_deg':180},
                {'type':'line','p1':[34,4],'p2':[46,4]},
                {'type':'line','p1':[34,5],'p2':[46,5]},
                {'type':'line','p1':[60,0],'p2':[64,0]},
                {'type':'line','p1':[60,-3],'p2':[60,3]}]");
            var response = Add("edited.dwg", "Model", edits);
            var hits = response["new_intersections"] as JArray ?? new JArray();
            bool Has(double x, double y) => hits.Any(h => (string)h["kind"] == "crossing" &&
                (double)h["point"][0] == x && (double)h["point"][1] == y);
            check(hits.Count == 2 && Has(20, 5) && (Has(37, 4) || Has(43, 4)),
                $"Expected arc and secant crossings only, got {hits}");
            var reopened = DwgHelpers.LoadDocumentFromDisk(Path.Combine(dir, "edited.dwg"), null);
            check(reopened.ModelSpace.Entities.OfType<Arc>().Count() == 1 &&
                reopened.ModelSpace.Entities.OfType<LwPolyline>().Single().Vertices[0].Bulge == 1, "Lost arc data");
            var sheet = Add("paper.dwg", doc.Layouts.First(l => l.IsPaperSpace).Name,
                JArray.Parse("[{'type':'line','p1':[56,0],'p2':[64,0]}]"));
            check(sheet["new_intersections"] == null, "Paper entity intersected model geometry");
            var scattered = Add("scattered.dwg", "Model", JArray.Parse(@"[
                {'type':'line','p1':[56,0],'p2':[64,0]},
                {'type':'line','p1':[5000000,0],'p2':[5000010,0]}]"));
            check((int?)scattered["new_intersections_count"] == 1,
                "A distant unrelated object changed the local endpoint tolerance");
            var many = new JArray();
            for (int i = 0; i < 21; i++)
            {
                double y = i * .2 - 2;
                many.Add(new JObject { ["type"] = "line", ["p1"] = new JArray(56, y), ["p2"] = new JArray(64, y) });
            }
            var limited = Add("limited.dwg", "Model", many);
            check((int?)limited["new_intersections_count"] == 20 &&
                limited["builder_warnings"].Any(w => w.ToString().Contains("new_intersections")),
                "Crossing limit was not reported");
            check(original.SequenceEqual(File.ReadAllBytes(path)), "Edit changed source bytes");
        }

        internal static void CheckClashes(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var reference = new Layer("REFERENCE");
            var checkLayer = new Layer("PROBE");
            doc.Layers.Add(reference);
            doc.Layers.Add(checkLayer);
            // The contact is between successive vertices of the legacy 24-chord circle.
            double t = Math.PI / 24, x = Math.Cos(t), y = Math.Sin(t);
            void Pair(double offset, double gap)
            {
                doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(offset, 0, 0), Radius = 100, Layer = reference });
                double cx = offset + (100 + gap) * x, cy = (100 + gap) * y;
                doc.ModelSpace.Entities.Add(new Line(new XYZ(cx - 4 * y, cy + 4 * x, 0),
                    new XYZ(cx + 4 * y, cy - 4 * x, 0)) { Layer = checkLayer });
            }
            Pair(0, 0);
            Pair(400, .25);
            // A short radial line crosses a chord, but lies wholly inside the circle.
            doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(800, 0, 0), Radius = 100, Layer = reference });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(800 + 99 * x, 99 * y, 0),
                new XYZ(800 + 99.5 * x, 99.5 * y, 0)) { Layer = checkLayer });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(1100, 0, 0), new XYZ(1120, 0, 0)) { Layer = reference });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(1130, 0, 0), new XYZ(1110, 0, 0)) { Layer = checkLayer });
            string path = Path.Combine(root, "contacts_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            byte[] source = File.ReadAllBytes(path);
            var result = TopologyEngine.DetectClashes(new JObject
            {
                ["file_path"] = path, ["layout"] = "Model", ["clearance_mm"] = .3,
                ["layers_a"] = new JArray(reference.Name), ["layers_b"] = new JArray(checkLayer.Name)
            });
            var hits = (JArray)result["clashes"];
            bool Hit(double px, double distance, string kind) => hits.Any(h =>
                Math.Abs((double)h["point"][0] - px) < .1 && (double)h["distance_mm"] == distance &&
                (string)h["kind"] == kind);
            check(hits.Count == 3 && (int)result["hard_clashes_count"] == 2 &&
                Hit(100 * x, 0, "hard_intersection") && Hit(400 + 100.125 * x, .25, "clearance_violation") &&
                Hit(1115, 0, "hard_intersection"), "Clash coordinates: " + string.Join(", ",
                    hits.Select(h => $"{h["point"][0]} / {h["kind"]} / {h["distance_mm"]}")));
            var secondPath = Path.ChangeExtension(path, "second.dwg");
            File.Copy(path, secondPath);
            JObject Part(string file, string name) => new JObject
            {
                ["file_path"] = file, ["discipline"] = name, ["include_layers"] = new JArray(name),
                ["rotation_deg"] = 37, ["scale"] = 2, ["offset"] = new JArray(1200, -500)
            };
            var coordination = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray(Part(path, reference.Name), Part(secondPath, checkLayer.Name)),
                ["clearance_mm"] = .6, ["render_composite_png"] = false, ["render_top_clashes"] = 0, ["output_dir"] = root
            });
            check((int)coordination["total_clashes"] == 3 && (int)coordination["hard_clashes"] == 2,
                $"Cross-drawing contacts: {coordination["total_clashes"]}/{coordination["hard_clashes"]}");
            check(source.SequenceEqual(File.ReadAllBytes(path)) && source.SequenceEqual(File.ReadAllBytes(secondPath)),
                "Clash detection changed an input DWG");
        }
    }
}
