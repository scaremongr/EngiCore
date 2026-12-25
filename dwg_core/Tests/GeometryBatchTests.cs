using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class GeometryBatchTests
    {
        internal static void Run(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "batch_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "source.dwg");
            string existing = Path.Combine(dir, "existing.dwg");
            string output = Path.Combine(dir, "output.dwg");
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(new Line(XYZ.Zero, new XYZ(10, 0, 0)));
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            doc.ModelSpace.Entities.Add(new Circle { Radius = 7 });
            DwgHelpers.SaveDocument(doc, existing, overwriteExisting: false);
            byte[] original = File.ReadAllBytes(source), other = File.ReadAllBytes(existing);

            var cache = new DocumentSessionCache();
            var snapshot = cache.GetOrLoad(source, null);
            var line = snapshot.ModelSpace.Entities.OfType<Line>().Single();
            string handle = DwgHelpers.FormatHandle(line.Handle);
            JObject Move() => new JObject { ["action"] = "move", ["handle"] = handle, ["delta"] = new JArray(3, -4) };
            JObject Apply(string path, params JToken[] operations) =>
                Program.DispatchWithCache(new JObject
                {
                    ["op"] = "modify_geometry", ["file_path"] = source, ["output_path"] = path,
                    ["overwrite_existing"] = false, ["operations"] = new JArray(operations)
                }, cache);

            void Reject(string path, string expected, params JToken[] operations)
            {
                int hits = cache.CacheHits, misses = cache.CacheMisses;
                string error = null;
                try { Apply(path, operations); }
                catch (ArgumentException ex) { error = ex.Message; }
                int index = operations.Length - 1;
                check(error != null && error.Contains($"operations[{index}]") && error.Contains(expected),
                    $"operations[{index}] expected '{expected}', got '{error ?? "accepted"}', output={File.Exists(output)}");
                check(!File.Exists(output) && original.SequenceEqual(File.ReadAllBytes(source)) &&
                    other.SequenceEqual(File.ReadAllBytes(existing)), "Rejected batch changed DWG files");
                check(cache.CacheHits == hits && cache.CacheMisses == misses && cache.Count == 1 &&
                    ReferenceEquals(snapshot, cache.GetOrLoad(source, null)) && line.StartPoint.X == 0,
                    "Rejected batch accessed or changed cached drawing");
            }

            var unknown = new JObject { ["action"] = "unknown_edit" };
            Reject(output, "unknown_edit", unknown);
            Reject(output, "unknown_edit", Move(), unknown);
            Reject(source, "unknown_edit", Move(), unknown);
            Reject(existing, "unknown_edit", Move(), unknown);
            Reject(output, "action", Move(), new JObject());
            Reject(output, "action", Move(), new JObject { ["action"] = " " });
            Reject(output, "action", Move(), new JObject { ["action"] = new JArray() });
            Reject(output, "action", Move(), JValue.CreateNull());
            Reject(output, "action", Move(), new JValue(42));
            Reject(output, "unknown_edit", Move(), new JObject { ["op:"] = "unknown_edit" });
            Reject(output, "action", Move(), new JObject { ["action"] = "move", ["action:"] = "erase" });
            Reject(output, "handles", Move(), new JObject { ["action"] = "erase",
                ["handles"] = new JArray(handle), ["handles ["] = new JArray("bad") });
            var caps = Program.DispatchWithCache(new JObject { ["op"] = "capabilities" }, cache);
            var actions = caps["modify_actions"].Values<string>().ToArray();
            check(actions.Length == 47 && actions.Distinct(StringComparer.OrdinalIgnoreCase).Count() == 47 &&
                actions.Contains("translate") && actions.Contains("script") &&
                actions.Contains("explode") && actions.Contains("burst") && actions.Contains("join") &&
                actions.Contains("fillet") && actions.Contains("chamfer") && actions.Contains("trim") &&
                actions.Contains("extend") && actions.Contains("align") && actions.Contains("pedit_join") &&
                actions.Contains("insert_vertex") && actions.Contains("move_vertex") && actions.Contains("delete_vertex") &&
                actions.Contains("set_bulge") && actions.Contains("break") && actions.Contains("boolean_contours") &&
                actions.Contains("edit_data_table"),
                "F05 CAD action compatibility");

            // A broken restriction must not turn a targeted delete into a whole-layer delete.
            var delete = new JObject { ["action"] = "erase", ["filter_layer"] = "0" };
            foreach (var bad in new JToken[] { new JValue("ZZ"), new JArray(), new JArray(handle, "?"), JValue.CreateNull() })
            {
                delete["handles"] = bad;
                Reject(output, "handles", Move(), delete);
            }
            delete.Remove("handles");
            delete["handle"] = "#?";
            Reject(output, "handle", delete);
            delete.Remove("handle");
            delete["target_handles"] = "0x" + handle + ",oops";
            Reject(output, "target_handles", delete);
            delete.Remove("target_handles");
            delete["filter_bbox"] = new JArray(0, 0, 20);
            Reject(output, "filter_bbox", delete);
            delete["filter_bbox"] = new JArray("invalid", 0, 20, 20);
            Reject(output, "filter_bbox", delete);
            delete["filter_bbox"] = new JArray(0, 0, double.PositiveInfinity, 20);
            Reject(output, "filter_bbox", delete);

            var clip = JObject.Parse(@"{'action':'trim_to_polygon','select_all':true,'polygon':[[1,0],[2,0],[3,0]]}");
            Reject(output, "polygon", Move(), clip);
            clip["polygon"] = JArray.Parse("[[0,0],[10,0],[null,2]]");
            Reject(output, "polygon", Move(), clip);
            clip["polygon"] = JArray.Parse("[[0,0],[10,0],[10,2]]");
            clip["mode"] = "outsdie";
            Reject(output, "mode", Move(), clip);

            foreach (var bad in new[]
            {
                ("factor", "{'action':'scale','factor':-2}"),
                ("factor", "{'action':'scale','factor':0.00001}"),
                ("angle", "{'action':'rotate','angle':'NaN'}"),
                ("delta", "{'action':'translate','delta':[1,'bad']}"),
                ("dy", "{'action':'move','dx':3,'dy':'Infinity'}"),
                ("window", "{'action':'stretch','window':[0,0,10,null],'dx':2}"),
                ("distance", "{'action':'offset','distance':'Infinity'}"),
                ("vertices", "{'action':'offset','vertices':[[0,1],{}],'distance':1}"),
                ("p2", "{'action':'mirror','p1':[1,1],'p2':[1,1]}"),
                ("deltas", "{'action':'copy','deltas':[[1,2],[null,3]]}"),
                ("properties", "{'action':'match_properties','source_handle':'47','properties':'color'}")
            })
            {
                var malformed = JObject.Parse(bad.Item2);
                malformed["handle"] = handle;
                Reject(output, bad.Item1, Move(), malformed);
            }

            var empty = Apply(output, new JObject { ["action"] = "add", ["entities"] = new JArray() });
            check(empty.Value<bool>("no_effective_changes") && !empty.Value<bool>("saved") && !File.Exists(output),
                "Empty add should not create output");
            var alias = new JObject { ["op:"] = " TRANSLATE ", ["handles ["] = new JArray(handle),
                ["offset"] = new JObject { ["X"] = 2 } };
            var result = Apply(output, Move(), alias);
            var moved = DwgHelpers.LoadDocumentFromDisk(output, null).ModelSpace.Entities.OfType<Line>().Single();
            check(result.Value<bool>("saved") && result.Value<int>("transformed_count") == 2 &&
                moved.StartPoint.X == 5 && moved.StartPoint.Y == -4 && moved.EndPoint.X == 15 && moved.EndPoint.Y == -4,
                "Move and normalized translate alias did not round-trip");
            check(original.SequenceEqual(File.ReadAllBytes(source)) && other.SequenceEqual(File.ReadAllBytes(existing)) &&
                line.StartPoint.X == 0, "Successful edit changed source, existing DWG or cached scene");
        }
    }
}
