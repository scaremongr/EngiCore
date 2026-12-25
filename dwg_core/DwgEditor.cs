using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore
{
    internal static class DwgEditor
    {
        public static JObject EditAttributes(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var outPath = req.Value<string>("output_path") ?? "";
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            var updates = req["updates"] as JArray;

            if (updates == null || updates.Count == 0)
                throw new ArgumentException("Параметр updates должен содержать хотя бы одно правило обновления атрибута.");

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["reason"] = "В чертеже обнаружены прокси-объекты или сложные таблицы — для 100% сохранности требуется AutoCAD Core Console (или явный флаг allow_proxy_save=true)."
                };
            }

            var layouts = DwgHelpers.GetLayouts(doc);
            var changes = new JArray();

            bool allowAll = req.Value<bool?>("allow_all") ?? false;
            foreach (var uToken in updates)
            {
                if (!(uToken is JObject u)) continue;
                var targetHandle = (u.Value<string>("handle") ?? "").Trim();
                var blockFilter = (u.Value<string>("block_name") ?? "").Trim();
                var layoutFilter = (u.Value<string>("layout") ?? "").Trim();
                var tagFilter = (u.Value<string>("tag") ?? "").Trim();
                var oldValFilter = u.Value<string>("old_value");
                JToken newValTok = u["new_value"] ?? u["value"] ?? u["text"];
                if (newValTok == null)
                {
                    warnings.Add($"edit_dwg_attributes: правило для tag='{tagFilter}' handle='{targetHandle}' не содержит поля new_value — пропущено (чтобы не очистить атрибут).");
                    continue;
                }
                var newVal = newValTok.Type == JTokenType.Null ? "" : (newValTok.ToString() ?? "");

                if (!allowAll && string.IsNullOrEmpty(targetHandle) && string.IsNullOrEmpty(blockFilter) &&
                    string.IsNullOrEmpty(layoutFilter) && string.IsNullOrEmpty(tagFilter) && oldValFilter == null)
                {
                    throw new ArgumentException("Правило обновления атрибута должно содержать хотя бы один фильтр (handle, tag, block_name, layout или old_value), иначе будут перезаписаны все атрибуты чертежа.");
                }

                ulong parsedHandle = 0;
                bool hasHandle = DwgHelpers.TryParseHandle(targetHandle, out parsedHandle);

                if (!string.IsNullOrEmpty(layoutFilter) &&
                    !layouts.Any(l => l.Name.Equals(layoutFilter, StringComparison.OrdinalIgnoreCase)))
                {
                    throw new ArgumentException($"Лист '{layoutFilter}' не найден в чертеже.");
                }

                foreach (var lay in layouts)
                {
                    if (!string.IsNullOrEmpty(layoutFilter) &&
                        !lay.Name.Equals(layoutFilter, StringComparison.OrdinalIgnoreCase))
                        continue;

                    foreach (var ent in lay.Block.Entities)
                    {
                        if (!(ent is Insert ins) || ins.Attributes == null || ins.Attributes.Count == 0)
                            continue;

                        string bName = ins.Block?.Name ?? "";
                        if (!string.IsNullOrEmpty(blockFilter) &&
                            bName.IndexOf(blockFilter, StringComparison.OrdinalIgnoreCase) < 0)
                            continue;

                        bool insertHandleMatch = hasHandle && ins.Handle == parsedHandle;

                        foreach (var att in ins.Attributes)
                        {
                            if (att == null) continue;
                            bool attrHandleMatch = hasHandle && att.Handle == parsedHandle;
                            if (hasHandle && !insertHandleMatch && !attrHandleMatch)
                                continue;

                            if (!string.IsNullOrEmpty(tagFilter) &&
                                !string.Equals(att.Tag ?? "", tagFilter, StringComparison.OrdinalIgnoreCase))
                                continue;

                            string cur = att.Value ?? "";
                            if (oldValFilter != null && !cur.Equals(oldValFilter, StringComparison.OrdinalIgnoreCase))
                                continue;

                            if (cur == newVal) continue;

                            att.Value = newVal;
                            changes.Add(new JObject
                            {
                                ["layout"] = lay.Name,
                                ["block_name"] = bName,
                                ["block_handle"] = DwgHelpers.FormatHandle(ins.Handle),
                                ["attr_handle"] = DwgHelpers.FormatHandle(att.Handle),
                                ["tag"] = att.Tag ?? "",
                                ["old_value"] = cur,
                                ["new_value"] = newVal
                            });
                        }
                    }
                }
            }

            if (changes.Count == 0)
            {
                return new JObject
                {
                    ["saved"] = false,
                    ["no_effective_changes"] = true,
                    ["engine"] = "AiDwgCore (ACadSharp)",
                    ["output_path"] = "",
                    ["has_proxies"] = proxies.HasProxies,
                    ["changes_count"] = 0,
                    ["changes"] = changes,
                    ["parser_warnings"] = new JArray(warnings)
                };
            }

            if (string.IsNullOrWhiteSpace(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"dwg_attr_{Guid.NewGuid():N}.dwg");

            bool overwriteExisting = req.Value<bool?>("overwrite_existing") ?? true;
            DwgHelpers.SaveDocument(doc, outPath, warnings, overwriteExisting);

            return new JObject
            {
                ["saved"] = true,
                ["no_effective_changes"] = false,
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["output_path"] = outPath,
                ["has_proxies"] = proxies.HasProxies,
                ["changes_count"] = changes.Count,
                ["changes"] = changes,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        public static JObject ReplaceText(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var outPath = req.Value<string>("output_path") ?? "";
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            var replacements = req["replacements"] as JObject;
            var layoutFilter = (req.Value<string>("layout") ?? "").Trim();
            var layerFilter = (req.Value<string>("layer") ?? "").Trim();
            bool includeAttributes = req.Value<bool?>("include_attributes") ?? true;
            bool caseSensitive = req.Value<bool?>("case_sensitive") ?? true;

            var handleFilter = new HashSet<ulong>();
            if (req["handles"] is JArray hArr)
            {
                foreach (var hv in hArr)
                    if (DwgHelpers.TryParseHandle(hv.ToString(), out var hh))
                        handleFilter.Add(hh);
            }

            if (replacements == null || !replacements.Properties().Any())
                throw new ArgumentException("Параметр replacements должен содержать хотя бы одну пару old_text -> new_text.");

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["reason"] = "В чертеже обнаружены прокси-объекты или сложные таблицы — для 100% сохранности требуется AutoCAD Core Console (или allow_proxy_save=true)."
                };
            }

            string ApplyAll(string src, bool isMtext, out int hits)
            {
                hits = 0;
                if (string.IsNullOrEmpty(src)) return src;
                string cur = src;
                var cmp = caseSensitive ? StringComparison.Ordinal : StringComparison.OrdinalIgnoreCase;
                foreach (var prop in replacements.Properties())
                {
                    string find = prop.Name;
                    string repl = prop.Value?.ToString() ?? "";
                    if (string.IsNullOrEmpty(find)) continue;
                    string effRepl = isMtext ? repl.Replace("\r\n", "\\P").Replace("\n", "\\P") : repl;
                    int propHits = 0;
                    int pos = 0;
                    while ((pos = cur.IndexOf(find, pos, cmp)) >= 0)
                    {
                        cur = cur.Substring(0, pos) + effRepl + cur.Substring(pos + find.Length);
                        pos += effRepl.Length;
                        propHits++;
                    }
                    // For MTEXT/MLEADER, callers often copy \n or \r\n from inspect_dwg where raw DXF stores \P
                    if (propHits == 0 && isMtext && (find.Contains("\n") || find.Contains("\r")))
                    {
                        string findM = find.Replace("\r\n", "\\P").Replace("\n", "\\P").Replace("\r", "\\P");
                        pos = 0;
                        while ((pos = cur.IndexOf(findM, pos, cmp)) >= 0)
                        {
                            cur = cur.Substring(0, pos) + effRepl + cur.Substring(pos + findM.Length);
                            pos += effRepl.Length;
                            propHits++;
                        }
                    }
                    hits += propHits;
                }
                return cur;
            }

            var layouts = DwgHelpers.GetLayouts(doc);
            var changes = new JArray();
            int totalReplacements = 0;

            foreach (var lay in layouts)
            {
                if (!string.IsNullOrEmpty(layoutFilter) &&
                    !lay.Name.Equals(layoutFilter, StringComparison.OrdinalIgnoreCase))
                    continue;

                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null) continue;
                    string layerName = ent.Layer?.Name ?? "0";
                    if (!string.IsNullOrEmpty(layerFilter) &&
                        layerName.IndexOf(layerFilter, StringComparison.OrdinalIgnoreCase) < 0)
                        continue;

                    if (ent is MText mt)
                    {
                        if (handleFilter.Count > 0 && !handleFilter.Contains(mt.Handle)) continue;
                        string oldVal = mt.Value ?? "";
                        string newVal = ApplyAll(oldVal, true, out int hits);
                        if (hits > 0 && newVal != oldVal)
                        {
                            mt.Value = newVal;
                            totalReplacements += hits;
                            changes.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(mt.Handle),
                                ["type"] = "MTEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["old_text"] = DwgHelpers.CleanMText(oldVal),
                                ["new_text"] = DwgHelpers.CleanMText(newVal)
                            });
                        }
                    }
                    else if (ent is TextEntity te)
                    {
                        if (handleFilter.Count > 0 && !handleFilter.Contains(te.Handle)) continue;
                        string oldVal = te.Value ?? "";
                        string newVal = ApplyAll(oldVal, false, out int hits);
                        if (hits > 0 && newVal != oldVal)
                        {
                            te.Value = newVal;
                            totalReplacements += hits;
                            changes.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(te.Handle),
                                ["type"] = "TEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["old_text"] = oldVal,
                                ["new_text"] = newVal
                            });
                        }
                    }
                    else if (ent is MultiLeader ml && ml.ContextData != null)
                    {
                        if (handleFilter.Count > 0 && !handleFilter.Contains(ml.Handle)) continue;
                        string oldVal = ml.ContextData.TextLabel ?? "";
                        string newVal = ApplyAll(oldVal, true, out int hits);
                        if (hits > 0 && newVal != oldVal)
                        {
                            ml.ContextData.TextLabel = newVal;
                            totalReplacements += hits;
                            changes.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(ml.Handle),
                                ["type"] = "MLEADER",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["old_text"] = DwgHelpers.CleanMText(oldVal),
                                ["new_text"] = DwgHelpers.CleanMText(newVal)
                            });
                        }
                    }
                    else if (ent is TableEntity tbl && tbl.Block != null)
                    {
                        if (handleFilter.Count > 0 && !handleFilter.Contains(tbl.Handle)) continue;
                        var rows = DwgHelpers.ExtractTableContent(tbl, int.MaxValue, out _);
                        var updates = new JArray();
                        for (int r = 0; r < rows.Count; r++)
                        {
                            for (int c = 0; c < rows[r].Count; c++)
                            {
                                string oldVal = rows[r][c] ?? "";
                                string newVal = ApplyAll(oldVal, false, out int hits);
                                if (hits > 0 && newVal != oldVal)
                                {
                                    updates.Add(new JObject { ["row"] = r, ["col"] = c, ["value"] = newVal });
                                    totalReplacements += hits;
                                    changes.Add(new JObject
                                    {
                                        ["handle"] = DwgHelpers.FormatHandle(tbl.Handle),
                                        ["type"] = "TABLE_CELL",
                                        ["row"] = r,
                                        ["col"] = c,
                                        ["layout"] = lay.Name,
                                        ["layer"] = layerName,
                                        ["old_text"] = oldVal,
                                        ["new_text"] = newVal
                                    });
                                }
                            }
                        }
                        if (updates.Count > 0)
                        {
                            AiDwgCore.Builder.Macros.GostTableGenerator.ApplyTableEdits(doc, tbl, updates, null, null);
                        }
                    }
                    else if (includeAttributes && ent is Insert ins && ins.Attributes != null)
                    {
                        foreach (var att in ins.Attributes)
                        {
                            if (att == null) continue;
                            if (handleFilter.Count > 0 && !handleFilter.Contains(att.Handle) && !handleFilter.Contains(ins.Handle))
                                continue;
                            string oldVal = att.Value ?? "";
                            string newVal = ApplyAll(oldVal, false, out int hits);
                            if (hits > 0 && newVal != oldVal)
                            {
                                att.Value = newVal;
                                totalReplacements += hits;
                                changes.Add(new JObject
                                {
                                    ["handle"] = DwgHelpers.FormatHandle(att.Handle),
                                    ["type"] = "ATTRIB",
                                    ["block_name"] = ins.Block?.Name ?? "",
                                    ["tag"] = att.Tag ?? "",
                                    ["layout"] = lay.Name,
                                    ["layer"] = layerName,
                                    ["old_text"] = oldVal,
                                    ["new_text"] = newVal
                                });
                            }
                        }
                    }
                }
            }

            if (totalReplacements == 0 || changes.Count == 0)
            {
                return new JObject
                {
                    ["saved"] = false,
                    ["no_effective_changes"] = true,
                    ["engine"] = "AiDwgCore (ACadSharp)",
                    ["output_path"] = "",
                    ["has_proxies"] = proxies.HasProxies,
                    ["replacements_applied"] = 0,
                    ["modified_entities"] = 0,
                    ["changes"] = changes,
                    ["parser_warnings"] = new JArray(warnings)
                };
            }

            if (string.IsNullOrWhiteSpace(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"dwg_text_{Guid.NewGuid():N}.dwg");

            bool overwriteExisting = req.Value<bool?>("overwrite_existing") ?? true;
            DwgHelpers.SaveDocument(doc, outPath, warnings, overwriteExisting);

            return new JObject
            {
                ["saved"] = true,
                ["no_effective_changes"] = false,
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["output_path"] = outPath,
                ["has_proxies"] = proxies.HasProxies,
                ["replacements_applied"] = totalReplacements,
                ["modified_entities"] = changes.Count,
                ["changes"] = changes,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        public static JObject FixLayers(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var outPath = req.Value<string>("output_path") ?? "";
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            var renameMap = req["rename_layers"] as JObject;
            var moveFromLayer = (req.Value<string>("move_from_layer") ?? "").Trim();
            var moveToLayer = (req.Value<string>("move_to_layer") ?? "").Trim();
            bool forceByLayer = req.Value<bool?>("force_bylayer") ?? false;
            bool purgeEmptyLayers = req.Value<bool?>("purge_empty_layers") ?? false;

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["reason"] = "В чертеже обнаружены прокси-объекты — для безопасного изменения слоёв требуется AutoCAD Core Console (или allow_proxy_save=true)."
                };
            }

            int renamedCount = 0;
            int movedCount = 0;
            int byLayerFixed = 0;
            int purgedLayersCount = 0;

            Layer EnsureLayer(string name)
            {
                var existing = doc.Layers.FirstOrDefault(l => l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (existing != null) return existing;
                var nl = new Layer(name);
                doc.Layers.Add(nl);
                return nl;
            }

            if (renameMap != null)
            {
                foreach (var prop in renameMap.Properties())
                {
                    var oldName = prop.Name.Trim();
                    var newName = (prop.Value?.ToString() ?? "").Trim();
                    if (string.IsNullOrEmpty(oldName) || string.IsNullOrEmpty(newName) ||
                        oldName.Equals("0", StringComparison.OrdinalIgnoreCase) ||
                        oldName.Equals("Defpoints", StringComparison.OrdinalIgnoreCase))
                        continue;

                    var srcLyr = doc.Layers.FirstOrDefault(l => l.Name.Equals(oldName, StringComparison.OrdinalIgnoreCase));
                    if (srcLyr == null) continue;
                    var dstLyr = doc.Layers.FirstOrDefault(l => l.Name.Equals(newName, StringComparison.OrdinalIgnoreCase));
                    if (dstLyr != null)
                    {
                        foreach (var br in doc.BlockRecords)
                        {
                            if (br?.Entities == null) continue;
                            foreach (var e in br.Entities)
                            {
                                if (e == null) continue;
                                if (e.Layer == srcLyr) { e.Layer = dstLyr; movedCount++; }
                                if (e is Insert ins && ins.Attributes != null)
                                {
                                    foreach (var att in ins.Attributes)
                                        if (att?.Layer == srcLyr) { att.Layer = dstLyr; movedCount++; }
                                }
                            }
                        }
                        if (string.Equals(doc.Header?.CurrentLayerName, srcLyr.Name, StringComparison.OrdinalIgnoreCase))
                            doc.Header.CurrentLayerName = dstLyr.Name;
                        try { doc.Layers.Remove(srcLyr.Name); } catch { }
                    }
                    else
                    {
                        srcLyr.Name = newName;
                        renamedCount++;
                    }
                }
            }

            Layer targetMoveLayer = null;
            if (!string.IsNullOrEmpty(moveFromLayer) && !string.IsNullOrEmpty(moveToLayer))
                targetMoveLayer = EnsureLayer(moveToLayer);

            foreach (var lay in DwgHelpers.GetLayouts(doc))
            {
                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null) continue;
                    if (targetMoveLayer != null && !(ent is Viewport) &&
                        ent.Layer != null &&
                        ent.Layer.Name.Equals(moveFromLayer, StringComparison.OrdinalIgnoreCase))
                    {
                        ent.Layer = targetMoveLayer;
                        movedCount++;
                    }
                    if (forceByLayer)
                    {
                        bool changed = false;
                        if (!ent.Color.IsByLayer) { ent.Color = ACadSharp.Color.ByLayer; changed = true; }
                        if (ent.LineWeight != LineWeightType.ByLayer) { ent.LineWeight = LineWeightType.ByLayer; changed = true; }
                        if (changed) byLayerFixed++;
                    }
                }
            }

            if (purgeEmptyLayers)
            {
                var used = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                if (!string.IsNullOrWhiteSpace(doc.Header?.CurrentLayerName))
                    used.Add(doc.Header.CurrentLayerName);
                foreach (var br in doc.BlockRecords)
                {
                    if (br?.Entities == null) continue;
                    foreach (var e in br.Entities)
                    {
                        if (e == null) continue;
                        if (e.Layer?.Name != null) used.Add(e.Layer.Name);
                        if (e is Insert ins && ins.Attributes != null)
                        {
                            foreach (var att in ins.Attributes)
                                if (att?.Layer?.Name != null) used.Add(att.Layer.Name);
                        }
                        if (e is Viewport vp && vp.FrozenLayers != null)
                        {
                            foreach (var fl in vp.FrozenLayers)
                                if (fl?.Name != null) used.Add(fl.Name);
                        }
                    }
                }
                var toRemove = doc.Layers
                    .Where(l => l != null &&
                                !l.Name.Equals("0", StringComparison.OrdinalIgnoreCase) &&
                                !l.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase) &&
                                !used.Contains(l.Name))
                    .Select(l => l.Name)
                    .ToList();
                foreach (var lname in toRemove)
                {
                    if (doc.Layers.Remove(lname) != null)
                        purgedLayersCount++;
                }
            }

            if (string.IsNullOrWhiteSpace(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"dwg_layers_{Guid.NewGuid():N}.dwg");

            DwgHelpers.SaveDocument(doc, outPath, warnings);

            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["output_path"] = outPath,
                ["has_proxies"] = proxies.HasProxies,
                ["layers_renamed"] = renamedCount,
                ["entities_moved"] = movedCount,
                ["entities_set_bylayer"] = byLayerFixed,
                ["layers_purged"] = purgedLayersCount,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        // Generates a clean self-test DWG (walls, cable polyline, title block with attributes,
        // text referencing old GOST, and an overridden dimension) for automated verification.
        public static JObject CreateSelfTestSample(JObject req)
        {
            var outPath = req.Value<string>("output_path") ?? "";
            if (string.IsNullOrWhiteSpace(outPath))
                throw new ArgumentException("output_path is required.");

            var doc = new CadDocument(ACadVersion.AC1032);
            var lyrWalls = new Layer("АР_Стены") { Color = new ACadSharp.Color(7) };
            var lyrCables = new Layer("ЭОМ_Кабели") { Color = new ACadSharp.Color(1) };
            var lyrStamp = new Layer("Штамп") { Color = new ACadSharp.Color(5) };
            var lyrUnused = new Layer("Пустой_слой_мусор");
            doc.Layers.Add(lyrWalls);
            doc.Layers.Add(lyrCables);
            doc.Layers.Add(lyrStamp);
            doc.Layers.Add(lyrUnused);

            // Closed room polyline 6000 x 4000
            var room = new LwPolyline { Layer = lyrWalls, IsClosed = true };
            room.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(6000, 0)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(6000, 4000)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(0, 4000)));
            doc.Entities.Add(room);

            // Cable line of length 5000
            doc.Entities.Add(new Line(new XYZ(500, 500, 0), new XYZ(5500, 500, 0)) { Layer = lyrCables });

            // Text with outdated GOST reference + typo
            doc.Entities.Add(new MText
            {
                Layer = lyrStamp,
                InsertPoint = new XYZ(200, 3400, 0),
                Height = 180,
                Value = "Примечания: оформить по ГОСТ Р 21.1101-2013. Кабель ВВГнг(А)-LS 3х2,5."
            });

            // Overridden dimension (actual 6000, manually typed 6500!)
            var dim = new DimensionLinear
            {
                Layer = lyrWalls,
                FirstPoint = new XYZ(0, 0, 0),
                SecondPoint = new XYZ(6000, 0, 0),
                DefinitionPoint = new XYZ(6000, -500, 0),
                Text = "6500"
            };
            doc.Entities.Add(dim);

            // Title block with attributes
            var stampBlock = new BlockRecord("Штамп_ГОСТ");
            var frame = new LwPolyline { Layer = lyrStamp, IsClosed = true };
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(1850, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(1850, 550)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 550)));
            stampBlock.Entities.Add(frame);
            doc.BlockRecords.Add(stampBlock);

            var ins = new Insert(stampBlock)
            {
                Layer = lyrStamp,
                InsertPoint = new XYZ(4150, 0, 0)
            };
            ins.Attributes.Add(new AttributeEntity
            {
                Tag = "ШИФР",
                Value = "123-ПД-ЭОМ",
                InsertPoint = new XYZ(4300, 350, 0),
                Height = 140,
                Layer = lyrStamp
            });
            ins.Attributes.Add(new AttributeEntity
            {
                Tag = "ЛИСТ",
                Value = "1",
                InsertPoint = new XYZ(5700, 150, 0),
                Height = 140,
                Layer = lyrStamp
            });
            ins.Attributes.Add(new AttributeEntity
            {
                Tag = "ГИП",
                Value = "",
                InsertPoint = new XYZ(4300, 100, 0),
                Height = 120,
                Layer = lyrStamp
            });
            doc.Entities.Add(ins);

            DwgHelpers.SaveDocument(doc, outPath);
            return new JObject
            {
                ["created"] = true,
                ["output_path"] = outPath
            };
        }
    }
}
