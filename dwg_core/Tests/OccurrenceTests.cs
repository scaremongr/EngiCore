using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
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
