using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Types.Units;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Scripting;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class CadSceneTests
    {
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
                    { ["type"] = "text", ["text"] = "A", ["height"] = 250 / mm }, scale);
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, new JObject
                    { ["type"] = "mtext", ["text"] = "B", ["paper_height_mm"] = 2.5 }, scale);
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.PaperSpace, new JObject
                    { ["type"] = "text", ["text"] = "C", ["paper_height_mm"] = 2.5 }, scale);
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
    }
}
