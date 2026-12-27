using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// NAT03: native ETRANSMIT-like package builder. Works ONLY on copies in a temp staging folder,
    /// recursively collects XRefs and raster references (reporting missing ones honestly),
    /// rewrites XRef paths to relative or binds them, and produces a ZIP with manifest + report.
    /// </summary>
    internal static class DwgEtransmitPackager
    {
        private sealed class PackFile
        {
            public string SourcePath;
            public string StagedRel;
            public string Kind; // drawing | xref | raster | support
            public string Sha256;
            public long SizeBytes;
        }

        private sealed class XrefEdge
        {
            public string BlockName;
            public string RawPath;
            public string ResolvedPath;
            public string StagedRel;
            public string Status;
            public string Error;
            public bool IsOverlay;
            public string Owner;
        }

        private sealed class DrawingNode
        {
            public string SourcePath;
            public string StagedRel;
            public readonly List<XrefEdge> Xrefs = new List<XrefEdge>();
            public readonly Dictionary<string, string> RasterStaged = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            public readonly List<JObject> Missing = new List<JObject>();
            public List<string> Warnings = new List<string>();
        }

        private static string Norm(string p)
        {
            try { return Path.GetFullPath(p).TrimEnd('\\', '/').ToLowerInvariant(); }
            catch { return (p ?? "").Trim().ToLowerInvariant(); }
        }

        private static string Sha256(string path)
        {
            using (var sha = SHA256.Create())
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                return BitConverter.ToString(sha.ComputeHash(fs)).Replace("-", "").ToLowerInvariant();
        }

        private static string ToZipPath(string rel) => (rel ?? "").Replace('\\', '/').TrimStart('/');

        private static string MakeRelativePath(string fromDir, string toPath)
        {
            if (string.IsNullOrEmpty(fromDir) || string.IsNullOrEmpty(toPath)) return "";
            try
            {
                var from = new Uri(AppendSlash(Path.GetFullPath(fromDir)));
                var to = new Uri(Path.GetFullPath(toPath));
                if (!string.Equals(from.Scheme, to.Scheme, StringComparison.OrdinalIgnoreCase)) return "";
                var rel = Uri.UnescapeDataString(from.MakeRelativeUri(to).ToString());
                return rel.Replace('/', Path.DirectorySeparatorChar);
            }
            catch { return ""; }
        }

        private static string AppendSlash(string dir) =>
            dir.EndsWith(Path.DirectorySeparatorChar.ToString(), StringComparison.Ordinal) ? dir : dir + Path.DirectorySeparatorChar;

        private static string SafeToken(string name)
        {
            var sb = new StringBuilder();
            foreach (char c in (name ?? ""))
                sb.Append(char.IsLetterOrDigit(c) || c == '_' || c == '-' ? c : '_');
            var s = sb.ToString().Trim('_');
            return string.IsNullOrEmpty(s) ? "file" : s;
        }

        private static string ShortHash(string s)
        {
            using (var sha = SHA256.Create())
                return BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(s ?? ""))).Replace("-", "").Substring(0, 8).ToLowerInvariant();
        }

        private static string[] CollectRootPaths(JObject req)
        {
            var roots = new List<string>();
            string single = (req?.Value<string>("file_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(single)) roots.Add(single);
            if (req?["files"] is JArray arr)
            {
                foreach (var v in arr)
                {
                    string p = v.Type == JTokenType.Object ? (v.Value<string>("file_path") ?? v.Value<string>("path") ?? "") : v.ToString();
                    p = (p ?? "").Trim();
                    if (!string.IsNullOrEmpty(p) && !roots.Contains(p, StringComparer.OrdinalIgnoreCase)) roots.Add(p);
                }
            }
            return roots.ToArray();
        }

        /// <summary>Resolves a path inside the package folder; absolute paths, drive letters and ".." are rejected.</summary>
        internal static string StagedPath(string stageDir, string relative)
        {
            string rel = (relative ?? "").Replace('\\', '/').Trim();
            bool escapes = rel.Length == 0 || rel[0] == '/' || rel.IndexOf(':') >= 0 ||
                           rel.Split('/').Any(part => part.Trim() == "..");
            string root = Path.GetFullPath(stageDir).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
            string full = escapes ? "" : Path.GetFullPath(Path.Combine(root, rel.Replace('/', Path.DirectorySeparatorChar)));
            if (escapes || !full.StartsWith(root, StringComparison.OrdinalIgnoreCase) || full.Length == root.Length)
                throw new ArgumentException($"target_path «{relative}» должен быть относительным путём внутри пакета.");
            return full;
        }

        public static JObject Package(JObject req)
        {
            var warnings = new List<string>();
            string outZipRaw = (req?.Value<string>("output_zip_path") ?? req?.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(outZipRaw))
                throw new ArgumentException("output_zip_path обязателен для etransmit_package.");
            string outZip = Path.GetFullPath(outZipRaw);

            bool relativeXref = req?.Value<bool?>("relative_xref_paths") ?? true;
            bool bindXref = req?.Value<bool?>("bind_xrefs") ?? false;
            bool allowProxySave = req?.Value<bool?>("allow_proxy_save") ?? false;
            string reportFormat = (req?.Value<string>("report_format") ?? "txt").Trim().ToLowerInvariant();
            if (reportFormat != "txt" && reportFormat != "json" && reportFormat != "both") reportFormat = "txt";

            var rootPaths = CollectRootPaths(req);
            if (rootPaths.Length == 0)
                throw new ArgumentException("Укажите file_path или непустой files[] (один или несколько DWG).");
            var rootFull = new List<string>();
            foreach (var rp in rootPaths)
            {
                string full = Path.GetFullPath(rp);
                if (!File.Exists(full)) throw new FileNotFoundException("Исходный чертёж не найден: " + rp, rp);
                if (!rootFull.Contains(full, StringComparer.OrdinalIgnoreCase)) rootFull.Add(full);
            }
            foreach (var r in rootFull)
            {
                if (string.Equals(r, outZip, StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("output_zip_path не может совпадать с исходным чертежом.");
            }

            string stageDir = Path.Combine(Path.GetTempPath(), "aicore_etransmit_" + Guid.NewGuid().ToString("N").Substring(0, 10));
            Directory.CreateDirectory(stageDir);
            try
            {
                var packed = new Dictionary<string, PackFile>(StringComparer.OrdinalIgnoreCase);
                var usedRel = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase); // lower rel -> source lower
                var drawingNodes = new Dictionary<string, DrawingNode>(StringComparer.OrdinalIgnoreCase);
                var missing = new JArray();

                string AllocateStagedRel(string rootBaseDir, string sourceFull, string prefix, string preferredRel = null)
                {
                    string key = Norm(sourceFull);
                    if (packed.TryGetValue(key, out var existing)) return existing.StagedRel;
                    string rel = preferredRel;
                    if (string.IsNullOrEmpty(rel))
                    {
                        string fromRoot = MakeRelativePath(rootBaseDir, sourceFull);
                        if (!string.IsNullOrEmpty(fromRoot) && !Path.IsPathRooted(fromRoot) &&
                            !fromRoot.StartsWith(".." + Path.DirectorySeparatorChar) && fromRoot != "..")
                            rel = fromRoot;
                    }
                    if (string.IsNullOrEmpty(rel))
                        rel = Path.Combine(prefix, SafeToken(Path.GetFileNameWithoutExtension(sourceFull)) + "_" +
                                                ShortHash(sourceFull) + Path.GetExtension(sourceFull));
                    rel = rel.Replace('/', Path.DirectorySeparatorChar).Replace('\\', Path.DirectorySeparatorChar).TrimStart('.', Path.DirectorySeparatorChar);
                    // Avoid two different sources landing in the same staged path.
                    while (usedRel.TryGetValue(rel.ToLowerInvariant(), out string owner) && owner != key)
                    {
                        string dir = Path.GetDirectoryName(rel) ?? "";
                        string name = Path.GetFileNameWithoutExtension(rel);
                        string ext = Path.GetExtension(rel);
                        rel = Path.Combine(dir, name + "_" + ShortHash(sourceFull + usedRel.Count.ToString()) + ext);
                    }
                    usedRel[rel.ToLowerInvariant()] = key;
                    packed[key] = new PackFile
                    {
                        SourcePath = sourceFull, StagedRel = rel,
                        Kind = "support", Sha256 = "", SizeBytes = new FileInfo(sourceFull).Length
                    };
                    return rel;
                }

                var walkingStack = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

                void ProcessDrawing(string full, string stagedRel, string rootBaseDir, int depth)
                {
                    string key = Norm(full);
                    if (depth > 24)
                    {
                        warnings.Add("etransmit: достигнут предел вложенности XRef (24) для " + full);
                        return;
                    }
                    if (drawingNodes.ContainsKey(key)) return;
                    if (!walkingStack.Add(key))
                    {
                        warnings.Add("etransmit: циклическая ссылка XRef остановлена на " + full);
                        return;
                    }
                    try
                    {
                        var node = new DrawingNode { SourcePath = full, StagedRel = stagedRel };
                        drawingNodes[key] = node;
                        var docWarn = new List<string>();
                        CadDocument doc = DwgHelpers.LoadDocument(full, docWarn);
                        node.Warnings.AddRange(docWarn);
                        var dir = Path.GetDirectoryName(full) ?? "";
                        using (var ctx = XrefResolver.BeginScope(full, req, resolveOverride: true))
                        {
                            foreach (var br in doc.BlockRecords)
                            {
                                if (br == null || !XrefResolver.IsXrefBlock(br)) continue;
                                ResolvedXrefRecord rec = null;
                                try { rec = ctx.Resolve(br, doc, dir, 0); }
                                catch (Exception ex) { warnings.Add($"etransmit: XRef '{br.Name}': {ex.Message}"); }
                                var edge = new XrefEdge
                                {
                                    BlockName = br.Name,
                                    RawPath = br.BlockEntity?.XRefPath ?? "",
                                    ResolvedPath = rec?.ResolvedPath ?? "",
                                    Status = rec?.Status ?? "error",
                                    Error = rec?.Error ?? "",
                                    IsOverlay = br.Flags.HasFlag(BlockTypeFlags.XRefOverlay),
                                    Owner = full
                                };
                                node.Xrefs.Add(edge);
                                if (rec != null && rec.Status == "resolved" && !string.IsNullOrEmpty(rec.ResolvedPath) && File.Exists(rec.ResolvedPath))
                                {
                                    string depStaged = AllocateStagedRel(rootBaseDir, rec.ResolvedPath, "_xrefs");
                                    edge.StagedRel = depStaged;
                                    var pf = packed[Norm(rec.ResolvedPath)];
                                    if (pf.Kind == "support") pf.Kind = "xref";
                                    if (depth < 24)
                                        ProcessDrawing(rec.ResolvedPath, depStaged, rootBaseDir, depth + 1);
                                }
                                else
                                {
                                    string status = rec?.Status ?? "missing";
                                    if (status == "unloaded")
                                    {
                                        node.Warnings.Add($"XRef '{br.Name}' выгружен (unloaded): {edge.RawPath}");
                                    }
                                    var miss = new JObject
                                    {
                                        ["kind"] = "xref",
                                        ["owner"] = stagedRel,
                                        ["owner_source"] = full,
                                        ["block_name"] = br.Name,
                                        ["raw_path"] = edge.RawPath,
                                        ["status"] = status,
                                        ["error"] = rec?.Error ?? "",
                                        ["is_overlay"] = edge.IsOverlay
                                    };
                                    node.Missing.Add(miss);
                                    missing.Add(miss);
                                }
                            }

                            // Raster references (all block definitions + layouts)
                            foreach (var blk in doc.BlockRecords)
                            {
                                if (blk?.Entities == null) continue;
                                foreach (var ri in blk.Entities.OfType<RasterImage>())
                                {
                                    if (ri?.Definition == null) continue;
                                    string defName = ri.Definition.Name ?? "";
                                    string defFile = ri.Definition.FileName ?? "";
                                    string located = null;
                                    try { located = ctx.LocateExternalFile(defName, defFile, dir, out bool blocked, out string blockReason); }
                                    catch { located = null; }
                                    if (!string.IsNullOrEmpty(located) && File.Exists(located))
                                    {
                                        string depStaged = AllocateStagedRel(rootBaseDir, located, "_images");
                                        var pf = packed[Norm(located)];
                                        if (pf.Kind == "support") pf.Kind = "raster";
                                        node.RasterStaged[defName] = depStaged;
                                        node.RasterStaged[defFile] = depStaged;
                                    }
                                    else
                                    {
                                        var miss = new JObject
                                        {
                                            ["kind"] = "raster",
                                            ["owner"] = stagedRel,
                                            ["owner_source"] = full,
                                            ["block_name"] = defName,
                                            ["raw_path"] = defFile,
                                            ["status"] = "missing",
                                            ["error"] = "Растровое изображение не найдено"
                                        };
                                        node.Missing.Add(miss);
                                        missing.Add(miss);
                                    }
                                }
                            }
                        }
                    }
                    finally { walkingStack.Remove(key); }
                }

                // Roots first
                foreach (var root in rootFull)
                {
                    string rootBase = Path.GetDirectoryName(root) ?? "";
                    string rootStaged = AllocateStagedRel(rootBase, root, "", Path.GetFileName(root));
                    var pf = packed[Norm(root)];
                    pf.Kind = "drawing";
                    ProcessDrawing(root, rootStaged, rootBase, 0);
                }

                // include_files[]
                if (req?["include_files"] is JArray includeArr)
                {
                    foreach (var iv in includeArr)
                    {
                        string raw = null, preferred = null;
                        if (iv.Type == JTokenType.Object)
                        {
                            raw = iv.Value<string>("file_path") ?? iv.Value<string>("path") ?? "";
                            preferred = iv.Value<string>("target_path") ?? iv.Value<string>("relative_path") ?? null;
                        }
                        else raw = iv.ToString();
                        raw = (raw ?? "").Trim();
                        if (string.IsNullOrEmpty(raw)) continue;
                        string full = null;
                        if (File.Exists(raw)) full = Path.GetFullPath(raw);
                        if (full == null)
                        {
                            foreach (var root in rootFull)
                            {
                                var cand = Path.Combine(Path.GetDirectoryName(root) ?? "", raw);
                                if (File.Exists(cand)) { full = Path.GetFullPath(cand); break; }
                            }
                        }
                        if (full == null)
                        {
                            missing.Add(new JObject
                            {
                                ["kind"] = "include",
                                ["raw_path"] = raw,
                                ["status"] = "missing",
                                ["error"] = "Дополнительный файл не найден"
                            });
                            warnings.Add("etransmit: include_files не найден: " + raw);
                            continue;
                        }
                        if (packed.ContainsKey(Norm(full))) continue;
                        string rel = (preferred ?? "").Trim();
                        if (rel.Length > 0) StagedPath(stageDir, rel); // reject before anything is copied
                        else
                        {
                            string baseDir = Path.GetDirectoryName(rootFull[0]) ?? "";
                            string fromRoot = MakeRelativePath(baseDir, full);
                            if (!string.IsNullOrEmpty(fromRoot) && !Path.IsPathRooted(fromRoot) &&
                                !fromRoot.StartsWith(".." + Path.DirectorySeparatorChar) && fromRoot != "..")
                                rel = fromRoot;
                            else rel = Path.Combine("_attachments", Path.GetFileName(full));
                        }
                        rel = rel.Replace('/', Path.DirectorySeparatorChar).Replace('\\', Path.DirectorySeparatorChar);
                        string relKey = rel.ToLowerInvariant();
                        if (usedRel.ContainsKey(relKey))
                            rel = Path.Combine("_attachments", Path.GetFileNameWithoutExtension(full) + "_" + ShortHash(full) + Path.GetExtension(full));
                        usedRel[rel.ToLowerInvariant()] = Norm(full);
                        packed[Norm(full)] = new PackFile
                        {
                            SourcePath = full, StagedRel = rel, Kind = "support",
                            Sha256 = "", SizeBytes = new FileInfo(full).Length
                        };
                    }
                }

                // Copy all packaged files to staging.
                foreach (var pf in packed.Values)
                {
                    string dst = StagedPath(stageDir, pf.StagedRel);
                    Directory.CreateDirectory(Path.GetDirectoryName(dst) ?? stageDir);
                    File.Copy(pf.SourcePath, dst, true);
                    pf.Sha256 = Sha256(dst);
                    pf.SizeBytes = new FileInfo(dst).Length;
                }
                foreach (var pf in packed.Values.Where(p => p.Kind == "support"))
                {
                    // support files still listed; no special handling
                }

                // Rewrite / bind staged copies.
                int rewrittenXrefs = 0;
                int boundXrefs = 0;
                if (relativeXref || bindXref)
                {
                    foreach (var kv in drawingNodes.ToList())
                    {
                        var node = kv.Value;
                        string stagedFull = Path.Combine(stageDir, node.StagedRel);
                        if (!File.Exists(stagedFull)) continue;
                        var docWarn = new List<string>();
                        CadDocument doc;
                        try { doc = DwgHelpers.LoadDocument(stagedFull, docWarn, forMutation: true); }
                        catch (Exception ex) { warnings.Add($"etransmit: не удалось открыть копию {node.StagedRel}: {ex.Message}"); continue; }
                        bool changed = false;
                        if (bindXref)
                        {
                            var proxies = DwgHelpers.DetectProxies(doc);
                            if (proxies.HasProxies && !allowProxySave)
                            {
                                warnings.Add($"etransmit: XRef-биндинг пропущен для {node.StagedRel} — в чертеже есть прокси-объекты (нужен allow_proxy_save=true).");
                            }
                            else
                            {
                                foreach (var br in doc.BlockRecords.ToList())
                                {
                                    if (br == null || !XrefResolver.IsXrefBlock(br)) continue;
                                    var edge = node.Xrefs.FirstOrDefault(e => string.Equals(e.BlockName, br.Name, StringComparison.OrdinalIgnoreCase));
                                    if (edge == null || string.IsNullOrEmpty(edge.StagedRel)) continue;
                                    string depFull = Path.Combine(stageDir, edge.StagedRel);
                                    if (!File.Exists(depFull)) continue;
                                    try
                                    {
                                        if (br.BlockEntity != null) br.BlockEntity.XRefPath = depFull;
                                        int n = XrefManager.BindXref(doc, br.Name, false, stagedFull, new JObject { ["resolve_xrefs"] = true });
                                        boundXrefs += Math.Max(1, n);
                                        changed = true;
                                    }
                                    catch (Exception ex) { warnings.Add($"etransmit: bind XRef '{br.Name}' не выполнен: {ex.Message}"); }
                                }
                            }
                        }
                        else if (relativeXref)
                        {
                            string hostDir = Path.GetDirectoryName(stagedFull) ?? "";
                            foreach (var br in doc.BlockRecords)
                            {
                                if (br == null || !XrefResolver.IsXrefBlock(br) || br.BlockEntity == null) continue;
                                var edge = node.Xrefs.FirstOrDefault(e => string.Equals(e.BlockName, br.Name, StringComparison.OrdinalIgnoreCase));
                                if (edge == null || string.IsNullOrEmpty(edge.StagedRel)) continue;
                                string depFull = Path.Combine(stageDir, edge.StagedRel);
                                string rel = MakeRelativePath(hostDir, depFull);
                                if (string.IsNullOrEmpty(rel)) rel = Path.GetFileName(depFull);
                                rel = rel.Replace('/', '\\');
                                if (!rel.StartsWith(".", StringComparison.Ordinal) && !Path.IsPathRooted(rel)) rel = ".\\" + rel;
                                if (!string.Equals(br.BlockEntity.XRefPath ?? "", rel, StringComparison.Ordinal))
                                {
                                    br.BlockEntity.XRefPath = rel;
                                    rewrittenXrefs++;
                                    changed = true;
                                }
                            }
                            // Raster image definition relative paths (shared per name in this drawing copy).
                            foreach (var blk in doc.BlockRecords)
                            {
                                if (blk?.Entities == null) continue;
                                foreach (var ri in blk.Entities.OfType<RasterImage>())
                                {
                                    if (ri?.Definition == null) continue;
                                    string mapped = null;
                                    if (!node.RasterStaged.TryGetValue(ri.Definition.Name ?? "", out mapped))
                                        node.RasterStaged.TryGetValue(ri.Definition.FileName ?? "", out mapped);
                                    if (string.IsNullOrEmpty(mapped)) continue;
                                    string depFull = Path.Combine(stageDir, mapped);
                                    string rel = MakeRelativePath(hostDir, depFull).Replace('/', '\\');
                                    if (!string.IsNullOrEmpty(rel)) { ri.Definition.FileName = rel; changed = true; }
                                }
                            }
                        }
                        if (changed)
                        {
                            try
                            {
                                DwgHelpers.SaveDocument(doc, stagedFull, docWarn, overwriteExisting: true);
                                if (packed.TryGetValue(kv.Key, out var modifiedPf) && File.Exists(stagedFull))
                                {
                                    modifiedPf.Sha256 = Sha256(stagedFull);
                                    modifiedPf.SizeBytes = new FileInfo(stagedFull).Length;
                                }
                            }
                            catch (Exception ex) { warnings.Add($"etransmit: не удалось сохранить изменённую копию {node.StagedRel}: {ex.Message}"); }
                        }
                        warnings.AddRange(docWarn.Where(w => !warnings.Contains(w)));
                    }
                }

                // Reports + manifest.
                var filesArr = new JArray();
                foreach (var pf in packed.Values.OrderBy(p => p.StagedRel, StringComparer.OrdinalIgnoreCase))
                {
                    filesArr.Add(new JObject
                    {
                        ["path"] = ToZipPath(pf.StagedRel),
                        ["kind"] = pf.Kind,
                        ["size_bytes"] = pf.SizeBytes,
                        ["sha256"] = pf.Sha256,
                        ["source_path"] = pf.SourcePath
                    });
                }
                var rootsArr = new JArray();
                foreach (var root in rootFull)
                {
                    var pf = packed[Norm(root)];
                    rootsArr.Add(new JObject { ["source_path"] = root, ["package_path"] = ToZipPath(pf.StagedRel) });
                }
                var drawingArr = new JArray();
                foreach (var node in drawingNodes.Values.OrderBy(n => n.StagedRel, StringComparer.OrdinalIgnoreCase))
                {
                    var xrefsArr = new JArray();
                    foreach (var e in node.Xrefs)
                    {
                        xrefsArr.Add(new JObject
                        {
                            ["block_name"] = e.BlockName,
                            ["raw_path"] = e.RawPath,
                            ["resolved_path"] = e.ResolvedPath ?? "",
                            ["package_path"] = ToZipPath(e.StagedRel ?? ""),
                            ["status"] = e.Status ?? "",
                            ["error"] = e.Error ?? "",
                            ["is_overlay"] = e.IsOverlay
                        });
                    }
                    drawingArr.Add(new JObject
                    {
                        ["source_path"] = node.SourcePath,
                        ["package_path"] = ToZipPath(node.StagedRel),
                        ["xrefs"] = xrefsArr,
                        ["missing_references"] = new JArray(node.Missing),
                        ["warnings"] = new JArray(node.Warnings)
                    });
                }
                var manifest = new JObject
                {
                    ["schema"] = "aicore.etransmit.manifest/1",
                    ["generated_utc"] = DateTime.UtcNow.ToString("o"),
                    ["relative_xref_paths"] = relativeXref,
                    ["bind_xrefs"] = bindXref,
                    ["roots"] = rootsArr,
                    ["files"] = filesArr,
                    ["drawings"] = drawingArr,
                    ["missing_references"] = missing,
                    ["warnings"] = new JArray(warnings),
                    ["summary"] = new JObject
                    {
                        ["files_count"] = packed.Count,
                        ["roots_count"] = rootFull.Count,
                        ["drawings_count"] = drawingNodes.Count,
                        ["missing_references_count"] = missing.Count,
                        ["rewritten_xrefs"] = rewrittenXrefs,
                        ["bound_xrefs"] = boundXrefs
                    }
                };

                string reportName = "transmittal_report.txt";
                string manifestName = "manifest.json";
                if (reportFormat == "txt" || reportFormat == "both")
                {
                    var sb = new StringBuilder();
                    sb.AppendLine("AiCore ETRANSMIT package report");
                    sb.AppendLine("Generated (UTC): " + DateTime.UtcNow.ToString("o"));
                    sb.AppendLine("Root drawings: " + rootFull.Count);
                    sb.AppendLine("Files in package: " + packed.Count);
                    sb.AppendLine("Missing references: " + missing.Count);
                    sb.AppendLine("Relative XRef paths: " + (relativeXref ? "yes" : "no"));
                    sb.AppendLine("Bind XRefs: " + (bindXref ? "yes" : "no"));
                    sb.AppendLine();
                    sb.AppendLine("== Drawings and XRef tree ==");
                    foreach (var node in drawingNodes.Values.OrderBy(n => n.StagedRel, StringComparer.OrdinalIgnoreCase))
                    {
                        sb.AppendLine("- " + ToZipPath(node.StagedRel) + "  (source: " + node.SourcePath + ")");
                        foreach (var e in node.Xrefs)
                            sb.AppendLine("    XRef '" + e.BlockName + "' -> " + (e.StagedRel != null ? ToZipPath(e.StagedRel) : "(missing)") +
                                          "  [" + e.Status + "]  raw=" + e.RawPath);
                    }
                    sb.AppendLine();
                    sb.AppendLine("== Files ==");
                    foreach (var pf in packed.Values.OrderBy(p => p.StagedRel, StringComparer.OrdinalIgnoreCase))
                        sb.AppendLine(ToZipPath(pf.StagedRel) + "  " + pf.SizeBytes + " bytes  " + pf.Kind + "  sha256=" + pf.Sha256);
                    sb.AppendLine();
                    sb.AppendLine("== Missing references ==");
                    if (missing.Count == 0) sb.AppendLine("(none)");
                    else foreach (var mv in missing.OfType<JObject>())
                        sb.AppendLine("- " + mv.Value<string>("kind") + " owner=" + mv.Value<string>("owner") +
                                      " block=" + mv.Value<string>("block_name") + " raw=" + mv.Value<string>("raw_path") +
                                      " status=" + mv.Value<string>("status"));
                    sb.AppendLine();
                    sb.AppendLine("== Warnings ==");
                    if (warnings.Count == 0) sb.AppendLine("(none)");
                    else foreach (var w in warnings) sb.AppendLine("- " + w);
                    File.WriteAllText(Path.Combine(stageDir, reportName), sb.ToString(), new UTF8Encoding(false));
                }
                if (reportFormat == "json" || reportFormat == "both")
                    File.WriteAllText(Path.Combine(stageDir, manifestName), manifest.ToString(Newtonsoft.Json.Formatting.Indented), new UTF8Encoding(false));
                else
                    File.WriteAllText(Path.Combine(stageDir, manifestName), manifest.ToString(Newtonsoft.Json.Formatting.None), new UTF8Encoding(false));

                // Build ZIP atomically (temp sibling -> replace).
                Directory.CreateDirectory(Path.GetDirectoryName(outZip) ?? ".");
                string tmpZip = outZip + ".aicore_tmp_" + Guid.NewGuid().ToString("N").Substring(0, 8);
                try
                {
                    using (var fs = new FileStream(tmpZip, FileMode.Create, FileAccess.ReadWrite, FileShare.None))
                    using (var zip = new ZipArchive(fs, ZipArchiveMode.Create))
                    {
                        foreach (var file in Directory.GetFiles(stageDir, "*", SearchOption.AllDirectories))
                        {
                            string rel = file.Substring(stageDir.Length).TrimStart(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                            string entryName = ToZipPath(rel);
                            var entry = zip.CreateEntry(entryName, CompressionLevel.Optimal);
                            using (var es = entry.Open())
                            using (var src = File.OpenRead(file))
                                src.CopyTo(es);
                        }
                    }
                    if (File.Exists(outZip)) File.Replace(tmpZip, outZip, null);
                    else File.Move(tmpZip, outZip);
                }
                finally
                {
                    try { if (File.Exists(tmpZip)) File.Delete(tmpZip); } catch { }
                }

                return new JObject
                {
                    ["engine"] = "AiDwgCore native ETRANSMIT packager",
                    ["saved"] = true,
                    ["output_path"] = outZip,
                    ["output_zip_path"] = outZip,
                    ["size_bytes"] = new FileInfo(outZip).Length,
                    ["files_count"] = packed.Count,
                    ["roots_count"] = rootFull.Count,
                    ["drawings_count"] = drawingNodes.Count,
                    ["missing_references_count"] = missing.Count,
                    ["missing_references"] = missing,
                    ["rewritten_xrefs"] = rewrittenXrefs,
                    ["bound_xrefs"] = boundXrefs,
                    ["relative_xref_paths"] = relativeXref,
                    ["bind_xrefs"] = bindXref,
                    ["report_format"] = reportFormat,
                    ["report_file"] = (reportFormat == "txt" || reportFormat == "both") ? reportName : "",
                    ["manifest_file"] = manifestName,
                    ["manifest"] = manifest,
                    ["warnings"] = new JArray(warnings),
                    ["source_untouched"] = true
                };
            }
            finally
            {
                try { if (Directory.Exists(stageDir)) Directory.Delete(stageDir, true); } catch { }
            }
        }
    }
}
