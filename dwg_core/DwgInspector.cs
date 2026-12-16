using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore
{
    internal static class DwgInspector
    {
        public static JObject Inspect(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var filterLayout = (req.Value<string>("layout") ?? "").Trim();
            var filterLayer = (req.Value<string>("layer") ?? "").Trim();
            var filterQuery = (req.Value<string>("query") ?? "").Trim();
            int maxTexts = Math.Max(20, Math.Min(1000, req.Value<int?>("max_texts") ?? 250));
            int maxBlocks = Math.Max(20, Math.Min(500, req.Value<int?>("max_blocks") ?? 200));
            bool includeQuantities = req.Value<bool?>("include_quantities") ?? true;

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var proxies = DwgHelpers.DetectProxies(doc);
            var layouts = DwgHelpers.GetLayouts(doc);

            // Entity count & length/area metrics per layer
            var layerEntityCounts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var layerLengths = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
            var layerAreas = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);

            var layoutsJson = new JArray();
            var blockCounts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var blockSampleAttrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var attributedBlocks = new JArray();
            var textsArr = new JArray();
            var mleadersArr = new JArray();
            var tablesArr = new JArray();
            var overriddenDimsArr = new JArray();

            int totalEntities = 0;
            int totalTexts = 0;
            int totalDims = 0;
            int totalInserts = 0;
            int totalTables = 0;
            int totalMLeaders = 0;

            bool MatchesQuery(string s)
            {
                return string.IsNullOrEmpty(filterQuery) ||
                       (!string.IsNullOrEmpty(s) && s.IndexOf(filterQuery, StringComparison.OrdinalIgnoreCase) >= 0);
            }

            foreach (var lay in layouts)
            {
                if (!string.IsNullOrEmpty(filterLayout) &&
                    !lay.Name.Equals(filterLayout, StringComparison.OrdinalIgnoreCase))
                    continue;

                int layEntities = 0;
                int layBlocks = 0;
                int layTexts = 0;

                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null) continue;
                    string layerName = ent.Layer?.Name ?? "0";
                    if (!string.IsNullOrEmpty(filterLayer) &&
                        layerName.IndexOf(filterLayer, StringComparison.OrdinalIgnoreCase) < 0)
                        continue;

                    totalEntities++;
                    layEntities++;
                    layerEntityCounts[layerName] = layerEntityCounts.TryGetValue(layerName, out var c) ? c + 1 : 1;

                    if (ent is TableEntity tbl)
                    {
                        totalTables++;
                        if (tablesArr.Count < 40)
                        {
                            var extractedRows = DwgHelpers.ExtractTableContent(tbl, 60, out string tblTitle);
                            var rowsOut = new JArray();
                            int maxCols = tbl.Columns?.Count ?? 0;
                            foreach (var rList in extractedRows)
                            {
                                if (rList.Count > maxCols) maxCols = rList.Count;
                                var rowCells = new JArray();
                                foreach (var cellTxt in rList)
                                    rowCells.Add(cellTxt);
                                rowsOut.Add(rowCells);
                            }
                            var tblJson = new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(tbl.Handle),
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["row_count"] = Math.Max(tbl.Rows?.Count ?? 0, extractedRows.Count),
                                ["col_count"] = maxCols,
                                ["rows"] = rowsOut
                            };
                            if (!string.IsNullOrEmpty(tblTitle))
                                tblJson["title"] = tblTitle;
                            tablesArr.Add(tblJson);
                        }
                    }
                    else if (ent is Insert ins)
                    {
                        totalInserts++;
                        layBlocks++;
                        string bName = ins.Block?.Name ?? "<unnamed>";
                        if (bName.StartsWith("*")) continue; // skip anonymous internal blocks like *D1, *U1 unless attributed

                        string key = $"{bName} | {layerName}";
                        blockCounts[key] = blockCounts.TryGetValue(key, out var bc) ? bc + 1 : 1;

                        if (ins.Attributes != null && ins.Attributes.Count > 0)
                        {
                            var attrMap = new JObject();
                            var attrHandles = new JObject();
                            var samplePairs = new List<string>();
                            bool queryHit = MatchesQuery(bName);

                            foreach (var att in ins.Attributes)
                            {
                                if (att == null) continue;
                                var tag = att.Tag ?? "";
                                var val = (att.Value ?? "").Trim();
                                attrMap[tag] = val;
                                attrHandles[tag] = DwgHelpers.FormatHandle(att.Handle);
                                if (!string.IsNullOrEmpty(val))
                                    samplePairs.Add($"{tag}={val}");
                                if (!queryHit && (MatchesQuery(tag) || MatchesQuery(val)))
                                    queryHit = true;
                            }

                            if (samplePairs.Count > 0 && !blockSampleAttrs.ContainsKey(key))
                                blockSampleAttrs[key] = string.Join("; ", samplePairs.Take(8));

                            if (queryHit && attributedBlocks.Count < maxBlocks)
                            {
                                attributedBlocks.Add(new JObject
                                {
                                    ["handle"] = DwgHelpers.FormatHandle(ins.Handle),
                                    ["block_name"] = bName,
                                    ["layout"] = lay.Name,
                                    ["layer"] = layerName,
                                    ["x"] = Math.Round(ins.InsertPoint.X, 2),
                                    ["y"] = Math.Round(ins.InsertPoint.Y, 2),
                                    ["attributes"] = attrMap,
                                    ["attribute_handles"] = attrHandles
                                });
                            }
                        }
                    }
                    else if (ent is MText mt)
                    {
                        totalTexts++;
                        layTexts++;
                        var txt = DwgHelpers.GetMTextPlain(mt);
                        if (!string.IsNullOrWhiteSpace(txt) && MatchesQuery(txt) && textsArr.Count < maxTexts)
                        {
                            textsArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(mt.Handle),
                                ["type"] = "MTEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["height"] = Math.Round(mt.Height, 2),
                                ["text"] = txt
                            });
                        }
                    }
                    else if (ent is TextEntity te)
                    {
                        totalTexts++;
                        layTexts++;
                        var txt = (te.Value ?? "").Trim();
                        if (!string.IsNullOrWhiteSpace(txt) && MatchesQuery(txt) && textsArr.Count < maxTexts)
                        {
                            textsArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(te.Handle),
                                ["type"] = "TEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["height"] = Math.Round(te.Height, 2),
                                ["text"] = txt
                            });
                        }
                    }
                    else if (ent is MultiLeader ml)
                    {
                        totalMLeaders++;
                        var txt = DwgHelpers.CleanMText(ml.ContextData?.TextLabel ?? "");
                        if (!string.IsNullOrWhiteSpace(txt) && MatchesQuery(txt) && mleadersArr.Count < 150)
                        {
                            mleadersArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(ml.Handle),
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["text"] = txt
                            });
                        }
                    }
                    else if (ent is Dimension dim)
                    {
                        totalDims++;
                        if (DwgHelpers.IsDimensionOverriddenMismatch(dim, out var ovTxt, out var parsedOv) &&
                            overriddenDimsArr.Count < 80)
                        {
                            overriddenDimsArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(dim.Handle),
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["measured_value"] = Math.Round(dim.Measurement, 3),
                                ["override_text"] = ovTxt,
                                ["override_numeric"] = Math.Round(parsedOv, 3)
                            });
                        }
                    }

                    // Geometry quantities (lengths and areas by layer)
                    if (includeQuantities && !lay.IsPaperSpace)
                    {
                        double addLen = 0;
                        double addArea = 0;
                        if (ent is Line ln)
                        {
                            var dx = ln.EndPoint.X - ln.StartPoint.X;
                            var dy = ln.EndPoint.Y - ln.StartPoint.Y;
                            var dz = ln.EndPoint.Z - ln.StartPoint.Z;
                            addLen = Math.Sqrt(dx * dx + dy * dy + dz * dz);
                        }
                        else if (ent is LwPolyline lwp)
                        {
                            addLen = DwgHelpers.ComputeLwPolylineLength(lwp);
                            addArea = DwgHelpers.ComputeLwPolylineArea(lwp);
                        }
                        else if (ent is Polyline2D p2)
                        {
                            addLen = DwgHelpers.ComputePolyline2DLength(p2);
                            addArea = DwgHelpers.ComputePolyline2DArea(p2);
                        }
                        else if (ent is Arc arc)
                        {
                            double sweep = arc.EndAngle - arc.StartAngle;
                            if (sweep <= 0) sweep += 2.0 * Math.PI;
                            addLen = arc.Radius * sweep;
                        }
                        else if (ent is Circle cir)
                        {
                            addLen = 2.0 * Math.PI * cir.Radius;
                            addArea = Math.PI * cir.Radius * cir.Radius;
                        }

                        if (addLen > 0)
                            layerLengths[layerName] = layerLengths.TryGetValue(layerName, out var lv) ? lv + addLen : addLen;
                        if (addArea > 0)
                            layerAreas[layerName] = layerAreas.TryGetValue(layerName, out var av) ? av + addArea : addArea;
                    }
                }

                layoutsJson.Add(new JObject
                {
                    ["name"] = lay.Name,
                    ["is_paper_space"] = lay.IsPaperSpace,
                    ["entity_count"] = layEntities,
                    ["block_count"] = layBlocks,
                    ["text_count"] = layTexts
                });
            }

            // Layers summary
            var layersArr = new JArray();
            foreach (var lyr in doc.Layers.OrderBy(l => l.Name))
            {
                if (lyr == null) continue;
                layerEntityCounts.TryGetValue(lyr.Name, out int ec);
                layerLengths.TryGetValue(lyr.Name, out double len);
                layerAreas.TryGetValue(lyr.Name, out double area);
                var obj = new JObject
                {
                    ["name"] = lyr.Name,
                    ["is_on"] = lyr.IsOn,
                    ["is_frozen"] = lyr.Flags.HasFlag(LayerFlags.Frozen),
                    ["is_locked"] = lyr.Flags.HasFlag(LayerFlags.Locked),
                    ["is_plottable"] = lyr.PlotFlag,
                    ["color_index"] = lyr.Color.Index,
                    ["entity_count"] = ec
                };
                if (includeQuantities && (len > 0.001 || area > 0.001))
                {
                    obj["total_length"] = Math.Round(len, 3);
                    obj["total_area"] = Math.Round(area, 3);
                }
                layersArr.Add(obj);
            }

            // External references (XRefs)
            var xrefsArr = new JArray();
            foreach (var br in doc.BlockRecords)
            {
                if (br == null) continue;
                bool isXref = br.Flags.HasFlag(BlockTypeFlags.XRef) || br.Flags.HasFlag(BlockTypeFlags.XRefOverlay);
                var xrefPath = br.BlockEntity?.XRefPath ?? "";
                if (!isXref && string.IsNullOrWhiteSpace(xrefPath)) continue;

                bool isAbs = !string.IsNullOrWhiteSpace(xrefPath) &&
                             (Path.IsPathRooted(xrefPath) || xrefPath.StartsWith("\\\\"));
                bool hasXClip = layouts.Any(l => l.Block.Entities.OfType<Insert>()
                    .Any(i => i.Block != null && i.Block.Name.Equals(br.Name, StringComparison.OrdinalIgnoreCase) && i.SpatialFilter != null));
                xrefsArr.Add(new JObject
                {
                    ["name"] = br.Name,
                    ["path"] = xrefPath,
                    ["is_overlay"] = br.Flags.HasFlag(BlockTypeFlags.XRefOverlay),
                    ["is_unloaded"] = br.IsUnloaded,
                    ["is_absolute_path"] = isAbs,
                    ["has_xclip"] = hasXClip
                });
            }

            // Block counts summary
            var blocksSummary = new JArray();
            foreach (var kv in blockCounts.OrderByDescending(k => k.Value).Take(maxBlocks))
            {
                var bo = new JObject
                {
                    ["block_and_layer"] = kv.Key,
                    ["count"] = kv.Value
                };
                if (blockSampleAttrs.TryGetValue(kv.Key, out var sa))
                    bo["sample_attrs"] = sa;
                blocksSummary.Add(bo);
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["units"] = doc.Header.InsUnits.ToString(),
                ["has_proxies"] = proxies.HasProxies,
                ["proxy_entity_count"] = proxies.ProxyEntityCount,
                ["unknown_entity_count"] = proxies.UnknownEntityCount,
                ["complex_table_count"] = proxies.ComplexTableCount,
                ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                ["total_entities"] = totalEntities,
                ["total_inserts"] = totalInserts,
                ["total_texts"] = totalTexts,
                ["total_mleaders"] = totalMLeaders,
                ["total_tables"] = totalTables,
                ["total_dimensions"] = totalDims,
                ["overridden_dimensions_count"] = overriddenDimsArr.Count,
                ["layouts"] = layoutsJson,
                ["layers_count"] = layersArr.Count,
                ["layers"] = layersArr,
                ["xrefs"] = xrefsArr,
                ["blocks_summary"] = blocksSummary,
                ["attributed_blocks"] = attributedBlocks,
                ["texts"] = textsArr,
                ["texts_truncated"] = totalTexts > textsArr.Count,
                ["mleaders"] = mleadersArr,
                ["tables"] = tablesArr,
                ["overridden_dimensions"] = overriddenDimsArr,
                ["parser_warnings"] = new JArray(warnings)
            };
        }
    }
}
