using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Newtonsoft.Json.Linq;
using SkiaSharp;
using UglyToad.PdfPig;
using UglyToad.PdfPig.Core;
using UglyToad.PdfPig.Outline;
using UglyToad.PdfPig.Outline.Destinations;
using UglyToad.PdfPig.Writer;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Lossless vector & text-layer-preserving PDF merger (op: "merge_pdf").
    /// Uses UglyToad.PdfPig.Writer.PdfDocumentBuilder.AddPage(PdfDocument, pageNum) to copy
    /// native PDF page objects directly WITHOUT rasterization — preserving vector CAD drawings,
    /// selectable Cyrillic text layers (required by Russian Order 783/pr for MGE/GGE expertise),
    /// and compact file sizes. Raster inputs (.png/.jpg/.tif/.bmp) are embedded cleanly as image pages.
    /// </summary>
    internal static class PdfMerger
    {
        public static JObject MergePdf(JObject req)
        {
            var sources = req["sources"] as JArray;
            if (sources == null || sources.Count == 0)
                throw new ArgumentException("Укажите непустой массив sources для merge_pdf.");

            string outPath = (req.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"merged_vector_{Guid.NewGuid():N}.pdf");

            string title = (req.Value<string>("title") ?? "Сшитый PDF-том").Trim();
            int fallbackDpi = Math.Max(72, Math.Min(300, req.Value<int?>("dpi") ?? 150));
            bool addBookmarks = req.Value<bool?>("add_bookmarks") ?? true;

            var builder = new UglyToad.PdfPig.Writer.PdfDocumentBuilder();
            builder.DocumentInformation.Title = title;
            builder.DocumentInformation.Creator = "AiCore / AiDwgCore (Lossless PDF Merger)";

            int totalPagesWritten = 0;
            var mergedSources = new JArray();
            var pagesMeta = new JArray();
            var bookmarkNodes = new List<BookmarkNode>();
            var distinctSizes = new HashSet<string>();

            for (int i = 0; i < sources.Count; i++)
            {
                int sourceIndex1 = i + 1;
                string srcPath;
                string pageRange = "";
                string label;
                if (sources[i].Type == JTokenType.String)
                {
                    srcPath = (sources[i].ToString() ?? "").Trim();
                    label = Path.GetFileName(srcPath);
                }
                else if (sources[i] is JObject so)
                {
                    srcPath = (so.Value<string>("file_path") ?? "").Trim();
                    pageRange = (so.Value<string>("page_range") ?? "").Trim();
                    label = (so.Value<string>("label") ?? "").Trim();
                    if (string.IsNullOrEmpty(label)) label = Path.GetFileName(srcPath);
                }
                else
                {
                    throw new ArgumentException($"Источник #{sourceIndex1}: ожидалась строка пути или объект с file_path.");
                }

                if (string.IsNullOrEmpty(srcPath) || !File.Exists(srcPath))
                    throw new FileNotFoundException($"Источник #{sourceIndex1} не найден.", srcPath);

                int sourceStartPage = totalPagesWritten + 1;
                int addedFromSource = 0;
                string ext = (Path.GetExtension(srcPath) ?? "").ToLowerInvariant();
                if (ext == ".pdf")
                {
                    PdfDocument srcDoc;
                    try
                    {
                        srcDoc = PdfDocument.Open(srcPath);
                    }
                    catch (Exception ex)
                    {
                        throw new InvalidDataException($"Источник #{sourceIndex1} ({label}): не удалось открыть PDF ({ex.Message}).", ex);
                    }
                    using (srcDoc)
                    {
                        var pageNums = ParsePageRangeOneBased(pageRange, srcDoc.NumberOfPages, sourceIndex1);
                        foreach (int pg in pageNums)
                        {
                            var srcPage = srcDoc.GetPage(pg);
                            double wMm = Math.Round(srcPage.Width * 25.4 / 72.0, 1);
                            double hMm = Math.Round(srcPage.Height * 25.4 / 72.0, 1);
                            distinctSizes.Add($"{Math.Round(wMm)}x{Math.Round(hMm)}");

                            builder.AddPage(srcDoc, pg);
                            addedFromSource++;
                            totalPagesWritten++;

                            pagesMeta.Add(new JObject
                            {
                                ["page"] = totalPagesWritten,
                                ["width_mm"] = wMm,
                                ["height_mm"] = hMm,
                                ["orientation"] = wMm >= hMm ? "landscape" : "portrait",
                                ["source"] = label,
                                ["source_page"] = pg
                            });
                        }
                        mergedSources.Add(new JObject
                        {
                            ["source"] = label,
                            ["type"] = "pdf",
                            ["lossless_vector"] = true,
                            ["pages_added"] = addedFromSource
                        });
                    }
                }
                else
                {
                    // Embed raster image (PNG/JPEG/BMP/TIFF) as PDF page(s)
                    addedFromSource = AddRasterImagePages(builder, srcPath, label, sourceIndex1, pageRange, fallbackDpi, pagesMeta, distinctSizes, ref totalPagesWritten);
                    mergedSources.Add(new JObject
                    {
                        ["source"] = label,
                        ["type"] = "image",
                        ["lossless_vector"] = false,
                        ["pages_added"] = addedFromSource
                    });
                }

                if (addBookmarks && addedFromSource > 0)
                {
                    bookmarkNodes.Add(new DocumentBookmarkNode(
                        label,
                        0,
                        new ExplicitDestination(sourceStartPage, ExplicitDestinationType.FitPage, ExplicitDestinationCoordinates.Empty),
                        Array.Empty<BookmarkNode>()));
                }
            }

            if (totalPagesWritten == 0)
                throw new InvalidOperationException("Не удалось добавить ни одной страницы в итоговый PDF.");

            if (addBookmarks && bookmarkNodes.Count > 0)
            {
                builder.Bookmarks = new Bookmarks(bookmarkNodes);
            }

            string fullOut = Path.GetFullPath(outPath);
            string outDir = Path.GetDirectoryName(fullOut);
            if (!string.IsNullOrEmpty(outDir))
                Directory.CreateDirectory(outDir);

            byte[] pdfBytes = builder.Build();
            string tmpOut = Path.Combine(outDir ?? Path.GetTempPath(), $".aipdf_tmp_{Guid.NewGuid():N}.pdf");
            string backupOut = Path.Combine(outDir ?? Path.GetTempPath(), $".aipdf_bak_{Guid.NewGuid():N}.pdf");
            try
            {
                File.WriteAllBytes(tmpOut, pdfBytes);

                // Post-write readback verification before replacing destination
                using (var checkDoc = PdfDocument.Open(tmpOut))
                {
                    if (checkDoc.NumberOfPages != totalPagesWritten)
                        throw new InvalidDataException($"Проверка собранного PDF не пройдена: ожидалось {totalPagesWritten} стр., фактически {checkDoc.NumberOfPages}.");
                    for (int pi = 0; pi < totalPagesWritten; pi++)
                    {
                        var cp = checkDoc.GetPage(pi + 1);
                        double gotW = cp.Width * 25.4 / 72.0;
                        double gotH = cp.Height * 25.4 / 72.0;
                        var pm = (JObject)pagesMeta[pi];
                        double expW = pm.Value<double>("width_mm");
                        double expH = pm.Value<double>("height_mm");
                        if (Math.Abs(gotW - expW) > 1.5 || Math.Abs(gotH - expH) > 1.5)
                        {
                            throw new InvalidDataException($"Проверка собранного PDF не пройдена на стр. {pi + 1}: ожидался размер {expW:F1}x{expH:F1} мм, фактически {gotW:F1}x{gotH:F1} мм.");
                        }
                    }
                }

                // Atomic replace with backup rollback so pre-existing destination is never deleted on failure
                if (File.Exists(fullOut))
                {
                    File.Move(fullOut, backupOut);
                    try
                    {
                        File.Move(tmpOut, fullOut);
                    }
                    catch
                    {
                        try { if (!File.Exists(fullOut) && File.Exists(backupOut)) File.Move(backupOut, fullOut); } catch { }
                        throw;
                    }
                    try { File.Delete(backupOut); } catch { }
                }
                else
                {
                    File.Move(tmpOut, fullOut);
                }
            }
            finally
            {
                try { if (File.Exists(tmpOut)) File.Delete(tmpOut); } catch { }
                try { if (File.Exists(backupOut) && File.Exists(fullOut)) File.Delete(backupOut); } catch { }
            }

            var fi = new FileInfo(fullOut);
            return new JObject
            {
                ["output_path"] = fullOut,
                ["total_pages"] = totalPagesWritten,
                ["size_bytes"] = fi.Length,
                ["size_mb"] = Math.Round(fi.Length / (1024.0 * 1024.0), 2),
                ["lossless_vector"] = true,
                ["has_pdf_bookmarks"] = addBookmarks && bookmarkNodes.Count > 0,
                ["bookmarks_count"] = addBookmarks ? bookmarkNodes.Count : 0,
                ["heterogeneous_sizes"] = distinctSizes.Count > 1,
                ["pages"] = pagesMeta,
                ["sources_merged"] = mergedSources.Count,
                ["sources"] = mergedSources
            };
        }

        private static int AddRasterImagePages(
            UglyToad.PdfPig.Writer.PdfDocumentBuilder builder,
            string imagePath,
            string label,
            int sourceIndex1,
            string pageRange,
            int fallbackDpi,
            JArray pagesMeta,
            HashSet<string> distinctSizes,
            ref int totalPagesWritten)
        {
            int pagesAdded = 0;
            using (var codec = SKCodec.Create(imagePath))
            {
                if (codec == null)
                    throw new InvalidDataException($"Источник #{sourceIndex1}: не удалось декодировать растровое изображение: {imagePath}");

                var info = codec.Info;
                if (info.Width <= 0 || info.Height <= 0)
                    throw new InvalidDataException($"Источник #{sourceIndex1}: некорректные размеры растрового изображения: {imagePath}");

                int frameCount = Math.Max(1, codec.FrameCount);
                var selectedFrames = ParsePageRangeOneBased(pageRange, frameCount, sourceIndex1);
                var decodeInfo = new SKImageInfo(info.Width, info.Height, SKColorType.Rgba8888, SKAlphaType.Premul);

                foreach (int frame1 in selectedFrames)
                {
                    int frame = frame1 - 1;
                    using (var srcBmp = new SKBitmap(decodeInfo))
                    {
                        var codecRes = frameCount > 1
                            ? codec.GetPixels(decodeInfo, srcBmp.GetPixels(), new SKCodecOptions(frame))
                            : codec.GetPixels(decodeInfo, srcBmp.GetPixels());
                        if (codecRes != SKCodecResult.Success && codecRes != SKCodecResult.IncompleteInput)
                        {
                            throw new InvalidDataException($"Источник #{sourceIndex1}: ошибка декодирования кадра {frame1} ({codecRes}): {imagePath}");
                        }

                        // Fit raster scan onto standard GOST A4 (210x297 mm = 595.28x841.89 pt) matching image orientation
                        // so expertise booklets comply with GOST 2.301 / Order 783/pr standard paper sizes!
                        bool landscape = srcBmp.Width > srcBmp.Height;
                        double wPt = landscape ? 841.89 : 595.28;
                        double hPt = landscape ? 595.28 : 841.89;
                        double imgAspect = (double)srcBmp.Width / Math.Max(1, srcBmp.Height);
                        double pageAspect = wPt / hPt;
                        double drawW, drawH;
                        if (imgAspect >= pageAspect)
                        {
                            drawW = wPt;
                            drawH = wPt / imgAspect;
                        }
                        else
                        {
                            drawH = hPt;
                            drawW = hPt * imgAspect;
                        }
                        double offX = (wPt - drawW) * 0.5;
                        double offY = (hPt - drawH) * 0.5;

                        // Convert frame to white-composited JPEG for compact, universal PdfPig embedding
                        byte[] jpegBytes;
                        using (var whiteBmp = new SKBitmap(new SKImageInfo(srcBmp.Width, srcBmp.Height, SKColorType.Rgba8888, SKAlphaType.Opaque)))
                        using (var canvas = new SKCanvas(whiteBmp))
                        using (var srcImg = SKImage.FromBitmap(srcBmp))
                        {
                            canvas.Clear(SKColors.White);
                            canvas.DrawImage(srcImg, 0f, 0f);
                            using (var outImg = SKImage.FromBitmap(whiteBmp))
                            using (var jpgData = outImg.Encode(SKEncodedImageFormat.Jpeg, 88))
                            {
                                if (jpgData == null)
                                    throw new InvalidOperationException($"Не удалось сжать кадр {frame + 1} в JPEG: {imagePath}");
                                jpegBytes = jpgData.ToArray();
                            }
                        }

                        var page = builder.AddPage(wPt, hPt);
                        page.AddJpeg(jpegBytes, new PdfRectangle(offX, offY, offX + drawW, offY + drawH));
                        pagesAdded++;
                        totalPagesWritten++;

                        double wMm = landscape ? 297.0 : 210.0;
                        double hMm = landscape ? 210.0 : 297.0;
                        distinctSizes.Add($"{Math.Round(wMm)}x{Math.Round(hMm)}");
                        pagesMeta.Add(new JObject
                        {
                            ["page"] = totalPagesWritten,
                            ["width_mm"] = wMm,
                            ["height_mm"] = hMm,
                            ["orientation"] = landscape ? "landscape" : "portrait",
                            ["source"] = label,
                            ["source_page"] = frame + 1
                        });
                    }
                }
            }
            return pagesAdded;
        }

        private static bool TryParseStrictPositiveInt(string s, out int value)
        {
            value = 0;
            if (string.IsNullOrEmpty(s)) return false;
            foreach (char ch in s)
            {
                if (ch < '0' || ch > '9') return false;
            }
            return int.TryParse(s, System.Globalization.NumberStyles.None,
                                System.Globalization.CultureInfo.InvariantCulture, out value) && value >= 1;
        }

        /// <summary>
        /// Strict 1-based page range parser:
        ///  - empty / whitespace-only: all pages [1..pageCount]
        ///  - comma/semicolon-separated tokens of N or A-B (reverse ranges like 3-1 emit descending pages)
        ///  - preserves exact requested order and explicit repeats (e.g. "3,1,2", "2,2,1")
        ///  - rejects invalid syntax, 0, negative numbers, and any out-of-range page (including mixed "1,99")
        ///    with an ArgumentException identifying the 1-based source index and reason.
        /// </summary>
        private static List<int> ParsePageRangeOneBased(string rangeSpec, int pageCount, int sourceIndex1)
        {
            if (pageCount <= 0)
                throw new ArgumentException($"Источник #{sourceIndex1}: документ не содержит страниц.");

            var result = new List<int>();
            if (string.IsNullOrWhiteSpace(rangeSpec))
            {
                for (int i = 1; i <= pageCount; i++) result.Add(i);
                return result;
            }

            var rawParts = rangeSpec.Split(new[] { ',', ';' }, StringSplitOptions.RemoveEmptyEntries);
            foreach (var rawPart in rawParts)
            {
                var part = rawPart.Trim();
                if (string.IsNullOrEmpty(part)) continue;

                int dash = part.IndexOf('-');
                if (dash >= 0)
                {
                    if (part.IndexOf('-', dash + 1) >= 0)
                        throw new ArgumentException($"Источник #{sourceIndex1}: некорректный диапазон страниц '{part}' в page_range='{rangeSpec}'.");
                    string left = part.Substring(0, dash).Trim();
                    string right = part.Substring(dash + 1).Trim();
                    if (!TryParseStrictPositiveInt(left, out int a) || !TryParseStrictPositiveInt(right, out int b))
                        throw new ArgumentException($"Источник #{sourceIndex1}: некорректный диапазон страниц '{part}' в page_range='{rangeSpec}'.");
                    if (a > pageCount || b > pageCount)
                        throw new ArgumentException($"Источник #{sourceIndex1}: диапазон '{part}' выходит за пределы документа (всего страниц: {pageCount}).");

                    if (a <= b)
                    {
                        for (int p = a; p <= b; p++) result.Add(p);
                    }
                    else
                    {
                        for (int p = a; p >= b; p--) result.Add(p);
                    }
                }
                else
                {
                    if (!TryParseStrictPositiveInt(part, out int single))
                        throw new ArgumentException($"Источник #{sourceIndex1}: некорректный номер страницы '{part}' в page_range='{rangeSpec}'.");
                    if (single > pageCount)
                        throw new ArgumentException($"Источник #{sourceIndex1}: страница {single} выходит за пределы документа (всего страниц: {pageCount}).");
                    result.Add(single);
                }
            }

            if (result.Count == 0)
                throw new ArgumentException($"Источник #{sourceIndex1}: page_range='{rangeSpec}' не содержит ни одного допустимого номера страницы.");

            return result;
        }
    }
}
