using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Diff
{
    /// <summary>
    /// W4-02: Private Golden Corpus verification runner (CLI: --verify-corpus, op: "verify_corpus").
    /// Supports either an explicit corpus.json manifest or zero-config directory auto-discovery
    /// pairing *.dwg/*.dxf with *.reference.pdf / *.ref.pdf / *.autocad.pdf / reference/&lt;stem&gt;.pdf.
    /// Exports each drawing with AiDwgCore, compares via PdfVisualComparer, and writes report.json + report.html.
    /// </summary>
    internal static class GoldenCorpusRunner
    {
        private sealed class CorpusCaseSpec
        {
            public string Id;
            public string Discipline;
            public string DwgPath;
            public string ReferencePdf;
            public string Layout;
            public string CtbPath;
            public double? MinSsim;
            public double? MinInkSsim;
            public double? MinTextRecall;
            public double? MaxBboxDriftMm;
        }

        public static JObject RunCorpus(JObject req)
        {
            if (req == null)
                throw new ArgumentNullException(nameof(req));

            string corpusDir = (req.Value<string>("corpus_dir") ?? req.Value<string>("dir") ?? "").Trim();
            if (string.IsNullOrEmpty(corpusDir))
                throw new ArgumentException("Параметр corpus_dir обязателен для verify_corpus.");
            if (!Directory.Exists(corpusDir))
                throw new DirectoryNotFoundException($"Каталог корпуса не найден: {corpusDir}");
            corpusDir = Path.GetFullPath(corpusDir);

            string outputDir = (req.Value<string>("output_dir") ?? req.Value<string>("out_dir") ?? "").Trim();
            if (string.IsNullOrEmpty(outputDir))
                outputDir = Path.Combine(corpusDir, "_report");
            outputDir = Path.GetFullPath(outputDir);
            Directory.CreateDirectory(outputDir);

            int defaultDpi = req.Value<int?>("dpi") ?? 150;
            int defaultMaxPx = req.Value<int?>("max_px") ?? 2200;
            string defaultRasterizer = (req.Value<string>("rasterizer") ?? "auto").Trim();
            double defaultMinSsim = req.Value<double?>("min_ssim") ?? 0.90;
            double defaultMinInkSsim = req.Value<double?>("min_ink_ssim") ?? 0.0;
            double defaultMinTextRecall = req.Value<double?>("min_text_recall") ?? 0.90;
            double defaultMaxBboxDriftMm = req.Value<double?>("max_bbox_drift_mm") ?? 5.0;

            var sw = Stopwatch.StartNew();
            var specs = LoadCaseSpecs(
                corpusDir,
                outputDir,
                ref defaultDpi,
                ref defaultMaxPx,
                ref defaultRasterizer,
                ref defaultMinSsim,
                ref defaultMinInkSsim,
                ref defaultMinTextRecall,
                ref defaultMaxBboxDriftMm);

            var caseResults = new JArray();
            var disciplineStats = new Dictionary<string, (int total, int passed, int failed, int errored, double ssimSum, double textSum, int metricCount, int textCount)>(StringComparer.OrdinalIgnoreCase);

            int passedCount = 0;
            int failedCount = 0;
            int erroredCount = 0;

            foreach (var spec in specs)
            {
                var caseSw = Stopwatch.StartNew();
                string safeId = SanitizeFileName(spec.Id);
                string caseDir = Path.Combine(outputDir, safeId);
                string diffDir = Path.Combine(caseDir, "diff");
                string actualPdf = Path.Combine(caseDir, "actual.pdf");
                Directory.CreateDirectory(caseDir);

                double minSsim = spec.MinSsim ?? defaultMinSsim;
                double minInkSsim = spec.MinInkSsim ?? defaultMinInkSsim;
                double minTextRecall = spec.MinTextRecall ?? defaultMinTextRecall;
                double maxBboxDriftMm = spec.MaxBboxDriftMm ?? defaultMaxBboxDriftMm;

                JObject caseObj = new JObject
                {
                    ["id"] = spec.Id,
                    ["discipline"] = spec.Discipline,
                    ["dwg"] = spec.DwgPath,
                    ["reference_pdf"] = spec.ReferencePdf,
                    ["actual_pdf"] = actualPdf,
                    ["layout"] = spec.Layout ?? "",
                    ["ctb_path"] = spec.CtbPath ?? ""
                };

                bool isPass = false;
                bool isErr = false;
                double? caseSsim = null;
                double? caseInkSsim = null;
                double? caseTextRecall = null;
                double? caseMaxDrift = null;

                try
                {
                    if (string.IsNullOrEmpty(spec.DwgPath) || !File.Exists(spec.DwgPath))
                        throw new FileNotFoundException("DWG/DXF файл не найден.", spec.DwgPath ?? "");
                    if (string.IsNullOrEmpty(spec.ReferencePdf) || !File.Exists(spec.ReferencePdf))
                        throw new FileNotFoundException("Эталонный PDF не найден.", spec.ReferencePdf ?? "");

                    var exportReq = new JObject
                    {
                        ["file_path"] = spec.DwgPath,
                        ["format"] = "pdf",
                        ["output_path"] = actualPdf
                    };
                    if (!string.IsNullOrWhiteSpace(spec.Layout))
                        exportReq["layouts"] = new JArray(spec.Layout.Trim());
                    if (!string.IsNullOrWhiteSpace(spec.CtbPath) && File.Exists(spec.CtbPath))
                        exportReq["plot_style_path"] = spec.CtbPath;

                    DwgRenderer.ExportVector(exportReq);

                    var cmpReq = new JObject
                    {
                        ["actual_pdf"] = actualPdf,
                        ["reference_pdf"] = spec.ReferencePdf,
                        ["diff_dir"] = diffDir,
                        ["dpi"] = defaultDpi,
                        ["max_px"] = defaultMaxPx,
                        ["rasterizer"] = defaultRasterizer,
                        ["min_ssim"] = minSsim,
                        ["min_ink_ssim"] = minInkSsim,
                        ["min_text_recall"] = minTextRecall,
                        ["max_bbox_drift_mm"] = maxBboxDriftMm
                    };
                    var cmp = PdfVisualComparer.Compare(cmpReq);
                    var summary = cmp["summary"] as JObject;

                    isPass = cmp.Value<bool>("passed");
                    caseSsim = summary?.Value<double?>("min_ssim");
                    caseInkSsim = summary?.Value<double?>("min_ink_ssim");
                    caseTextRecall = summary?.Value<double?>("min_text_recall");
                    caseMaxDrift = summary?.Value<double?>("max_bbox_drift_mm");

                    caseObj["status"] = isPass ? "PASS" : "FAIL";
                    caseObj["passed"] = isPass;
                    caseObj["raster_backend"] = cmp.Value<string>("raster_backend") ?? "";
                    caseObj["page_count_match"] = cmp.Value<bool>("page_count_match");
                    caseObj["failures"] = cmp["failures"];
                    caseObj["warnings"] = cmp["warnings"];
                    caseObj["summary"] = summary ?? new JObject();
                    caseObj["thresholds"] = cmp["thresholds"] ?? new JObject();

                    // Collect compact missing texts & diff PNG links for report
                    var diffPngs = new JArray();
                    var missingTexts = new JArray();
                    if (cmp["pages"] is JArray pages)
                    {
                        foreach (var pg in pages.OfType<JObject>())
                        {
                            string dp = pg.Value<string>("diff_png") ?? "";
                            if (!string.IsNullOrEmpty(dp))
                                diffPngs.Add(MakeRelativePath(outputDir, dp));
                            if (pg["missing_texts"] is JArray mt)
                            {
                                foreach (var tok in mt)
                                {
                                    if (missingTexts.Count < 12)
                                        missingTexts.Add(tok.ToString());
                                }
                            }
                        }
                    }
                    caseObj["diff_pngs"] = diffPngs;
                    caseObj["missing_texts"] = missingTexts;
                    caseObj["error"] = "";
                }
                catch (Exception ex)
                {
                    isErr = true;
                    caseObj["status"] = "ERROR";
                    caseObj["passed"] = false;
                    caseObj["error"] = ex.Message;
                    caseObj["diff_pngs"] = new JArray();
                    caseObj["missing_texts"] = new JArray();
                }

                caseSw.Stop();
                caseObj["elapsed_ms"] = caseSw.ElapsedMilliseconds;
                caseResults.Add(caseObj);

                if (isErr) erroredCount++;
                else if (isPass) passedCount++;
                else failedCount++;

                string discKey = string.IsNullOrWhiteSpace(spec.Discipline) ? "General" : spec.Discipline.Trim();
                if (!disciplineStats.TryGetValue(discKey, out var st))
                    st = (0, 0, 0, 0, 0.0, 0.0, 0, 0);
                st.total++;
                if (isErr) st.errored++;
                else if (isPass) st.passed++;
                else st.failed++;
                if (caseSsim.HasValue)
                {
                    st.ssimSum += caseSsim.Value;
                    st.metricCount++;
                }
                if (caseTextRecall.HasValue)
                {
                    st.textSum += caseTextRecall.Value;
                    st.textCount++;
                }
                disciplineStats[discKey] = st;
            }

            sw.Stop();

            var byDiscArr = new JArray();
            foreach (var kv in disciplineStats.OrderBy(k => k.Key, StringComparer.OrdinalIgnoreCase))
            {
                var st = kv.Value;
                byDiscArr.Add(new JObject
                {
                    ["discipline"] = kv.Key,
                    ["total"] = st.total,
                    ["passed"] = st.passed,
                    ["failed"] = st.failed,
                    ["errored"] = st.errored,
                    ["avg_min_ssim"] = st.metricCount > 0 ? Math.Round(st.ssimSum / st.metricCount, 4) : 0.0,
                    ["avg_text_recall"] = st.textCount > 0 ? Math.Round(st.textSum / st.textCount, 4) : (double?)null
                });
            }

            bool allPassed = specs.Count > 0 && failedCount == 0 && erroredCount == 0;
            string reportJsonPath = Path.Combine(outputDir, "report.json");
            string reportHtmlPath = Path.Combine(outputDir, "report.html");

            var result = new JObject
            {
                ["corpus_dir"] = corpusDir,
                ["output_dir"] = outputDir,
                ["total_cases"] = specs.Count,
                ["passed_cases"] = passedCount,
                ["failed_cases"] = failedCount,
                ["errored_cases"] = erroredCount,
                ["all_passed"] = allPassed,
                ["elapsed_ms"] = sw.ElapsedMilliseconds,
                ["defaults"] = new JObject
                {
                    ["dpi"] = defaultDpi,
                    ["max_px"] = defaultMaxPx,
                    ["rasterizer"] = defaultRasterizer,
                    ["min_ssim"] = defaultMinSsim,
                    ["min_ink_ssim"] = defaultMinInkSsim,
                    ["min_text_recall"] = defaultMinTextRecall,
                    ["max_bbox_drift_mm"] = defaultMaxBboxDriftMm
                },
                ["by_discipline"] = byDiscArr,
                ["cases"] = caseResults,
                ["report_json"] = reportJsonPath,
                ["report_html"] = reportHtmlPath
            };

            File.WriteAllText(reportJsonPath, result.ToString(Formatting.Indented), new UTF8Encoding(false));
            File.WriteAllText(reportHtmlPath, BuildHtmlReport(result), new UTF8Encoding(false));

            return result;
        }

        private static List<CorpusCaseSpec> LoadCaseSpecs(
            string corpusDir,
            string outputDir,
            ref int dpi,
            ref int maxPx,
            ref string rasterizer,
            ref double minSsim,
            ref double minInkSsim,
            ref double minTextRecall,
            ref double maxBboxDriftMm)
        {
            string manifestPath = Path.Combine(corpusDir, "corpus.json");
            if (File.Exists(manifestPath))
            {
                var root = JObject.Parse(File.ReadAllText(manifestPath, Encoding.UTF8));
                if (root["defaults"] is JObject defs)
                {
                    if (defs["dpi"] != null) dpi = defs.Value<int>("dpi");
                    if (defs["max_px"] != null) maxPx = defs.Value<int>("max_px");
                    if (defs["rasterizer"] != null) rasterizer = (defs.Value<string>("rasterizer") ?? rasterizer).Trim();
                    if (defs["min_ssim"] != null) minSsim = defs.Value<double>("min_ssim");
                    if (defs["min_ink_ssim"] != null) minInkSsim = defs.Value<double>("min_ink_ssim");
                    if (defs["min_text_recall"] != null) minTextRecall = defs.Value<double>("min_text_recall");
                    if (defs["max_bbox_drift_mm"] != null) maxBboxDriftMm = defs.Value<double>("max_bbox_drift_mm");
                }

                var list = new List<CorpusCaseSpec>();
                if (root["cases"] is JArray arr)
                {
                    int idx = 1;
                    foreach (var c in arr.OfType<JObject>())
                    {
                        string dwgRel = (c.Value<string>("dwg") ?? c.Value<string>("file") ?? "").Trim();
                        string refRel = (c.Value<string>("reference_pdf") ?? c.Value<string>("ref_pdf") ?? "").Trim();
                        string ctbRel = (c.Value<string>("ctb_path") ?? c.Value<string>("plot_style_path") ?? "").Trim();
                        string dwgFull = ResolvePath(corpusDir, dwgRel);
                        string refFull = ResolvePath(corpusDir, refRel);
                        string ctbFull = string.IsNullOrEmpty(ctbRel) ? "" : ResolvePath(corpusDir, ctbRel);
                        string id = (c.Value<string>("id") ?? "").Trim();
                        if (string.IsNullOrEmpty(id))
                            id = string.IsNullOrEmpty(dwgFull) ? $"case_{idx}" : Path.GetFileNameWithoutExtension(dwgFull);
                        string disc = (c.Value<string>("discipline") ?? "").Trim();
                        if (string.IsNullOrEmpty(disc))
                            disc = InferDiscipline(corpusDir, dwgFull);

                        list.Add(new CorpusCaseSpec
                        {
                            Id = id,
                            Discipline = disc,
                            DwgPath = dwgFull,
                            ReferencePdf = refFull,
                            Layout = (c.Value<string>("layout") ?? "").Trim(),
                            CtbPath = ctbFull,
                            MinSsim = c.Value<double?>("min_ssim"),
                            MinInkSsim = c.Value<double?>("min_ink_ssim"),
                            MinTextRecall = c.Value<double?>("min_text_recall"),
                            MaxBboxDriftMm = c.Value<double?>("max_bbox_drift_mm")
                        });
                        idx++;
                    }
                }
                return list;
            }

            // Zero-config auto-discovery
            var discovered = new List<CorpusCaseSpec>();
            var usedIds = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            string normalizedOut = EnsureTrailingSeparator(outputDir);
            string defaultReportDir = EnsureTrailingSeparator(Path.Combine(corpusDir, "_report"));

            var cadFiles = Directory.GetFiles(corpusDir, "*.*", SearchOption.AllDirectories)
                .Where(f =>
                {
                    string ext = Path.GetExtension(f).ToLowerInvariant();
                    if (ext != ".dwg" && ext != ".dxf") return false;
                    string full = Path.GetFullPath(f);
                    if (full.StartsWith(normalizedOut, StringComparison.OrdinalIgnoreCase)) return false;
                    if (full.StartsWith(defaultReportDir, StringComparison.OrdinalIgnoreCase)) return false;
                    return true;
                })
                .OrderBy(f => f, StringComparer.OrdinalIgnoreCase)
                .ToList();

            foreach (var cadFile in cadFiles)
            {
                string dir = Path.GetDirectoryName(cadFile) ?? corpusDir;
                string stem = Path.GetFileNameWithoutExtension(cadFile);
                string[] refCandidates =
                {
                    Path.Combine(dir, stem + ".reference.pdf"),
                    Path.Combine(dir, stem + ".ref.pdf"),
                    Path.Combine(dir, stem + ".autocad.pdf"),
                    Path.Combine(dir, "reference", stem + ".pdf"),
                    Path.Combine(corpusDir, "reference", stem + ".pdf")
                };

                string foundRef = refCandidates.FirstOrDefault(File.Exists);
                if (foundRef == null)
                    continue;

                string ctb = "";
                string sibCtb = Path.Combine(dir, stem + ".ctb");
                string sibStb = Path.Combine(dir, stem + ".stb");
                if (File.Exists(sibCtb)) ctb = sibCtb;
                else if (File.Exists(sibStb)) ctb = sibStb;

                string baseId = stem;
                string id = baseId;
                int suffix = 2;
                while (!usedIds.Add(id))
                    id = baseId + "_" + suffix++;

                discovered.Add(new CorpusCaseSpec
                {
                    Id = id,
                    Discipline = InferDiscipline(corpusDir, cadFile),
                    DwgPath = cadFile,
                    ReferencePdf = foundRef,
                    Layout = "",
                    CtbPath = ctb
                });
            }

            return discovered;
        }

        private static string InferDiscipline(string corpusDir, string filePath)
        {
            if (string.IsNullOrEmpty(filePath)) return "General";
            try
            {
                string rel = MakeRelativePath(corpusDir, filePath).Replace('\\', '/');
                int slash = rel.IndexOf('/');
                if (slash > 0)
                {
                    string folder = rel.Substring(0, slash).Trim();
                    string up = folder.ToUpperInvariant();
                    switch (up)
                    {
                        case "AR":
                        case "АР":
                            return "АР";
                        case "KJ":
                        case "КЖ":
                            return "КЖ";
                        case "OV":
                        case "ОВ":
                            return "ОВ";
                        case "VK":
                        case "ВК":
                            return "ВК";
                        case "EOM":
                        case "ЭОМ":
                            return "ЭОМ";
                        case "GP":
                        case "ГП":
                            return "ГП";
                        case "SPDS":
                        case "СПДС":
                            return "СПДС";
                        case "MECH":
                        case "МАШИНОСТРОЕНИЕ":
                            return "Машиностроение";
                        default:
                            return folder;
                    }
                }
            }
            catch { }
            return "General";
        }

        private static string ResolvePath(string baseDir, string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return "";
            if (Path.IsPathRooted(path)) return Path.GetFullPath(path);
            return Path.GetFullPath(Path.Combine(baseDir, path));
        }

        private static string EnsureTrailingSeparator(string path)
        {
            string full = Path.GetFullPath(path);
            if (!full.EndsWith(Path.DirectorySeparatorChar.ToString()) && !full.EndsWith(Path.AltDirectorySeparatorChar.ToString()))
                full += Path.DirectorySeparatorChar;
            return full;
        }

        private static string MakeRelativePath(string baseDir, string targetPath)
        {
            try
            {
                var baseUri = new Uri(EnsureTrailingSeparator(baseDir));
                var targetUri = new Uri(Path.GetFullPath(targetPath));
                if (baseUri.Scheme != targetUri.Scheme)
                    return targetPath;
                return Uri.UnescapeDataString(baseUri.MakeRelativeUri(targetUri).ToString());
            }
            catch
            {
                return targetPath;
            }
        }

        private static string SanitizeFileName(string name)
        {
            if (string.IsNullOrWhiteSpace(name)) return "case";
            var invalid = Path.GetInvalidFileNameChars();
            var sb = new StringBuilder(name.Length);
            foreach (char ch in name.Trim())
            {
                if (invalid.Contains(ch) || ch == ' ' || ch == '/' || ch == '\\')
                    sb.Append('_');
                else
                    sb.Append(ch);
            }
            return sb.Length > 0 ? sb.ToString() : "case";
        }

        private static string Enc(string s) => WebUtility.HtmlEncode(s ?? "");

        private static string BuildHtmlReport(JObject r)
        {
            int total = r.Value<int>("total_cases");
            int passed = r.Value<int>("passed_cases");
            int failed = r.Value<int>("failed_cases");
            int errored = r.Value<int>("errored_cases");
            long elapsedMs = r.Value<long>("elapsed_ms");
            bool allPass = r.Value<bool>("all_passed");

            var sb = new StringBuilder();
            sb.AppendLine("<!DOCTYPE html>");
            sb.AppendLine("<html lang=\"ru\"><head><meta charset=\"utf-8\">");
            sb.AppendLine("<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
            sb.AppendLine("<title>AiDwgCore · Golden Corpus Report</title>");
            sb.AppendLine("<style>");
            sb.AppendLine("body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;margin:0;padding:24px;background:#f4f6f9;color:#1b2430;}");
            sb.AppendLine("@media (prefers-color-scheme:dark){body{background:#12161c;color:#e6edf3;} .card,.tbl{background:#1b222c;border-color:#2d3748;} th{background:#232c38;} .muted{color:#9aa7b8;}}");
            sb.AppendLine("h1{margin:0 0 6px;font-size:22px;} .muted{color:#5c6773;font-size:13px;}");
            sb.AppendLine(".kpis{display:flex;flex-wrap:wrap;gap:12px;margin:18px 0;}");
            sb.AppendLine(".card{background:#fff;border:1px solid #d9e0e8;border-radius:10px;padding:14px 18px;min-width:120px;}");
            sb.AppendLine(".kpi-val{font-size:24px;font-weight:700;} .kpi-lbl{font-size:12px;opacity:.75;}");
            sb.AppendLine(".ok{color:#15803d;} .bad{color:#b91c1c;} .err{color:#b45309;}");
            sb.AppendLine(".badge{display:inline-block;padding:2px 8px;border-radius:999px;font-size:11px;font-weight:700;color:#fff;}");
            sb.AppendLine(".b-pass{background:#16a34a;} .b-fail{background:#dc2626;} .b-err{background:#d97706;}");
            sb.AppendLine("table.tbl{width:100%;border-collapse:collapse;background:#fff;border:1px solid #d9e0e8;border-radius:10px;overflow:hidden;margin:14px 0 24px;font-size:13px;}");
            sb.AppendLine("th,td{padding:9px 12px;border-bottom:1px solid rgba(128,128,128,.2);text-align:left;vertical-align:top;}");
            sb.AppendLine("th{background:#eef2f6;font-weight:600;} tr:last-child td{border-bottom:none;}");
            sb.AppendLine("img.thumb{max-width:220px;max-height:140px;border:1px solid rgba(128,128,128,.3);border-radius:4px;display:block;margin-top:4px;}");
            sb.AppendLine("code{font-size:12px;background:rgba(128,128,128,.12);padding:1px 4px;border-radius:3px;}");
            sb.AppendLine("</style></head><body>");

            sb.AppendLine($"<h1>AiDwgCore · Отчёт регрессии Golden Corpus <span class=\"badge {(allPass ? "b-pass" : "b-fail")}\">{(allPass ? "ALL PASSED" : "ISSUES FOUND")}</span></h1>");
            sb.AppendLine($"<div class=\"muted\">Корпус: <code>{Enc(r.Value<string>("corpus_dir"))}</code> &middot; Время: {elapsedMs} мс</div>");

            sb.AppendLine("<div class=\"kpis\">");
            sb.AppendLine($"<div class=\"card\"><div class=\"kpi-val\">{total}</div><div class=\"kpi-lbl\">Всего чертежей</div></div>");
            sb.AppendLine($"<div class=\"card\"><div class=\"kpi-val ok\">{passed}</div><div class=\"kpi-lbl\">PASS</div></div>");
            sb.AppendLine($"<div class=\"card\"><div class=\"kpi-val bad\">{failed}</div><div class=\"kpi-lbl\">FAIL</div></div>");
            sb.AppendLine($"<div class=\"card\"><div class=\"kpi-val err\">{errored}</div><div class=\"kpi-lbl\">ERROR</div></div>");
            sb.AppendLine("</div>");

            sb.AppendLine("<h2>Сводка по разделам</h2>");
            sb.AppendLine("<table class=\"tbl\"><thead><tr><th>Раздел</th><th>Всего</th><th>PASS</th><th>FAIL</th><th>ERROR</th><th>Ср. min SSIM</th><th>Ср. text recall</th></tr></thead><tbody>");
            if (r["by_discipline"] is JArray discs)
            {
                foreach (var d in discs.OfType<JObject>())
                {
                    sb.AppendLine($"<tr><td>{Enc(d.Value<string>("discipline"))}</td><td>{d.Value<int>("total")}</td><td class=\"ok\">{d.Value<int>("passed")}</td><td class=\"bad\">{d.Value<int>("failed")}</td><td class=\"err\">{d.Value<int>("errored")}</td><td>{d.Value<double>("avg_min_ssim").ToString("0.0000", CultureInfo.InvariantCulture)}</td><td>{(d.Value<double>("avg_text_recall") * 100.0).ToString("0.0", CultureInfo.InvariantCulture)}%</td></tr>");
                }
            }
            sb.AppendLine("</tbody></table>");

            sb.AppendLine("<h2>Детализация по файлам</h2>");
            sb.AppendLine("<table class=\"tbl\"><thead><tr><th>ID</th><th>Раздел</th><th>Статус</th><th>SSIM</th><th>Ink SSIM</th><th>Text Recall</th><th>Max Drift (мм)</th><th>Diff / Детали</th></tr></thead><tbody>");
            if (r["cases"] is JArray cases)
            {
                foreach (var c in cases.OfType<JObject>())
                {
                    string status = c.Value<string>("status") ?? "ERROR";
                    string bClass = status == "PASS" ? "b-pass" : (status == "FAIL" ? "b-fail" : "b-err");
                    var sum = c["summary"] as JObject;
                    string ssimStr = sum != null ? sum.Value<double>("min_ssim").ToString("0.0000", CultureInfo.InvariantCulture) : "—";
                    string inkStr = sum != null ? sum.Value<double>("min_ink_ssim").ToString("0.0000", CultureInfo.InvariantCulture) : "—";
                    string txtStr = sum?.Value<double?>("min_text_recall") is double rec ? (rec * 100.0).ToString("0.0", CultureInfo.InvariantCulture) + "%" : "—";
                    string driftStr = sum != null ? sum.Value<double>("max_bbox_drift_mm").ToString("0.00", CultureInfo.InvariantCulture) : "—";

                    var details = new StringBuilder();
                    string err = c.Value<string>("error") ?? "";
                    if (!string.IsNullOrEmpty(err))
                        details.Append($"<div class=\"err\">{Enc(err)}</div>");
                    if (c["failures"] is JArray fl && fl.Count > 0)
                        details.Append($"<div class=\"err\">Не прошло: {Enc(string.Join(", ", fl.Select(x => x.ToString())))}</div>");
                    if (c["warnings"] is JArray wl)
                        foreach (var w in wl)
                            details.Append($"<div class=\"muted\">{Enc(w.ToString())}</div>");
                    if (c["missing_texts"] is JArray mt && mt.Count > 0)
                        details.Append($"<div class=\"muted\">Пропущено: {Enc(string.Join(", ", mt.Select(x => x.ToString())))}</div>");
                    if (c["diff_pngs"] is JArray dps && dps.Count > 0)
                    {
                        foreach (var dp in dps.Take(2))
                        {
                            string rel = dp.ToString();
                            details.Append($"<a href=\"{Enc(rel)}\" target=\"_blank\">{Enc(Path.GetFileName(rel))}<img class=\"thumb\" src=\"{Enc(rel)}\" alt=\"diff\"></a>");
                        }
                    }

                    sb.AppendLine($"<tr><td><strong>{Enc(c.Value<string>("id"))}</strong><div class=\"muted\">{Enc(Path.GetFileName(c.Value<string>("dwg") ?? ""))}</div></td><td>{Enc(c.Value<string>("discipline"))}</td><td><span class=\"badge {bClass}\">{Enc(status)}</span></td><td>{ssimStr}</td><td>{inkStr}</td><td>{txtStr}</td><td>{driftStr}</td><td>{details}</td></tr>");
                }
            }
            sb.AppendLine("</tbody></table>");
            sb.AppendLine("</body></html>");
            return sb.ToString();
        }
    }
}
