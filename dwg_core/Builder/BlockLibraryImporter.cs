using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Corporate DWG/DWT block & symbol library manager (Milestone 10):
    /// - extract_block_catalog: inspects any corporate .dwg/.dwt/.dxf template and lists all available
    ///   block definitions (UGO symbols, title blocks), their dimensions, and attribute tags.
    /// - ImportBlocksFromLibrary: clones corporate BlockRecords (with AttributeDefinitions & layers)
    ///   into a target CadDocument so build_drawing / modify_geometry can instantiate them by name!
    /// </summary>
    internal static class BlockLibraryImporter
    {
        public static JObject ExtractBlockCatalog(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string query = (req.Value<string>("query") ?? "").Trim();
            int maxBlocks = Math.Max(10, Math.Min(500, req.Value<int?>("max_blocks") ?? 150));

            if (string.IsNullOrEmpty(path) || !File.Exists(path))
                throw new FileNotFoundException("Файл шаблона/библиотеки DWG не найден.", path);

            var warnings = new List<string>();
            var doc = DwgHelpers.LoadDocument(path, warnings);

            var blocksArr = new JArray();
            foreach (var br in doc.BlockRecords)
            {
                if (br == null || string.IsNullOrWhiteSpace(br.Name)) continue;
                if (br.Name.StartsWith("*", StringComparison.OrdinalIgnoreCase)) continue;
                if (XrefResolver.IsXrefBlock(br)) continue;
                if (!string.IsNullOrEmpty(query) && br.Name.IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0)
                    continue;

                var b = Box2D.Empty;
                var attrs = new JArray();
                int entCount = 0;

                if (br.Entities != null)
                {
                    foreach (var ent in br.Entities)
                    {
                        if (ent == null || ent.IsInvisible) continue;
                        entCount++;
                        if (ent is AttributeDefinition ad)
                        {
                            attrs.Add(new JObject
                            {
                                ["tag"] = ad.Tag ?? "",
                                ["prompt"] = ad.Prompt ?? "",
                                ["default"] = ad.Value ?? "",
                                ["height"] = Math.Round(ad.Height, 2)
                            });
                        }
                        else
                        {
                            var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                            if (eb.IsValid) b.Include(eb);
                        }
                    }
                }

                if (entCount == 0) continue;

                bool isTitleBlock = attrs.Count >= 4 ||
                                    br.Name.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                    br.Name.IndexOf("Основн", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                    br.Name.IndexOf("Stamp", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                    br.Name.IndexOf("Title", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                    br.Name.IndexOf("Форм", StringComparison.OrdinalIgnoreCase) >= 0;

                blocksArr.Add(new JObject
                {
                    ["name"] = br.Name,
                    ["entities_count"] = entCount,
                    ["width"] = b.IsValid ? Math.Round(b.Width, 2) : 0.0,
                    ["height"] = b.IsValid ? Math.Round(b.Height, 2) : 0.0,
                    ["is_title_block"] = isTitleBlock,
                    ["attributes_count"] = attrs.Count,
                    ["attributes"] = attrs
                });

                if (blocksArr.Count >= maxBlocks) break;
            }

            var layersArr = new JArray(doc.Layers
                .Where(l => l != null && !string.IsNullOrWhiteSpace(l.Name))
                .Select(l => l.Name)
                .Take(120));

            return new JObject
            {
                ["engine"] = "AiDwgCore Corporate Block Library Catalog",
                ["file_path"] = path,
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["units"] = doc.Header.InsUnits.ToString(),
                ["blocks_count"] = blocksArr.Count,
                ["blocks"] = blocksArr,
                ["layers"] = layersArr,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        public static int ImportBlocksFromLibrary(
            CadDocument targetDoc,
            string libraryPath,
            HashSet<string> filterNames = null)
        {
            if (targetDoc == null || string.IsNullOrWhiteSpace(libraryPath) || !File.Exists(libraryPath))
                return 0;

            var warnings = new List<string>();
            var srcDoc = DwgHelpers.LoadDocument(libraryPath, warnings);
            var textStyle = GostStandards.EnsureGostTextStyle(targetDoc);

            // 1. Copy missing layers from corporate library
            var layerMap = new Dictionary<string, Layer>(StringComparer.OrdinalIgnoreCase);
            foreach (var sl in srcDoc.Layers)
            {
                if (sl == null || string.IsNullOrWhiteSpace(sl.Name)) continue;
                var existing = targetDoc.Layers.FirstOrDefault(l => l != null && l.Name.Equals(sl.Name, StringComparison.OrdinalIgnoreCase));
                if (existing == null)
                {
                    existing = new Layer(sl.Name)
                    {
                        Color = sl.Color,
                        LineWeight = sl.LineWeight,
                        IsOn = sl.IsOn,
                        PlotFlag = sl.PlotFlag
                    };
                    targetDoc.Layers.Add(existing);
                }
                layerMap[sl.Name] = existing;
            }

            // 2. Clone non-system BlockRecords into targetDoc
            int imported = 0;
            foreach (var sbr in srcDoc.BlockRecords)
            {
                if (sbr == null || string.IsNullOrWhiteSpace(sbr.Name)) continue;
                if (sbr.Name.StartsWith("*", StringComparison.OrdinalIgnoreCase)) continue;
                if (XrefResolver.IsXrefBlock(sbr)) continue;
                if (filterNames != null && filterNames.Count > 0 && !filterNames.Contains(sbr.Name))
                    continue;

                if (targetDoc.BlockRecords.Any(b => b != null && b.Name.Equals(sbr.Name, StringComparison.OrdinalIgnoreCase)))
                    continue;

                var dstBr = new BlockRecord(sbr.Name);
                if (sbr.BlockEntity != null && dstBr.BlockEntity != null)
                    dstBr.BlockEntity.BasePoint = sbr.BlockEntity.BasePoint;

                int copiedEnts = 0;
                if (sbr.Entities != null)
                {
                    foreach (var ent in sbr.Entities)
                    {
                        if (ent == null || ent is Viewport) continue;
                        try
                        {
                            if (ent.Clone() is Entity cl)
                            {
                                string ln = ent.Layer?.Name ?? "0";
                                cl.Layer = layerMap.TryGetValue(ln, out var ml) ? ml : targetDoc.Layers["0"];
                                if (cl is TextEntity te) te.Style = textStyle;
                                else if (cl is MText mt) mt.Style = textStyle;
                                dstBr.Entities.Add(cl);
                                copiedEnts++;
                            }
                        }
                        catch { }
                    }
                }

                if (copiedEnts > 0)
                {
                    targetDoc.BlockRecords.Add(dstBr);
                    imported++;
                }
            }

            return imported;
        }
    }
}
