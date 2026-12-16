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
            var bulge = new Polyline2D(new[] { new Vertex2D(new XY(0, 0)) { Bulge = -1 },
                new Vertex2D(new XY(10, 0)) }, false);
            var mirrored = new Xform2D { M12 = -2, M21 = -2, Dx = 50, Dy = 100 };
            check(Has(CurveProjection2D.Project(bulge, mirrored, new XY(38, 90)), 40, 90), "Mirrored bulge");
            bool invalid = false;
            try { CurveProjection2D.Project(line, id, new XY(double.NaN, 0)); }
            catch (ArgumentException) { invalid = true; }
            check(invalid, "Invalid projection query accepted");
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
