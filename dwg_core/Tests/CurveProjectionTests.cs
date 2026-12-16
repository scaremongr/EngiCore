using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class CurveProjectionTests
    {
        internal static void CheckFeet(Action<bool, string> check)
        {
            bool Has(CurveProjection2D result, double x, double y) =>
                result.Points.Any(p => GeometryMath2D.Distance(p, new XY(x, y)) < 1e-8);
            var line = new Line(XYZ.Zero, new XYZ(3, 4, 0));
            var id = Xform2D.Identity;
            var foot = CurveProjection2D.Project(line, id, new XY(0, 5), perpendicular: true);
            check(foot.Points.Count == 1 && Has(foot, 2.4, 3.2), "Orthogonal projection on diagonal");
            var outside = new XY(6, 8);
            check(Has(CurveProjection2D.Project(line, id, outside), 3, 4) &&
                CurveProjection2D.Project(line, id, outside, true).Points.Count == 0, "Extended segment accepted");
            var zero = new Line(XYZ.Zero, XYZ.Zero);
            check(Has(CurveProjection2D.Project(zero, id, outside), 0, 0) &&
                CurveProjection2D.Project(zero, id, outside, true).Points.Count == 0, "Zero-length normal");
            var arc = new Arc { Center = XYZ.Zero, Radius = 5, StartAngle = 1.5 * Math.PI, EndAngle = .5 * Math.PI };
            var left = new XY(-7, 0);
            var tied = CurveProjection2D.Project(arc, id, left);
            check(tied.Points.Count == 2 && Has(tied, 0, 5) && Has(tied, 0, -5), "Equal closest arc endpoints");
            var normal = CurveProjection2D.Project(arc, id, left, true);
            check(normal.Points.Count == 1 && Has(normal, 5, 0), "Arc normal outside angular span");
            var center = CurveProjection2D.Project(arc, id, XY.Zero);
            check(center.Continuum && center.Points.Count == 0 && Math.Abs(center.Distance - 5) < 1e-9,
                "Arc center must not select a unique point");
            var circle = new Circle { Radius = 5, Center = XYZ.Zero };
            var both = CurveProjection2D.Project(circle, id, new XY(9, 12), true);
            check(both.Points.Count == 2 && Has(both, 3, 4) && Has(both, -3, -4), "Both circle normals");
            var small = new Circle { Radius = .01 };
            check(CurveProjection2D.Project(small, id, new XY(0, 1), true, .1).Points.Count == 2,
                "Distance tie tolerance merged distinct normals on a small circle");
            var bulge = new Polyline2D(new[] { new Vertex2D(new XY(0, 0)) { Bulge = -1 },
                new Vertex2D(new XY(10, 0)) }, false);
            var mirrored = new Xform2D { M12 = -2, M21 = -2, Dx = 50, Dy = 100 };
            check(Has(CurveProjection2D.Project(bulge, mirrored, new XY(38, 90)), 40, 90), "Mirrored bulge");
            bool invalid = false;
            try { CurveProjection2D.Project(line, id, new XY(double.NaN, 0)); }
            catch (ArgumentException) { invalid = true; }
            check(invalid, "Invalid projection query accepted");
            // Each next foot is within tolerance of the previous one, but not of the first one.
            var zigzag = new LwPolyline();
            foreach (var p in new[] { new XY(-20, 10), new XY(9.94, 10), new XY(9.94, -9.88), new XY(-20, -9.88) })
                zigzag.Vertices.Add(new LwPolyline.Vertex(p));
            var close = CurveProjection2D.Project(zigzag, id, XY.Zero, tolerance: .1);
            check(close.Points.Count == 2 && Has(close, 9.94, 0) && Has(close, 0, -9.88),
                "Near ties drifted beyond tolerance of final minimum");
        }

        internal static void CheckAffine(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var block = new ACadSharp.Tables.BlockRecord("OVAL");
            doc.BlockRecords.Add(block);
            var circle = new Circle { Center = XYZ.Zero, Radius = 1 };
            block.Entities.Add(circle);
            var insert = new Insert(block) { XScale = -5, YScale = 2, Rotation = Math.PI / 2 };
            doc.ModelSpace.Entities.Add(insert);
            string path = Path.Combine(root, "ellipse_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var request = new JObject { ["file_path"] = path, ["center"] = new JArray(0, 0),
                ["radius"] = 1.9, ["type"] = "CIRCLE" };
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 0,
                "Interior of nonuniformly scaled circle treated as boundary");
            request["radius"] = 2;
            var hit = SpatialIndexer.QuerySpatial(request);
            check((int)hit["matched_count"] == 1 && Math.Abs((double)hit["items"][0]["distance"] - 2) < 1e-8,
                "Minor-axis contact lost");
            var xf = Xform2D.FromInsert(insert);
            var tied = CurveProjection2D.Project(circle, xf, XY.Zero);
            var normals = CurveProjection2D.Project(circle, xf, XY.Zero, true);
            check(!tied.Continuum && tied.Points.Count == 2 && normals.Points.Count == 4 &&
                tied.Points.All(p => Math.Abs(Math.Abs(p.X) - 2) < 1e-9), "Ellipse center normal count");
            check(CurveProjection2D.Project(circle, xf, XY.Zero, true, 0).Points.Count == 4,
                "Duplicate roots at affine projection chart boundaries");
            var native = new Ellipse { Center = XYZ.Zero, MajorAxisEndPoint = new XYZ(5, 0, 0),
                RadiusRatio = .4, StartParameter = 0, EndParameter = Math.PI * 2 };
            var cusp = CurveProjection2D.Project(native, Xform2D.Identity, new XY(4.2, 0), true);
            check(cusp.Points.Count == 2 && cusp.Points.All(p => Math.Abs(Math.Abs(p.X) - 5) < 1e-8),
                "Multiple normal at the evolute cusp");
            var oblique = new Ellipse { Center = new XYZ(100, -50, 0), MajorAxisEndPoint = new XYZ(3, 4, 0),
                RadiusRatio = .4, StartParameter = 0, EndParameter = Math.PI * 2 };
            var box = GeometryMath2D.ComputeEntityBounds(oblique, Xform2D.Identity);
            check(Math.Abs(box.MinX - 96.6) < 1e-9 && Math.Abs(box.MaxY + 50 - Math.Sqrt(17.44)) < 1e-9,
                "Exact extents of a rotated ellipse");
            var tangent = CurveProjection2D.Project(oblique, Xform2D.Identity, new XY(103, -46));
            check(tangent.Distance < 1e-9, "Point on major axis lost");
            var partial = new Arc { Center = XYZ.Zero, Radius = 1, StartAngle = 0, EndAngle = Math.PI / 2 };
            var rng = new Random(362);
            for (int i = 0; i < 64; i++)
            {
                xf = new Xform2D { M11 = -5, M12 = rng.NextDouble() * 3, M21 = rng.NextDouble(), M22 = 2,
                    Dx = 1e5, Dy = -1e5 };
                var q = new XY(xf.Dx + rng.NextDouble() * 16 - 8, xf.Dy + rng.NextDouble() * 16 - 8);
                var nearest = CurveProjection2D.Project(partial, xf, q);
                double sampled = double.PositiveInfinity;
                for (int j = 0; j <= 2048; j++)
                {
                    double a = Math.PI * .5 * j / 2048;
                    sampled = Math.Min(sampled, GeometryMath2D.Distance(q, xf.Apply(Math.Cos(a), Math.Sin(a))));
                }
                check(nearest.Distance <= sampled + 1e-8 && sampled - nearest.Distance < .003 &&
                    nearest.Points.Count != 0, $"Affine arc {i}: {nearest.Distance} vs {sampled}");
                foreach (var p in CurveProjection2D.Project(partial, xf, q, true).Points)
                {
                    check(xf.TryInvert(out var inv), "Unexpected singular test matrix");
                    var unit = inv.Apply(p);
                    double tx = -xf.M11 * unit.Y + xf.M12 * unit.X;
                    double ty = -xf.M21 * unit.Y + xf.M22 * unit.X;
                    check(unit.X >= -1e-8 && unit.Y >= -1e-8 &&
                        Math.Abs((q.X - p.X) * tx + (q.Y - p.Y) * ty) < 1e-7, "Non-normal affine foot");
                }
            }
        }

        internal static void CheckNearestSearch(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var anchor = new Circle { Center = XYZ.Zero, Radius = .1 };
            doc.ModelSpace.Entities.Add(anchor);
            for (int i = 0; i < 60; i++)
                doc.ModelSpace.Entities.Add(new Circle { Radius = 100 + i });
            var target = new ACadSharp.Tables.Layer("TARGET");
            doc.Layers.Add(target);
            for (int i = 30; i > 0; i--)
                doc.ModelSpace.Entities.Add(new Line(new XYZ(i, -1, 0), new XYZ(i, 1, 0)) { Layer = target });
            string path = Path.Combine(root, "nearest_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var request = new JObject { ["file_path"] = path, ["around_handle"] = DwgHelpers.FormatHandle(anchor.Handle),
                ["layers"] = new JArray("TARGET"), ["max_results"] = 10 };
            var nearest = SpatialIndexer.QuerySpatial(request);
            check((int)nearest["matched_count"] == 20 &&
                nearest["items"].Select(s => (int)s["distance"]).SequenceEqual(Enumerable.Range(1, 10)),
                $"Filtered nearest window: {(int)nearest["matched_count"]} hits");
            request["radius"] = .5;
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 0, "Sub-unit search radius enlarged");
            request["radius"] = 1;
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 1, "Radius boundary lost");
            foreach (var bad in new JToken[] { new JValue(-1), new JValue("bad"), new JValue(double.NaN) })
            {
                request["radius"] = bad;
                bool failed = false;
                try { SpatialIndexer.QuerySpatial(request); }
                catch (ArgumentException e) { failed = e.Message.Contains("radius"); }
                check(failed, "Invalid search radius accepted");
            }
        }

        internal static void CheckSpatial(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(new Line(new XYZ(-5, 4, 0), new XYZ(4, -5, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(2, 1, 0), new XYZ(4, 1, 0)));
            doc.ModelSpace.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 10 });
            doc.ModelSpace.Entities.Add(new Arc { Center = XYZ.Zero, Radius = 7, StartAngle = 0, EndAngle = Math.PI });
            var pl = new LwPolyline();
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(-3, 0)) { Bulge = 1 });
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(3, 0)));
            doc.ModelSpace.Entities.Add(pl);
            var path = Path.Combine(root, "projection_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var original = File.ReadAllBytes(path);
            var request = new JObject { ["file_path"] = path, ["op"] = "query_spatial", ["layout"] = "Model",
                ["center"] = new JArray(0, 0), ["radius"] = 1 };
            var near = SpatialIndexer.QuerySpatial(request);
            var items = (JArray)near["items"];
            check(items.Count == 1 && (string)items[0]["type"] == "LINE" && (double)items[0]["distance"] == .71,
                $"Expected one diagonal at .71, got {items.Count} items");
            request["radius"] = 10;
            var all = SpatialIndexer.QuerySpatial(request);
            var distances = all["items"].Select(it => (double)it["distance"]).ToArray();
            check(distances.SequenceEqual(new[] { .71, 2.24, 3, 7, 10 }), "Distances: " + string.Join(",", distances));
            request["bbox"] = new JArray(-.1, -.1, .1, .1);
            check((int)SpatialIndexer.QuerySpatial(request)["matched_count"] == 4, "Bounding box query changed");
            check(original.SequenceEqual(File.ReadAllBytes(path)), "Spatial query modified source");
            var distance = GeometryMath2D.DistancePointToSegment(new XY(2e-8, 1e-8), XY.Zero, new XY(4e-8, 0), out var foot);
            check(Math.Abs(distance - 1e-8) < 1e-18 && Math.Abs(foot.X - 2e-8) < 1e-18, "Short segment collapsed");
        }
    }
}
