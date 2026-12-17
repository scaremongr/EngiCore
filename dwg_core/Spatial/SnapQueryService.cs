using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    internal static class SnapQueryService
    {
        internal static string ComputeFileSha256Hex(string filePath)
        {
            if (string.IsNullOrWhiteSpace(filePath) || !File.Exists(filePath))
                return "";
            using (var sha = SHA256.Create())
            using (var fs = File.OpenRead(filePath))
            {
                byte[] hash = sha.ComputeHash(fs);
                return BitConverter.ToString(hash).Replace("-", "").ToLowerInvariant();
            }
        }

        internal static JArray ParseInsertPathArray(string insertPath)
        {
            var arr = new JArray();
            if (string.IsNullOrEmpty(insertPath))
                return arr;
            foreach (string rawPart in insertPath.Split(new[] { '/' }, StringSplitOptions.RemoveEmptyEntries))
            {
                string part = rawPart.Trim();
                int lb = part.IndexOf('[');
                if (lb > 0 && part.EndsWith("]", StringComparison.Ordinal))
                {
                    string h = part.Substring(0, lb);
                    string inner = part.Substring(lb + 1, part.Length - lb - 2);
                    var rc = inner.Split(',');
                    if (rc.Length == 2 &&
                        int.TryParse(rc[0], out int row) &&
                        int.TryParse(rc[1], out int col))
                    {
                        arr.Add(new JObject
                        {
                            ["handle"] = h,
                            ["row"] = row,
                            ["col"] = col
                        });
                        continue;
                    }
                }
                arr.Add(new JObject { ["handle"] = part });
            }
            return arr;
        }

        public static JObject QuerySnaps(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            if (string.IsNullOrWhiteSpace(path))
                throw new ArgumentException("Параметр file_path обязателен для query_snaps.");

            var guard = FileBoundaryGuard.FromRequest(req);
            if (!guard.IsReadAllowed(path, "", out string readErr))
                throw new UnauthorizedAccessException(readErr);
            if (!File.Exists(path))
                throw new FileNotFoundException($"Файл DWG не найден: {path}", path);

            string docSha256 = ComputeFileSha256Hex(path);
            string expectedSha = (req.Value<string>("expected_sha256") ?? req.Value<string>("expected_revision") ?? "").Trim().ToLowerInvariant();
            if (!string.IsNullOrEmpty(expectedSha) && !string.Equals(expectedSha, docSha256, StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidOperationException(
                    $"stale_revision: ревизия документа изменилась (ожидалась '{expectedSha}', фактическая '{docSha256}').");
            }

            if (!(req["center"] is JArray cArr) || cArr.Count < 2)
                throw new ArgumentException("Параметр center:[x,y] обязателен для query_snaps.");
            double cx = cArr[0].Value<double>();
            double cy = cArr[1].Value<double>();
            if (double.IsNaN(cx) || double.IsInfinity(cx) || double.IsNaN(cy) || double.IsInfinity(cy))
                throw new ArgumentException("Некорректные координаты center для query_snaps.");

            if (req["radius"] == null)
                throw new ArgumentException("Параметр radius обязателен для query_snaps.");
            double radius = req["radius"].Value<double>();
            if (double.IsNaN(radius) || double.IsInfinity(radius) || radius < 0.0)
                throw new ArgumentException("Параметр radius должен быть неотрицательным конечным числом.");

            double tolerance = req.Value<double?>("tolerance") ?? 1e-6;
            if (double.IsNaN(tolerance) || double.IsInfinity(tolerance) || tolerance < 0.0)
                throw new ArgumentException("Параметр tolerance должен быть неотрицательным конечным числом.");

            int maxPieces = Math.Max(1, Math.Min(100000, req.Value<int?>("max_pieces") ?? 20000));
            int maxPairs = Math.Max(1, Math.Min(100000, req.Value<int?>("max_pairs") ?? 20000));
            bool includeViewports = req.Value<bool?>("include_viewports") ?? false;
            string vpFilterReq = (req.Value<string>("viewport_handle") ?? "").Trim();

            var kpKinds = (EntitySnaps.KeyPointKind)0;
            var projKinds = (EntitySnaps.ProjectionKind)0;
            bool wantIntersection = false;

            var parsedKinds = new List<string>();
            if (req["kinds"] is JArray kArr)
            {
                foreach (var kv in kArr)
                {
                    string ks = kv?.ToString()?.Trim().ToLowerInvariant();
                    if (!string.IsNullOrEmpty(ks)) parsedKinds.Add(ks);
                }
            }
            else if (req["kinds"] != null && req["kinds"].Type == JTokenType.String)
            {
                foreach (var ks in req["kinds"].Value<string>().Split(new[] { ',', ';', ' ' }, StringSplitOptions.RemoveEmptyEntries))
                    parsedKinds.Add(ks.Trim().ToLowerInvariant());
            }

            if (parsedKinds.Count == 0)
            {
                kpKinds = EntitySnaps.KeyPointKind.All;
                projKinds = EntitySnaps.ProjectionKind.Nearest | EntitySnaps.ProjectionKind.Perpendicular;
            }
            else
            {
                foreach (string ks in parsedKinds)
                {
                    switch (ks)
                    {
                        case "endpoint": case "e": kpKinds |= EntitySnaps.KeyPointKind.Endpoint; break;
                        case "midpoint": case "m": kpKinds |= EntitySnaps.KeyPointKind.Midpoint; break;
                        case "center": case "c": kpKinds |= EntitySnaps.KeyPointKind.Center; break;
                        case "insertion": case "i": case "insert": kpKinds |= EntitySnaps.KeyPointKind.Insertion; break;
                        case "nearest": case "near": projKinds |= EntitySnaps.ProjectionKind.Nearest; break;
                        case "perpendicular": case "perp": projKinds |= EntitySnaps.ProjectionKind.Perpendicular; break;
                        case "intersection": case "int": wantIntersection = true; break;
                        case "all":
                            kpKinds = EntitySnaps.KeyPointKind.All;
                            projKinds = EntitySnaps.ProjectionKind.Nearest | EntitySnaps.ProjectionKind.Perpendicular;
                            wantIntersection = true;
                            break;
                        default:
                            throw new ArgumentException($"Неподдерживаемый режим привязки kinds: '{ks}'.");
                    }
                }
            }

            var centerPt = new XY(cx, cy);
            var searchWindow = new Box2D(cx - radius, cy - radius, cx + radius, cy + radius);
            var warnings = new List<string>();

            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
                CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
                var allLayouts = DwgHelpers.GetLayouts(doc);
                string reqLayout = (req.Value<string>("layout") ?? "Model").Trim();
                var targetLay = SpatialIndexer.ResolveLayout(doc, reqLayout);
                if (targetLay == null)
                    throw new ArgumentException($"Лист '{reqLayout}' не найден в чертеже.");

                string reqSpace = (req.Value<string>("space") ?? (targetLay.IsPaperSpace ? "P" : "M")).Trim().ToUpperInvariant();
                if (reqSpace != "M" && reqSpace != "P")
                    throw new ArgumentException("Параметр space должен быть 'M' или 'P'.");
                if (!targetLay.IsPaperSpace && reqSpace == "P")
                    throw new ArgumentException($"Лист '{targetLay.Name}' является пространством модели и не содержит space='P'.");

                var xrefRefCache = new Dictionary<string, (string path, string sha)>(StringComparer.OrdinalIgnoreCase);
                foreach (var rec in xrefCtx.AllRecords)
                {
                    if (rec.Status == "resolved" && !string.IsNullOrEmpty(rec.ResolvedPath) && File.Exists(rec.ResolvedPath))
                    {
                        if (!xrefRefCache.ContainsKey(rec.BlockName))
                            xrefRefCache[rec.BlockName] = (rec.ResolvedPath, ComputeFileSha256Hex(rec.ResolvedPath));
                    }
                }

                JObject BuildDocumentRef(SpatialItem item)
                {
                    string refPath = Path.GetFullPath(path);
                    string refSha = docSha256;
                    if (item != null && !string.IsNullOrEmpty(item.XrefName))
                    {
                        string leafXref = item.XrefName.Contains("|")
                            ? item.XrefName.Substring(item.XrefName.LastIndexOf('|') + 1)
                            : item.XrefName;
                        if (xrefRefCache.TryGetValue(leafXref, out var xr))
                        {
                            refPath = xr.path;
                            refSha = xr.sha;
                        }
                    }
                    return new JObject
                    {
                        ["path"] = refPath,
                        ["sha256"] = refSha,
                        ["revision"] = refSha
                    };
                }

                JObject BuildLocator(SpatialItem item, int segment, string indexSpace)
                {
                    string handleHex = item != null ? DwgHelpers.FormatHandle(item.EntityHandle) : "";
                    string vpHex = item?.View != null ? DwgHelpers.FormatHandle(item.View.Handle) : "";
                    string effSpace = item?.View != null ? "M" : indexSpace;
                    return new JObject
                    {
                        ["kind"] = "dwg_entity",
                        ["document_ref"] = BuildDocumentRef(item),
                        ["address"] = new JObject
                        {
                            ["space"] = effSpace,
                            ["layout"] = targetLay.Name,
                            ["handle"] = handleHex,
                            ["viewport_handle"] = vpHex,
                            ["segment"] = segment,
                            ["insert_path"] = ParseInsertPathArray(item?.InsertPath ?? "")
                        }
                    };
                }

                var modelLay = allLayouts.FirstOrDefault(l => !l.IsPaperSpace) ?? targetLay;
                var indices = new List<(string spaceTag, RTree2D<SpatialItem> index)>();
                int unsupportedCount = 0;
                bool anyTruncated = false;
                int totalTestedPieces = 0;
                int totalTestedPairs = 0;

                if (targetLay.IsPaperSpace)
                {
                    if (!string.IsNullOrEmpty(vpFilterReq))
                    {
                        if (!DwgHelpers.TryParseHandle(vpFilterReq, out ulong reqVpHandle))
                            throw new ArgumentException($"Некорректный viewport_handle '{vpFilterReq}'.");
                        Viewport matchedVp = targetLay.Block?.Entities?.OfType<Viewport>()
                            .FirstOrDefault(v => !v.RepresentsPaper && !v.IsInvisible && v.Handle == reqVpHandle);
                        if (matchedVp == null)
                            throw new ArgumentException($"Видовой экран '{vpFilterReq}' не найден на листе '{targetLay.Name}'.");
                        var vpIdx = SpatialIndexer.BuildIndex(modelLay, true, true, out _, expandXrefs: true,
                            arrayWindow: searchWindow, warnings: warnings, viewport: matchedVp);
                        indices.Add(("M", vpIdx));
                    }
                    else
                    {
                        if (reqSpace == "P")
                        {
                            var pIdx = SpatialIndexer.BuildIndex(targetLay, true, true, out _, expandXrefs: true,
                                arrayWindow: searchWindow, warnings: warnings, viewport: null);
                            indices.Add(("P", pIdx));
                        }
                        if (reqSpace == "M" || includeViewports)
                        {
                            if (targetLay.Block?.Entities != null)
                            {
                                foreach (var vp in targetLay.Block.Entities.OfType<Viewport>())
                                {
                                    if (vp.RepresentsPaper || vp.IsInvisible) continue;
                                    try
                                    {
                                        var vpIdx = SpatialIndexer.BuildIndex(modelLay, true, true, out _, expandXrefs: true,
                                            arrayWindow: searchWindow, warnings: warnings, viewport: vp);
                                        indices.Add(("M", vpIdx));
                                    }
                                    catch (Exception ex) when (ex is NotSupportedException || ex is ArgumentException)
                                    {
                                        unsupportedCount++;
                                        warnings.Add($"Видовой экран {DwgHelpers.FormatHandle(vp.Handle)}: {ex.Message}");
                                    }
                                }
                            }
                        }
                    }
                }
                else
                {
                    var mIdx = SpatialIndexer.BuildIndex(targetLay, true, true, out _, expandXrefs: true,
                        arrayWindow: searchWindow, warnings: warnings, viewport: null);
                    indices.Add(("M", mIdx));
                }

                var rawCandidates = new List<(double dist, JObject json)>();
                var overlapsArr = new JArray();

                foreach (var entry in indices)
                {
                    if (kpKinds != 0)
                    {
                        var kp = EntitySnaps.KeyPoints(entry.index, centerPt, radius, kpKinds, tolerance, maxPieces);
                        if (kp.Truncated) anyTruncated = true;
                        unsupportedCount += kp.Unsupported;
                        totalTestedPieces += kp.TestedPieces;
                        foreach (var c in kp.Candidates)
                        {
                            var sp = c.SourcePoint;
                            var jo = new JObject
                            {
                                ["kind"] = c.Kind.ToString().ToLowerInvariant(),
                                ["point"] = new JArray(Math.Round(c.Point.X, 9), Math.Round(c.Point.Y, 9)),
                                ["source_point"] = new JArray(Math.Round(sp.X, 9), Math.Round(sp.Y, 9)),
                                ["distance"] = Math.Round(c.Distance, 9),
                                ["continuous_locus"] = false,
                                ["locator"] = BuildLocator(c.Item, c.Segment, entry.spaceTag)
                            };
                            rawCandidates.Add((c.Distance, jo));
                        }
                    }

                    if (projKinds != 0)
                    {
                        var pr = EntitySnaps.Projections(entry.index, centerPt, radius, projKinds, tolerance, maxPieces);
                        if (pr.Truncated) anyTruncated = true;
                        unsupportedCount += pr.Unsupported;
                        totalTestedPieces += pr.TestedPieces;
                        foreach (var c in pr.Candidates)
                        {
                            var jo = new JObject
                            {
                                ["kind"] = c.Kind.ToString().ToLowerInvariant(),
                                ["point"] = c.Foot.Point.HasValue
                                    ? (JToken)new JArray(Math.Round(c.Foot.Point.Value.X, 9), Math.Round(c.Foot.Point.Value.Y, 9))
                                    : JValue.CreateNull(),
                                ["source_point"] = c.SourcePoint.HasValue
                                    ? (JToken)new JArray(Math.Round(c.SourcePoint.Value.X, 9), Math.Round(c.SourcePoint.Value.Y, 9))
                                    : JValue.CreateNull(),
                                ["distance"] = Math.Round(c.Foot.Distance, 9),
                                ["continuous_locus"] = !c.Foot.Point.HasValue,
                                ["locator"] = BuildLocator(c.Item, c.Foot.Segment, entry.spaceTag)
                            };
                            rawCandidates.Add((c.Foot.Distance, jo));
                        }
                    }

                    if (wantIntersection)
                    {
                        var ir = EntitySnaps.Intersections(entry.index, centerPt, radius, maxPairs, maxPieces);
                        if (ir.Truncated) anyTruncated = true;
                        unsupportedCount += ir.Unsupported;
                        totalTestedPairs += ir.TestedPairs;
                        foreach (var pt in ir.Points)
                        {
                            var spA = pt.A.Item?.View != null ? pt.A.Item.View.PaperToModel.Apply(pt.Point) : pt.Point;
                            var jo = new JObject
                            {
                                ["kind"] = "intersection",
                                ["point"] = new JArray(Math.Round(pt.Point.X, 9), Math.Round(pt.Point.Y, 9)),
                                ["source_point"] = new JArray(Math.Round(spA.X, 9), Math.Round(spA.Y, 9)),
                                ["distance"] = Math.Round(pt.Distance, 9),
                                ["continuous_locus"] = false,
                                ["tangent"] = pt.Tangent,
                                ["segment_a"] = pt.A.Segment,
                                ["segment_b"] = pt.B.Segment,
                                ["locator"] = BuildLocator(pt.A.Item, pt.A.Segment, entry.spaceTag),
                                ["locator_a"] = BuildLocator(pt.A.Item, pt.A.Segment, entry.spaceTag),
                                ["locator_b"] = BuildLocator(pt.B.Item, pt.B.Segment, entry.spaceTag)
                            };
                            rawCandidates.Add((pt.Distance, jo));
                        }
                        foreach (var ov in ir.Overlaps)
                        {
                            overlapsArr.Add(new JObject
                            {
                                ["locator_a"] = BuildLocator(ov.A.Item, ov.A.Segment, entry.spaceTag),
                                ["locator_b"] = BuildLocator(ov.B.Item, ov.B.Segment, entry.spaceTag),
                                ["segment_a"] = ov.A.Segment,
                                ["segment_b"] = ov.B.Segment
                            });
                        }
                    }
                }

                rawCandidates.Sort((a, b) => a.dist.CompareTo(b.dist));
                int closestCount = 0;
                if (rawCandidates.Count > 0)
                {
                    double minDist = rawCandidates[0].dist;
                    foreach (var rc in rawCandidates)
                    {
                        if (rc.dist <= minDist + tolerance) closestCount++;
                        else break;
                    }
                }
                bool ambiguousClosest = closestCount > 1 || (rawCandidates.Count > 0 && rawCandidates[0].json.Value<bool>("continuous_locus"));

                var candArr = new JArray();
                foreach (var rc in rawCandidates)
                    candArr.Add(rc.json);

                bool complete = !anyTruncated && unsupportedCount == 0;
                InteractiveSceneExporter.ResolveUnitsStrings(doc, targetLay.IsPaperSpace, out string unitsCode, out string unitsLabel);
                return new JObject
                {
                    ["engine"] = "AiDwgCore EntitySnaps Dynamic Query v1",
                    ["layout"] = targetLay.Name,
                    ["space"] = reqSpace,
                    ["document_sha256"] = docSha256,
                    ["units"] = unitsCode,
                    ["units_label"] = unitsLabel,
                    ["complete"] = complete,
                    ["truncated"] = anyTruncated,
                    ["unsupported_count"] = unsupportedCount,
                    ["tested_pieces"] = totalTestedPieces,
                    ["tested_pairs"] = totalTestedPairs,
                    ["closest_count"] = closestCount,
                    ["ambiguous_closest"] = ambiguousClosest,
                    ["candidates_count"] = candArr.Count,
                    ["candidates"] = candArr,
                    ["overlaps"] = overlapsArr,
                    ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                    ["parser_warnings"] = new JArray(warnings)
                };
            }
        }
    }
}
