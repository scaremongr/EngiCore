using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class GeometryEditTests
    {
        internal static void CheckContourSafety(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "contours_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "source.dwg");
            var doc = new CadDocument();
            var square = new LwPolyline { IsClosed = true };
            foreach (var point in PolygonBoolean2D.RectPoly(0, 0, 10, 10))
                square.Vertices.Add(new LwPolyline.Vertex(point));
            doc.ModelSpace.Entities.Add(square);
            var arc = new LwPolyline();
            arc.Vertices.Add(new LwPolyline.Vertex(new XY(0, 20)) { Bulge = 0.25 });
            arc.Vertices.Add(new LwPolyline.Vertex(new XY(10, 20)));
            doc.ModelSpace.Entities.Add(arc);
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            var before = File.ReadAllBytes(source);
            var failures = new System.Collections.Generic.List<string>();
            void Reject(string reason, string json)
            {
                string output = Path.Combine(dir, reason + ".dwg");
                try
                {
                    DwgGeometryModifier.ModifyGeometry(new JObject
                    {
                        ["file_path"] = source, ["output_path"] = output, ["overwrite_existing"] = false,
                        ["operations"] = new JArray(JObject.Parse(json))
                    });
                    failures.Add(reason);
                }
                catch (ArgumentException ex)
                {
                    check(ex.Message.Contains("operations[0]") && !File.Exists(output), "Unsafe rejection: " + ex.Message);
                }
            }
            Reject("hole", @"{'action':'clip','mode':'outside','filter_bbox':[0,0,10,10],
                'polygon':[[2,2],[8,2],[8,8],[2,8]]}");
            Reject("clip_arc", @"{'action':'clip','filter_bbox':[0,15,10,21],
                'polygon':[[2,16],[8,16],[8,21],[2,21]]}");
            Reject("offset_arc", @"{'action':'offset','distance':1,'filter_bbox':[0,15,10,21],'keep_original':false}");
            Reject("clip_self_bowtie", @"{'action':'clip','filter_bbox':[0,0,10,10],
                'polygon':[[0,0],[10,10],[10,0],[0,4]]}");
            Reject("clip_self_pinch", @"{'action':'clip','filter_bbox':[0,0,10,10],
                'polygon':[[0,0],[10,0],[5,0],[10,5],[0,5]]}");
            Reject("stretch_self_bowtie", @"{'action':'stretch',
                'polygon':[[0,0],[10,10],[10,0],[0,4]],'dx':1,'dy':0}");
            string mixedOut = Path.Combine(dir, "mixed_self.dwg");
            bool mixedRejected = false;
            try
            {
                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = source, ["output_path"] = mixedOut, ["overwrite_existing"] = false,
                    ["operations"] = new JArray(
                        JObject.Parse(@"{'action':'move','filter_bbox':[0,0,10,10],'dx':1}"),
                        JObject.Parse(@"{'action':'clip','filter_bbox':[0,0,10,10],'polygon':[[0,0],[10,10],[10,0],[0,4]]}"))
                });
            }
            catch (ArgumentException ex) { mixedRejected = ex.Message.Contains("operations[1]") && !File.Exists(mixedOut); }
            check(mixedRejected, "Mixed batch with self-intersecting clip polygon was not rejected at operations[1]");
            check(failures.Count == 0 && before.SequenceEqual(File.ReadAllBytes(source)),
                "Lossy contour edits accepted: " + string.Join(", ", failures));
            foreach (bool reverse in new[] { false, true })
            {
                var points = PolygonBoolean2D.RectPoly(0, 0, 10, 10);
                if (reverse) points.Reverse();
                check(DwgGeometryModifier.OffsetPolyline2D(points, true, -6) == null &&
                    DwgGeometryModifier.OffsetPolyline2D(points, true, 6, new XY(5, 5)) == null,
                    "Collapsed inner square reappeared with reversed edges");
            }
        }

        internal static void CheckTitleBlock(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "sheet_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "source.dwg"), output = Path.Combine(dir, "revision.dwg");
            var doc = new CadDocument();
            PrimitiveBuilder.BuildCustomBlockDefinition(doc, JObject.Parse(@"{
                'name':'STAMP','attributes':[{'tag':'REV','default':'A'},{'tag':'CODE','default':'123','pos':[12,0]}]
            }"), 1);
            foreach (var block in new[] { doc.ModelSpace, doc.PaperSpace })
                block.Entities.Add(PrimitiveBuilder.BuildInsert(doc, JObject.Parse(@"{
                    'block':'STAMP','pos':[5,10],'attributes':{'REV':'A','CODE':'123'}}"), 1));
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            var original = File.ReadAllBytes(source);
            JObject Inspect(string file, string revision)
            {
                var inspect = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = file });
                var rows = (JArray)inspect["block_inserts"];
                check(inspect["completeness"].Value<bool>("complete") && rows.Count == 2 &&
                    rows.All(i => i.Value<string>("name") == "STAMP" && i.Value<double>("x") == 5 &&
                        i.Value<double>("y") == 10 && (string)i["attributes"]["CODE"] == "123" &&
                        (string)i["attributes"]["REV"] == (i.Value<bool>("is_paper_space") ? revision : "A")),
                    $"Unexpected title block change: {rows}");
                return (JObject)rows.Single(i => i.Value<bool>("is_paper_space"));
            }
            JObject Apply(string file, string destination, params JObject[] operations) =>
                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = file, ["output_path"] = destination, ["overwrite_existing"] = false,
                    ["operations"] = new JArray(operations)
                });
            JObject Update(JObject stamp) => new JObject
            {
                ["action"] = "set_properties", ["handle"] = stamp["handle"], ["layout"] = stamp["layout"],
                ["attributes"] = new JObject { ["REV"] = "B" }
            };
            var edit = Update(Inspect(source, "A"));
            string bad = Path.Combine(dir, "wrong.dwg");
            bool rejected = false;
            try
            {
                Apply(source, bad, edit, JObject.Parse(@"{
                    'action':'add','layout':'NO_SUCH_SHEET','type':'circle','center':[1,1],'radius':5}"));
            }
            catch (ArgumentException ex) { rejected = ex.Message.Contains("operations[1]") && ex.Message.Contains("NO_SUCH_SHEET"); }
            check(rejected && !File.Exists(bad), "Unknown sheet fell back to Model and published a partial edit");
            var changed = Apply(source, output, edit);
            var updated = Inspect(output, "B");
            var repeated = Apply(output, bad, Update(updated));
            check(changed.Value<int>("properties_changed_count") == 1 && repeated.Value<bool>("no_effective_changes") &&
                !File.Exists(bad) && original.SequenceEqual(File.ReadAllBytes(source)), "Title block repeat or source safety failed");
        }

        internal static void CheckXrefs(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "xref_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "host.dwg"), child = Path.Combine(dir, "child.dwg");
            string attached = Path.Combine(dir, "attached.dwg"), detached = Path.Combine(dir, "detached.dwg");
            var doc = new CadDocument();
            var local = new ACadSharp.Tables.BlockRecord("LOCAL");
            local.Entities.Add(new Circle { Radius = 4 });
            doc.BlockRecords.Add(local);
            doc.ModelSpace.Entities.Add(new Insert(local));
            doc.PaperSpace.Entities.Add(new Insert(local));
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            var external = new CadDocument();
            external.ModelSpace.Entities.Add(new Line(XYZ.Zero, new XYZ(50, 0, 0)));
            DwgHelpers.SaveDocument(external, child, overwriteExisting: false);
            byte[] before = File.ReadAllBytes(source), childBefore = File.ReadAllBytes(child);
            JObject Apply(string input, string output, params JObject[] ops) =>
                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = input, ["output_path"] = output,
                    ["overwrite_existing"] = false, ["operations"] = new JArray(ops)
                });

            bool rejected = false;
            try
            {
                Apply(source, attached, JObject.Parse(@"{'action':'detach_xref','name':'local'}"));
            }
            catch (ArgumentException ex) { rejected = ex.Message.Contains("detach_xref"); }
            check(rejected && !File.Exists(attached), "detach_xref accepted a local block");

            var attach = new JObject { ["action"] = "attach_xref", ["file_path"] = child,
                ["name"] = "BASE", ["relative_path"] = false };
            var reserved = new ACadSharp.Tables.BlockRecord("BASE");
            doc.BlockRecords.Add(reserved);
            var renamed = XrefManager.AttachXref(doc, doc.ModelSpace, attach, source);
            check(!XrefResolver.IsXrefBlock(reserved) && renamed.Block.Name == "BASE_XREF_1",
                "XRef attachment overwrote an empty local definition");
            var r = Apply(source, attached, attach, new JObject { ["action"] = "fix_xref_paths" });
            var linked = DwgHelpers.LoadDocumentFromDisk(attached, null);
            var xref = linked.BlockRecords.Single(b => b.Name == "BASE");
            check(r.Value<int>("properties_changed_count") == 1 && XrefResolver.IsXrefBlock(xref) &&
                !Path.IsPathRooted(xref.BlockEntity.XRefPath), "Missing relative attachment");
            var result = Apply(attached, detached, JObject.Parse(@"{'action':'detach_xref','xref_name':'base'}"));
            var after = DwgHelpers.LoadDocumentFromDisk(detached, null);
            var inspect = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = detached });
            var inserts = (JArray)inspect["block_inserts"];
            check(DwgInsertContract.ValidateInspectResult(inspect, out string error) &&
                inspect["completeness"].Value<bool>("complete") && inserts.Count == 2 &&
                inserts.All(i => i.Value<string>("name") == "LOCAL") &&
                inserts.Select(i => i.Value<string>("space")).Distinct().Count() == 2 &&
                result.Value<int>("deleted_count") == 1 && !after.BlockRecords.Any(b => b.Name == "BASE") &&
                before.SequenceEqual(File.ReadAllBytes(source)) && childBefore.SequenceEqual(File.ReadAllBytes(child)),
                $"XRef detach or B01 insert preservation failed: {error}");
        }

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
            var arcHandle = DwgHelpers.FormatHandle(DwgHelpers.LoadDocumentFromDisk(source, null)
                .ModelSpace.Entities.OfType<Arc>().Single().Handle);
            var repeat = Apply(JObject.Parse(@"{'action':'set_properties','filter_type':'ARC','color':3}"),
                new JObject { ["action"] = "clone_style", ["from_handle"] = arcHandle,
                    ["filter_type"] = "LINE", ["properties"] = new JArray("layer") });
            check(repeat.Value<bool>("no_effective_changes") && !File.Exists(output),
                "Reapplying the same color and layer wrote a new DWG");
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

            output = Path.Combine(dir, "style.dwg");
            var changed = Apply(new JObject { ["action"] = "match_properties", ["source_handle"] = arcHandle,
                    ["filter_type"] = "LINE", ["properties"] = new JArray("color") },
                JObject.Parse(@"{'action':'change_properties','filter_type':'ARC','color':5}"));
            var styled = DwgHelpers.LoadDocumentFromDisk(output, null).ModelSpace.Entities;
            check(changed.Value<int>("properties_changed_count") == 2 && styled.OfType<Arc>().Single().Color.Index == 5 &&
                styled.OfType<Line>().Single().Color.Index == 3, "Property changes did not round-trip");
        }
    }
}
