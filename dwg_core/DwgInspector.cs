using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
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
        private sealed class BlockInsertRecord
        {
            public string InsertId;
            public string Handle;
            public string Name;
            public string RawBlockName;
            public string Layer;
            public string Layout;
            public string Space;
            public bool IsPaperSpace;
            public double X;
            public double Y;
            public double Z;
            public int Instances; // cells of a MINSERT array, 1 for a plain insert
            public JObject Attributes;
            public JObject AttributeHandles;
            public string SourceKind;
            public string SourceFile;
            public string XrefName;
            public string[] XrefChain;
        }

        private sealed class BlockGroupAccum
        {
            public string Name;
            public string Layer;
            public string Layout;
            public string Space;
            public bool IsPaperSpace;
            public bool IsXref;
            public string XrefName;
            public string SourceFile;
            public int Count;
            public readonly List<string> Handles = new List<string>();
        }

        private static int InstanceCount(Insert ins) => Math.Max(1, (int)ins.RowCount) * Math.Max(1, (int)ins.ColumnCount);

        private static string ComputeSha256Hex(string filePath)
        {
            try
            {
                if (string.IsNullOrWhiteSpace(filePath) || !File.Exists(filePath))
                    return "";
                using (var sha = SHA256.Create())
                using (var fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                {
                    var hash = sha.ComputeHash(fs);
                    return BitConverter.ToString(hash).Replace("-", "").ToLowerInvariant();
                }
            }
            catch
            {
                return "";
            }
        }

        private static JObject BuildSourceObject(string path, CadDocument doc)
        {
            string fullPath = string.IsNullOrWhiteSpace(path) ? "" : Path.GetFullPath(path);
            long sizeBytes = 0;
            try
            {
                if (!string.IsNullOrEmpty(fullPath) && File.Exists(fullPath))
                    sizeBytes = new FileInfo(fullPath).Length;
            }
            catch { }

            return new JObject
            {
                ["file_path"] = fullPath,
                ["file_name"] = string.IsNullOrEmpty(fullPath) ? "" : Path.GetFileName(fullPath),
                ["size_bytes"] = sizeBytes,
                ["sha256"] = ComputeSha256Hex(fullPath),
                ["dwg_version"] = doc.Header.Version.ToString()
            };
        }

        private static string NormalizeSpaceFilter(string raw)
        {
            string s = (raw ?? "").Trim().ToLowerInvariant();
            if (s == "model" || s == "modelspace" || s == "model_space")
                return "model";
            if (s == "paper" || s == "paperspace" || s == "paper_space")
                return "paper";
            return "all";
        }

        private static JObject CollectStructuredBlockData(
            CadDocument hostDoc,
            string hostPath,
            JObject req,
            bool isFullViewDefault)
        {
            string filterLayout = (req.Value<string>("layout") ?? "").Trim();
            string filterLayer = (req.Value<string>("layer") ?? "").Trim();
            string filterQuery = (req.Value<string>("query") ?? "").Trim();
            string view = (req.Value<string>("view") ?? (isFullViewDefault ? "full" : "chat")).Trim().ToLowerInvariant();
            if (view != "full" && view != "chat")
                view = isFullViewDefault ? "full" : "chat";

            string spaceFilter = NormalizeSpaceFilter(req.Value<string>("space"));
            bool includeXrefInserts = req.Value<bool?>("include_xref_inserts") ?? true;

            int defaultBlocks = (view == "full") ? DwgInsertContract.DefaultFullMaxBlocks : DwgInsertContract.DefaultChatMaxBlocks;
            int defaultPageSize = (view == "full") ? DwgInsertContract.DefaultFullPageSize : DwgInsertContract.DefaultChatMaxInserts;
            int maxBlocks = Math.Max(1, Math.Min(DwgInsertContract.MaxPageSize, req.Value<int?>("max_blocks") ?? defaultBlocks));
            int pageSize = Math.Max(1, Math.Min(DwgInsertContract.MaxPageSize,
                req.Value<int?>("page_size") ?? (req.Value<int?>("max_inserts") ?? defaultPageSize)));
            int offset = Math.Max(0, req.Value<int?>("offset") ?? 0);
            int maxScanInserts = Math.Max(1, Math.Min(DwgInsertContract.MaxScanInsertsCap,
                req.Value<int?>("max_scan_inserts") ?? DwgInsertContract.DefaultMaxScanInserts));

            bool MatchesQuery(string s) =>
                string.IsNullOrEmpty(filterQuery) ||
                (!string.IsNullOrEmpty(s) && s.IndexOf(filterQuery, StringComparison.OrdinalIgnoreCase) >= 0);

            var allRecords = new List<BlockInsertRecord>();
            var unresolvedXrefs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var completenessReasons = new List<string>();
            bool xrefsResolved = true;
            bool scanLimitHit = false;
            string hostFullPath = string.IsNullOrWhiteSpace(hostPath) ? "" : Path.GetFullPath(hostPath);

            var visitedXrefKeys = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            void ScanDocument(
                CadDocument curDoc,
                string curFilePath,
                bool isXrefDoc,
                string[] xrefChain,
                string curXrefName,
                XrefContext xctx,
                int depth)
            {
                if (curDoc == null || scanLimitHit)
                    return;

                var curLayouts = DwgHelpers.GetLayouts(curDoc);
                var insertedXrefBlocks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                string curDir = string.IsNullOrWhiteSpace(curFilePath) ? "" : Path.GetDirectoryName(Path.GetFullPath(curFilePath));

                foreach (var lay in curLayouts)
                {
                    if (scanLimitHit) break;
                    if (!isXrefDoc && !string.IsNullOrEmpty(filterLayout) &&
                        !lay.Name.Equals(filterLayout, StringComparison.OrdinalIgnoreCase))
                        continue;

                    // Inside XRefs, only ModelSpace geometry participates in XRef content unless PaperSpace explicitly requested inside child
                    if (isXrefDoc && lay.IsPaperSpace)
                        continue;

                    if (!isXrefDoc)
                    {
                        if (spaceFilter == "model" && lay.IsPaperSpace) continue;
                        if (spaceFilter == "paper" && !lay.IsPaperSpace) continue;
                    }

                    string laySpace = lay.IsPaperSpace ? "PaperSpace" : "ModelSpace";
                    foreach (var ent in lay.Block.Entities)
                    {
                        if (scanLimitHit) break;
                        if (!(ent is Insert ins)) continue;

                        if (ins.Block != null && XrefResolver.IsXrefBlock(ins.Block))
                        {
                            if (includeXrefInserts)
                                insertedXrefBlocks.Add(ins.Block.Name ?? "");
                            continue;
                        }

                        string rawBlockName = ins.Block?.Name ?? "";
                        string bName = DwgHelpers.ResolveEffectiveBlockName(ins);
                        if (string.IsNullOrWhiteSpace(bName) || bName.StartsWith("*"))
                            continue;

                        string layerName = ins.Layer?.Name ?? "0";
                        if (!string.IsNullOrEmpty(filterLayer) &&
                            layerName.IndexOf(filterLayer, StringComparison.OrdinalIgnoreCase) < 0)
                            continue;

                        var attrMap = new JObject();
                        var attrHandles = new JObject();
                        bool queryHit = MatchesQuery(bName) || MatchesQuery(layerName);

                        if (ins.Attributes != null)
                        {
                            foreach (var att in ins.Attributes)
                            {
                                if (att == null) continue;
                                var tag = att.Tag ?? "";
                                var val = (att.Value ?? "").Trim();
                                attrMap[tag] = val;
                                attrHandles[tag] = DwgHelpers.FormatHandle(att.Handle);
                                if (!queryHit && (MatchesQuery(tag) || MatchesQuery(val)))
                                    queryHit = true;
                            }
                        }
                        if (!queryHit) continue;

                        if (allRecords.Count >= maxScanInserts)
                        {
                            scanLimitHit = true;
                            break;
                        }

                        string hHex = DwgHelpers.FormatHandle(ins.Handle);
                        string prefix = isXrefDoc ? string.Join("/", xrefChain) : "host";
                        allRecords.Add(new BlockInsertRecord
                        {
                            InsertId = $"{prefix}:{lay.Name}:{hHex}",
                            Handle = hHex,
                            Name = bName,
                            RawBlockName = rawBlockName,
                            Layer = layerName,
                            Layout = lay.Name,
                            Space = laySpace,
                            IsPaperSpace = lay.IsPaperSpace,
                            X = Math.Round(ins.InsertPoint.X, 3),
                            Y = Math.Round(ins.InsertPoint.Y, 3),
                            Z = Math.Round(ins.InsertPoint.Z, 3),
                            Instances = InstanceCount(ins),
                            Attributes = attrMap,
                            AttributeHandles = attrHandles,
                            SourceKind = isXrefDoc ? "xref" : "host",
                            SourceFile = curFilePath ?? "",
                            XrefName = curXrefName ?? "",
                            XrefChain = xrefChain ?? Array.Empty<string>()
                        });
                    }
                }

                if (!includeXrefInserts || scanLimitHit || xctx == null || depth >= 4)
                    return;

                // Resolve all XRef block records (whether inserted cleanly or attached without an explicit ModelSpace Insert)
                foreach (var br in curDoc.BlockRecords.Where(XrefResolver.IsXrefBlock))
                {
                    if (scanLimitHit) break;
                    string xbName = br.Name ?? "";
                    if (!isXrefDoc && !string.IsNullOrEmpty(filterLayout) && insertedXrefBlocks.Count > 0 &&
                        !insertedXrefBlocks.Contains(xbName))
                        continue;

                    var rec = xctx.Resolve(br, curDoc, curDir, depth);
                    if (rec == null) continue;

                    if (rec.Status == "resolved" && rec.Document != null)
                    {
                        string nextKey = $"{curFilePath}|{rec.ResolvedPath}|{xbName}";
                        if (!visitedXrefKeys.Add(nextKey)) continue;

                        var nextChain = (xrefChain ?? Array.Empty<string>()).Concat(new[] { xbName }).ToArray();
                        ScanDocument(rec.Document, rec.ResolvedPath, true, nextChain, xbName, xctx, depth + 1);
                    }
                    else if (rec.Status != "unloaded")
                    {
                        xrefsResolved = false;
                        if (!string.IsNullOrEmpty(xbName))
                            unresolvedXrefs.Add(xbName);
                        string detail = string.IsNullOrWhiteSpace(rec.Error) ? rec.Status : $"{rec.Status}: {rec.Error}";
                        string reason = $"XRef '{xbName}' not resolved ({detail}).";
                        if (!completenessReasons.Contains(reason))
                            completenessReasons.Add(reason);
                    }
                }
            }

            if (includeXrefInserts)
            {
                using (var xctx = XrefResolver.BeginScope(hostFullPath, req, resolveOverride: true))
                {
                    ScanDocument(hostDoc, hostFullPath, false, Array.Empty<string>(), "", xctx, 0);
                }
            }
            else
            {
                ScanDocument(hostDoc, hostFullPath, false, Array.Empty<string>(), "", null, 0);
            }

            // Deterministic group aggregation directly from structured insert fields (never split strings!)
            var groupsMap = new Dictionary<string, BlockGroupAccum>(StringComparer.Ordinal);
            foreach (var r in allRecords)
            {
                bool isXref = r.SourceKind == "xref";
                string groupKey = string.Join("\u001F", new[]
                {
                    r.Name ?? "",
                    r.Layer ?? "",
                    r.Layout ?? "",
                    r.Space ?? "",
                    isXref ? "1" : "0",
                    r.XrefName ?? "",
                    r.SourceFile ?? ""
                });

                if (!groupsMap.TryGetValue(groupKey, out var acc))
                {
                    acc = new BlockGroupAccum
                    {
                        Name = r.Name,
                        Layer = r.Layer,
                        Layout = r.Layout,
                        Space = r.Space,
                        IsPaperSpace = r.IsPaperSpace,
                        IsXref = isXref,
                        XrefName = r.XrefName ?? "",
                        SourceFile = r.SourceFile ?? ""
                    };
                    groupsMap[groupKey] = acc;
                }
                acc.Count += r.Instances;
                if (!string.IsNullOrEmpty(r.Handle))
                    acc.Handles.Add(r.Handle);
            }

            var sortedGroups = groupsMap.Values
                .OrderByDescending(g => g.Count)
                .ThenBy(g => g.Name, StringComparer.OrdinalIgnoreCase)
                .ThenBy(g => g.Layer, StringComparer.OrdinalIgnoreCase)
                .ThenBy(g => g.Layout, StringComparer.OrdinalIgnoreCase)
                .ThenBy(g => g.XrefName, StringComparer.OrdinalIgnoreCase)
                .ToList();

            var blocksArr = new JArray();
            foreach (var g in sortedGroups.Take(maxBlocks))
            {
                bool capHandles = (view == "chat") && g.Handles.Count > 25;
                var handlesOut = capHandles ? g.Handles.Take(25) : g.Handles;
                blocksArr.Add(new JObject
                {
                    ["name"] = g.Name,
                    ["block_name"] = g.Name,
                    ["effective_block_name"] = g.Name,
                    ["layer"] = g.Layer,
                    ["layout"] = g.Layout,
                    ["space"] = g.Space,
                    ["is_paper_space"] = g.IsPaperSpace,
                    ["is_xref"] = g.IsXref,
                    ["xref_name"] = g.XrefName,
                    ["source_file"] = g.SourceFile,
                    ["count"] = g.Count,
                    ["total_count"] = g.Count,
                    ["handles_truncated"] = capHandles,
                    ["insert_handles"] = new JArray(handlesOut)
                });
            }

            var sortedInserts = allRecords
                .OrderBy(r => r.SourceKind, StringComparer.Ordinal)
                .ThenBy(r => r.XrefName, StringComparer.OrdinalIgnoreCase)
                .ThenBy(r => r.Layout, StringComparer.OrdinalIgnoreCase)
                .ThenBy(r => r.Name, StringComparer.OrdinalIgnoreCase)
                .ThenBy(r => r.Layer, StringComparer.OrdinalIgnoreCase)
                .ThenBy(r => r.Handle, StringComparer.OrdinalIgnoreCase)
                .ToList();

            int totalInsertsMatched = sortedInserts.Count;
            var pageSlice = sortedInserts.Skip(offset).Take(pageSize).ToList();
            var insertsArr = new JArray();
            foreach (var r in pageSlice)
            {
                var insObj = new JObject
                {
                    ["insert_id"] = r.InsertId,
                    ["handle"] = r.Handle,
                    ["name"] = r.Name,
                    ["block_name"] = r.Name,
                    ["effective_block_name"] = r.Name,
                    ["layer"] = r.Layer,
                    ["layout"] = r.Layout,
                    ["space"] = r.Space,
                    ["is_paper_space"] = r.IsPaperSpace,
                    ["x"] = r.X,
                    ["y"] = r.Y,
                    ["z"] = r.Z,
                    ["attributes"] = r.Attributes,
                    ["attribute_handles"] = r.AttributeHandles,
                    ["source_kind"] = r.SourceKind,
                    ["source_file"] = r.SourceFile,
                    ["xref_name"] = r.XrefName,
                    ["xref_chain"] = new JArray(r.XrefChain)
                };
                if (!string.IsNullOrEmpty(r.RawBlockName) &&
                    !string.Equals(r.RawBlockName, r.Name, StringComparison.Ordinal))
                {
                    insObj["raw_block_name"] = r.RawBlockName;
                }
                insertsArr.Add(insObj);
            }

            bool hasMore = (offset + pageSlice.Count) < totalInsertsMatched;
            int nextOffset = hasMore ? (offset + pageSlice.Count) : totalInsertsMatched;
            bool blocksTruncated = (blocksArr.Count < sortedGroups.Count) || scanLimitHit;
            bool insertsTruncated = (offset > 0) || hasMore || scanLimitHit;

            if (blocksArr.Count < sortedGroups.Count)
                completenessReasons.Add($"blocks[] truncated at max_blocks={maxBlocks} (returned {blocksArr.Count} of {sortedGroups.Count}).");
            if (hasMore || offset > 0)
                completenessReasons.Add($"block_inserts[] paginated (offset={offset}, returned={pageSlice.Count}, total={totalInsertsMatched}).");
            if (scanLimitHit)
                completenessReasons.Add($"Scan stopped at max_scan_inserts={maxScanInserts}.");

            bool allComplete = !blocksTruncated && !insertsTruncated && xrefsResolved && !scanLimitHit;

            return new JObject
            {
                ["schema_version"] = DwgInsertContract.SchemaVersion,
                ["contract_version"] = DwgInsertContract.ContractVersion,
                ["view"] = view,
                ["space_filter"] = spaceFilter,
                ["include_xref_inserts"] = includeXrefInserts,
                ["source"] = BuildSourceObject(hostFullPath, hostDoc),
                ["blocks"] = blocksArr,
                ["blocks_total_groups"] = sortedGroups.Count,
                ["blocks_truncated"] = blocksTruncated,
                ["block_inserts"] = insertsArr,
                ["inserts_truncated"] = insertsTruncated,
                ["scan_limit_hit"] = scanLimitHit,
                ["xrefs_resolved"] = xrefsResolved,
                ["pagination"] = new JObject
                {
                    ["offset"] = offset,
                    ["page_size"] = pageSize,
                    ["total_inserts"] = totalInsertsMatched,
                    ["returned_inserts"] = insertsArr.Count,
                    ["has_more"] = hasMore,
                    ["next_offset"] = nextOffset
                },
                ["limits"] = new JObject
                {
                    ["max_blocks"] = maxBlocks,
                    ["max_inserts"] = pageSize,
                    ["page_size"] = pageSize,
                    ["max_scan_inserts"] = maxScanInserts
                },
                ["completeness"] = new JObject
                {
                    ["complete"] = allComplete,
                    ["blocks_complete"] = !blocksTruncated && !scanLimitHit,
                    ["inserts_complete"] = !insertsTruncated && !scanLimitHit,
                    ["xrefs_resolved"] = xrefsResolved,
                    ["unresolved_xrefs"] = new JArray(unresolvedXrefs.OrderBy(x => x, StringComparer.OrdinalIgnoreCase)),
                    ["scan_limit_hit"] = scanLimitHit,
                    ["reasons"] = new JArray(completenessReasons)
                }
            };
        }

        public static JObject InspectBlockInserts(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            JObject payload = CollectStructuredBlockData(doc, path, req, isFullViewDefault: true);
            payload["engine"] = "AiDwgCore (ACadSharp)";
            payload["dwg_version"] = doc.Header.Version.ToString();
            payload["units"] = doc.Header.InsUnits.ToString();
            payload["parser_warnings"] = new JArray(warnings);
            return payload;
        }

        public static JObject Inspect(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var filterLayout = (req.Value<string>("layout") ?? "").Trim();
            var filterLayer = (req.Value<string>("layer") ?? "").Trim();
            var filterQuery = (req.Value<string>("query") ?? "").Trim();
            int maxTexts = Math.Max(20, Math.Min(1000, req.Value<int?>("max_texts") ?? 250));
            int maxBlocks = Math.Max(1, Math.Min(DwgInsertContract.MaxPageSize,
                req.Value<int?>("max_blocks") ?? DwgInsertContract.DefaultChatMaxBlocks));
            bool includeQuantities = req.Value<bool?>("include_quantities") ?? true;

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var proxies = DwgHelpers.DetectProxies(doc);
            var layouts = DwgHelpers.GetLayouts(doc);

            // Collect versioned structured B01 block inserts & XRef/space metadata
            JObject structured = CollectStructuredBlockData(doc, path, req, isFullViewDefault: false);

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

            var modelExtents = AiDwgCore.Spatial.Box2D.Empty;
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

                    if (!lay.IsPaperSpace)
                    {
                        var eb = AiDwgCore.Spatial.GeometryMath2D.ComputeEntityBounds(ent, AiDwgCore.Spatial.Xform2D.Identity, 0);
                        if (eb.IsValid) modelExtents.Include(eb);
                    }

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
                            double tx = Math.Round(tbl.InsertPoint.X, 2);
                            double ty = Math.Round(tbl.InsertPoint.Y, 2);
                            var tblJson = new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(tbl.Handle),
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["x"] = tx,
                                ["y"] = ty,
                                ["pos"] = new JArray(tx, ty),
                                ["row_count"] = Math.Max(tbl.Rows?.Count ?? 0, extractedRows.Count),
                                ["col_count"] = maxCols,
                                ["rows"] = rowsOut
                            };
                            var tb = AiDwgCore.Spatial.GeometryMath2D.ComputeEntityBounds(tbl, AiDwgCore.Spatial.Xform2D.Identity, 0);
                            if (tb.IsValid)
                            {
                                tblJson["bbox"] = new JArray(
                                    Math.Round(tb.MinX, 2), Math.Round(tb.MinY, 2),
                                    Math.Round(tb.MaxX, 2), Math.Round(tb.MaxY, 2));
                            }
                            if (!string.IsNullOrEmpty(tblTitle))
                                tblJson["title"] = tblTitle;
                            tablesArr.Add(tblJson);
                        }
                    }
                    else if (ent is Insert ins)
                    {
                        totalInserts++;
                        layBlocks++;
                        string rawBlockName = ins.Block?.Name ?? "<unnamed>";
                        string bName = DwgHelpers.ResolveEffectiveBlockName(ins);
                        if (string.IsNullOrWhiteSpace(bName)) bName = rawBlockName;
                        if (bName.StartsWith("*")) continue; // skip anonymous internal blocks like *D1, *U1 unless resolved

                        string key = $"{bName} | {layerName}";
                        blockCounts[key] = (blockCounts.TryGetValue(key, out var bc) ? bc : 0) + InstanceCount(ins);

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
                                var abObj = new JObject
                                {
                                    ["handle"] = DwgHelpers.FormatHandle(ins.Handle),
                                    ["block_name"] = bName,
                                    ["effective_block_name"] = bName,
                                    ["layout"] = lay.Name,
                                    ["layer"] = layerName,
                                    ["x"] = Math.Round(ins.InsertPoint.X, 2),
                                    ["y"] = Math.Round(ins.InsertPoint.Y, 2),
                                    ["attributes"] = attrMap,
                                    ["attribute_handles"] = attrHandles
                                };
                                if (!string.Equals(rawBlockName, bName, StringComparison.Ordinal))
                                    abObj["raw_block_name"] = rawBlockName;
                                attributedBlocks.Add(abObj);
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
                            double mx = Math.Round(mt.InsertPoint.X, 2);
                            double my = Math.Round(mt.InsertPoint.Y, 2);
                            textsArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(mt.Handle),
                                ["type"] = "MTEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["x"] = mx,
                                ["y"] = my,
                                ["pos"] = new JArray(mx, my),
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
                            double tx = Math.Round(te.InsertPoint.X, 2);
                            double ty = Math.Round(te.InsertPoint.Y, 2);
                            textsArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(te.Handle),
                                ["type"] = "TEXT",
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["x"] = tx,
                                ["y"] = ty,
                                ["pos"] = new JArray(tx, ty),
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
                            double lx = 0.0, ly = 0.0;
                            bool hasLoc = false;
                            if (ml.ContextData != null)
                            {
                                var tl = ml.ContextData.TextLocation;
                                if (!double.IsNaN(tl.X) && !double.IsNaN(tl.Y) &&
                                    (Math.Abs(tl.X) > 1e-6 || Math.Abs(tl.Y) > 1e-6))
                                {
                                    lx = tl.X;
                                    ly = tl.Y;
                                    hasLoc = true;
                                }
                            }
                            if (!hasLoc)
                            {
                                var mb = AiDwgCore.Spatial.GeometryMath2D.ComputeEntityBounds(ml, AiDwgCore.Spatial.Xform2D.Identity, 0);
                                if (mb.IsValid)
                                {
                                    lx = mb.Center.X;
                                    ly = mb.Center.Y;
                                }
                            }
                            double rlx = Math.Round(lx, 2);
                            double rly = Math.Round(ly, 2);
                            mleadersArr.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(ml.Handle),
                                ["layout"] = lay.Name,
                                ["layer"] = layerName,
                                ["x"] = rlx,
                                ["y"] = rly,
                                ["pos"] = new JArray(rlx, rly),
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

                var layEntry = new JObject
                {
                    ["name"] = lay.Name,
                    ["is_paper_space"] = lay.IsPaperSpace,
                    ["tab_order"] = lay.LayoutObj?.TabOrder ?? (lay.IsPaperSpace ? 1 : 0),
                    ["entity_count"] = layEntities,
                    ["block_count"] = layBlocks,
                    ["text_count"] = layTexts
                };
                var plotInfo = DwgRenderer.DescribeLayoutPlotSettings(lay);
                if (plotInfo != null)
                    layEntry["plot_settings"] = plotInfo;
                layoutsJson.Add(layEntry);
            }

            // Layers summary (host layers + resolved XRef layers "XrefName|LayerName")
            var layersArr = new JArray();
            var seenLayerNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            int xrefLayersCount = 0;
            foreach (var lyr in doc.Layers.OrderBy(l => l.Name, StringComparer.OrdinalIgnoreCase))
            {
                if (lyr == null || string.IsNullOrEmpty(lyr.Name)) continue;
                seenLayerNames.Add(lyr.Name);
                bool isXrefOverride = lyr.Name.IndexOf('|') >= 0;
                if (isXrefOverride) xrefLayersCount++;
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
                    ["entity_count"] = ec,
                    ["is_xref_layer"] = isXrefOverride
                };
                if (isXrefOverride)
                    obj["xref_name"] = lyr.Name.Substring(0, lyr.Name.IndexOf('|'));
                if (includeQuantities && (len > 0.001 || area > 0.001))
                {
                    obj["total_length"] = Math.Round(len, 3);
                    obj["total_area"] = Math.Round(area, 3);
                }
                layersArr.Add(obj);
            }

            bool includeXrefLayers = req.Value<bool?>("include_xref_layers") ?? true;
            if (includeXrefLayers)
            {
                using (var xrefCtx = XrefResolver.BeginScope(path, req))
                {
                    string hostDir = string.IsNullOrEmpty(path) ? "" : (Path.GetDirectoryName(Path.GetFullPath(path)) ?? "");
                    void CollectXrefLayersForInspect(CadDocument curDoc, string curDir, string prefix, int depth)
                    {
                        if (curDoc == null || depth > 8) return;
                        foreach (var br in curDoc.BlockRecords.OrderBy(b => b?.Name ?? "", StringComparer.OrdinalIgnoreCase))
                        {
                            if (br == null || !XrefResolver.IsXrefBlock(br)) continue;
                            var rec = xrefCtx.Resolve(br, curDoc, curDir, depth);
                            if (rec == null || rec.Status != "resolved" || rec.Document == null) continue;
                            if (!xrefCtx.TryEnterFile(rec.ResolvedPath)) continue;
                            try
                            {
                                string nextPrefix = string.IsNullOrEmpty(prefix) ? rec.BlockName : (prefix + "|" + rec.BlockName);
                                var xEntCounts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                                if (rec.Document.ModelSpace?.Entities != null)
                                {
                                    foreach (var xe in rec.Document.ModelSpace.Entities)
                                    {
                                        string ln = xe?.Layer?.Name ?? "0";
                                        xEntCounts[ln] = xEntCounts.TryGetValue(ln, out int c) ? c + 1 : 1;
                                    }
                                }
                                foreach (var xLyr in rec.Document.Layers.OrderBy(l => l?.Name ?? "", StringComparer.OrdinalIgnoreCase))
                                {
                                    if (xLyr == null || string.IsNullOrWhiteSpace(xLyr.Name)) continue;
                                    if (xLyr.Name.Equals("0", StringComparison.OrdinalIgnoreCase) ||
                                        xLyr.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase))
                                        continue;
                                    string fullName = nextPrefix + "|" + xLyr.Name;
                                    if (!seenLayerNames.Add(fullName)) continue;
                                    xEntCounts.TryGetValue(xLyr.Name, out int xec);
                                    xrefLayersCount++;
                                    layersArr.Add(new JObject
                                    {
                                        ["name"] = fullName,
                                        ["is_on"] = xLyr.IsOn,
                                        ["is_frozen"] = xLyr.Flags.HasFlag(LayerFlags.Frozen),
                                        ["is_locked"] = xLyr.Flags.HasFlag(LayerFlags.Locked),
                                        ["is_plottable"] = xLyr.PlotFlag,
                                        ["color_index"] = xLyr.Color.Index,
                                        ["entity_count"] = xec,
                                        ["is_xref_layer"] = true,
                                        ["xref_name"] = nextPrefix
                                    });
                                }
                                string childDir = Path.GetDirectoryName(rec.ResolvedPath) ?? curDir;
                                CollectXrefLayersForInspect(rec.Document, childDir, nextPrefix, depth + 1);
                            }
                            finally
                            {
                                xrefCtx.ExitFile(rec.ResolvedPath);
                            }
                        }
                    }
                    CollectXrefLayersForInspect(doc, hostDir, "", 0);
                }
            }

            // External references (XRefs) with INSUNITS auto-reconciliation metadata
            var xrefsArr = new JArray();
            using (var inspXrefCtx = XrefResolver.BeginScope(path, req))
            {
                string hostDir = string.IsNullOrEmpty(path) ? "" : (Path.GetDirectoryName(Path.GetFullPath(path)) ?? "");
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
                    var xRec = inspXrefCtx.Resolve(br, doc, hostDir, 0);
                    var xObj = new JObject
                    {
                        ["name"] = br.Name,
                        ["path"] = xrefPath,
                        ["is_overlay"] = br.Flags.HasFlag(BlockTypeFlags.XRefOverlay),
                        ["is_unloaded"] = br.IsUnloaded,
                        ["is_absolute_path"] = isAbs,
                        ["has_xclip"] = hasXClip,
                        ["status"] = xRec?.Status ?? "",
                        ["applied_unit_scale"] = Math.Round(xRec?.AppliedUnitScale ?? 1.0, 6),
                        ["xref_units"] = (xRec?.XrefUnits ?? ACadSharp.Types.Units.UnitsType.Unitless).ToString(),
                        ["host_units"] = doc.Header.InsUnits.ToString()
                    };
                    if (!string.IsNullOrEmpty(xRec?.UnitWarning))
                        xObj["unit_warning"] = xRec.UnitWarning;
                    xrefsArr.Add(xObj);
                }
            }

            // Block counts summary (legacy display field preserved for backward compatibility)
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

            bool explicitChatView = string.Equals((req.Value<string>("view") ?? "").Trim(), "chat", StringComparison.OrdinalIgnoreCase);
            bool xrefLayersGrouped = false;
            var xrefLayersSummary = new JArray();
            var layersOut = layersArr;
            if (explicitChatView && xrefLayersCount > 25)
            {
                xrefLayersGrouped = true;
                layersOut = new JArray();
                var groupedXref = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
                foreach (var lObj in layersArr.OfType<JObject>())
                {
                    if (lObj.Value<bool>("is_xref_layer"))
                    {
                        string xn = lObj.Value<string>("xref_name") ?? "";
                        if (string.IsNullOrEmpty(xn))
                        {
                            string nm = lObj.Value<string>("name") ?? "";
                            int bar = nm.IndexOf('|');
                            xn = bar > 0 ? nm.Substring(0, bar) : "XRef";
                        }
                        List<string> lst;
                        if (!groupedXref.TryGetValue(xn, out lst))
                        {
                            lst = new List<string>();
                            groupedXref[xn] = lst;
                        }
                        lst.Add(lObj.Value<string>("name") ?? "");
                    }
                    else
                    {
                        layersOut.Add(lObj);
                    }
                }
                foreach (var kv in groupedXref.OrderByDescending(k => k.Value.Count).ThenBy(k => k.Key, StringComparer.OrdinalIgnoreCase))
                {
                    xrefLayersSummary.Add(new JObject
                    {
                        ["xref_name"] = kv.Key,
                        ["layer_count"] = kv.Value.Count,
                        ["sample_layers"] = new JArray(kv.Value.Take(5))
                    });
                }
            }

            JArray attrBlocksOut = attributedBlocks;
            bool attrDeduped = false;
            if (explicitChatView && structured["block_inserts"] is JArray biArr && biArr.Count > 0 && attributedBlocks.Count > 0)
            {
                var emittedHandles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (var bi in biArr.OfType<JObject>())
                {
                    string h = (bi.Value<string>("handle") ?? "").Trim();
                    if (!string.IsNullOrEmpty(h)) emittedHandles.Add(h);
                }
                var remainingAttr = new JArray();
                foreach (var ab in attributedBlocks.OfType<JObject>())
                {
                    string h = (ab.Value<string>("handle") ?? "").Trim();
                    if (!string.IsNullOrEmpty(h) && emittedHandles.Contains(h))
                    {
                        attrDeduped = true;
                        continue;
                    }
                    remainingAttr.Add(ab);
                }
                attrBlocksOut = remainingAttr;
            }

            var res = new JObject
            {
                ["schema_version"] = structured["schema_version"],
                ["contract_version"] = structured["contract_version"],
                ["view"] = structured["view"],
                ["space_filter"] = structured["space_filter"],
                ["include_xref_inserts"] = structured["include_xref_inserts"],
                ["source"] = structured["source"],
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["units"] = doc.Header.InsUnits.ToString(),
                ["has_proxies"] = proxies.HasProxies,
                ["proxy_entity_count"] = proxies.ProxyEntityCount,
                ["unknown_entity_count"] = proxies.UnknownEntityCount,
                ["complex_table_count"] = proxies.ComplexTableCount,
                ["proxies_with_graphics_count"] = proxies.ProxiesWithGraphicsCount,
                ["empty_proxies_count"] = proxies.EmptyProxiesCount,
                ["proxy_graphics_ratio"] = Math.Round(proxies.ProxyGraphicsRatio, 3),
                ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                ["proxy_summary"] = proxies.ToSummaryJson(),
                ["total_entities"] = totalEntities,
                ["total_inserts"] = totalInserts,
                ["total_texts"] = totalTexts,
                ["total_mleaders"] = totalMLeaders,
                ["total_tables"] = totalTables,
                ["total_dimensions"] = totalDims,
                ["overridden_dimensions_count"] = overriddenDimsArr.Count,
                ["layouts"] = layoutsJson,
                ["layers_count"] = layersArr.Count,
                ["xref_layers_count"] = xrefLayersCount,
                ["layers"] = layersOut,
                ["xrefs"] = xrefsArr,
                ["blocks"] = structured["blocks"],
                ["blocks_total_groups"] = structured["blocks_total_groups"],
                ["blocks_truncated"] = structured["blocks_truncated"],
                ["block_inserts"] = structured["block_inserts"],
                ["inserts_truncated"] = structured["inserts_truncated"],
                ["scan_limit_hit"] = structured["scan_limit_hit"],
                ["xrefs_resolved"] = structured["xrefs_resolved"],
                ["pagination"] = structured["pagination"],
                ["limits"] = structured["limits"],
                ["completeness"] = structured["completeness"],
                ["blocks_summary"] = blocksSummary,
                ["attributed_blocks"] = attrBlocksOut,
                ["attributed_blocks_count"] = attributedBlocks.Count,
                ["texts"] = textsArr,
                ["texts_truncated"] = totalTexts > textsArr.Count,
                ["mleaders"] = mleadersArr,
                ["tables"] = tablesArr,
                ["overridden_dimensions"] = overriddenDimsArr,
                ["parser_warnings"] = new JArray(warnings)
            };
            if (modelExtents.IsValid)
            {
                res["model_extents"] = new JArray(
                    Math.Round(modelExtents.MinX, 3), Math.Round(modelExtents.MinY, 3),
                    Math.Round(modelExtents.MaxX, 3), Math.Round(modelExtents.MaxY, 3));
            }
            if (xrefLayersGrouped)
            {
                res["xref_layers_grouped"] = true;
                res["xref_layers_summary"] = xrefLayersSummary;
            }
            if (attrDeduped)
            {
                res["attributed_blocks_deduped_in_chat"] = true;
            }
            // ECO01: full drawing configuration so the agent can inspect/apply .las and
            // manage styles/linetypes/layouts/layer states without AutoCAD installed.
            var extendedCfg = DwgLayerState.BuildExtendedInspection(doc, warnings);
            res["linetypes"] = extendedCfg["linetypes"];
            res["text_styles"] = extendedCfg["text_styles"];
            res["dim_styles"] = extendedCfg["dim_styles"];
            res["layer_states"] = extendedCfg["layer_states"];
            res["parser_warnings"] = new JArray(warnings);
            return res;
        }
    }
}
