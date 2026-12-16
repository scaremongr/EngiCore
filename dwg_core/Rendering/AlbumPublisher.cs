using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Types.Units;
using GdiColor = System.Drawing.Color;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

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
            public string Note;
            public Bitmap Thumb;
        }

        public static JObject PublishAlbum(JObject req)
        {
            var rawItems = req["drawings"] as JArray ?? req["files"] as JArray;
            if (rawItems == null || rawItems.Count == 0)
                throw new ArgumentException("Укажите непустой массив drawings или files для publish_dwg_album.");

            string outPdf = (req.Value<string>("output_pdf") ?? req.Value<string>("output_path") ?? "").Trim();
            string outDir = (req.Value<string>("output_dir") ?? "").Trim();
            if (string.IsNullOrEmpty(outDir))
                outDir = !string.IsNullOrEmpty(outPdf)
                    ? (Path.GetDirectoryName(Path.GetFullPath(outPdf)) ?? Path.GetTempPath())
                    : Path.GetTempPath();
            Directory.CreateDirectory(outDir);
            if (string.IsNullOrEmpty(outPdf))
                outPdf = Path.Combine(outDir, $"album_{DateTime.Now:yyyyMMdd_HHmmss_fff}.pdf");

            bool includeSheetList = req.Value<bool?>("include_sheet_list") ?? true;
            bool renderContactSheet = req.Value<bool?>("render_contact_sheet") ?? true;
            string contactPng = (req.Value<string>("contact_sheet_png") ?? "").Trim();
            if (renderContactSheet && string.IsNullOrEmpty(contactPng))
                contactPng = Path.Combine(outDir, Path.GetFileNameWithoutExtension(outPdf) + "_contact.png");

            string albumTitle = (req.Value<string>("album_title") ?? req.Value<string>("title") ?? "Альбом рабочих чертежей").Trim();
            string albumCode = (req.Value<string>("code") ?? "").Trim();
            string albumStage = (req.Value<string>("stage") ?? "Р").Trim();
            string projectName = (req.Value<string>("project_name") ?? albumTitle).Trim();
            string organization = (req.Value<string>("organization") ?? "").Trim();
            string gip = (req.Value<string>("gip") ?? "").Trim();
            string watermark = (req.Value<string>("watermark_text") ?? req.Value<string>("stamp_text") ?? "").Trim();
            string watermarkSub = (req.Value<string>("watermark_subtext") ?? req.Value<string>("stamp_subtext") ?? "").Trim();
            bool watermarkRed = req.Value<bool?>("watermark_red") ?? false;

            var warnings = new List<string>();
            var entries = new List<SheetEntry>();
            var renderedPagesData = new List<(string title, double wMm, double hMm, byte[] pdfBytes)>();

            var pdfBuilder = new PdfDocumentBuilder { DocumentTitle = string.IsNullOrEmpty(albumCode) ? albumTitle : $"{albumCode} — {albumTitle}" };

            // First pass: load all drawings, extract metadata, and render each target sheet into PDF content bytes + thumbnail
            int autoSheetSeq = includeSheetList ? 2 : 1;
            int idx = 0;

            foreach (var tok in rawItems)
            {
                idx++;
                string fPath;
                string reqLayout = "";
                string reqPaper = "";
                double reqScale = 0.0;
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
                    reqPaper = (jo.Value<string>("paper_format") ?? "").Trim();
                    reqScale = GostStandards.ParseScaleDenominator(jo.Value<string>("scale"), 0.0);
                    overCode = (jo.Value<string>("code") ?? "").Trim();
                    overSheet = (jo.Value<string>("sheet") ?? "").Trim();
                    overTitle = (jo.Value<string>("name") ?? jo.Value<string>("title") ?? "").Trim();
                    overNote = (jo.Value<string>("note") ?? "").Trim();
                    itemReq = jo["xref_map"] != null ? jo : req;
                }
                else continue;

                if (string.IsNullOrEmpty(fPath) || !File.Exists(fPath))
                {
                    warnings.Add($"Файл #{idx} не найден: {fPath}");
                    continue;
                }

                using (new DwgRenderer.PlotStyleScope(req))
                using (XrefResolver.BeginScope(fPath, itemReq))
                {
                    CadDocument doc = DwgHelpers.LoadDocument(fPath, warnings);
                    var allLayouts = DwgHelpers.GetLayouts(doc);
                    List<LayoutSlice> targets;
                    if (!string.IsNullOrEmpty(reqLayout))
                    {
                        var fnd = allLayouts.FirstOrDefault(l => l.Name.Equals(reqLayout, StringComparison.OrdinalIgnoreCase));
                        targets = fnd != null ? new List<LayoutSlice> { fnd } : DwgRenderer.SelectTargetLayouts(allLayouts, "", 1);
                    }
                    else
                    {
                        var paperSheets = allLayouts
                            .Where(l => l.IsPaperSpace && l.Block.Entities.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper)) >= 2)
                            .ToList();
                        targets = paperSheets.Count > 0 ? paperSheets : DwgRenderer.SelectTargetLayouts(allLayouts, "", 1);
                    }

                    foreach (var lay in targets)
                    {
                        var stampInfo = ExtractStampMetadata(lay);
                        string code = !string.IsNullOrEmpty(overCode) ? overCode : (!string.IsNullOrEmpty(stampInfo.code) ? stampInfo.code : albumCode);
                        string sheet = !string.IsNullOrEmpty(overSheet) ? overSheet : (!string.IsNullOrEmpty(stampInfo.sheet) ? stampInfo.sheet : autoSheetSeq.ToString(CultureInfo.InvariantCulture));
                        string title = !string.IsNullOrEmpty(overTitle) ? overTitle : (!string.IsNullOrEmpty(stampInfo.title) ? stampInfo.title : Path.GetFileNameWithoutExtension(fPath));
                        string stage = !string.IsNullOrEmpty(stampInfo.stage) ? stampInfo.stage : albumStage;
                        if (string.IsNullOrEmpty(albumCode) && !string.IsNullOrEmpty(code)) albumCode = code;

                        var bounds = DwgRenderer.CollectLayoutBounds(doc, lay);
                        DwgRenderer.ResolveExportPageSizeAndBounds(lay, bounds, reqPaper, reqScale,
                            out Box2D exportView, out PaperSizeMm pageMm, out double unitsPerMm);

                        int drawn = 0;
                        byte[] contentBytes;
                        using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm))
                        {
                            DwgRenderer.RenderLayoutToCanvas(doc, lay, pdfCanvas, exportView, null, null, ref drawn);
                            if (!string.IsNullOrEmpty(watermark))
                                pdfCanvas.DrawProductionStamp(watermark, watermarkSub, watermarkRed);
                            contentBytes = pdfCanvas.BuildContentBytes();
                        }

                        Bitmap thumb = null;
                        if (renderContactSheet && entries.Count < 16)
                        {
                            thumb = RenderThumbnailBitmap(doc, lay, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm);
                        }

                        string fmtLbl = DetectGostFormatLabel(pageMm.WidthMm, pageMm.HeightMm, out double a4Eq);
                        string bookmarkTitle = $"Лист {sheet} — {title} ({fmtLbl})";

                        renderedPagesData.Add((bookmarkTitle, pageMm.WidthMm, pageMm.HeightMm, contentBytes));
                        entries.Add(new SheetEntry
                        {
                            PageIndex = renderedPagesData.Count + (includeSheetList ? 1 : 0),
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
                            Note = string.IsNullOrEmpty(overNote) ? fmtLbl : overNote,
                            Thumb = thumb
                        });
                        autoSheetSeq++;
                    }
                }
            }

            if (entries.Count == 0)
                throw new InvalidOperationException("Не удалось обработать ни одного листа DWG для публикации альбома.");

            // Optional Page 1..K: GOST R 21.101-2020 Form 1 "Ведомость рабочих чертежей основного комплекта"
            // Automatically paginates onto Form 6 continuation pages when > 24 rows so it NEVER crashes into the stamp!
            // If input drawings already claim Sheet "1", label the auto-generated cover register "ОД" to prevent duplicate Sheet "1"!
            SheetEntry registerEntry = null;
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
                for (int rpi = 0; rpi < regChunks.Count; rpi++)
                {
                    int formForPage = rpi == 0 ? 5 : 6;
                    string pageSheetLbl = drawingsClaimOne
                        ? (regChunks.Count > 1 ? $"ОД-{rpi + 1}" : "ОД")
                        : (rpi + 1).ToString(CultureInfo.InvariantCulture);
                    var regDoc = BuildGostSheetListDocument(
                        albumCode, projectName, albumTitle, albumStage, organization, gip,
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
                        Bitmap regThumb = renderContactSheet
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

            // Append all drawing pages in order
            foreach (var pg in renderedPagesData)
                pdfBuilder.AddPage(pg.title, pg.wMm, pg.hMm, pg.pdfBytes);

            pdfBuilder.Save(outPdf);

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

            foreach (var s in allSheets)
            {
                totalA4 += s.A4Equivalent;
                formatCounts[s.FormatLabel] = (formatCounts.Value<int?>(s.FormatLabel) ?? 0) + 1;
                if (!string.IsNullOrEmpty(s.SheetNum) && !seenNums.Add(s.SheetNum))
                    duplicateNums.Add(s.SheetNum);

                sheetsJson.Add(new JObject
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
                    ["source_file"] = s.SourcePath
                });
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Multi-Sheet Vector PDF Album Publisher",
                ["output_pdf"] = outPdf,
                ["pdf_size_bytes"] = new FileInfo(outPdf).Length,
                ["contact_sheet_png"] = savedContactPng,
                ["album_title"] = albumTitle,
                ["code"] = albumCode,
                ["total_pages"] = allSheets.Count,
                ["drawings_sheets_count"] = entries.Count,
                ["has_sheet_list_page"] = includeSheetList,
                ["has_pdf_bookmarks"] = allSheets.Count > 1,
                ["watermark_applied"] = watermark,
                ["total_a4_equivalent"] = Math.Round(totalA4, 1),
                ["format_counts"] = formatCounts,
                ["duplicate_sheet_numbers"] = duplicateNums,
                ["sheets"] = sheetsJson,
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
                ["code"] = string.IsNullOrEmpty(code) ? "000-Р-ОД" : code,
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
                    ? "Ведомость рабочих чертежей основного комплекта (ГОСТ Р 21.101-2020, Форма 1)"
                    : "Ведомость рабочих чертежей основного комплекта (продолжение)",
                ["pos"] = new JArray(25, 282),
                ["headers"] = new JArray("Лист", "Наименование", "Примечание"),
                ["col_widths"] = new JArray(18, 122, 40),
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

        private static Bitmap RenderThumbnailBitmap(
            CadDocument doc, LayoutSlice lay, Box2D viewBox, double wMm, double hMm, double unitsPerMm)
        {
            int maxDim = 680;
            double aspect = Math.Max(0.25, Math.Min(4.0, wMm / Math.Max(1.0, hMm)));
            int imgW = aspect >= 1.0 ? maxDim : Math.Max(220, (int)Math.Round(maxDim * aspect));
            int imgH = aspect >= 1.0 ? Math.Max(220, (int)Math.Round(maxDim / aspect)) : maxDim;

            int drawn = 0;
            using (var canvas = new GdiPlusCanvas(imgW, imgH, viewBox, marginPx: 8, unitsPerMm: unitsPerMm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, lay, canvas, viewBox, null, null, ref drawn);
                return (Bitmap)canvas.RawBitmap.Clone();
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

            using (var bmp = new Bitmap(totalW, totalH, PixelFormat.Format32bppArgb))
            using (var g = Graphics.FromImage(bmp))
            {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.TextRenderingHint = TextRenderingHint.ClearTypeGridFit;
                g.Clear(GdiColor.FromArgb(245, 247, 250));

                using (var hdrBrush = new SolidBrush(GdiColor.FromArgb(28, 39, 56)))
                using (var hdrFont = new Font("Segoe UI", 14f, FontStyle.Bold))
                using (var subFont = new Font("Segoe UI", 10f, FontStyle.Regular))
                using (var cardBg = new SolidBrush(GdiColor.White))
                using (var borderPen = new Pen(GdiColor.FromArgb(190, 200, 214), 1.2f))
                using (var badgeBg = new SolidBrush(GdiColor.FromArgb(37, 99, 235)))
                using (var whiteBrush = new SolidBrush(GdiColor.White))
                using (var txtBrush = new SolidBrush(GdiColor.FromArgb(30, 41, 59)))
                using (var lblFont = new Font("Segoe UI", 9.5f, FontStyle.Bold))
                {
                    g.FillRectangle(hdrBrush, 0, 0, totalW, headerH);
                    string hdrText = string.IsNullOrEmpty(code)
                        ? $"АЛЬБОМ ЧЕРТЕЖЕЙ: {title} ({sheets.Count} л.)"
                        : $"АЛЬБОМ {code} — {title} ({sheets.Count} л.)";
                    g.DrawString(hdrText, hdrFont, whiteBrush, pad, 15);

                    for (int i = 0; i < thumbs.Count; i++)
                    {
                        var s = thumbs[i];
                        int r = i / cols;
                        int c = i % cols;
                        int x = pad + c * (cellW + pad);
                        int y = headerH + pad + r * (cellH + labelH + pad);

                        g.FillRectangle(cardBg, x, y, cellW, cellH + labelH);
                        g.DrawRectangle(borderPen, x, y, cellW, cellH + labelH);

                        // Fit thumbnail proportionally inside cellW x cellH with padding
                        int innerPad = 10;
                        double sc = Math.Min((cellW - 2 * innerPad) / (double)s.Thumb.Width,
                                             (cellH - 2 * innerPad) / (double)s.Thumb.Height);
                        int dw = Math.Max(20, (int)Math.Round(s.Thumb.Width * sc));
                        int dh = Math.Max(20, (int)Math.Round(s.Thumb.Height * sc));
                        int dx = x + (cellW - dw) / 2;
                        int dy = y + (cellH - dh) / 2;

                        g.DrawImage(s.Thumb, dx, dy, dw, dh);
                        g.DrawRectangle(borderPen, dx, dy, dw, dh);

                        // Format pill badge
                        g.FillRectangle(badgeBg, x + 8, y + cellH + 9, 44, 22);
                        g.DrawString(s.FormatLabel, subFont, whiteBrush, x + 16, y + cellH + 11);

                        // Sheet title
                        string cap = $"Стр.{s.PageIndex} (Л.{s.SheetNum}) — {s.Title}";
                        if (cap.Length > 48) cap = cap.Substring(0, 45) + "...";
                        g.DrawString(cap, lblFont, txtBrush, x + 60, y + cellH + 11);
                    }
                }

                var dir = Path.GetDirectoryName(Path.GetFullPath(outPng));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                bmp.Save(outPng, ImageFormat.Png);
            }
        }
    }
}
