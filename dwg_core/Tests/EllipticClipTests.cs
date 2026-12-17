using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class EllipticClipTests
    {
        private static Ellipse Oval(double start = 0, double end = 2 * PI) =>
            new Ellipse { MajorAxisEndPoint = new XYZ(5, 0, 0), RadiusRatio = .4,
                StartParameter = start, EndParameter = end };

        private static SpatialItem Clip(Entity entity, Xform2D xf, Box2D box)
        {
            var item = new SpatialItem { Entity = entity, WorldTransform = xf,
                WorldBounds = GeometryMath2D.ComputeEntityBounds(entity, xf) };
            return new SpatialClip(box).Apply(item) ? item : null;
        }

        internal static void CheckIntervals(Action<bool, string> check)
        {
            var id = Xform2D.Identity;
            var right = Clip(Oval(), id, new Box2D(3, -3, 6, 3));
            var nearest = CurveProjection2D.Project(right, XY.Zero);
            check(right.VisiblePieces.Length == 1 && nearest.Points.Count == 2 &&
                nearest.Points.All(p => Abs(p.X - 3) < 1e-9 && Abs(Abs(p.Y) - 1.6) < 1e-9) &&
                Abs(nearest.Distance - 3.4) < 1e-9, "Seam or tied elliptic ends lost");
            var normal = CurveProjection2D.Project(right, XY.Zero, true);
            check(normal.Points.Count == 1 && normal.Points[0].X == 5,
                "Hidden normal or boundary point promoted to perpendicular");
            var band = Clip(Oval(), id, new Box2D(-3, -3, 3, 3));
            check(band.VisiblePieces.Length == 2 &&
                CurveProjection2D.Project(band, XY.Zero, true).Points.Count == 2 &&
                band.VisiblePieces.All(p => !p.IntersectsRectangle(new Box2D(-1, -1, 1, 1))),
                "Disjoint elliptic intervals bridged");
            var quadrant = Clip(Oval(0, PI / 2), id, new Box2D(-4, -4, 3, 4));
            check(quadrant.VisiblePieces.Length == 1 && Abs(quadrant.WorldBounds.MinY - 1.6) < 1e-9 &&
                Abs(quadrant.WorldBounds.MinX) < 1e-9 && Abs(quadrant.WorldBounds.MaxY - 2) < 1e-9,
                "Native ellipse sweep was extended");
            var tangent = Clip(Oval(), id, new Box2D(-6, 2, 6, 4));
            check(tangent.VisiblePieces.Single().Simple.Length == 0 &&
                CurveProjection2D.Project(tangent, new XY(0, 3), true).Points.Count == 1 &&
                CurveProjection2D.Project(tangent, new XY(1, 3), true).Points.Count == 0,
                "Tangent-only ellipse fails orthogonality check");
            check(Clip(Oval(), id, new Box2D(-6, 2.00001, 6, 4)) == null &&
                Clip(Oval(), id, new Box2D(-6, 1.99999999, 6, 4)).WorldBounds.Width > .0009,
                "Separated ellipse or narrow cap misclassified");

            var path = new LwPolyline();
            path.Vertices.Add(new LwPolyline.Vertex(new XY(-7, 0)));
            path.Vertices.Add(new LwPolyline.Vertex(new XY(-5, 0)) { Bulge = -1 });
            path.Vertices.Add(new LwPolyline.Vertex(new XY(5, 0)));
            var mirror = new Xform2D { M11 = -2, M22 = 1 };
            var clipped = Clip(path, mirror, new Box2D(-6, -1, 13, 6));
            check(clipped.VisiblePieces.Length == 2 && !clipped.VisiblePieces[0].IsArc &&
                clipped.VisiblePieces[1].Sweep < 0 && clipped.HasEllipticPieces,
                "Mixed reflected path lost signed bulge or straight segment");
            var tree = new RTree2D<SpatialItem>();
            tree.Insert(clipped.WorldBounds, clipped);
            var feet = EntitySnaps.Projections(tree, new XY(0, 8), 4, EntitySnaps.ProjectionKind.Perpendicular);
            check(feet.Complete && feet.Candidates.Single().Foot.Segment == 1 &&
                GeometryMath2D.Distance(feet.Candidates[0].Foot.Point.Value, new XY(0, 5)) < 1e-9,
                "Mirrored elliptic bulge normal or original segment lost");
            var transformed = right.VisiblePieces.Single().TransformUniform(
                new Xform2D { M12 = -2, M21 = 2, Dx = 100, Dy = 50 }, 2);
            check(Abs(transformed.Bounds.MinX - 96.8) < 1e-9 && Abs(transformed.Bounds.MaxY - 60) < 1e-9,
                "Coordination transform lost clipped ellipse");
        }

        internal static void CheckCrossings(Action<bool, string> check)
        {
            var index = new RTree2D<SpatialItem>();
            var right = Clip(Oval(), Xform2D.Identity, new Box2D(3, -3, 6, 3));
            void Add(Entity e)
            {
                var item = new SpatialItem { Entity = e, WorldTransform = Xform2D.Identity,
                    WorldBounds = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity) };
                index.Insert(item.WorldBounds, item);
            }
            void Vertical(double x, double low, double high) =>
                Add(new Line(new XYZ(x, low, 0), new XYZ(x, high, 0)));
            Vertical(4, -2, 2);
            index.Insert(right.WorldBounds, right);
            Vertical(5, -2, 2);
            Vertical(3, 0, 2);
            Vertical(-4, -2, 2);
            Vertical(3.5, -.2, .2);
            var hits = EntitySnaps.Intersections(index, XY.Zero, 5);
            check(hits.Unsupported == 0 && hits.Points.Count == 4 && hits.Points.Count(p => p.Tangent) == 1 &&
                hits.Points.Count(p => Abs(p.Point.X - 4) < 1e-9 && Abs(Abs(p.Point.Y) - 1.2) < 1e-9) == 2 &&
                hits.Points.Any(p => GeometryMath2D.Distance(p.Point, new XY(3, 1.6)) < 1e-9) &&
                hits.Points.All(p => p.A.Item == right || p.B.Item == right),
                $"Expected 4 finite elliptic hits, got {hits.Points.Count}, unsupported {hits.Unsupported}");
            check(EntitySnaps.Intersections(index, new XY(5, 0), 0).Points.Single().Tangent,
                "Exact tangent lost at zero radius");
            Add(new Circle { Radius = 4 });
            var conics = EntitySnaps.Intersections(index, XY.Zero, 6);
            var visible = conics.Points.Where(p => p.A.Item == right && p.B.Item.Entity is Circle ||
                p.B.Item == right && p.A.Item.Entity is Circle).ToList();
            check(conics.Unsupported == 0 && visible.Count == 2 &&
                visible.All(p => Abs(p.Point.X - Sqrt(100.0 / 7)) < 1e-9), "Wrong clipped ellipse-circle hits");
            index = new RTree2D<SpatialItem>();
            Add(Oval());
            Vertical(-5, -1, 1);
            check(EntitySnaps.Intersections(index, new XY(-5, 0), 0).Points.Count == 1,
                "Left extremum displaced by angular reconstruction");
        }

        internal static void CheckAffine(Action<bool, string> check)
        {
            var rng = new Random(3167);
            var unit = new Circle { Radius = 1 };
            for (int i = 0; i < 80; i++)
            {
                var xf = new Xform2D
                {
                    M11 = (i % 2 == 0 ? -1 : 1) * (4 + rng.NextDouble()), M12 = rng.NextDouble() * 2,
                    M21 = rng.NextDouble(), M22 = 1 + rng.NextDouble(), Dx = 123456.78, Dy = -456789.01
                };
                double h = Sqrt(xf.M21 * xf.M21 + xf.M22 * xf.M22);
                var touch = new XY(xf.Dx + (xf.M11 * xf.M21 + xf.M12 * xf.M22) / h, xf.Dy + h);
                var tangent = Clip(unit, xf, new Box2D(xf.Dx - 10, touch.Y, xf.Dx + 10, touch.Y + 2));
                check(tangent != null && tangent.VisiblePieces.Length == 1 &&
                    !tangent.VisiblePieces[0].IsArc && GeometryMath2D.Distance(tangent.VisiblePieces[0].A, touch) < 1e-8,
                    $"Affine ellipse {i}: expected one isolated contact at a translated tangent");

                double low = xf.Dy + h * (rng.NextDouble() - .5);
                var visible = Clip(unit, xf, new Box2D(xf.Dx - 10, low, xf.Dx + 10, xf.Dy + 4));
                var arc = visible.VisiblePieces.Single();
                check(Abs(arc.A.Y - low) < 1e-8 && Abs(arc.B.Y - low) < 1e-8 &&
                    Abs(visible.WorldBounds.MaxY - touch.Y) < 1e-8, $"Oblique clip {i}: bad endpoints or bounds");
                var q = new XY(xf.Dx + rng.NextDouble() * 14 - 7, xf.Dy + rng.NextDouble() * 8 - 4);
                var closest = CurveProjection2D.Project(visible, q);
                double sampled = double.PositiveInfinity;
                for (int j = 0; j < 8192; j++)
                {
                    double angle = (2 * PI / 8192) * j;
                    var point = xf.Apply(Cos(angle), Sin(angle));
                    if (point.Y >= low) sampled = Min(sampled, GeometryMath2D.Distance(point, q));
                }
                check(closest.Points.Count > 0 && closest.Points.All(p => p.Y >= low - 1e-8) &&
                    closest.Distance <= sampled + 1e-8 && sampled - closest.Distance < .005,
                    $"Affine ellipse {i}: nearest {closest.Distance} vs sampled {sampled}");
                check(xf.TryInvert(out var inverse), "Invalid test transform");
                foreach (var foot in CurveProjection2D.Project(visible, q, true).Points)
                {
                    var p = inverse.Apply(foot);
                    double tx = xf.M12 * p.X - xf.M11 * p.Y, ty = xf.M22 * p.X - xf.M21 * p.Y;
                    check(foot.Y >= low - 1e-8 && Abs(p.X * p.X + p.Y * p.Y - 1) < 1e-8 &&
                        Abs(tx * (q.X - foot.X) + ty * (q.Y - foot.Y)) < 1e-7,
                        $"Affine ellipse {i}: off-curve or non-normal projection");
                }
            }
        }

        internal static void CheckClashes(string root, Action<bool, string> check)
        {
            var clipped = Clip(Oval(), Xform2D.Identity, new Box2D(3, -3, 6, 3));
            var probeEnd = new SpatialItem { Entity = new Line(new XYZ(6, 0, 0), new XYZ(8, 0, 0)),
                WorldTransform = Xform2D.Identity };
            var arcEnd = new SpatialItem { Entity = new Line(new XYZ(2, 1, 0), new XYZ(2, 2, 0)),
                WorldTransform = Xform2D.Identity };
            foreach (var item in new[] { probeEnd, arcEnd })
            {
                check(CurveIntersections2D.TryClash(item, clipped, 1.01, out _, out double gap, out bool hard) &&
                    !hard && Abs(gap - 1) < 1e-9 && !CurveIntersections2D.TryClash(clipped, item, .99,
                    out _, out _, out _), "Incorrect endpoint minimum or asymmetric clearance");
            }
            var otherCurve = new SpatialItem { Entity = new Circle { Radius = 4 }, WorldTransform = Xform2D.Identity };
            var warnings = new System.Collections.Generic.List<string>();
            foreach (bool reverse in new[] { false, true })
                check(CurveIntersections2D.TryClash(reverse ? clipped : otherCurve, reverse ? otherCurve : clipped,
                    0, out var witness, out var distance, out bool direct, warnings) && direct && distance == 0 &&
                    Abs(witness.X - Sqrt(100.0 / 7)) < 1e-9 && warnings.Count == 0, "Inexact clipped conic clash");
            var doc = new CadDocument();
            var oval = new BlockRecord("CLIPPED_OVAL");
            doc.BlockRecords.Add(oval);
            var reference = new Layer("OVAL");
            var probe = new Layer("PROBE");
            doc.Layers.Add(reference);
            doc.Layers.Add(probe);
            oval.Entities.Add(new Circle { Radius = 50, Layer = reference });
            double t = PI / 24, x = 100 * Cos(t), y = 50 * Sin(t);
            double len = Sqrt(Cos(t) * Cos(t) + 4 * Sin(t) * Sin(t));
            double nx = Cos(t) / len, ny = 2 * Sin(t) / len;
            void Pair(double offset, double gap)
            {
                var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
                filter.BoundaryPoints.Add(new XY(0, -55));
                filter.BoundaryPoints.Add(new XY(55, 55));
                doc.ModelSpace.Entities.Add(new Insert(oval) { XScale = 2, InsertPoint = new XYZ(offset, 0, 0),
                    SpatialFilter = filter });
                XYZ At(double normal, double along) =>
                    new XYZ(offset + x + normal * nx - along * ny, y + normal * ny + along * nx, 0);
                // The third probe crosses only an approximation chord, inside the true ellipse.
                var line = gap < 0 ? new Line(At(-1.1, 0), At(-.5, 0)) : new Line(At(gap, -3), At(gap, 3));
                line.Layer = probe;
                doc.ModelSpace.Entities.Add(line);
            }
            Pair(0, 0);
            Pair(400, .25);
            Pair(800, -1);
            string path = Path.Combine(root, "oval_contacts_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var source = File.ReadAllBytes(path);
            var contacts = TopologyEngine.DetectClashes(new JObject { ["file_path"] = path, ["clearance_mm"] = .3,
                ["layers_a"] = new JArray(reference.Name), ["layers_b"] = new JArray(probe.Name) });
            var hits = (JArray)contacts["clashes"];
            check(hits.Count == 2 && (int)contacts["hard_clashes_count"] == 1 &&
                hits.Any(h => Abs((double)h["point"][0] - x) < .1 && (double)h["distance_mm"] == 0) &&
                hits.Any(h => Abs((double)h["point"][0] - x - 400 - nx * .125) < .1 && (double)h["distance_mm"] == .25),
                "Elliptic clashes: " + string.Join(", ", hits.Select(h => $"{h["point"][0]} / {h["distance_mm"]}")));
            string copy = Path.ChangeExtension(path, "second.dwg");
            File.Copy(path, copy);
            JObject Part(string file, string name) => new JObject
            {
                ["file_path"] = file, ["discipline"] = name, ["include_layers"] = new JArray(name),
                ["rotation_deg"] = 37, ["scale"] = 2, ["offset"] = new JArray(1200, -500)
            };
            var report = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray(Part(path, reference.Name), Part(copy, probe.Name)),
                ["clearance_mm"] = .6, ["render_composite_png"] = false, ["render_top_clashes"] = 0, ["output_dir"] = root
            });
            check((int)report["total_clashes"] == 2 && (int)report["hard_clashes"] == 1,
                $"Coordinated ellipse contacts: {report["total_clashes"]}/{report["hard_clashes"]}");
            check(source.SequenceEqual(File.ReadAllBytes(path)) && source.SequenceEqual(File.ReadAllBytes(copy)),
                "Clash queries changed an input DWG");
        }

        internal static void CheckViewport(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var block = new BlockRecord("ELLIPTIC_WINDOW");
            doc.BlockRecords.Add(block);
            block.Entities.Add(Oval());
            var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
            filter.BoundaryPoints.Add(new XY(-6, .5));
            filter.BoundaryPoints.Add(new XY(6, 3));
            doc.ModelSpace.Entities.Add(new Insert(block) { SpatialFilter = filter });
            var vp = new Viewport { Center = new XYZ(50, 40, 0), Width = 10, Height = 6,
                ViewHeight = 6, TwistAngle = PI / 2 };
            doc.PaperSpace.Entities.Add(vp);
            string path = Path.Combine(root, "oval_view_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            byte[] before = File.ReadAllBytes(path);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var view = reopened.PaperSpace.Entities.OfType<Viewport>().Single(v => v.Handle == vp.Handle);
            var model = new LayoutSlice { Name = "Model", Block = reopened.ModelSpace };
            var index = SpatialIndexer.BuildIndex(model, true, false, out var items, viewport: view);
            var oval = items.Single(i => i.Entity is Ellipse);
            check(oval.HasEllipticPieces && oval.VisiblePieces.Length == 1 &&
                Abs(oval.WorldBounds.MinX - 48) < 1e-9 && Abs(oval.WorldBounds.MaxX - 48.4) < 1e-9 &&
                Abs(oval.WorldBounds.MinY - 37) < 1e-9 && Abs(oval.WorldBounds.MaxY - 43) < 1e-9,
                "Viewport and block clip not combined");
            var hits = EntitySnaps.Projections(index, new XY(50, 40), 2.1,
                EntitySnaps.ProjectionKind.Nearest | EntitySnaps.ProjectionKind.Perpendicular);
            check(hits.Complete && hits.Candidates.Count == 2 && hits.Candidates.All(c =>
                c.ViewportHandle == vp.Handle && GeometryMath2D.Distance(c.SourcePoint.Value, new XY(0, 2)) < 1e-9 &&
                GeometryMath2D.Distance(c.Foot.Point.Value, new XY(48, 40)) < 1e-9), "Viewport normal in wrong space");
            check(before.SequenceEqual(File.ReadAllBytes(path)), "Viewport query changed DWG bytes");
        }
    }
}
