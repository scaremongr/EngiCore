using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Types.Units;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Scripting;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class CadSceneTests
    {
        internal static void CheckLabeledRegion(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var model = new LayoutSlice { Block = doc.ModelSpace, Name = "Model" };
            var expected = new List<string>();
            for (int i = 0; i < 10000; i++)
            {
                double x = i % 100 * 20, y = i / 100 * 20;
                var line = new Line(new XYZ(x, y, 0), new XYZ(x + 3, y + 3, 0));
                doc.ModelSpace.Entities.Add(line);
                if (x >= 100 && x <= 140 && y >= 100 && y <= 140)
                    expected.Add(DwgHelpers.FormatHandle(line.Handle));
            }
            var view = new Box2D(95, 95, 145, 145);
            var highlight = new HashSet<ulong> { Convert.ToUInt64(expected[4], 16) };
            var badges = new List<RenderHandleBadge>();
            using (var canvas = new SkiaCanvas(320, 320, view))
            {
                void Draw()
                {
                    int count = 0;
                    badges.Clear();
                    DwgRenderer.RenderLayoutToCanvas(doc, model, canvas, view, highlight, badges, ref count);
                    check(count == 9 && badges.Select(b => b.Handle).SequenceEqual(expected) &&
                        badges.Count(b => b.Highlighted) == 1 && badges[4].Highlighted,
                        $"Expected 9 ordered badges, got {badges.Count}, drawn={count}");
                }
                var timer = Stopwatch.StartNew();
                Draw();
                double first = timer.Elapsed.TotalMilliseconds;
                timer.Restart();
                for (int i = 0; i < 30; i++) Draw();
                double warm = timer.Elapsed.TotalMilliseconds / 30;
                string log = Path.Combine(root, "region_" + Guid.NewGuid().ToString("N") + ".txt");
                File.WriteAllText(log, FormattableString.Invariant($"10000 lines, 9 badges, first={first:F3} ms, mean={warm:F3} ms"));
            }
        }

        internal static void CheckPalette(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "palette_" + Guid.NewGuid().ToString("N"))).FullName;
            var doc = new CadDocument();
            var layer = new ACadSharp.Tables.Layer("ORANGE") { Color = new Color(30) };
            doc.Layers.Add(layer);
            for (short i = 10; i <= 255; i++)
            {
                var line = new Line(new XYZ(0, i, 0), new XYZ(50, i, 0)) { Color = new Color(i) };
                doc.ModelSpace.Entities.Add(line);
                var expected = Color.GetIndexRGB((byte)i);
                var actual = DwgRenderer.ResolveEntityColor(line, null);
                check(actual.R == expected[0] && actual.G == expected[1] && actual.B == expected[2],
                    $"ACI {i} expected {expected[0]},{expected[1]},{expected[2]} got {actual.R},{actual.G},{actual.B}");
            }
            var byLayer = new Line(XYZ.Zero, new XYZ(50, 0, 0)) { Layer = layer, Color = Color.ByLayer };
            doc.ModelSpace.Entities.Add(byLayer);
            var orange = DwgRenderer.ResolveEntityColor(byLayer, null);
            check(orange.R == 255 && orange.G >= 127 && orange.G <= 128 && orange.B == 0, "ByLayer ACI 30");
            var trueColor = new Line(new XYZ(0, 1, 0), new XYZ(50, 1, 0)) { Color = new Color(12, 34, 56) };
            doc.ModelSpace.Entities.Add(trueColor);
            string path = Path.Combine(dir, "palette.dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var export = DwgRenderer.ExportVector(new JObject
                { ["file_path"] = path, ["format"] = "svg", ["layout"] = "Model", ["output_dir"] = dir });
            string svg = File.ReadAllText((string)export["svg_paths"][0]).ToUpperInvariant();
            check(svg.Contains($"#FF{orange.G:X2}00") && svg.Contains("#0C2238"), "Missing indexed or TrueColor SVG stroke");
        }

        internal static void CheckArrayBounds(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var block = new ACadSharp.Tables.BlockRecord("ARRAY_CELL");
            doc.BlockRecords.Add(block);
            block.BlockEntity.BasePoint = new XYZ(1, 1, 0);
            block.Entities.Add(new Line(new XYZ(1, 1, 0), new XYZ(4, 3, 0)));
            doc.ModelSpace.Entities.Add(new Insert(block)
            {
                InsertPoint = new XYZ(100, 200, 0), XScale = -2, YScale = 3, Rotation = Math.PI / 2,
                ColumnCount = 3, ColumnSpacing = 12, RowCount = 2, RowSpacing = 20
            });
            string path = Path.Combine(root, "array_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var array = reopened.ModelSpace.Entities.OfType<Insert>().Single();
            check(array.ColumnCount == 3 && array.RowCount == 2, "MINSERT counts lost on round-trip");
            var bounds = GeometryMath2D.ComputeEntityBounds(array, Xform2D.Identity, 0);
            check(Math.Abs(bounds.MinX - 74) < 1e-8 && Math.Abs(bounds.MinY - 194) < 1e-8 &&
                Math.Abs(bounds.MaxX - 100) < 1e-8 && Math.Abs(bounds.MaxY - 224) < 1e-8,
                $"MINSERT bounds {bounds.MinX},{bounds.MinY}..{bounds.MaxX},{bounds.MaxY}");
            var index = GeometryMath2D.GetOrBuildBlockSpatialIndex(reopened.ModelSpace);
            check(index.QueryOrderedIndices(new Box2D(76, 220, 78, 222)).Count == 1,
                "R-tree misses the last MINSERT cell");
        }

        internal static void CheckBlockSnaps(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "insert_" + Guid.NewGuid().ToString("N"))).FullName;
            string path = Path.Combine(dir, "insert.dwg");
            var doc = new CadDocument();
            var leaf = new ACadSharp.Tables.BlockRecord("LEAF");
            var wrapper = new ACadSharp.Tables.BlockRecord("WRAPPER");
            doc.BlockRecords.Add(leaf);
            doc.BlockRecords.Add(wrapper);
            var hidden = new ACadSharp.Tables.Layer("HIDDEN") { IsOn = false };
            doc.Layers.Add(hidden);
            leaf.BlockEntity.BasePoint = new XYZ(1, 1, 0);
            leaf.Entities.Add(new Line(new XYZ(1, 1, 0), new XYZ(5, 1, 0)));
            leaf.Entities.Add(new Circle { Center = new XYZ(1, 1, 0), Radius = 1 });
            leaf.Entities.Add(new Line(new XYZ(2, 1, 0), new XYZ(4, 1, 0)) { Layer = hidden });
            wrapper.Entities.Add(new Insert(leaf) { InsertPoint = new XYZ(3, 4, 0) });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(104, 181, 0), new XYZ(104, 223, 0)));
            doc.ModelSpace.Entities.Add(new Insert(wrapper)
            {
                InsertPoint = new XYZ(100, 200, 0), XScale = -2, Rotation = Math.PI / 2,
                RowCount = 2, RowSpacing = 10, ColumnCount = 2, ColumnSpacing = 20
            });
            var vp = new Viewport { Center = new XYZ(50, 40, 0), Width = 12, Height = 8,
                ViewHeight = 16, ViewTarget = new XYZ(96, 190, 0), TwistAngle = Math.PI / 2 };
            doc.PaperSpace.Entities.Add(vp);
            doc.PaperSpace.Entities.Add(new Line(new XYZ(48, 40, 0), new XYZ(52, 40, 0)));
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var request = new JObject { ["file_path"] = path, ["output_dir"] = dir, ["max_px"] = 800,
                ["layout"] = "Model", ["world_bbox"] = new JArray(80, 180, 110, 225) };
            bool Has(JArray snaps, string kind, double x, double y) => snaps.Any(s => s[4].Value<string>() == kind &&
                Math.Abs(s[2].Value<double>() - x) < 1e-4 && Math.Abs(s[3].Value<double>() - y) < 1e-4);
            foreach (var scene in new[] { InteractiveSceneExporter.RenderInteractiveScene(request),
                InteractiveSceneExporter.RenderInteractiveTile(request) })
            {
                var snaps = (JArray)scene["snap_points"];
                check(Has(snaps, "I", 100, 200) && Has(snaps, "I", 96, 194) && Has(snaps, "E", 96, 194) &&
                    Has(snaps, "C", 96, 194) && Has(snaps, "M", 96, 190) && Has(snaps, "E", 96, 186) &&
                    !Has(snaps, "E", 96, 192) && Has(snaps, "M", 86, 210), $"Nested array snaps: {snaps}");
            }
            request["world_bbox"] = new JArray(84, 208, 88, 212);
            var tile = (JArray)InteractiveSceneExporter.RenderInteractiveTile(request)["snap_points"];
            check(tile.Count == 1 && Has(tile, "M", 86, 210), $"Clipped tile: {tile}");
            request["max_snap_points"] = 1;
            check(InteractiveSceneExporter.RenderInteractiveScene(request)["snap_points"].Count() == 1,
                "Preview exceeded the snap limit");
            request.Remove("max_snap_points");
            request["include_snap_points"] = false;
            check(!InteractiveSceneExporter.RenderInteractiveTile(request)["snap_points"].Any(),
                "Tile included unwanted snap points");
            request.Remove("include_snap_points");
            request["layout"] = doc.Layouts.First(l => l.IsPaperSpace).Name;
            request["world_bbox"] = new JArray(40, 30, 60, 50);
            var sheet = InteractiveSceneExporter.RenderInteractiveTile(request);
            var paper = (JArray)sheet["snap_points"];
            var modelEnd = paper.SingleOrDefault(s => (string)s[4] == "E" && (string)s[5] == "M" && (double)s[3] == 194);
            var paperEnd = paper.SingleOrDefault(s => (string)s[4] == "E" && (string)s[5] == "P" && (double)s[2] == 48);
            check(modelEnd != null && paperEnd != null && (string)modelEnd[6] == DwgHelpers.FormatHandle(vp.Handle) &&
                (double)modelEnd[2] == 96 && Math.Abs((double)modelEnd[0] - (double)paperEnd[0]) < .02 &&
                Math.Abs((double)modelEnd[1] - (double)paperEnd[1]) < .02 && !Has(paper, "M", 86, 210),
                $"Twisted viewport snaps: {paper}");

            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var window = reopened.PaperSpace.Entities.OfType<Viewport>().Single(v => v.Handle == vp.Handle);
            var modelIndex = SpatialIndexer.BuildIndex(new LayoutSlice { Name = "Model", Block = reopened.ModelSpace },
                true, false, out _, viewport: window);
            var paperIndex = SpatialIndexer.BuildIndex(new LayoutSlice { Name = "Layout", Block = reopened.PaperSpace },
                true, false, out _);
            var cursor = new XY(48, 40.25);
            var modelHit = EntitySnaps.Projections(modelIndex, cursor, .3).Candidates.Single(c => c.Item.Entity is Line);
            var paperHit = EntitySnaps.Projections(paperIndex, cursor, .3).Candidates.Single();
            check(modelHit.ViewportHandle == window.Handle && !paperHit.ViewportHandle.HasValue &&
                modelHit.Item.View.PaperLayout == (string)request["layout"] &&
                modelHit.Item.InsertPath.Contains("[0,0]/") &&
                GeometryMath2D.Distance(modelHit.Foot.Point.Value, paperHit.Foot.Point.Value) < 1e-9 &&
                GeometryMath2D.Distance(modelHit.SourcePoint.Value,
                    new XY((double)modelEnd[2], (double)modelEnd[3])) < 1e-9 &&
                GeometryMath2D.Distance(paperHit.SourcePoint.Value,
                    new XY((double)paperEnd[2], (double)paperEnd[3])) < 1e-9,
                "Model and paper candidates disagree with the exported tile");

            var clipped = new CadDocument();
            var symbol = new ACadSharp.Tables.BlockRecord("CLIPPED");
            clipped.BlockRecords.Add(symbol);
            symbol.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
            var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
            filter.BoundaryPoints.Add(new XY(-1, -1));
            filter.BoundaryPoints.Add(new XY(5, 1));
            clipped.ModelSpace.Entities.Add(new Insert(symbol) { SpatialFilter = filter, ColumnCount = 2, ColumnSpacing = 20 });
            path = Path.Combine(dir, "clip.dwg");
            DwgHelpers.SaveDocument(clipped, path, overwriteExisting: false);
            request["file_path"] = path;
            request["layout"] = "Model";
            request["world_bbox"] = new JArray(-5, -10, 35, 10);
            var visible = (JArray)InteractiveSceneExporter.RenderInteractiveTile(request)["snap_points"];
            check(Has(visible, "M", 5, 0) && Has(visible, "M", 25, 0) && !Has(visible, "E", 10, 0) &&
                !Has(visible, "E", 30, 0), $"MINSERT XCLIP: {visible}");
        }

        internal static void CheckArrayTile(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var block = new ACadSharp.Tables.BlockRecord("TILE");
            doc.BlockRecords.Add(block);
            block.Entities.Add(new Line(XYZ.Zero, new XYZ(4, 2, 0)));
            doc.ModelSpace.Entities.Add(new Insert(block)
            {
                RowCount = 100, ColumnCount = 100, RowSpacing = -10, ColumnSpacing = 10,
                Rotation = Math.PI / 2, XScale = -1
            });
            string path = Path.Combine(root, "tile_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var request = new JObject { ["file_path"] = path, ["layout"] = "Model", ["output_dir"] = root,
                ["max_px"] = 400, ["max_snap_points"] = 500, ["world_bbox"] = new JArray(986, 985, 992, 991) };
            var timer = Stopwatch.StartNew();
            var scene = InteractiveSceneExporter.RenderInteractiveTile(request);
            var snaps = (JArray)scene["snap_points"];
            check(snaps.Count == 4 && snaps.Any(s => (string)s[4] == "M" && (double)s[2] == 989 && (double)s[3] == 988),
                $"Last cell of 100x100 array: {snaps}, {timer.ElapsedMilliseconds} ms");
            File.WriteAllText(Path.ChangeExtension(path, "txt"), $"100x100 array, last cell: {timer.ElapsedMilliseconds} ms");
            var parent = new Xform2D { M11 = 1.7, M12 = .3, M21 = -.4, M22 = -.6, Dx = 120, Dy = -8 };
            var grid = new InsertGrid(new Insert(block) { XScale = -3, YScale = 1.5, Rotation = .41,
                RowCount = 100, ColumnCount = 100, RowSpacing = -20, ColumnSpacing = 22 });
            var local = new Box2D(0, 0, 4, 2);
            foreach (int r in new[] { 0, 31, 99 })
            foreach (int c in new[] { 0, 52, 99 })
            {
                var p = Xform2D.Multiply(grid.CellParent(parent, r, c), grid.First).Apply(4, 2);
                var view = new Box2D(p.X - .01, p.Y - .01, p.X + .01, p.Y + .01);
                var range = grid.VisibleRange(parent, view, local);
                check(range.firstRow <= r && r < range.endRow && range.firstColumn <= c && c < range.endColumn &&
                    (range.endColumn - range.firstColumn) * (range.endRow - range.firstRow) <= 9,
                    $"Array range {range} lost cell ({r},{c}) or visited too many candidates");
            }
            var fallback = grid.VisibleRange(default, local, local);
            check(fallback.endRow == 100 && fallback.endColumn == 100, "Singular matrix caused false culling");
        }

        internal static void CheckSnaps(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "snap_" + Guid.NewGuid().ToString("N"))).FullName;
            var doc = new CadDocument();
            var poly = new LwPolyline();
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = 1 });
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = -0.5 });
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(40, 0)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(50, 0)));
            doc.ModelSpace.Entities.Add(poly);
            doc.ModelSpace.Entities.Add(new Arc { Center = new XYZ(60, 0, 0), Radius = 5,
                StartAngle = 1.5 * Math.PI, EndAngle = 0.5 * Math.PI });
            string path = Path.Combine(dir, "snaps.dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var request = new JObject
            {
                ["file_path"] = path, ["layout"] = "Model", ["output_dir"] = dir, ["max_px"] = 1000,
                ["world_bbox"] = new JArray(-5, -15, 70, 15), ["include_snap_points"] = true
            };
            foreach (var scene in new[] { InteractiveSceneExporter.RenderInteractiveScene(request),
                InteractiveSceneExporter.RenderInteractiveTile(request) })
            {
                var snaps = (JArray)scene["snap_points"];
                bool Has(string kind, double x, double y) => snaps.Any(s => s[4].Value<string>() == kind &&
                    Math.Abs(s[2].Value<double>() - x) < 1e-4 && Math.Abs(s[3].Value<double>() - y) < 1e-4);
                check(Has("M", 10, -10) && Has("M", 30, 5) && !Has("M", 10, 0) && Has("M", 45, 0) &&
                    Has("M", 65, 0) && Has("C", 60, 0) && Has("E", 60, 5), $"Incorrect OSNAP coordinates: {snaps}");
            }

            var block = new ACadSharp.Tables.BlockRecord("MIRRORED");
            var insert = new Insert(block)
            {
                InsertPoint = new XYZ(100, 200, 0), XScale = -2, YScale = 1, Rotation = Math.PI / 2
            };
            var viewport = new Viewport
            {
                Center = new XYZ(50, 40, 0), Width = 100, Height = 80, ViewHeight = 160,
                ViewTarget = new XYZ(100, 200, 0), TwistAngle = Math.PI / 2
            };
            check(Xform2D.TryFromViewport(viewport, out var view, out var box), "Invalid viewport");
            var transform = Xform2D.Multiply(view, Xform2D.FromInsert(insert));
            var paper = transform.Apply(3, 4);
            check(transform.IsMirrored && box.Contains(paper.X, paper.Y) &&
                GeometryMath2D.Distance(paper, new XY(53, 38)) < 1e-9 && transform.TryInvert(out var inverse) &&
                GeometryMath2D.Distance(inverse.Apply(paper.X, paper.Y), new XY(3, 4)) < 1e-9,
                "Mirrored insert to twisted viewport round-trip");
            check(!default(Xform2D).TryInvert(out _), "Singular snap transform must fail");
        }

        internal static void CheckCurveBounds(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var classic = new Polyline2D(new[] {
                new Vertex2D(new XY(0, 0)) { Bulge = 1 },
                new Vertex2D(new XY(20, 0)) { Bulge = 1 }
            }, true);
            doc.ModelSpace.Entities.Add(classic);
            string path = Path.Combine(root, "curves_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var restored = reopened.ModelSpace.Entities.OfType<Polyline2D>().Single();
            var bounds = GeometryMath2D.ComputeEntityBounds(restored, Xform2D.Identity);
            check(Math.Abs(bounds.MinY + 10) < 1e-8 && Math.Abs(bounds.MaxY - 10) < 1e-8,
                $"Classic bulge bounds {bounds.MinY}..{bounds.MaxY}");
            foreach (int y in new[] { -10, 10 })
            {
                var scene = InteractiveSceneExporter.RenderInteractiveTile(new JObject
                {
                    ["file_path"] = path, ["layout"] = "Model", ["output_dir"] = root, ["max_px"] = 400,
                    ["world_bbox"] = new JArray(9, y - 1, 11, y + 1)
                });
                var snaps = (JArray)scene["snap_points"];
                check((int)scene["entities_drawn"] == 1 && snaps.Count == 1 && (string)snaps[0][4] == "M" &&
                    (double)snaps[0][2] == 10 && (double)snaps[0][3] == y, $"Classic arc tile {y}: {snaps}");
            }
            var lightweight = new LwPolyline { IsClosed = true };
            lightweight.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = -1 });
            lightweight.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = -1 });
            var xf = new Xform2D { M11 = -.7, M12 = .9, M21 = 2, M22 = .3, Dx = 5, Dy = -4 };
            var circle = new Circle { Center = new XYZ(10, 0, 0), Radius = 10 };
            foreach (Entity entity in new Entity[] { restored, lightweight, circle })
            {
                var b = GeometryMath2D.ComputeEntityBounds(entity, xf);
                double dx = 10 * Math.Sqrt(1.3), dy = 10 * Math.Sqrt(4.09);
                check(Math.Abs(b.MinX + 2 + dx) < 1e-8 && Math.Abs(b.MaxX + 2 - dx) < 1e-8 &&
                    Math.Abs(b.MinY - 16 + dy) < 1e-8 && Math.Abs(b.MaxY - 16 - dy) < 1e-8,
                    $"Affine bounds for {entity.GetType().Name}: {b.MinX},{b.MinY}..{b.MaxX},{b.MaxY}");
            }
            var partial = new Arc { Center = XYZ.Zero, Radius = 10, StartAngle = 5.8, EndAngle = .3 };
            var arc = GeometryMath2D.ComputeEntityBounds(partial, Xform2D.Identity);
            check(Math.Abs(arc.MaxX - 10) < 1e-9 && Math.Abs(arc.MinX - 10 * Math.Cos(5.8)) < 1e-9 &&
                Math.Abs(arc.MaxY - 10 * Math.Sin(.3)) < 1e-9, "Partial arc crossed angle zero incorrectly");
            var major = new LwPolyline();
            major.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = -2 });
            major.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = 10 });
            var cw = GeometryMath2D.ComputeEntityBounds(major, Xform2D.Identity);
            check(Math.Abs(cw.MinX + 2.5) < 1e-9 && Math.Abs(cw.MaxX - 22.5) < 1e-9 &&
                Math.Abs(cw.MinY) < 1e-9 && Math.Abs(cw.MaxY - 20) < 1e-9,
                "Clockwise major arc or unused final open vertex");
            var small = new Arc { Center = XYZ.Zero, Radius = 1000000, StartAngle = 0, EndAngle = 5e-10 };
            var tiny = GeometryMath2D.ComputeEntityBounds(small, Xform2D.Identity);
            check(tiny.Width < 1e-7 && Math.Abs(tiny.Height - .0005) < 1e-10,
                $"Short arc mistaken for a circle: {tiny.Width} x {tiny.Height}");
            var sample = GeometryMath2D.SampleArc(XY.Zero, small.Radius, 0, small.EndAngle);
            check(sample.All(p => p.X > 999999.999 && p.Y >= 0 && p.Y < .00051) &&
                Math.Abs(sample.Last().Y - .0005) < 1e-10, "Short arc rendering");
            var full = GeometryMath2D.SampleArc(XY.Zero, 10, 0, 2 * Math.PI, false);
            check(full.Count == 49 && Math.Abs(full[12].Y + 10) < 1e-9, "Clockwise full turn");
        }

        internal static void CheckUnits(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "units_" + Guid.NewGuid().ToString("N"))).FullName;
            const double scale = 100, toleranceMm = 1e-6;
            bool Near(double actual, double expected) => Math.Abs(actual - expected) < toleranceMm;
            foreach (var (units, mm) in new[] { (UnitsType.Millimeters, 1.0), (UnitsType.Meters, 1000.0), (UnitsType.Inches, 25.4) })
            {
                var doc = new CadDocument();
                doc.Header.InsUnits = units;
                var script = CadScriptEngine.Execute(doc, doc.ModelSpace, "cad.text(1,2,'S'); cad.mtext(2,3,'T');", scale);
                check(script.Success && script.EntitiesCreated == 2 &&
                    Near(doc.ModelSpace.Entities.OfType<TextEntity>().Single().Height * mm / scale, 2.5) &&
                    Near(doc.ModelSpace.Entities.OfType<MText>().Single().Height * mm / scale, 2.5),
                    $"{units}: wrong script label height {script.Error}");
                doc.ModelSpace.Entities.Add(new Line(XYZ.Zero, new XYZ(6000 / mm, 0, 0)));
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, new JObject
                    { ["type"] = "text", ["pos"] = new JArray(0, 0), ["text"] = "A", ["height"] = 250 / mm }, scale);
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, new JObject
                    { ["type"] = "mtext", ["pos"] = new JArray(0, 0), ["text"] = "B", ["paper_height_mm"] = 2.5 }, scale);
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.PaperSpace, new JObject
                    { ["type"] = "text", ["pos"] = new JArray(0, 0), ["text"] = "C", ["paper_height_mm"] = 2.5 }, scale);
                string path = Path.Combine(dir, units + ".dwg");
                DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
                var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
                double unitMm = DwgHelpers.GetUnitToMetersFromHeader(reopened, double.NaN) * 1000;
                var entities = reopened.ModelSpace.Entities;
                double length = entities.OfType<Line>().Single().EndPoint.X * unitMm;
                double text = entities.OfType<TextEntity>().Single(t => t.Value == "A").Height * unitMm / scale;
                double mtext = entities.OfType<MText>().Single(t => t.Value == "B").Height * unitMm / scale;
                double paper = reopened.PaperSpace.Entities.OfType<TextEntity>().Single().Height;
                check(Near(unitMm, mm) && Near(length, 6000) && Near(length / scale, 60) &&
                    Near(text, 2.5) && Near(mtext, 2.5) && Near(paper, 2.5),
                    $"{units}: length={length} mm, text={text}, mtext={mtext}, paper={paper} mm");
            }

            const double x = 800000000, y = -700000000;
            var ring = PolygonBoolean2D.RectPoly(x, y, 6, 2);
            foreach (int sign in new[] { 1, -1 })
            {
                var pl = new LwPolyline { IsClosed = true };
                foreach (var p in ring) pl.Vertices.Add(new LwPolyline.Vertex(p));
                double signed = PolygonBoolean2D.SignedArea(ring);
                var center = PolygonBoolean2D.Centroid(ring);
                double area = GeometryMath2D.ComputeExactLwPolylineArea(pl);
                check(Near(signed, 12 * sign) && Near(area, 12) && Near(center.X, x + 3) && Near(center.Y, y + 1),
                    $"Translated polygon: signed={signed}, area={area}, centroid={center}");
                ring.Reverse();
            }
            // A trapezoid distinguishes the area centroid from the mean of its vertices.
            ring[2] = new XY(x + 3, y + 2);
            var centroid = PolygonBoolean2D.Centroid(ring);
            check(Near(centroid.X, x + 7.0 / 3) && Near(centroid.Y, y + 8.0 / 9), "Translated trapezoid centroid");
        }

        internal static void CheckUnitsAutoDimsAndLayout(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "units_dims_" + Guid.NewGuid().ToString("N"))).FullName;
            foreach (var (units, mm) in new[] { (UnitsType.Millimeters, 1.0), (UnitsType.Meters, 1000.0), (UnitsType.Inches, 25.4) })
            {
                double u = 1.0 / mm;
                var doc = new CadDocument();
                doc.Header.InsUnits = units;
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(12000 * u, 0, 0)));
                doc.ModelSpace.Entities.Add(new Line(new XYZ(12000 * u, 0, 0), new XYZ(12000 * u, 6000 * u, 0)));
                doc.ModelSpace.Entities.Add(new Line(new XYZ(12000 * u, 6000 * u, 0), new XYZ(0, 6000 * u, 0)));
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 6000 * u, 0), new XYZ(0, 0, 0)));
                doc.ModelSpace.Entities.Add(new Line(new XYZ(6000 * u, 0, 0), new XYZ(6000 * u, 6000 * u, 0)));

                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, new JObject
                    { ["type"] = "mtext", ["pos"] = new JArray(3000 * u, 3000 * u), ["text"] = "Label A", ["paper_height_mm"] = 2.5 }, 50.0);
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, new JObject
                    { ["type"] = "mtext", ["pos"] = new JArray(3000 * u, 3000 * u), ["text"] = "Label B", ["paper_height_mm"] = 2.5 }, 50.0);

                var calloutLayer = new ACadSharp.Tables.Layer("Выноски");
                doc.Layers.Add(calloutLayer);
                var shelf = new Line(new XYZ(1000 * u, 5000 * u, 0), new XYZ(2500 * u, 5000 * u, 0)) { Layer = calloutLayer };
                var leg = new LwPolyline { Layer = calloutLayer };
                leg.Vertices.Add(new LwPolyline.Vertex(new XY(800 * u, 4500 * u)));
                leg.Vertices.Add(new LwPolyline.Vertex(new XY(1000 * u, 5000 * u)));
                var calloutText = new MText("Callout 1")
                {
                    InsertPoint = new XYZ(1050 * u, 5050 * u, 0),
                    Height = 2.5 * 50.0 * u,
                    AttachmentPoint = AttachmentPointType.BottomLeft,
                    Layer = calloutLayer
                };
                var overlapCallout = new MText("Fixed Note")
                {
                    InsertPoint = new XYZ(1050 * u, 5050 * u, 0),
                    Height = 3.5 * 50.0 * u,
                    AttachmentPoint = AttachmentPointType.BottomLeft
                };
                doc.ModelSpace.Entities.Add(shelf);
                doc.ModelSpace.Entities.Add(leg);
                doc.ModelSpace.Entities.Add(calloutText);
                doc.ModelSpace.Entities.Add(overlapCallout);

                var autoRes = AutoDimensionEngine.ApplyToDocument(doc,
                    JObject.Parse("{'add_dimensions':true,'auto_sheet':true,'paper_format':'A3','landscape':true}"));
                int resolved = AnnotationLayoutSolver.ResolveOverlaps(doc.ModelSpace);

                string path = Path.Combine(dir, units + "_auto.dwg");
                DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
                var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);

                double scaleDenom = autoRes.Value<double>("scale_denominator");
                check(Math.Abs(scaleDenom - 50.0) < 1e-6 &&
                    autoRes.Value<int>("dimensions_added") == 4 &&
                    autoRes.Value<int>("x_stations_count") == 3 &&
                    autoRes.Value<int>("y_stations_count") == 2 &&
                    resolved >= 2,
                    $"{units}: scale={scaleDenom}, dims={autoRes["dimensions_added"]}, stations={autoRes["x_stations_count"]}/{autoRes["y_stations_count"]}, resolved={resolved}");

                var dims = reopened.ModelSpace.Entities.OfType<DimensionLinear>().ToList();
                check(dims.Count == 4, $"{units}: expected 4 reopened dims, got {dims.Count}");
                foreach (var d in dims)
                {
                    double paperDimTextMm = d.Style.TextHeight * d.Style.ScaleFactor * mm / scaleDenom;
                    check(Math.Abs(paperDimTextMm - 2.5) < 1e-5, $"{units}: dim paper text {paperDimTextMm} != 2.5 mm");
                }
                double firstHorizOffsetMm = dims.Where(d => Math.Abs(Math.Sin(d.Rotation)) < 0.5)
                    .Min(d => -d.DefinitionPoint.Y) * mm / scaleDenom;
                check(Math.Abs(firstHorizOffsetMm - 12.0) < 0.05,
                    $"{units}: first horiz dim offset {firstHorizOffsetMm} != 12.0 mm");

                var vp = reopened.Layouts.First(l => l.IsPaperSpace).Viewports.First(v => !v.RepresentsPaper);
                double vpScale = vp.ViewHeight * mm / vp.Height;
                check(Math.Abs(vpScale - scaleDenom) < 1e-6, $"{units}: viewport scale {vpScale} != {scaleDenom}");

                var movedShelf = reopened.ModelSpace.Entities.OfType<Line>().Single(l =>
                    l.Layer != null && l.Layer.Name == "Выноски");
                var movedCalloutText = reopened.ModelSpace.Entities.OfType<MText>().Single(m => m.Value == "Callout 1");
                double shelfGapMm = Math.Abs(movedCalloutText.InsertPoint.Y - movedShelf.StartPoint.Y) * mm / scaleDenom;
                check(shelfGapMm <= 3.0, $"{units}: callout shelf detached ({shelfGapMm} mm)");
            }
        }
    }
}
