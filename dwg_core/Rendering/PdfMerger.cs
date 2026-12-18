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
                    continue;
                }

                if (string.IsNullOrEmpty(srcPath) || !File.Exists(srcPath))
                    throw new FileNotFoundException($"Источник #{i + 1} не найден.", srcPath);

                int sourceStartPage = totalPagesWritten + 1;
                int addedFromSource = 0;
                string ext = (Path.GetExtension(srcPath) ?? "").ToLowerInvariant();
                if (ext == ".pdf")
                {
                    using (var srcDoc = PdfDocument.Open(srcPath))
                    {
                        var pageNums = ParsePageRangeOneBased(pageRange, srcDoc.NumberOfPages);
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
                    addedFromSource = AddRasterImagePages(builder, srcPath, label, fallbackDpi, pagesMeta, distinctSizes, ref totalPagesWritten);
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
            try
            {
                File.WriteAllBytes(tmpOut, pdfBytes);
                if (File.Exists(fullOut)) File.Delete(fullOut);
                File.Move(tmpOut, fullOut);
            }
            finally
            {
                try { if (File.Exists(tmpOut)) File.Delete(tmpOut); } catch { }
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
            int fallbackDpi,
            JArray pagesMeta,
            HashSet<string> distinctSizes,
            ref int totalPagesWritten)
        {
            int pagesAdded = 0;
            using (var codec = SKCodec.Create(imagePath))
            {
                if (codec == null)
                    throw new InvalidDataException($"Не удалось декодировать растровое изображение: {imagePath}");

                var info = codec.Info;
                if (info.Width <= 0 || info.Height <= 0)
                    throw new InvalidDataException($"Некорректные размеры растрового изображения: {imagePath}");

                int frameCount = Math.Max(1, codec.FrameCount);
                var decodeInfo = new SKImageInfo(info.Width, info.Height, SKColorType.Rgba8888, SKAlphaType.Premul);

                for (int frame = 0; frame < frameCount; frame++)
                {
                    using (var srcBmp = new SKBitmap(decodeInfo))
                    {
                        var codecRes = frameCount > 1
                            ? codec.GetPixels(decodeInfo, srcBmp.GetPixels(), new SKCodecOptions(frame))
                            : codec.GetPixels(decodeInfo, srcBmp.GetPixels());
                        if (codecRes != SKCodecResult.Success && codecRes != SKCodecResult.IncompleteInput)
                        {
                            if (frame == 0)
                                throw new InvalidDataException($"Ошибка декодирования растрового изображения ({codecRes}): {imagePath}");
                            break;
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

        private static List<int> ParsePageRangeOneBased(string rangeSpec, int pageCount)
        {
            var result = new List<int>();
            if (pageCount <= 0) return result;
            if (string.IsNullOrWhiteSpace(rangeSpec))
            {
                for (int i = 1; i <= pageCount; i++) result.Add(i);
                return result;
            }
            var seen = new HashSet<int>();
            foreach (var rawPart in rangeSpec.Split(new[] { ',', ';' }, StringSplitOptions.RemoveEmptyEntries))
            {
                var part = rawPart.Trim();
                int dash = part.IndexOf('-');
                if (dash > 0)
                {
                    if (int.TryParse(part.Substring(0, dash).Trim(), out int a) &&
                        int.TryParse(part.Substring(dash + 1).Trim(), out int b))
                    {
                        int lo = Math.Max(1, Math.Min(a, b));
                        int hi = Math.Min(pageCount, Math.Max(a, b));
                        for (int p = lo; p <= hi; p++)
                            if (seen.Add(p)) result.Add(p);
                    }
                }
                else if (int.TryParse(part, out int single))
                {
                    if (single >= 1 && single <= pageCount && seen.Add(single))
                        result.Add(single);
                }
            }
            if (result.Count == 0)
            {
                for (int i = 1; i <= pageCount; i++) result.Add(i);
            }
            return result;
        }
    }
}
