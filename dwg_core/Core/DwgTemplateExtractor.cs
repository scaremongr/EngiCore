using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Extracts a structured corporate CAD standard profile from 1..N reference DWG/DXF files:
    /// layers (ACI/RGB, linetype, lineweight, entity statistics & inferred role),
    /// text styles, dimension styles, title-block / frame definitions with attribute tag maps,
    /// and applied UGO symbol block catalog with bounds, base point, attributes, and boundary port candidates.
    /// Compatible with net48 and net8.0.
    /// </summary>
    internal static class DwgTemplateExtractor
    {
        private sealed class LayerStats
        {
            public string Name;
            public short Aci;
            public string RgbHex;
            public string LineType;
            public double LineWeightMm;
            public bool Plottable = true;
            public int TotalEntities;
            public int TextCount;
            public int DimCount;
            public int HatchCount;
            public int InsertCount;
            public int ViewportCount;
            public int CurveCount;
            public int SeenInFiles;
        }

        private sealed class BlockSummary
        {
            public string Name;
            public bool IsTitleBlock;
            public int EntityCount;
            public int InsertCount;
            public XY BasePoint;
            public Box2D Bounds = Box2D.Empty;
            public HashSet<string> AttrTags = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public Dictionary<string, string> SampleAttrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            public List<JObject> PortCandidates = new List<JObject>();
        }

        public static JObject ExtractTemplate(JObject req)
        {
            var filePaths = new List<string>();
            if (req["file_paths"] is JArray arr)
            {
                foreach (var t in arr)
                {
                    string p = (t?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(p)) filePaths.Add(p);
                }
            }
            string single = (req.Value<string>("file_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(single) && !filePaths.Contains(single, StringComparer.OrdinalIgnoreCase))
                filePaths.Add(single);

            if (filePaths.Count == 0)
                throw new ArgumentException("extract_template requires at least one file_path or file_paths entry.");

            var boundaryGuard = FileBoundaryGuard.FromRequest(req);
            var layersMap = new Dictionary<string, LayerStats>(StringComparer.OrdinalIgnoreCase);
            var textStylesMap = new Dictionary<string, JObject>(StringComparer.OrdinalIgnoreCase);
            var dimStylesMap = new Dictionary<string, JObject>(StringComparer.OrdinalIgnoreCase);
            var blocksMap = new Dictionary<string, BlockSummary>(StringComparer.OrdinalIgnoreCase);
            var warnings = new List<string>();
            var analyzedFiles = new JArray();

            foreach (string path in filePaths)
            {
                if (!boundaryGuard.IsReadAllowed(path, "", out string bErr))
                    throw new UnauthorizedAccessException(bErr);
                if (!File.Exists(path))
                    throw new FileNotFoundException($"Template DWG/DXF not found: {path}", path);

                var doc = DwgHelpers.LoadDocument(path, warnings, forMutation: false);
                analyzedFiles.Add(Path.GetFileName(path));

                // 1. Collect all declared layers
                foreach (var lyr in doc.Layers)
                {
                    if (lyr == null || string.IsNullOrWhiteSpace(lyr.Name)) continue;
                    if (!layersMap.TryGetValue(lyr.Name, out var ls))
                    {
                        ls = new LayerStats
                        {
                            Name = lyr.Name,
                            Aci = lyr.Color.Index,
                            RgbHex = FormatColorRgb(lyr.Color),
                            LineType = lyr.LineType?.Name ?? "Continuous",
                            LineWeightMm = LineWeightToMm(lyr.LineWeight),
                            Plottable = lyr.PlotFlag
                        };
                        layersMap[lyr.Name] = ls;
                    }
                    ls.SeenInFiles++;
                }

                // 2. Collect entity statistics across ModelSpace & all PaperSpace layouts
                var allContainers = new List<(BlockRecord blk, bool isPaper)> { (doc.ModelSpace, false) };
                foreach (var lay in DwgHelpers.GetLayouts(doc))
                {
                    if (lay.IsPaperSpace && lay.Block != null)
                        allContainers.Add((lay.Block, true));
                }

                var insertCounts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                var paperBlockNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                var attrSamplesByBlock = new Dictionary<string, Dictionary<string, string>>(StringComparer.OrdinalIgnoreCase);

                foreach (var (blk, isPaper) in allContainers)
                {
                    foreach (var ent in blk.Entities)
                    {
                        if (ent == null) continue;
                        string lName = ent.Layer?.Name ?? "0";
                        if (!layersMap.TryGetValue(lName, out var ls))
                        {
                            ls = new LayerStats { Name = lName, Aci = 7, RgbHex = "#FFFFFF", LineType = "Continuous", LineWeightMm = 0.25 };
                            layersMap[lName] = ls;
                        }
                        ls.TotalEntities++;
                        if (ent is TextEntity || ent is MText || ent is MultiLeader) ls.TextCount++;
                        else if (ent is Dimension) ls.DimCount++;
                        else if (ent is Hatch) ls.HatchCount++;
                        else if (ent is Viewport) ls.ViewportCount++;
                        else if (ent is Insert ins)
                        {
                            ls.InsertCount++;
                            string bName = ins.Block?.Name ?? "";
                            if (!string.IsNullOrEmpty(bName) && !bName.StartsWith("*"))
                            {
                                insertCounts[bName] = insertCounts.TryGetValue(bName, out int c) ? c + 1 : 1;
                                if (isPaper) paperBlockNames.Add(bName);
                                if (ins.Attributes != null && ins.Attributes.Count > 0)
                                {
                                    if (!attrSamplesByBlock.TryGetValue(bName, out var samp))
                                    {
                                        samp = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                                        attrSamplesByBlock[bName] = samp;
                                    }
                                    foreach (var a in ins.Attributes)
                                    {
                                        if (!string.IsNullOrWhiteSpace(a.Tag) && !samp.ContainsKey(a.Tag))
                                            samp[a.Tag] = (a.Value ?? "").Trim();
                                    }
                                }
                            }
                        }
                        else
                        {
                            ls.CurveCount++;
                        }
                    }
                }

                // 3. Collect text styles
                foreach (var ts in doc.TextStyles)
                {
                    if (ts == null || string.IsNullOrWhiteSpace(ts.Name)) continue;
                    if (!textStylesMap.ContainsKey(ts.Name))
                    {
                        textStylesMap[ts.Name] = new JObject
                        {
                            ["name"] = ts.Name,
                            ["font_file"] = ts.Filename ?? "",
                            ["big_font"] = ts.BigFontFilename ?? "",
                            ["height"] = Math.Round(ts.Height, 3),
                            ["width_factor"] = Math.Round(ts.Width, 3),
                            ["oblique_angle"] = Math.Round(ts.ObliqueAngle, 3)
                        };
                    }
                }

                // 4. Collect dimension styles
                foreach (var ds in doc.DimensionStyles)
                {
                    if (ds == null || string.IsNullOrWhiteSpace(ds.Name)) continue;
                    if (!dimStylesMap.ContainsKey(ds.Name))
                    {
                        dimStylesMap[ds.Name] = new JObject
                        {
                            ["name"] = ds.Name,
                            ["text_height"] = Math.Round(ds.TextHeight, 3),
                            ["arrow_size"] = Math.Round(ds.ArrowSize, 3),
                            ["scale_factor"] = Math.Round(ds.ScaleFactor, 3),
                            ["decimal_places"] = ds.DecimalPlaces,
                            ["text_style"] = ds.Style?.Name ?? ""
                        };
                    }
                }

                // 5. Inspect block definitions: separate title blocks/frames from applied UGO symbol blocks
                foreach (var br in doc.BlockRecords)
                {
                    if (br == null || string.IsNullOrWhiteSpace(br.Name)) continue;
                    if (br.Name.StartsWith("*")) continue;
                    if (br.Name.Equals("Model_Space", StringComparison.OrdinalIgnoreCase) ||
                        br.Name.Equals("Paper_Space", StringComparison.OrdinalIgnoreCase)) continue;

                    if (!blocksMap.TryGetValue(br.Name, out var bs))
                    {
                        bs = new BlockSummary
                        {
                            Name = br.Name,
                            BasePoint = br.BlockEntity != null
                                ? new XY(br.BlockEntity.BasePoint.X, br.BlockEntity.BasePoint.Y)
                                : new XY(0, 0)
                        };

                        var bounds = Box2D.Empty;
                        var lineEndpoints = new List<XY>();
                        foreach (var ent in br.Entities)
                        {
                            if (ent == null) continue;
                            bs.EntityCount++;
                            if (ent is AttributeDefinition ad && !string.IsNullOrWhiteSpace(ad.Tag))
                            {
                                bs.AttrTags.Add(ad.Tag.Trim());
                                continue;
                            }
                            var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                            if (eb.IsValid) bounds.Include(eb);
                            if (ent is Line ln)
                            {
                                lineEndpoints.Add(new XY(ln.StartPoint.X, ln.StartPoint.Y));
                                lineEndpoints.Add(new XY(ln.EndPoint.X, ln.EndPoint.Y));
                            }
                            else if (ent is LwPolyline pl && !pl.IsClosed && pl.Vertices.Count >= 2)
                            {
                                lineEndpoints.Add(pl.Vertices[0].Location);
                                lineEndpoints.Add(pl.Vertices[pl.Vertices.Count - 1].Location);
                            }
                        }
                        bs.Bounds = bounds;
                        bs.PortCandidates = DetectBoundaryPortCandidates(bounds, lineEndpoints);
                        blocksMap[br.Name] = bs;
                    }

                    if (insertCounts.TryGetValue(br.Name, out int ic))
                        bs.InsertCount += ic;
                    if (attrSamplesByBlock.TryGetValue(br.Name, out var sampMap))
                    {
                        foreach (var kv in sampMap)
                        {
                            bs.AttrTags.Add(kv.Key);
                            if (!bs.SampleAttrs.ContainsKey(kv.Key))
                                bs.SampleAttrs[kv.Key] = kv.Value;
                        }
                    }

                    bool isTitle = DrawingStandardProfile.IsTitleBlockName(br.Name)
                        || (paperBlockNames.Contains(br.Name) && bs.AttrTags.Count >= 3)
                        || (bs.Bounds.IsValid && bs.Bounds.Width >= 140.0 && bs.AttrTags.Count >= 3);
                    if (isTitle) bs.IsTitleBlock = true;
                }
            }

            // Build output JSON
            var layersArr = new JArray();
            foreach (var ls in layersMap.Values.OrderBy(l => l.Name, StringComparer.OrdinalIgnoreCase))
            {
                layersArr.Add(new JObject
                {
                    ["name"] = ls.Name,
                    ["color_aci"] = ls.Aci,
                    ["color_rgb"] = ls.RgbHex,
                    ["linetype"] = ls.LineType,
                    ["lineweight_mm"] = Math.Round(ls.LineWeightMm, 2),
                    ["plottable"] = ls.Plottable,
                    ["seen_in_files"] = ls.SeenInFiles,
                    ["entity_count"] = ls.TotalEntities,
                    ["inferred_role"] = InferLayerRole(ls),
                    ["entity_breakdown"] = new JObject
                    {
                        ["curves"] = ls.CurveCount,
                        ["texts"] = ls.TextCount,
                        ["dimensions"] = ls.DimCount,
                        ["hatches"] = ls.HatchCount,
                        ["inserts"] = ls.InsertCount,
                        ["viewports"] = ls.ViewportCount
                    }
                });
            }

            var titleBlocksArr = new JArray();
            var symbolBlocksArr = new JArray();
            foreach (var bs in blocksMap.Values.OrderBy(b => b.Name, StringComparer.OrdinalIgnoreCase))
            {
                var sampleObj = new JObject();
                foreach (var kv in bs.SampleAttrs) sampleObj[kv.Key] = kv.Value;
                var bJson = new JObject
                {
                    ["name"] = bs.Name,
                    ["entity_count"] = bs.EntityCount,
                    ["insert_count"] = bs.InsertCount,
                    ["base_point"] = new JArray(Math.Round(bs.BasePoint.X, 3), Math.Round(bs.BasePoint.Y, 3)),
                    ["width"] = bs.Bounds.IsValid ? Math.Round(bs.Bounds.Width, 3) : 0.0,
                    ["height"] = bs.Bounds.IsValid ? Math.Round(bs.Bounds.Height, 3) : 0.0,
                    ["bounds"] = bs.Bounds.IsValid
                        ? new JArray(Math.Round(bs.Bounds.MinX, 3), Math.Round(bs.Bounds.MinY, 3),
                                     Math.Round(bs.Bounds.MaxX, 3), Math.Round(bs.Bounds.MaxY, 3))
                        : new JArray(0, 0, 0, 0),
                    ["attribute_tags"] = new JArray(bs.AttrTags.OrderBy(t => t, StringComparer.OrdinalIgnoreCase)),
                    ["sample_attributes"] = sampleObj
                };
                if (bs.IsTitleBlock)
                {
                    titleBlocksArr.Add(bJson);
                }
                else
                {
                    bJson["port_candidates"] = new JArray(bs.PortCandidates);
                    symbolBlocksArr.Add(bJson);
                }
            }

            return new JObject
            {
                ["files_analyzed"] = analyzedFiles.Count,
                ["source_files"] = analyzedFiles,
                ["layers"] = layersArr,
                ["text_styles"] = new JArray(textStylesMap.Values),
                ["dim_styles"] = new JArray(dimStylesMap.Values),
                ["title_blocks"] = titleBlocksArr,
                ["symbol_blocks"] = symbolBlocksArr,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private static string InferLayerRole(LayerStats ls)
        {
            string low = (ls.Name ?? "").ToLowerInvariant();
            if (ls.ViewportCount > 0 || low.Contains("viewport") || low.Contains("видов")) return "viewport";
            if (DrawingStandardProfile.IsStampOrFrameLayer(ls.Name)) return "title_block";
            if (low.Contains("оси") || low.Contains("axis") || low.Contains("axes") || low.Contains("grid") ||
                (ls.LineType ?? "").IndexOf("CENTER", StringComparison.OrdinalIgnoreCase) >= 0) return "axes";
            if (ls.TotalEntities == 0) return "empty";
            if (ls.DimCount >= ls.TotalEntities * 0.5 || low.Contains("размер") || low.Contains("dim")) return "dimensions";
            if (ls.TextCount >= ls.TotalEntities * 0.5 || low.Contains("текст") || low.Contains("text") || low.Contains("anno")) return "text";
            if (ls.HatchCount >= ls.TotalEntities * 0.5 || low.Contains("штрих") || low.Contains("hatch")) return "hatch";
            if (ls.InsertCount >= ls.TotalEntities * 0.5 || low.Contains("оборуд") || low.Contains("equip") || low.Contains("ugo") || low.Contains("уго")) return "blocks";
            return "geometry";
        }

        private static List<JObject> DetectBoundaryPortCandidates(Box2D bounds, List<XY> endpoints)
        {
            var res = new List<JObject>();
            if (!bounds.IsValid) return res;

            double tol = Math.Max(0.25, Math.Max(bounds.Width, bounds.Height) * 0.04);
            var seen = new HashSet<string>();

            void AddPort(string name, string side, XY pt)
            {
                string key = $"{Math.Round(pt.X, 1)}|{Math.Round(pt.Y, 1)}";
                if (!seen.Add(key)) return;
                res.Add(new JObject
                {
                    ["name"] = name,
                    ["side"] = side,
                    ["x"] = Math.Round(pt.X, 3),
                    ["y"] = Math.Round(pt.Y, 3)
                });
            }

            int lIdx = 0, rIdx = 0, tIdx = 0, bIdx = 0;
            foreach (var p in endpoints)
            {
                if (Math.Abs(p.X - bounds.MinX) <= tol)
                    AddPort(lIdx++ == 0 ? "left" : $"left_{lIdx}", "left", p);
                else if (Math.Abs(p.X - bounds.MaxX) <= tol)
                    AddPort(rIdx++ == 0 ? "right" : $"right_{rIdx}", "right", p);
                else if (Math.Abs(p.Y - bounds.MaxY) <= tol)
                    AddPort(tIdx++ == 0 ? "top" : $"top_{tIdx}", "top", p);
                else if (Math.Abs(p.Y - bounds.MinY) <= tol)
                    AddPort(bIdx++ == 0 ? "bottom" : $"bottom_{bIdx}", "bottom", p);
            }

            if (res.Count == 0)
            {
                AddPort("left", "left", new XY(bounds.MinX, 0.5 * (bounds.MinY + bounds.MaxY)));
                AddPort("right", "right", new XY(bounds.MaxX, 0.5 * (bounds.MinY + bounds.MaxY)));
            }
            return res;
        }

        private static string FormatColorRgb(Color col)
        {
            if (col.IsTrueColor)
                return $"#{col.R:X2}{col.G:X2}{col.B:X2}";
            switch (col.Index)
            {
                case 1: return "#FF0000";
                case 2: return "#FFFF00";
                case 3: return "#00FF00";
                case 4: return "#00FFFF";
                case 5: return "#0000FF";
                case 6: return "#FF00FF";
                case 7: return "#FFFFFF";
                case 8: return "#808080";
                case 9: return "#C0C0C0";
                default: return $"ACI:{col.Index}";
            }
        }

        private static double LineWeightToMm(LineWeightType lw)
        {
            int raw = (int)lw;
            if (raw > 0 && raw <= 211) return raw / 100.0;
            return 0.25;
        }
    }
}
