using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class GeometryEditTests
    {
        internal static void Run(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "edits_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "source.dwg");
            string output = Path.Combine(dir, "result.dwg");
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(new Arc
            {
                Center = new XYZ(50, 20, 4), Radius = 8, StartAngle = 1.5 * Math.PI, EndAngle = 0.5 * Math.PI,
                Color = new Color(3)
            });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, -5), new XYZ(10, 0, 15)));
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] original = File.ReadAllBytes(source);
            JObject Apply(params JObject[] actions) => DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = source, ["output_path"] = output, ["overwrite_existing"] = false,
                ["operations"] = new JArray(actions)
            });

            var offset = JObject.Parse(@"{'action':'offset','filter_type':'ARC','distance':2,'keep_original':false}");
            var impossible = (JObject)offset.DeepClone();
            impossible["distance"] = -8;
            var skipped = Apply(impossible);
            check(skipped.Value<bool>("no_effective_changes") && skipped["builder_warnings"]?.HasValues == true &&
                !File.Exists(output), "A collapsed arc offset must preserve its source and explain why");
            var unchanged = Apply(
                JObject.Parse(@"{'action':'rotate','filter_type':'ARC','angle_deg':360}"),
                JObject.Parse(@"{'action':'scale','filter_type':'LINE','factor':1}"));
            check(!unchanged.Value<bool>("saved") && unchanged.Value<bool>("no_effective_changes") &&
                !File.Exists(output), "Identity transforms wrote a new DWG");
            var clip = JObject.Parse(@"{'action':'clip','filter_type':'LINE','mode':'outside',
                'boundary':[[2,-1],[8,-1],[8,1],[2,1]]}");
            var result = Apply(offset, clip);
            var entities = DwgHelpers.LoadDocumentFromDisk(output, null).ModelSpace.Entities;
            var arc = entities.OfType<Arc>().SingleOrDefault();
            var lines = entities.OfType<Line>().OrderBy(l => l.StartPoint.X).ToList();
            bool Near(double a, double b) => Math.Abs(a - b) < 1e-8;
            bool arcOk = arc != null && Near(arc.Radius, 10) && Near(arc.Center.Z, 4) &&
                Near(arc.StartAngle, 1.5 * Math.PI) && Near(arc.EndAngle, 0.5 * Math.PI) && arc.Color.Index == 3;
            bool zOk = lines.Count == 2 && Near(lines[0].StartPoint.Z, -5) && Near(lines[0].EndPoint.X, 2) &&
                Near(lines[0].EndPoint.Z, -1) && Near(lines[1].StartPoint.X, 8) &&
                Near(lines[1].StartPoint.Z, 11) && Near(lines[1].EndPoint.Z, 15);
            check(arcOk && zOk, $"Offset arc preserved={arcOk}, clipped line Z interpolated={zOk}");
            check(result.Value<int>("added_count") == 3 && result.Value<int>("deleted_count") == 2 &&
                entities.Count == 3 && original.SequenceEqual(File.ReadAllBytes(source)), "Unexpected offset/clip effects");
        }
    }
}
