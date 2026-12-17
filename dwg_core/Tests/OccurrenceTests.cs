using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class OccurrenceTests
    {
        private static CadDocument Array(int count)
        {
            var doc = new CadDocument();
            var leaf = new BlockRecord("CELL");
            var wrapper = new BlockRecord("ASSEMBLY");
            doc.BlockRecords.Add(leaf);
            doc.BlockRecords.Add(wrapper);
            leaf.BlockEntity.BasePoint = new XYZ(1, 1, 0);
            leaf.Entities.Add(new Line(new XYZ(1, 1, 0), new XYZ(5, 1, 0)));
            wrapper.Entities.Add(new Insert(leaf));
            wrapper.Entities.Add(new Insert(leaf) { InsertPoint = new XYZ(0, 3, 0) });
            doc.ModelSpace.Entities.Add(new Insert(wrapper)
            {
                InsertPoint = new XYZ(100, 200, 0), Rotation = Math.PI / 2, XScale = -2,
                RowCount = (ushort)count, ColumnCount = (ushort)count, RowSpacing = -10, ColumnSpacing = 10
            });
            return doc;
        }

        private static ACadSharp.Objects.SpatialFilter Filter(params XY[] points)
        {
            var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
            foreach (var point in points) filter.BoundaryPoints.Add(point);
            return filter;
        }

        internal static void CheckClips(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var leaf = new BlockRecord("SPAN");
            var wrapper = new BlockRecord("FRAME");
            doc.BlockRecords.Add(leaf);
            doc.BlockRecords.Add(wrapper);
            var axis = new Layer("SPAN_LINE");
            var probes = new Layer("PROBE");
            doc.Layers.Add(axis);
            doc.Layers.Add(probes);
            leaf.Entities.Add(new Line(new XYZ(-2, 0, 0), new XYZ(12, 0, 0)) { Layer = axis });
            doc.ModelSpace.Entities.Add(new Insert(wrapper)
            {
                SpatialFilter = Filter(new XY(0, -2), new XY(10, -2), new XY(10, 2), new XY(7, 2),
                    new XY(7, -1), new XY(3, -1), new XY(3, 2), new XY(0, 2)),
                ColumnCount = 2, ColumnSpacing = 20
            });
            wrapper.Entities.Add(new Insert(leaf) { SpatialFilter = Filter(new XY(1, -2), new XY(9, 2)) });
            foreach (double x in new[] { 2, 5, 22, 25 })
                doc.ModelSpace.Entities.Add(new Line(new XYZ(x, -1, 0), new XYZ(x, 1, 0)) { Layer = probes });
            string file = Path.Combine(root, "xclip_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, file, overwriteExisting: false);
            var source = File.ReadAllBytes(file);
            JObject Search(double x, double radius) => SpatialIndexer.QuerySpatial(new JObject
            {
                ["file_path"] = file, ["types"] = new JArray("LINE"), ["layers"] = new JArray(axis.Name),
                ["center"] = new JArray(x, 0), ["radius"] = radius
            });
            check((int)Search(5, 1)["matched_count"] == 0, "Hidden span matched in concave XCLIP gap");
            check((int)Search(.5, .1)["matched_count"] == 0 && (int)Search(25, 1)["matched_count"] == 0,
                "Inner filter or repeated cell clip lost");
            var visible = Search(25, 2.1);
            check((int)visible["matched_count"] == 1 && (double)visible["items"][0]["distance"] == 2 &&
                (double)visible["items"][0]["bbox"][0] == 21 && (double)visible["items"][0]["bbox"][2] == 29,
                "Expected distance to visible interval and clipped extents");
            check((double)visible["items"][0]["p1"][0] == 18 && (double)visible["items"][0]["p2"][0] == 32 &&
                visible["parser_warnings"].Any(w => w.ToString().Contains("XCLIP")), "Original endpoints or clip notice missing");
            var gap = SpatialIndexer.QuerySpatial(new JObject { ["file_path"] = file, ["types"] = new JArray("LINE"),
                ["layers"] = new JArray(axis.Name), ["bbox"] = new JArray(4, -1, 6, 1) });
            check((int)gap["matched_count"] == 0, "Bounding box found only a hidden portion");
            var reopened = DwgHelpers.LoadDocumentFromDisk(file, null);
            var model = new LayoutSlice { Block = reopened.ModelSpace, Name = "Model" };
            var index = SpatialIndexer.BuildIndex(model, true, false, out _);
            var snaps = EntitySnaps.Intersections(index, new XY(15, 0), 20);
            check(snaps.Points.Count == 2 && snaps.Points.All(p => p.A.Segment == 0 && p.B.Segment == 0) &&
                snaps.Points.Any(p => p.Point.X == 2) && snaps.Points.Any(p => p.Point.X == 22),
                "Snap included hidden intersection or changed segment identity");
            var contacts = TopologyEngine.DetectClashes(new JObject { ["file_path"] = file,
                ["layers_a"] = new JArray(axis.Name), ["layers_b"] = new JArray(probes.Name) });
            check((int)contacts["hard_clashes_count"] == 2, "Hidden clashes returned");
            string second = Path.ChangeExtension(file, "copy.dwg");
            File.Copy(file, second);
            JObject Part(string path, string layer) => new JObject
            {
                ["file_path"] = path, ["discipline"] = layer, ["include_layers"] = new JArray(layer),
                // Even the nearest two probes must be farther apart than the default 250 mm cluster.
                ["rotation_deg"] = 37, ["scale"] = 100, ["offset"] = new JArray(1200, -500)
            };
            var coordination = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray(Part(file, axis.Name), Part(second, probes.Name)),
                ["clearance_mm"] = .1, ["render_composite_png"] = false, ["render_top_clashes"] = 0, ["output_dir"] = root
            });
            check((int)coordination["hard_clashes"] == 2, $"Coordinated hits: {coordination["hard_clashes"]}");
            var host = new CadDocument();
            string hostPath = Path.ChangeExtension(file, "host.dwg");
            var link = XrefManager.AttachXref(host, host.ModelSpace, new JObject
            {
                ["file_path"] = file, ["name"] = "NESTED", ["pos"] = new JArray(100, 0),
                ["xclip"] = new JArray(102, -1, 108, 1)
            }, hostPath);
            link.ColumnCount = 2;
            link.ColumnSpacing = 40;
            DwgHelpers.SaveDocument(host, hostPath, overwriteExisting: false);
            var originalHost = File.ReadAllBytes(hostPath);
            var external = SpatialIndexer.QuerySpatial(new JObject { ["file_path"] = hostPath,
                ["types"] = new JArray("LINE"), ["layers"] = new JArray(axis.Name),
                ["center"] = new JArray(145, 0), ["radius"] = 2.1 });
            check((int)external["matched_count"] == 1 && (double)external["items"][0]["distance"] == 2 &&
                (double)external["items"][0]["bbox"][0] == 142 && (double)external["items"][0]["bbox"][2] == 148,
                "Xref array lost parent or child filter");
            var hostBox = GeometryMath2D.ComputeEntityBounds(link, Xform2D.Identity);
            check(hostBox.MinX == 102 && hostBox.MaxX == 148, $"Xref extent ends at {hostBox.MaxX}");
            using (XrefResolver.BeginScope(hostPath, new JObject()))
            {
                var linked = DwgHelpers.LoadDocumentFromDisk(hostPath, null);
                var layout = new LayoutSlice { Block = linked.ModelSpace, Name = "Model" };
                var spatial = SpatialIndexer.BuildIndex(layout, true, false, out var entries);
                var span = entries.Single(i => i.Entity is Line && i.RawLayerName == axis.Name &&
                    i.WorldBounds.MinX == 142);
                var center = new XY(145, 0);
                var nearest = CurveProjection2D.Project(span, center);
                check(nearest.Points.Count == 2 && nearest.Points[0].X == 143 && nearest.Points[1].X == 147 &&
                    nearest.Distance == 2, $"Expected two visible feet at distance 2, got {nearest.Points.Count} at {nearest.Distance}");
                check(CurveProjection2D.Project(span, center, true).Points.Count == 0 &&
                    CurveProjection2D.Project(span, new XY(142.5, 2), true).Points.Single().X == 142.5,
                    "Perpendicular foot outside the visible finite segment");
                var hits = EntitySnaps.Projections(spatial, center, 2,
                    EntitySnaps.ProjectionKind.Nearest | EntitySnaps.ProjectionKind.Perpendicular);
                var feet = hits.Candidates.Where(c => c.Item == span).ToArray();
                check(hits.Complete && feet.Length == 2 && feet[0].Foot.Point.Value.X == 143 &&
                    feet[1].Foot.Point.Value.X == 147 && feet.All(c => c.Kind == EntitySnaps.ProjectionKind.Nearest &&
                    c.Foot.Distance == 2 && c.Foot.Segment == 0 && c.Item.InsertPath.Contains("[0,1]/")) &&
                    feet[0].Foot.Piece != feet[1].Foot.Piece, "Ambiguous Xref feet lost their source");
                check(!EntitySnaps.Projections(spatial, center, 1, tolerance: 3).Candidates.Any(c => c.Item == span),
                    "Tie tolerance enlarged radius through hidden interval");
            }
            check(originalHost.SequenceEqual(File.ReadAllBytes(hostPath)), "Host DWG modified by Xref lookup");
            check(source.SequenceEqual(File.ReadAllBytes(file)) && source.SequenceEqual(File.ReadAllBytes(second)),
                "Indexing changed source geometry");
        }

        internal static void CheckEllipticClip(string root, Action<bool, string> check)
        {
            // The visible interval lies between two samples of the old 24-chord approximation.
            var doc = new CadDocument();
            var block = new BlockRecord("NARROW");
            doc.BlockRecords.Add(block);
            block.Entities.Add(new Circle { Radius = 5 });
            double t = Math.PI / 24;
            var point = new XY(10 * Math.Cos(t), 5 * Math.Sin(t));
            doc.ModelSpace.Entities.Add(new Insert(block)
            {
                XScale = 2, SpatialFilter = Filter(new XY(point.X / 2 - .01, point.Y - .01),
                    new XY(point.X / 2 + .01, point.Y + .01))
            });
            string file = Path.Combine(root, "elliptic_clip_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, file, overwriteExisting: false);
            byte[] source = File.ReadAllBytes(file);
            var request = new JObject { ["file_path"] = file, ["types"] = new JArray("CIRCLE"),
                ["center"] = new JArray(point.X, point.Y), ["radius"] = 1e-7 };
            var reply = SpatialIndexer.QuerySpatial(request);
            check((int)reply["matched_count"] == 1,
                $"Expected a visible elliptic arc at t=pi/24, got {reply["matched_count"]}");
            check(reply["parser_warnings"].Any(w => w.ToString().Contains("radius")) &&
                Math.Abs((double)reply["items"][0]["radius"] - 7.071) < 1e-8,
                "Legacy scalar radius on ellipse lacks context");
            var opened = DwgHelpers.LoadDocumentFromDisk(file, null);
            var index = SpatialIndexer.BuildIndex(new LayoutSlice { Name = "Model", Block = opened.ModelSpace },
                true, false, out var items);
            var item = items.Single(i => i.Entity is Circle);
            check(!item.SampledClip && Math.Abs(item.WorldBounds.MinY - point.Y + .01) < 1e-9 &&
                Math.Abs(item.WorldBounds.MaxY - point.Y - .01) < 1e-9, "Narrow elliptic bounds");
            var query = new XY(point.X + Math.Cos(t), point.Y + 2 * Math.Sin(t));
            var result = EntitySnaps.Projections(index, query, 2,
                EntitySnaps.ProjectionKind.Nearest | EntitySnaps.ProjectionKind.Perpendicular);
            check(result.Complete && result.Candidates.Count == 2 &&
                result.Candidates.All(c => GeometryMath2D.Distance(c.Foot.Point.Value, point) < 1e-9),
                "Expected the exact normal and nearest point inside the narrow window");
            request.Remove("center");
            request.Remove("radius");
            request["bbox"] = new JArray(point.X - 1e-5, point.Y - 1e-5, point.X + 1e-5, point.Y + 1e-5);
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 1, "Elliptic bbox crossing lost");
            request["bbox"] = new JArray(point.X - .002, point.Y - .009, point.X - .001, point.Y - .008);
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 0, "Empty corner of ellipse bounds hit");
            check(source.SequenceEqual(File.ReadAllBytes(file)), "Ellipse lookup mutated the DWG");
        }

        internal static void CheckClipCurves(Action<bool, string> check)
        {
            var doc = new CadDocument();
            var disk = new BlockRecord("DISK");
            doc.BlockRecords.Add(disk);
            disk.Entities.Add(new Circle { Radius = 5 });
            Insert Place(double x, double scale, double cut)
            {
                var ins = new Insert(disk)
                {
                    XScale = scale, InsertPoint = new XYZ(x, 0, 0),
                    SpatialFilter = Filter(new XY(cut, -6), new XY(6, 6))
                };
                doc.ModelSpace.Entities.Add(ins);
                return ins;
            }
            var mirror = Place(100, -1, 3);
            var tangent = Place(200, 1, 5);
            var stretched = Place(300, 2, 3);
            Place(400, 1, 5.1);
            doc.ModelSpace.Entities.Add(new Line(new XYZ(90, 0, 0), new XYZ(110, 0, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(300, 0, 0), new XYZ(315, 0, 0)));
            var model = new LayoutSlice { Block = doc.ModelSpace, Name = "Model" };
            var warnings = new System.Collections.Generic.List<string>();
            var index = SpatialIndexer.BuildIndex(model, true, true, out var items, warnings: warnings);
            var arcs = items.Where(i => i.Entity is Circle).ToArray();
            check(arcs.Length == 3, "Fully hidden circle retained");
            var reflected = arcs.Single(i => i.RootInsert == mirror);
            var piece = reflected.VisiblePieces.Single().Simple;
            check(piece.IsArc && piece.Sweep < 0 && Math.Abs(piece.Length - 10 * Math.Acos(.6)) < 1e-10 &&
                Math.Abs(reflected.WorldBounds.MinX - 95) < 1e-10 && Math.Abs(reflected.WorldBounds.MaxY - 4) < 1e-10 &&
                CurveProjection2D.TryDistance(reflected, new XY(105, 0), out var d) && Math.Abs(d - Math.Sqrt(80)) < 1e-10,
                "Mirrored arc seam, extrema or distance corrupted");
            var contact = arcs.Single(i => i.RootInsert == tangent).VisiblePieces.Single().Simple;
            check(contact.Length == 0 && contact.A.X == 205, "Isolated boundary point lost or duplicated");
            var isolated = arcs.Single(i => i.RootInsert == tangent);
            check(CurveProjection2D.Project(isolated, new XY(210, 0), true).Points.SingleOrDefault().X == 205 &&
                CurveProjection2D.Project(isolated, new XY(210, 1), true).Points.Count == 0 &&
                CurveProjection2D.Project(isolated, new XY(200, 0), true).Points.SingleOrDefault().X == 205,
                "Isolated XCLIP contact lost its source tangent");
            check(CurveProjection2D.Project(reflected, new XY(100, 0)).Continuum &&
                CurveProjection2D.Project(reflected, new XY(105, 0), true).Points.Single().X == 95 &&
                CurveProjection2D.Project(reflected, new XY(105, 0)).Points.Count == 2,
                "Clipped arc center or mirrored normal is incorrect");
            var hits = EntitySnaps.Intersections(index, new XY(200, 0), 150);
            check(hits.Points.Count == 2 && hits.Points.Any(p => p.Point.X == 95) &&
                hits.Points.Any(p => p.Point.X == 310) && hits.Unsupported == 0 &&
                warnings.Any(s => s.Contains("XCLIP")) && arcs.Single(i => i.RootInsert == stretched).HasEllipticPieces,
                "Chord promoted to a snap or seam duplicated");
            var elliptic = EntitySnaps.Projections(index, new XY(310, 0), 1);
            check(elliptic.Complete && elliptic.Candidates.Any(c => c.Item.RootInsert == stretched &&
                c.Foot.Point.Value.X == 310 && c.Foot.Distance == 0), "Exact elliptic projection omitted");

            var path = new LwPolyline();
            path.Vertices.Add(new LwPolyline.Vertex(new XY(-10, 0)));
            path.Vertices.Add(new LwPolyline.Vertex(new XY(-5, 0)) { Bulge = -1 });
            path.Vertices.Add(new LwPolyline.Vertex(new XY(5, 0)));
            var inner = new SpatialClip(null, new Insert(disk)
            {
                SpatialFilter = Filter(new XY(-3, 0), new XY(3, 6))
            }, Xform2D.Identity);
            var curve = new SpatialItem { Entity = path, WorldTransform = Xform2D.Identity };
            check(inner.Apply(curve) && curve.SourceSegments.Single() == 1 && curve.VisiblePieces.Single().Sweep < 0 &&
                Math.Abs(curve.WorldBounds.MinY - 4) < 1e-9, "Signed bulge or original ordinal lost");
            var one = new RTree2D<SpatialItem>();
            one.Insert(curve.WorldBounds, curve);
            var normal = EntitySnaps.Projections(one, new XY(0, 8), 4, EntitySnaps.ProjectionKind.Perpendicular);
            check(normal.Candidates.Single().Foot.Segment == 1 &&
                Math.Abs(normal.Candidates[0].Foot.Point.Value.Y - 5) < 1e-9, "Clipped bulge lost segment identity");
            var edge = new SpatialItem { Entity = new Line(new XYZ(-9, 0, 0), new XYZ(12, 0, 0)),
                WorldTransform = Xform2D.Identity };
            check(inner.Apply(edge) && Math.Abs(edge.VisiblePieces.Single().Simple.Length - 6) < 1e-10,
                "Collinear boundary incorrectly excluded");
            Place(500, 1, 6);
            bool rejected = false;
            try { SpatialIndexer.BuildIndex(model, true, false, out _); }
            catch (InvalidOperationException ex) { rejected = ex.Message.Contains("XCLIP"); }
            check(rejected, "Degenerate filter ignored");
        }

        internal static void CheckArray(string root, Action<bool, string> check)
        {
            var doc = Array(3);
            string small = Path.Combine(root, "occ_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, small, overwriteExisting: false);
            var input = File.ReadAllBytes(small);
            var request = new JObject { ["file_path"] = small, ["layout"] = "Model", ["types"] = new JArray("LINE") };
            var response = SpatialIndexer.QuerySpatial(request);
            var lines = (JArray)response["items"];
            check(lines.Count == 18, $"Expected 18 nested line occurrences, got {lines.Count}");
            var reopened = DwgHelpers.LoadDocumentFromDisk(small, null);
            var model = new LayoutSlice { Block = reopened.ModelSpace, Name = "Model" };
            SpatialIndexer.BuildIndex(model, true, false, out var all);
            var occurrences = all.Where(i => i.Entity is Line).ToArray();
            check(occurrences.Select(i => i.InsertPath).Distinct().Count() == 18 &&
                occurrences.Count(i => i.InsertPath.Contains("[2,2]/")) == 2 &&
                occurrences.Select(i => i.EntityHandle).Distinct().Count() == 1,
                "Insert path must distinguish repeated definitions and array cells");
            check(lines.Any(l => Math.Abs((double)l["p1"][0] - 117) < 1e-8 &&
                Math.Abs((double)l["p2"][1] - 212) < 1e-8), "Last rotated occurrence missing");
            request["expand_blocks"] = false;
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 0, "Expansion disabled");
            request["expand_blocks"] = true;
            request["around_handle"] = lines[0]["handle"];
            bool ambiguous = false;
            try { SpatialIndexer.QuerySpatial(request); }
            catch (ArgumentException e) { ambiguous = e.Message.Contains("handle"); }
            check(ambiguous, "Ambiguous definition handle selected an arbitrary occurrence");
            request.Remove("around_handle");
            check(input.SequenceEqual(File.ReadAllBytes(small)), "Query changed DWG bytes");

            var barrier = new Layer("BARRIER");
            reopened.Layers.Add(barrier);
            reopened.ModelSpace.Entities.Add(new Line(new XYZ(90, 216, 0), new XYZ(130, 216, 0)) { Layer = barrier });
            var clashPath = Path.ChangeExtension(small, "contacts.dwg");
            DwgHelpers.SaveDocument(reopened, clashPath, overwriteExisting: false);
            var clashes = TopologyEngine.DetectClashes(new JObject { ["file_path"] = clashPath,
                ["layers_a"] = new JArray("BARRIER"), ["layers_b"] = new JArray("0") });
            check((int)clashes["hard_clashes_count"] == 6 &&
                clashes["clashes"].Select(c => (double)c["point"][0]).Distinct().Count() == 6,
                "Duplicate definition handles merged independent clashes");

            string large = Path.Combine(root, "large_grid_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(Array(512), large, overwriteExisting: false);
            request["file_path"] = large;
            request["bbox"] = new JArray(5209, 5304, 5211, 5308);
            var last = SpatialIndexer.QuerySpatial(request);
            check((int)last["matched_count"] == 1 && (int)last["indexed_total"] < 100 &&
                (double)last["items"][0]["p1"][0] == 5210 && (double)last["items"][0]["p2"][1] == 5302,
                $"Large grid: indexed={last["indexed_total"]}, hits={last["matched_count"]}");
            request.Remove("bbox");
            request["center"] = new JArray(5207, 5306);
            request["radius"] = .1;
            var radius = SpatialIndexer.QuerySpatial(request);
            check((int)radius["matched_count"] == 1 && (double)radius["items"][0]["distance"] == 0,
                "Nested grid radius query missed the other insert");
            var largeDoc = DwgHelpers.LoadDocumentFromDisk(large, null);
            var region = SpatialIndexer.BuildIndex(new LayoutSlice { Name = "Model", Block = largeDoc.ModelSpace },
                true, false, out _, arrayWindow: new Box2D(5206, 5305, 5208, 5307));
            var target = EntitySnaps.Projections(region, new XY(5207.5, 5306), 1, EntitySnaps.ProjectionKind.Perpendicular);
            check(target.Complete && target.Candidates.Single().Item.InsertPath.Contains("[511,511]/") &&
                Math.Abs(target.Candidates[0].Foot.Distance - .5) < 1e-9, "Wrong far-cell projection address");
            var tile = InteractiveSceneExporter.RenderInteractiveTile(new JObject
            {
                ["layout"] = "Model", ["file_path"] = large, ["output_dir"] = root, ["max_px"] = 400,
                ["world_bbox"] = new JArray(5206, 5305, 5208, 5307), ["include_snap_points"] = true
            });
            check((int)tile["entities_drawn"] > 0 && tile["snap_points"].Any(s =>
                (string)s[4] == "M" && (double)s[2] == 5207 && (double)s[3] == 5306),
                "Spatial hit beyond cell 200 missing from interactive tile");
        }
    }
}
