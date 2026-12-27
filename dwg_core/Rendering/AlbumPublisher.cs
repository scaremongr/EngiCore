using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Types.Units;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Milestone 11: Multi-Sheet Heterogeneous Vector PDF Album Publisher (zero AutoCAD required).
    /// - Publishes N DWG/DXF drawings (each with 1+ layouts, mixed A4/A3/A2/A1/A0 formats) into a single
    ///   Vector PDF 1.4 with exact GOST 2.301 mm page sizes, OCG CAD layers, embedded Cyrillic TrueType,
    ///   and clickable Russian PDF Bookmarks (/Outlines).
    /// - Optionally prepends a GOST R 21.101-2020 Form 1 "Ведомость рабочих чертежей основного комплекта"
    ///   page automatically built from extracted title blocks.
    /// - Optionally overlays a blue/red production stamp ("В ПРОИЗВОДСТВО РАБОТ", date, etc.).
    /// - Audits sheet numbering & computes A4-equivalent sheet count (Приведённые листы А4).
    /// - Renders a visual Contact Sheet PNG grid so Vision can verify the entire album at a glance.
    /// </summary>
    internal static class AlbumPublisher
    {
        private sealed class SheetEntry
        {
            public int PageIndex;
            public string SourcePath;
            public string LayoutName;
            public string SheetNum;
            public string Code;
            public string Title;
            public string Stage;
            public string FormatLabel;
            public double WidthMm;
            public double HeightMm;
            public double A4Equivalent;
            public string PlotSource;
            public string StyleSheet;
            public string StyleSheetSource;
            public bool Monochrome;
            public int ContentRotationDeg;
            public double UnitsPerMm = 1.0;
            public string PhysicalScaleRatio = "1:1";
            public string PagePdfPath;
            public string Note;
            public JObject Protocol;
            public SKBitmap Thumb;
        }

        public static JObject PublishAlbum(JObject req)
        {
            var boundaryGuard = FileBoundaryGuard.FromRequest(req);
            var styleSearchPaths = new List<string>();
            if (req["style_search_paths"] is JArray sspArr)
            {
                foreach (var sp in sspArr)
                {
                    string s = (sp?.ToString() ?? "").Trim();
                    if (string.IsNullOrEmpty(s)) continue;
                    if (!boundaryGuard.IsReadAllowed(s, "", out string sspErr))
                        throw new UnauthorizedAccessException(sspErr);
                    styleSearchPaths.Add(s);
                }
            }
            if (req["support_dirs"] is JArray supArr)
            {
                foreach (var sp in supArr)
                {
                    string s = (sp?.ToString() ?? "").Trim();
                    if (string.IsNullOrEmpty(s)) continue;
                    if (!boundaryGuard.IsReadAllowed(s, "", out string supErr))
                        throw new UnauthorizedAccessException(supErr);
                    if (!styleSearchPaths.Contains(s, StringComparer.OrdinalIgnoreCase))
                        styleSearchPaths.Add(s);
                }
            }

            var rawItems = req["drawings"] as JArray ?? req["files"] as JArray;
            string inputDir = (req.Value<string>("input_dir") ?? "").Trim();
            string folderPath = (req.Value<string>("folder_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(inputDir) && !string.IsNullOrEmpty(folderPath) &&
                !string.Equals(Path.GetFullPath(inputDir), Path.GetFullPath(folderPath), StringComparison.OrdinalIgnoreCase))
            {
                throw new ArgumentException("Указаны конфликтующие input_dir и folder_path.");
            }
            if (string.IsNullOrEmpty(inputDir)) inputDir = folderPath;

            if ((rawItems == null || rawItems.Count == 0) && !string.IsNullOrEmpty(inputDir))
            {
                if (!boundaryGuard.IsReadAllowed(inputDir, "", out string dirErr))
                    throw new UnauthorizedAccessException(dirErr);
                if (!Directory.Exists(inputDir))
                    throw new DirectoryNotFoundException($"Папка с чертежами не найдена: {inputDir}");
                bool recursive = req.Value<bool?>("recursive") ?? false;
                var opt = recursive ? SearchOption.AllDirectories : SearchOption.TopDirectoryOnly;
                var foundFiles = new List<string>();
                foreach (var p in Directory.EnumerateFiles(inputDir, "*.*", opt))
                {
                    string ext = Path.GetExtension(p)?.ToLowerInvariant() ?? "";
                    string fn = Path.GetFileName(p) ?? "";
                    if ((ext != ".dwg" && ext != ".dxf") || fn.StartsWith(".aidwg_", StringComparison.OrdinalIgnoreCase))
                        continue;
                    if (!boundaryGuard.IsReadAllowed(p, inputDir, out string fileErr))
                        throw new UnauthorizedAccessException(fileErr);
                    foundFiles.Add(Path.GetFullPath(p));
                }
                foundFiles.Sort(StringComparer.OrdinalIgnoreCase);
                if (foundFiles.Count == 0)
                    throw new ArgumentException($"В папке '{inputDir}' не найдено файлов DWG/DXF.");
                rawItems = new JArray(foundFiles.Select(p => (JToken)new JObject { ["file_path"] = p }));
            }
            if (rawItems == null || rawItems.Count == 0)
                throw new ArgumentException("Укажите непустой массив drawings/files или input_dir для publish_dwg_album.");

            string outputMode = (req.Value<string>("output_mode") ?? "merged").Trim().ToLowerInvariant();
            if (outputMode != "merged" && outputMode != "per_layout" && outputMode != "both")
                throw new ArgumentException($"Неподдерживаемый output_mode '{outputMode}'. Укажите 'merged', 'per_layout' или 'both'.");
            bool wantMerged = outputMode == "merged" || outputMode == "both";
            bool wantPerLayout = outputMode == "per_layout" || outputMode == "both";
            bool respectPlotSettings = req.Value<bool?>("respect_plot_settings") ?? true;
            bool strictMode = req.Value<bool?>("strict") ?? false;
            bool skipEmptyLayouts = req.Value<bool?>("skip_empty_layouts") ?? true;
            string explicitPlotStyle = (req.Value<string>("plot_style") ?? "").Trim().ToLowerInvariant();
            string explicitPlotStylePath = (req.Value<string>("plot_style_path") ?? "").Trim();
            int? globalRotDeg = req["rotation_deg"] != null ? (int?)req.Value<int>("rotation_deg") : null;
            string globalPaperFormat = (req.Value<string>("paper_format") ?? "").Trim();
            double globalScaleDenom = GostStandards.ParseScaleDenominator(req.Value<string>("scale"), 0.0);

            var requestedLayoutsList = new List<string>();
            if (req["layouts"] is JArray layArr)
            {
                foreach (var lv in layArr)
                {
                    string ln = (lv?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(ln)) requestedLayoutsList.Add(ln);
                }
            }
            var excludeLayoutsSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (req["exclude_layouts"] is JArray exArr)
            {
                foreach (var ev in exArr)
                {
                    string ln = (ev?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(ln)) excludeLayoutsSet.Add(ln);
                }
            }

            string outPdf = (req.Value<string>("output_pdf") ?? req.Value<string>("output_path") ?? "").Trim();
            string outDir = (req.Value<string>("output_dir") ?? "").Trim();
            if (string.IsNullOrEmpty(outDir))
                outDir = !string.IsNullOrEmpty(outPdf)
                    ? (Path.GetDirectoryName(Path.GetFullPath(outPdf)) ?? Path.GetTempPath())
                    : Path.GetTempPath();
            Directory.CreateDirectory(outDir);
            if (wantMerged && string.IsNullOrEmpty(outPdf))
                outPdf = Path.Combine(outDir, $"album_{DateTime.Now:yyyyMMdd_HHmmss_fff}.pdf");
            if (!wantMerged)
                outPdf = "";

            bool includeSheetList = wantMerged && (req.Value<bool?>("include_sheet_list") ?? (outputMode == "merged"));
            bool renderContactSheet = req.Value<bool?>("render_contact_sheet") ?? true;
            string contactPng = (req.Value<string>("contact_sheet_png") ?? "").Trim();
            if (renderContactSheet && string.IsNullOrEmpty(contactPng))
            {
                string contactBase = !string.IsNullOrEmpty(outPdf) ? Path.GetFileNameWithoutExtension(outPdf) : "album";
                contactPng = Path.Combine(outDir, contactBase + "_contact.png");
            }

            string albumTitle = (req.Value<string>("album_title") ?? req.Value<string>("title") ?? "Альбом рабочих чертежей").Trim();
            string albumCode = (req.Value<string>("code") ?? "").Trim();
            string albumStage = (req.Value<string>("stage") ?? "").Trim();
            string projectName = (req.Value<string>("project_name") ?? albumTitle).Trim();
            string organization = (req.Value<string>("organization") ?? "").Trim();
            string gip = (req.Value<string>("gip") ?? "").Trim();
            string watermark = (req.Value<string>("watermark_text") ?? req.Value<string>("stamp_text") ?? "").Trim();
            string watermarkSub = (req.Value<string>("watermark_subtext") ?? req.Value<string>("stamp_subtext") ?? "").Trim();
            bool watermarkRed = req.Value<bool?>("watermark_red") ?? false;

            var warnings = new List<string>();
            var entries = new List<SheetEntry>();
            var pagePdfsJson = new JArray();
            var usedSingleNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var renderedPagesData = new List<(string title, double wMm, double hMm, byte[] pdfBytes)>();

            var pdfBuilder = wantMerged
                ? new PdfDocumentBuilder { DocumentTitle = string.IsNullOrEmpty(albumCode) ? albumTitle : $"{albumCode} — {albumTitle}" }
                : null;
            var pendingPerLayoutCommits = new List<(string tmpPath, string finalPath, JObject meta)>();
            SheetEntry registerEntry = null;

            // First pass: load all drawings, extract metadata, and render each target sheet into staged temp files.
            // Existing output PDFs are ONLY replaced after ALL drawings, sheets, and strict checks succeed!
            int autoSheetSeq = includeSheetList ? 2 : 1;
            int idx = 0;

            try
            {
            foreach (var tok in rawItems)
            {
                idx++;
                string fPath;
                string reqLayout = "";
                string reqPaper = globalPaperFormat;
                double reqScale = globalScaleDenom;
                int? reqRotDeg = globalRotDeg;
                string reqPlotStyleItem = explicitPlotStyle;
                string reqPlotStylePathItem = explicitPlotStylePath;
                string overCode = "";
                string overSheet = "";
                string overTitle = "";
                string overNote = "";
                JObject itemReq = req;

                if (tok.Type == JTokenType.String)
                {
                    fPath = tok.ToString().Trim();
                }
                else if (tok is JObject jo)
                {
                    fPath = (jo.Value<string>("file_path") ?? jo.Value<string>("path") ?? "").Trim();
                    reqLayout = (jo.Value<string>("layout") ?? "").Trim();
                    string itemPaper = (jo.Value<string>("paper_format") ?? "").Trim();
                    if (!string.IsNullOrEmpty(itemPaper)) reqPaper = itemPaper;
                    double itemScale = GostStandards.ParseScaleDenominator(jo.Value<string>("scale"), 0.0);
                    if (itemScale > 1e-6) reqScale = itemScale;
                    if (jo["rotation_deg"] != null) reqRotDeg = jo.Value<int>("rotation_deg");
                    string itemPs = (jo.Value<string>("plot_style") ?? "").Trim().ToLowerInvariant();
                    if (!string.IsNullOrEmpty(itemPs)) reqPlotStyleItem = itemPs;
                    string itemPsp = (jo.Value<string>("plot_style_path") ?? "").Trim();
                    if (!string.IsNullOrEmpty(itemPsp)) reqPlotStylePathItem = itemPsp;
                    overCode = (jo.Value<string>("code") ?? "").Trim();
                    overSheet = (jo.Value<string>("sheet") ?? "").Trim();
                    overTitle = (jo.Value<string>("name") ?? jo.Value<string>("title") ?? "").Trim();
                    overNote = (jo.Value<string>("note") ?? "").Trim();
                    itemReq = jo["xref_map"] != null ? jo : req;
                }
                else continue;

                if (!string.IsNullOrEmpty(fPath) && !boundaryGuard.IsReadAllowed(fPath, "", out string itemPathErr))
                    throw new UnauthorizedAccessException(itemPathErr);

                if (string.IsNullOrEmpty(fPath) || !File.Exists(fPath))
                {
                    if (strictMode)
                        throw new FileNotFoundException($"Строгий режим печати: файл #{idx} не найден: '{fPath}'.", fPath);
                    warnings.Add($"Файл #{idx} не найден: {fPath}");
                    continue;
                }

                // Clear ambient outer .ctb/.stb inside this loop; each sheet resolves its own isolated plot style.
                using (new TrueTypeFontData.FontSearchScope(fPath, styleSearchPaths))
                using (var xrefCtx = XrefResolver.BeginScope(fPath, itemReq))
                {
                    CadDocument doc = DwgHelpers.LoadDocument(fPath, warnings);
                    var allLayouts = DwgHelpers.GetLayouts(doc);
                    List<LayoutSlice> targets;
                    if (!string.IsNullOrEmpty(reqLayout))
                    {
                        var fnd = allLayouts.FirstOrDefault(l => l.Name.Equals(reqLayout, StringComparison.OrdinalIgnoreCase));
                        if (fnd == null)
                            throw new ArgumentException($"Лист '{reqLayout}' не найден в файле '{Path.GetFileName(fPath)}'.");
                        targets = new List<LayoutSlice> { fnd };
                    }
                    else if (requestedLayoutsList.Count > 0)
                    {
                        targets = new List<LayoutSlice>();
                        foreach (string reqLn in requestedLayoutsList)
                        {
                            var fnd = allLayouts.FirstOrDefault(l => l.Name.Equals(reqLn, StringComparison.OrdinalIgnoreCase));
                            if (fnd != null && !targets.Contains(fnd))
                                targets.Add(fnd);
                        }
                    }
                    else
                    {
                        var paperSheets = allLayouts
                            .Where(l => l.IsPaperSpace &&
                                        !excludeLayoutsSet.Contains(l.Name) &&
                                        (!skipEmptyLayouts || l.Block.Entities.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper)) >= 2))
                            .OrderBy(l => l.LayoutObj?.TabOrder ?? 0)
                            .ToList();
                        targets = paperSheets.Count > 0 ? paperSheets : DwgRenderer.SelectTargetLayouts(allLayouts, "", 1);
                    }

                    var xrefMissing = new List<string>();
                    if (doc.BlockRecords != null)
                    {
                        foreach (var br in doc.BlockRecords)
                        {
                            if (br == null || !XrefResolver.IsXrefBlock(br) || br.IsUnloaded) continue;
                            var xr = xrefCtx.Resolve(br, doc, Path.GetDirectoryName(Path.GetFullPath(fPath)), 0);
                            if (xr != null && (xr.Status == "missing" || xr.Status == "error" || xr.Status == "circular" || xr.Status == "blocked_by_boundary"))
                                xrefMissing.Add($"xref_{xr.Status}:{xr.BlockName}");
                        }
                    }

                    foreach (var lay in targets)
                    {
                        if (excludeLayoutsSet.Contains(lay.Name) && string.IsNullOrEmpty(reqLayout))
                            continue;

                        var stampInfo = ExtractStampMetadata(lay);
                        string code = !string.IsNullOrEmpty(overCode) ? overCode : (!string.IsNullOrEmpty(stampInfo.code) ? stampInfo.code : albumCode);
                        string sheet = !string.IsNullOrEmpty(overSheet) ? overSheet : (!string.IsNullOrEmpty(stampInfo.sheet) ? stampInfo.sheet : autoSheetSeq.ToString(CultureInfo.InvariantCulture));
                        string title = !string.IsNullOrEmpty(overTitle) ? overTitle : (!string.IsNullOrEmpty(stampInfo.title) ? stampInfo.title : Path.GetFileNameWithoutExtension(fPath));
                        string stage = !string.IsNullOrEmpty(stampInfo.stage) ? stampInfo.stage : albumStage;
                        if (string.IsNullOrEmpty(albumCode) && !string.IsNullOrEmpty(code)) albumCode = code;

                        var bounds = DwgRenderer.CollectLayoutBounds(doc, lay, out int leftOut);
                        var plan = DwgRenderer.ResolvePlotPlan(doc, lay, bounds, fPath, reqPaper, reqScale,
                            reqRotDeg, reqPlotStyleItem, reqPlotStylePathItem, styleSearchPaths,
                            respectPlotSettings, strictMode, boundaryGuard);
                        if (leftOut > 0 && !plan.PlotSource.Contains("window") && !plan.PlotSource.Contains("limits"))
                            plan.Warnings.Add(DwgRenderer.LeftOutWarning(lay, leftOut));
                        var exportView = plan.ExportView;
                        var pageMm = plan.PageMm;
                        double unitsPerMm = plan.UnitsPerMm;
                        string plotSource = plan.PlotSource;
                        string styleSheet = plan.StyleSheet;
                        bool useMono = plan.Monochrome;

                        foreach (var mx in xrefMissing)
                        {
                            if (!plan.MissingDependencies.Contains(mx))
                                plan.MissingDependencies.Add(mx);
                        }
                        if (strictMode && (plan.UnsupportedPlotType || plan.MissingDependencies.Count > 0))
                        {
                            throw new InvalidOperationException(
                                $"Строгий режим печати заблокировал лист '{lay.Name}' ({Path.GetFileName(fPath)}): " +
                                string.Join("; ", plan.MissingDependencies.Concat(plan.Warnings)));
                        }
                        foreach (var pw in plan.Warnings)
                            warnings.Add($"[{Path.GetFileName(fPath)}:{lay.Name}] {pw}");

                        string fmtLbl = DetectGostFormatLabel(pageMm.WidthMm, pageMm.HeightMm, out double a4Eq);
                        string bookmarkTitle = $"Лист {sheet} — {title} ({fmtLbl})";
                        string pagePdfPath = "";
                        int sheetDrawn = 0;

                        using (var report = new DrawReport())
                        using (new DwgRenderer.PlotStyleScope(useMono, plan.LoadedStyleTable, respectPlotFlag: true))
                        {
                            if (pdfBuilder != null)
                            {
                                int drawn = 0;
                                byte[] contentBytes;
                                using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm, plan.ContentRotationDeg))
                                {
                                    DwgRenderer.RenderLayoutToCanvas(doc, lay, pdfCanvas, exportView, null, null, ref drawn, plotClipBox: plan.ClipBox);
                                    if (!string.IsNullOrEmpty(watermark))
                                        pdfCanvas.DrawProductionStamp(watermark, watermarkSub, watermarkRed);
                                    contentBytes = pdfCanvas.BuildContentBytes();
                                }
                                sheetDrawn = Math.Max(sheetDrawn, drawn);
                                renderedPagesData.Add((bookmarkTitle, pageMm.WidthMm, pageMm.HeightMm, contentBytes));
                            }

                            if (wantPerLayout)
                            {
                                string safeLay = DwgRenderer.SanitizeFileName(lay.Name, $"layout_{entries.Count + 1}");
                                string baseFileName = $"{entries.Count + 1:00}_{safeLay}";
                                string candidateName = baseFileName + ".pdf";
                                int dup = 2;
                                while (!usedSingleNames.Add(candidateName))
                                {
                                    candidateName = $"{baseFileName}_{dup++}.pdf";
                                }
                                pagePdfPath = Path.Combine(outDir, candidateName);
                                string tmpPagePdf = Path.Combine(outDir, $".aidwg_tmp_page_{Guid.NewGuid():N}.pdf");
                                var singleBuilder = new PdfDocumentBuilder { DocumentTitle = bookmarkTitle };
                                int singleDrawn = 0;
                                using (var singleCanvas = new PdfVectorCanvas(singleBuilder, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm, plan.ContentRotationDeg))
                                {
                                    DwgRenderer.RenderLayoutToCanvas(doc, lay, singleCanvas, exportView, null, null, ref singleDrawn, plotClipBox: plan.ClipBox);
                                    if (!string.IsNullOrEmpty(watermark))
                                        singleCanvas.DrawProductionStamp(watermark, watermarkSub, watermarkRed);
                                    singleBuilder.AddPage(bookmarkTitle, pageMm.WidthMm, pageMm.HeightMm, singleCanvas.BuildContentBytes());
                                }
                                singleBuilder.Save(tmpPagePdf);
                                sheetDrawn = Math.Max(sheetDrawn, singleDrawn);
                                var pageMeta = new JObject
                                {
                                    ["file_path"] = Path.GetFullPath(pagePdfPath),
                                    ["file_name"] = candidateName,
                                    ["layout"] = lay.Name,
                                    ["sheet"] = sheet,
                                    ["title"] = title,
                                    ["format"] = fmtLbl,
                                    ["width_mm"] = Math.Round(pageMm.WidthMm, 1),
                                    ["height_mm"] = Math.Round(pageMm.HeightMm, 1),
                                    ["plot_source"] = plotSource,
                                    ["style_sheet"] = styleSheet,
                                    ["style_sheet_source"] = plan.StyleSheetSource,
                                    ["monochrome"] = useMono,
                                    ["content_rotation_deg"] = plan.ContentRotationDeg,
                                    ["units_per_mm"] = Math.Round(unitsPerMm, 6),
                                    ["physical_scale_ratio"] = plan.PhysicalScaleRatio(),
                                    ["size_bytes"] = new FileInfo(tmpPagePdf).Length,
                                    ["source_file"] = fPath
                                };
                                pendingPerLayoutCommits.Add((tmpPagePdf, Path.GetFullPath(pagePdfPath), pageMeta));
                                pagePdfsJson.Add(pageMeta);
                            }
                            plan.Undrawn = report.ToJson();
                            if (!report.IsEmpty)
                            {
                                string lost = $"Лист '{lay.Name}': объекты " + report.Describe();
                                if (strictMode)
                                    throw new InvalidOperationException($"Строгий режим печати заблокировал лист '{lay.Name}' ({Path.GetFileName(fPath)}): {lost}");
                                plan.Warnings.Add(lost);
                                warnings.Add($"[{Path.GetFileName(fPath)}] {lost}");
                            }
                        }

                        if (strictMode && sheetDrawn == 0)
                        {
                            throw new InvalidOperationException(
                                $"Строгий режим печати: лист '{lay.Name}' ({Path.GetFileName(fPath)}) дал пустой вывод (0 объектов).");
                        }

                        var reqSpecJson = new JObject
                        {
                            ["paper_format"] = reqPaper,
                            ["scale"] = reqScale > 1e-6 ? $"1:{reqScale.ToString(CultureInfo.InvariantCulture)}" : "",
                            ["rotation_deg"] = reqRotDeg.HasValue ? (JToken)reqRotDeg.Value : JValue.CreateNull(),
                            ["plot_style"] = reqPlotStyleItem,
                            ["plot_style_path"] = reqPlotStylePathItem,
                            ["respect_plot_settings"] = respectPlotSettings,
                            ["strict"] = strictMode
                        };
                        var protocolObj = plan.ToProtocolJson(lay, fPath, sheetDrawn, reqSpecJson);

                        SKBitmap thumb = null;
                        if (renderContactSheet && entries.Count < 16)
                        {
                            using (new DwgRenderer.PlotStyleScope(useMono, plan.LoadedStyleTable, respectPlotFlag: true))
                                thumb = RenderThumbnailBitmap(doc, lay, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm);
                        }

                        int sheetPageIdx = wantMerged
                            ? (renderedPagesData.Count + (includeSheetList ? 1 : 0))
                            : (entries.Count + 1);

                        entries.Add(new SheetEntry
                        {
                            PageIndex = sheetPageIdx,
                            SourcePath = fPath,
                            LayoutName = lay.Name,
                            SheetNum = sheet,
                            Code = code,
                            Title = title,
                            Stage = stage,
                            FormatLabel = fmtLbl,
                            WidthMm = Math.Round(pageMm.WidthMm, 1),
                            HeightMm = Math.Round(pageMm.HeightMm, 1),
                            A4Equivalent = a4Eq,
                            PlotSource = plotSource,
                            StyleSheet = styleSheet,
                            StyleSheetSource = plan.StyleSheetSource,
                            Monochrome = useMono,
                            ContentRotationDeg = plan.ContentRotationDeg,
                            UnitsPerMm = unitsPerMm,
                            PhysicalScaleRatio = plan.PhysicalScaleRatio(),
                            PagePdfPath = pagePdfPath,
                            Note = string.IsNullOrEmpty(overNote) ? fmtLbl : overNote,
                            Protocol = protocolObj,
                            Thumb = thumb
                        });
                        autoSheetSeq++;
                    }
                }
            }

            if (entries.Count == 0)
            {
                if (requestedLayoutsList.Count > 0)
                    throw new ArgumentException($"Запрошенные листы ({string.Join(", ", requestedLayoutsList)}) не найдены ни в одном из файлов DWG.");
                throw new InvalidOperationException("Не удалось обработать ни одного листа DWG для публикации альбома.");
            }

            // Optional Page 1..K: GOST R 21.101-2020 Form 1 "Ведомость рабочих чертежей основного комплекта"
            // Automatically paginates onto Form 6 continuation pages when > 24 rows so it NEVER crashes into the stamp!
            // If input drawings already claim Sheet "1", label the auto-generated cover register "ОД" to prevent duplicate Sheet "1"!
            if (includeSheetList)
            {
                const int maxRowsFirstPage = 24;
                const int maxRowsNextPage = 30;
                bool drawingsClaimOne = entries.Any(e => string.Equals((e.SheetNum ?? "").Trim(), "1", StringComparison.OrdinalIgnoreCase));
                string regSheetNum = drawingsClaimOne ? "ОД" : "1";

                var allRegRows = new List<JArray>
                {
                    new JArray(regSheetNum, "Общие данные. Ведомость рабочих чертежей основного комплекта", "А4")
                };
                foreach (var e in entries)
                    allRegRows.Add(new JArray(e.SheetNum, e.Title, e.Note));

                var regChunks = new List<JArray>();
                int cursor = 0;
                while (cursor < allRegRows.Count)
                {
                    int take = regChunks.Count == 0 ? maxRowsFirstPage : maxRowsNextPage;
                    var chunk = new JArray();
                    for (int k = 0; k < take && cursor < allRegRows.Count; k++, cursor++)
                        chunk.Add(allRegRows[cursor]);
                    regChunks.Add(chunk);
                }

                int totalAlbumSheets = entries.Count + regChunks.Count;
                string regStage = albumStage.Length > 0 ? albumStage : entries.Select(e => e.Stage).FirstOrDefault(s => !string.IsNullOrWhiteSpace(s)) ?? "";
                for (int rpi = 0; rpi < regChunks.Count; rpi++)
                {
                    int formForPage = rpi == 0 ? 5 : 6;
                    string pageSheetLbl = drawingsClaimOne
                        ? (regChunks.Count > 1 ? $"ОД-{rpi + 1}" : "ОД")
                        : (rpi + 1).ToString(CultureInfo.InvariantCulture);
                    var regDoc = BuildGostSheetListDocument(
                        albumCode, projectName, albumTitle, regStage, organization, gip,
                        totalAlbumSheets, regChunks[rpi], pageNum: rpi + 1, stampForm: formForPage, sheetLabelOverride: pageSheetLbl);
                    var regLay = DwgHelpers.GetLayouts(regDoc).First(l => l.IsPaperSpace);
                    var regBounds = new Box2D(0, 0, 210, 297);
                    int regDrawn = 0;
                    byte[] regBytes;
                    using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, regBounds, 210.0, 297.0, 1.0))
                    {
                        DwgRenderer.RenderLayoutToCanvas(regDoc, regLay, pdfCanvas, regBounds, null, null, ref regDrawn);
                        if (!string.IsNullOrEmpty(watermark))
                            pdfCanvas.DrawProductionStamp(watermark, watermarkSub, watermarkRed);
                        regBytes = pdfCanvas.BuildContentBytes();
                    }

                    string pageLabel = rpi == 0
                        ? $"Лист {pageSheetLbl} — Ведомость рабочих чертежей (А4)"
                        : $"Лист {pageSheetLbl} — Ведомость рабочих чертежей (продолж., А4)";
                    pdfBuilder.AddPage(pageLabel, 210.0, 297.0, regBytes);

                    if (rpi == 0)
                    {
                        SKBitmap regThumb = renderContactSheet
                            ? RenderThumbnailBitmap(regDoc, regLay, regBounds, 210.0, 297.0, 1.0)
                            : null;
                        registerEntry = new SheetEntry
                        {
                            PageIndex = 1,
                            SourcePath = "(auto-generated)",
                            LayoutName = "Ведомость чертежей",
                            SheetNum = pageSheetLbl,
                            Code = albumCode,
                            Title = "Ведомость рабочих чертежей основного комплекта",
                            Stage = albumStage,
                            FormatLabel = "А4",
                            WidthMm = 210.0,
                            HeightMm = 297.0,
                            A4Equivalent = 1.0,
                            Note = "ГОСТ Р 21.101-2020 Форма 1",
                            Thumb = regThumb
                        };
                    }
                }
            }

            // Append all drawing pages in order & save merged album PDF if requested
            if (pdfBuilder != null)
            {
                foreach (var pg in renderedPagesData)
                    pdfBuilder.AddPage(pg.title, pg.wMm, pg.hMm, pg.pdfBytes);
                pdfBuilder.Save(outPdf);
            }

            // Atomically commit staged per-layout PDFs ONLY after all sheets and merged PDF succeeded.
            foreach (var (tmpPath, finalPath, meta) in pendingPerLayoutCommits)
            {
                if (File.Exists(finalPath))
                {
                    try { File.Replace(tmpPath, finalPath, null, ignoreMetadataErrors: true); }
                    catch (PlatformNotSupportedException)
                    {
                        string bak = Path.Combine(Path.GetDirectoryName(finalPath) ?? outDir, $".aidwg_bak_{Guid.NewGuid():N}.pdf");
                        File.Move(finalPath, bak);
                        try { File.Move(tmpPath, finalPath); }
                        catch
                        {
                            try { if (File.Exists(bak) && !File.Exists(finalPath)) File.Move(bak, finalPath); } catch { }
                            throw;
                        }
                        try { File.Delete(bak); } catch { }
                    }
                }
                else
                {
                    File.Move(tmpPath, finalPath);
                }
                meta["size_bytes"] = new FileInfo(finalPath).Length;
            }
            pendingPerLayoutCommits.Clear();
            }
            finally
            {
                foreach (var (tmpPath, _, _) in pendingPerLayoutCommits)
                {
                    try { if (File.Exists(tmpPath)) File.Delete(tmpPath); } catch { }
                }
            }

            // Combine all sheets (including optional sheet list page)
            var allSheets = new List<SheetEntry>();
            if (registerEntry != null) allSheets.Add(registerEntry);
            allSheets.AddRange(entries);

            // Render Contact Sheet PNG for Vision overview of entire album
            string savedContactPng = "";
            if (renderContactSheet && allSheets.Any(s => s.Thumb != null))
            {
                BuildContactSheetPng(allSheets, albumCode, albumTitle, contactPng);
                savedContactPng = contactPng;
            }
            foreach (var s in allSheets) s.Thumb?.Dispose();

            // Audit numbering & format stats
            var formatCounts = new JObject();
            double totalA4 = 0.0;
            var seenNums = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var duplicateNums = new JArray();
            var sheetsJson = new JArray();
            var protocolJson = new JArray();

            foreach (var s in allSheets)
            {
                totalA4 += s.A4Equivalent;
                formatCounts[s.FormatLabel] = (formatCounts.Value<int?>(s.FormatLabel) ?? 0) + 1;
                if (!string.IsNullOrEmpty(s.SheetNum) && !seenNums.Add(s.SheetNum))
                    duplicateNums.Add(s.SheetNum);

                var shObj = new JObject
                {
                    ["pdf_page"] = s.PageIndex,
                    ["sheet"] = s.SheetNum,
                    ["code"] = s.Code,
                    ["title"] = s.Title,
                    ["layout"] = s.LayoutName,
                    ["format"] = s.FormatLabel,
                    ["width_mm"] = s.WidthMm,
                    ["height_mm"] = s.HeightMm,
                    ["a4_equivalent"] = s.A4Equivalent,
                    ["plot_source"] = s.PlotSource ?? "",
                    ["style_sheet"] = s.StyleSheet ?? "",
                    ["style_sheet_source"] = s.StyleSheetSource ?? "none",
                    ["monochrome"] = s.Monochrome,
                    ["content_rotation_deg"] = s.ContentRotationDeg,
                    ["units_per_mm"] = Math.Round(s.UnitsPerMm, 6),
                    ["physical_scale_ratio"] = s.PhysicalScaleRatio ?? "",
                    ["source_file"] = s.SourcePath
                };
                if (!string.IsNullOrEmpty(s.PagePdfPath))
                    shObj["page_pdf_path"] = Path.GetFullPath(s.PagePdfPath);
                sheetsJson.Add(shObj);
                if (s.Protocol != null)
                    protocolJson.Add(s.Protocol);
            }

            long mergedSize = wantMerged && !string.IsNullOrEmpty(outPdf) && File.Exists(outPdf)
                ? new FileInfo(outPdf).Length
                : 0;

            return new JObject
            {
                ["engine"] = "AiDwgCore Multi-Sheet Vector PDF Album Publisher",
                ["output_mode"] = outputMode,
                ["output_dir"] = Path.GetFullPath(outDir),
                ["output_pdf"] = wantMerged ? Path.GetFullPath(outPdf) : "",
                ["pdf_size_bytes"] = mergedSize,
                ["page_pdfs"] = pagePdfsJson,
                ["page_pdfs_count"] = pagePdfsJson.Count,
                ["contact_sheet_png"] = savedContactPng,
                ["album_title"] = albumTitle,
                ["code"] = albumCode,
                ["total_pages"] = allSheets.Count,
                ["drawings_sheets_count"] = entries.Count,
                ["has_sheet_list_page"] = includeSheetList,
                ["has_pdf_bookmarks"] = wantMerged && allSheets.Count > 1,
                ["watermark_applied"] = watermark,
                ["total_a4_equivalent"] = Math.Round(totalA4, 1),
                ["format_counts"] = formatCounts,
                ["duplicate_sheet_numbers"] = duplicateNums,
                ["strict"] = strictMode,
                ["sheets"] = sheetsJson,
                ["plot_protocol"] = protocolJson,
                ["complete"] = protocolJson.OfType<JObject>().All(p => !(p["undrawn_entities"] is JArray u) || u.Count == 0),
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private static CadDocument BuildGostSheetListDocument(
            string code, string projectName, string albumTitle, string stage,
            string org, string gip, int totalSheets, JArray rows, int pageNum = 1, int stampForm = 5, string sheetLabelOverride = null)
        {
            var doc = new CadDocument();
            doc.Header.Version = ACadVersion.AC1027;
            doc.Header.InsUnits = UnitsType.Millimeters;

            string sheetVal = !string.IsNullOrEmpty(sheetLabelOverride)
                ? sheetLabelOverride
                : pageNum.ToString(CultureInfo.InvariantCulture);

            var sheetSpec = new JObject
            {
                ["name"] = $"Лист {sheetVal}",
                ["format"] = "A4",
                ["landscape"] = false,
                ["form"] = stampForm,
                ["code"] = code,
                ["project_name"] = projectName,
                ["drawing_title"] = "Ведомость рабочих чертежей основного комплекта",
                ["stage"] = stage,
                ["sheet"] = sheetVal,
                ["total_sheets"] = totalSheets.ToString(CultureInfo.InvariantCulture),
                ["organization"] = org,
                ["gip"] = gip,
                ["include_viewport"] = false
            };
            var layout = GostSheetGenerator.GenerateSheet(doc, sheetSpec, pageNum, 1.0);

            var tblSpec = new JObject
            {
                ["title"] = pageNum == 1
                    ? "Ведомость рабочих чертежей основного комплекта"
                    : "Ведомость рабочих чертежей основного комплекта (продолжение)",
                ["pos"] = new JArray(20, 282),
                ["headers"] = new JArray("Лист", "Наименование", "Примечание"),
                ["col_widths"] = new JArray(15, 140, 30), // form of the list of drawings, GOST R 21.101
                ["rows"] = rows,
                ["layer"] = "СПДС_Таблицы"
            };
            var tbl = GostTableGenerator.BuildTable(doc, tblSpec, 1.0);
            if (tbl != null) layout.AssociatedBlock.Entities.Add(tbl);

            return doc;
        }

        private static (string code, string sheet, string title, string stage) ExtractStampMetadata(LayoutSlice lay)
        {
            string code = "", sheet = "", title = "", stage = "";
            if (lay?.Block?.Entities == null) return (code, sheet, title, stage);

            foreach (var ent in lay.Block.Entities)
            {
                if (ent is Insert ins && ins.Attributes != null && ins.Attributes.Count > 0)
                {
                    foreach (var att in ins.Attributes)
                    {
                        string tag = (att.Tag ?? "").Trim().ToUpperInvariant();
                        string val = (att.Value ?? "").Replace("\r\n", " ").Replace("\n", " ").Trim();
                        if (string.IsNullOrEmpty(val)) continue;
                        if (string.IsNullOrEmpty(code) && (tag == "CODE" || tag == "ШИФР" || tag == "ОБОЗНАЧЕНИЕ" || tag == "OBOZN"))
                            code = val;
                        else if (string.IsNullOrEmpty(sheet) && (tag == "SHEET" || tag == "ЛИСТ" || tag == "LIST"))
                            sheet = val;
                        else if (string.IsNullOrEmpty(title) && (tag == "НАИМ" || tag == "DRAWING_TITLE" || tag == "TITLE" || tag == "НАИМЕНОВАНИЕ" || tag == "NAME" || tag == "NAIM"))
                            title = val;
                        else if (string.IsNullOrEmpty(stage) && (tag == "STAGE" || tag == "СТАДИЯ" || tag == "STAD"))
                            stage = val;
                    }
                }
            }
            return (code, sheet, title, stage);
        }

        private static string DetectGostFormatLabel(double wMm, double hMm, out double a4Eq)
        {
            double lo = Math.Min(wMm, hMm);
            double hi = Math.Max(wMm, hMm);
            double areaA4 = 210.0 * 297.0;
            a4Eq = Math.Max(1.0, Math.Round((wMm * hMm) / areaA4, 1));

            if (lo <= 220 && hi <= 310) { a4Eq = 1; return "А4"; }
            if (lo <= 310 && hi <= 440) { a4Eq = 2; return "А3"; }
            if (lo <= 440 && hi <= 615) { a4Eq = 4; return "А2"; }
            if (lo <= 615 && hi <= 865) { a4Eq = 8; return "А1"; }
            if (lo <= 865 && hi <= 1220) { a4Eq = 16; return "А0"; }
            return $"Кратный ({Math.Round(wMm)}x{Math.Round(hMm)})";
        }

        private static SKBitmap RenderThumbnailBitmap(
            CadDocument doc, LayoutSlice lay, Box2D viewBox, double wMm, double hMm, double unitsPerMm)
        {
            int maxDim = 680;
            double aspect = Math.Max(0.25, Math.Min(4.0, wMm / Math.Max(1.0, hMm)));
            int imgW = aspect >= 1.0 ? maxDim : Math.Max(220, (int)Math.Round(maxDim * aspect));
            int imgH = aspect >= 1.0 ? Math.Max(220, (int)Math.Round(maxDim / aspect)) : maxDim;

            int drawn = 0;
            using (var canvas = new SkiaCanvas(imgW, imgH, viewBox, marginPx: 8, unitsPerMm: unitsPerMm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, lay, canvas, viewBox, null, null, ref drawn);
                return canvas.RawBitmap.Copy();
            }
        }

        private static void BuildContactSheetPng(List<SheetEntry> sheets, string code, string title, string outPng)
        {
            var thumbs = sheets.Where(s => s.Thumb != null).Take(12).ToList();
            if (thumbs.Count == 0) return;

            int cols = thumbs.Count <= 2 ? thumbs.Count : (thumbs.Count <= 6 ? 3 : 4);
            int rows = (int)Math.Ceiling(thumbs.Count / (double)cols);
            int cellW = 540, cellH = 420, pad = 24, headerH = 56, labelH = 42;
            int totalW = pad + cols * (cellW + pad);
            int totalH = headerH + pad + rows * (cellH + labelH + pad);

            using (var bmp = new SKBitmap(new SKImageInfo(totalW, totalH, SKColorType.Rgba8888, SKAlphaType.Premul)))
            using (var g = new SKCanvas(bmp))
            {
                g.Clear(new SKColor(245, 247, 250));

                var sansBold = SkiaCanvas.ResolveUiTypeface(bold: true, mono: false);
                var sansReg = SkiaCanvas.ResolveUiTypeface(bold: false, mono: false);
                var sampling = new SKSamplingOptions(SKCubicResampler.CatmullRom);

                using (var hdrBrush = new SKPaint { Color = new SKColor(28, 39, 56), Style = SKPaintStyle.Fill })
                using (var hdrFont = new SKFont(sansBold, 18.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
                using (var subFont = new SKFont(sansReg, 13.0f) { Subpixel = true, Edging = SKFontEdging.Antialias })
                using (var cardBg = new SKPaint { Color = SKColors.White, Style = SKPaintStyle.Fill })
                using (var borderPen = new SKPaint { Color = new SKColor(190, 200, 214), StrokeWidth = 1.2f, Style = SKPaintStyle.Stroke, IsAntialias = true })
                using (var badgeBg = new SKPaint { Color = new SKColor(37, 99, 235), Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var whiteBrush = new SKPaint { Color = SKColors.White, Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var txtBrush = new SKPaint { Color = new SKColor(30, 41, 59), Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var lblFont = new SKFont(sansBold, 12.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
                {
                    g.DrawRect(SKRect.Create(0, 0, totalW, headerH), hdrBrush);
                    string hdrText = string.IsNullOrEmpty(code)
                        ? $"АЛЬБОМ ЧЕРТЕЖЕЙ: {title} ({sheets.Count} л.)"
                        : $"АЛЬБОМ {code} — {title} ({sheets.Count} л.)";
                    SkiaCanvas.DrawTextTopLeft(g, hdrText, hdrFont, whiteBrush, pad, 16);

                    for (int i = 0; i < thumbs.Count; i++)
                    {
                        var s = thumbs[i];
                        int r = i / cols;
                        int c = i % cols;
                        int x = pad + c * (cellW + pad);
                        int y = headerH + pad + r * (cellH + labelH + pad);

                        var cardRect = SKRect.Create(x, y, cellW, cellH + labelH);
                        g.DrawRect(cardRect, cardBg);
                        g.DrawRect(cardRect, borderPen);

                        // Fit thumbnail proportionally inside cellW x cellH with padding
                        int innerPad = 10;
                        double sc = Math.Min((cellW - 2 * innerPad) / (double)s.Thumb.Width,
                                             (cellH - 2 * innerPad) / (double)s.Thumb.Height);
                        int dw = Math.Max(20, (int)Math.Round(s.Thumb.Width * sc));
                        int dh = Math.Max(20, (int)Math.Round(s.Thumb.Height * sc));
                        int dx = x + (cellW - dw) / 2;
                        int dy = y + (cellH - dh) / 2;

                        var imgRect = SKRect.Create(dx, dy, dw, dh);
                        using (var thumbImg = SKImage.FromBitmap(s.Thumb))
                        {
                            g.DrawImage(thumbImg, imgRect, sampling);
                        }
                        g.DrawRect(imgRect, borderPen);

                        // Format pill badge
                        g.DrawRect(SKRect.Create(x + 8, y + cellH + 9, 44, 22), badgeBg);
                        SkiaCanvas.DrawTextTopLeft(g, s.FormatLabel, subFont, whiteBrush, x + 16, y + cellH + 12);

                        // Sheet title
                        string cap = $"Стр.{s.PageIndex} (Л.{s.SheetNum}) — {s.Title}";
                        if (cap.Length > 48) cap = cap.Substring(0, 45) + "...";
                        SkiaCanvas.DrawTextTopLeft(g, cap, lblFont, txtBrush, x + 60, y + cellH + 12);
                    }
                }

                var dir = Path.GetDirectoryName(Path.GetFullPath(outPng));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                using (var outImg = SKImage.FromBitmap(bmp))
                using (var pngData = outImg.Encode(SKEncodedImageFormat.Png, 100))
                using (var fs = File.Open(outPng, FileMode.Create, FileAccess.Write, FileShare.None))
                {
                    if (pngData == null)
                        throw new InvalidOperationException($"Skia failed to encode contact sheet PNG: {outPng}");
                    pngData.SaveTo(fs);
                }
            }
        }
    }
}
