using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using AiDwgCore.Rendering;
using Newtonsoft.Json.Linq;
using SkiaSharp;
using UglyToad.PdfPig;
using UglyToad.PdfPig.Content;
using UglyToad.PdfPig.Core;
using UglyToad.PdfPig.Graphics;
using UglyToad.PdfPig.Graphics.Colors;

namespace AiDwgCore.Diff
{
    /// <summary>
    /// W4-01: Visual and semantic PDF regression comparer (CLI: --compare-pdf, op: "compare_pdf").
    /// Computes windowed 8x8 SSIM, ink-region SSIM, pixel diff %, exact &amp; ±2px-tolerant ink IoU,
    /// PSNR, color-coded diff map PNGs, and word-level text recall / precision / F1 / bbox drift (mm).
    /// Supports optional external rasterizers (pdftoppm, mutool, gs) with a zero-dependency
    /// pure-managed PdfPig + SkiaSharp fallback so it works out of the box on Linux &amp; Windows.
    /// </summary>
    internal static class PdfVisualComparer
    {
        private const double PtToMm = 25.4 / 72.0;
        private const double SsimC1 = 6.5025;   // (0.01 * 255)^2
        private const double SsimC2 = 58.5225;  // (0.03 * 255)^2

        private sealed class WordBoxMm
        {
            public string Text;
            public string NormText;
            public double MinX;
            public double MinY;
            public double MaxX;
            public double MaxY;
            public double CenterX => (MinX + MaxX) * 0.5;
            public double CenterY => (MinY + MaxY) * 0.5;
            public double Width => MaxX - MinX;
            public double Height => MaxY - MinY;
        }

        private sealed class PageTextAndBounds
        {
            public List<WordBoxMm> Words = new List<WordBoxMm>();
            public bool HasContentBounds;
            public double MinX, MinY, MaxX, MaxY;
            public double PageWidthMm;
            public double PageHeightMm;
        }

        private sealed class PixelMetrics
        {
            public bool Resized;
            public int Width;
            public int Height;
            public double Ssim;
            public double InkSsim;
            public double PixelDiffPct;
            public double InkIoU;
            public double InkIoUTol2Px;
            public double PsnrDb;
            public int DiffPixels;
            public int TotalPixels;
            public int RefInkPixels;
            public int ActualInkPixels;
        }

        private sealed class TextComparison
        {
            public int RefWordCount;
            public int ActualWordCount;
            public int MatchedWordCount;
            public double Recall;
            public double Precision;
            public double F1;
            public double MeanBboxDriftMm;
            public double MaxBboxDriftMm;
            public double MeanWidthDeltaMm;
            public List<string> MissingTexts = new List<string>();
            public List<string> ExtraTexts = new List<string>();
            public List<JObject> WorstDrifted = new List<JObject>();
            public bool HasContentDelta;
            public double ContentBboxDeltaMm;
            public double[] RefContentBbox;
            public double[] ActualContentBbox;
        }

        public static JObject Compare(JObject req)
        {
            if (req == null)
                throw new ArgumentNullException(nameof(req));

            string actualPdf = (req.Value<string>("actual_pdf") ?? req.Value<string>("actual_path") ?? req.Value<string>("actual") ?? "").Trim();
            string refPdf = (req.Value<string>("reference_pdf") ?? req.Value<string>("reference_path") ?? req.Value<string>("reference") ?? req.Value<string>("expected_pdf") ?? "").Trim();

            if (string.IsNullOrEmpty(actualPdf))
                throw new ArgumentException("Параметр actual_pdf обязателен для compare_pdf.");
            if (string.IsNullOrEmpty(refPdf))
                throw new ArgumentException("Параметр reference_pdf обязателен для compare_pdf.");
            if (!File.Exists(actualPdf))
                throw new FileNotFoundException("Actual PDF-файл не найден.", actualPdf);
            if (!File.Exists(refPdf))
                throw new FileNotFoundException("Reference PDF-файл не найден.", refPdf);

            string diffDir = (req.Value<string>("diff_dir") ?? "").Trim();
            string diffPngExplicit = (req.Value<string>("diff_png") ?? "").Trim();
            int dpi = ClampInt(req.Value<int?>("dpi") ?? 150, 72, 300);
            int maxPx = ClampInt(req.Value<int?>("max_px") ?? 2200, 400, 4000);
            string rasterizerPref = (req.Value<string>("rasterizer") ?? "auto").Trim().ToLowerInvariant();

            double minSsimThresh = req.Value<double?>("min_ssim") ?? 0.90;
            double minInkSsimThresh = req.Value<double?>("min_ink_ssim") ?? 0.0;
            double minTextRecallThresh = req.Value<double?>("min_text_recall") ?? 0.90;
            double maxBboxDriftThresh = req.Value<double?>("max_bbox_drift_mm") ?? 5.0;
            double maxPageSizeThresh = req.Value<double?>("max_page_size_delta_mm") ?? 2.0;

            if (!string.IsNullOrEmpty(diffDir))
                Directory.CreateDirectory(diffDir);

            string selectedBackend = ResolveRasterBackend(rasterizerPref);

            int actualPagesCount;
            int refPagesCount;
            using (var ad = PdfDocument.Open(actualPdf))
                actualPagesCount = ad.NumberOfPages;
            using (var rd = PdfDocument.Open(refPdf))
                refPagesCount = rd.NumberOfPages;

            bool pageCountMatch = (actualPagesCount == refPagesCount);
            int comparedPages = Math.Min(actualPagesCount, refPagesCount);

            var pagesArr = new JArray();
            double sumSsim = 0.0, minSsim = comparedPages > 0 ? 1.0 : 0.0;
            double sumInkSsim = 0.0, minInkSsim = comparedPages > 0 ? 1.0 : 0.0;
            double maxPixelDiffPct = 0.0;
            double minTextRecall = comparedPages > 0 ? 1.0 : 0.0;
            double minTextPrecision = comparedPages > 0 ? 1.0 : 0.0;
            double maxBboxDriftMm = 0.0;
            double maxContentBboxDeltaMm = 0.0;
            double maxPageSizeDeltaMm = 0.0;
            var pagesWithoutText = new List<int>();
            string actualBackendUsed = selectedBackend == "pdfpig" ? "pdfpig_skia" : selectedBackend;

            for (int pageNum = 1; pageNum <= comparedPages; pageNum++)
            {
                string pageBackend = actualBackendUsed;
                using (var actualBmp = RasterizePdfPage(actualPdf, pageNum, dpi, maxPx, selectedBackend, out string usedA))
                using (var refBmp = RasterizePdfPage(refPdf, pageNum, dpi, maxPx, selectedBackend, out string usedR))
                {
                    pageBackend = usedA == usedR ? usedA : (usedA + "+" + usedR);
                    actualBackendUsed = pageBackend;

                    SKBitmap alignedActual = actualBmp;
                    bool ownAligned = false;
                    bool resized = false;
                    if (actualBmp.Width != refBmp.Width || actualBmp.Height != refBmp.Height)
                    {
                        var targetInfo = new SKImageInfo(refBmp.Width, refBmp.Height, SKColorType.Bgra8888, SKAlphaType.Premul);
                        var sampling = new SKSamplingOptions(SKFilterMode.Linear, SKMipmapMode.None);
                        alignedActual = actualBmp.Resize(targetInfo, sampling);
                        if (alignedActual == null)
                            throw new InvalidOperationException($"Не удалось масштабировать растр страницы {pageNum}.");
                        ownAligned = true;
                        resized = true;
                    }

                    try
                    {
                        var refText = ExtractPageTextAndBounds(refPdf, pageNum);
                        var actText = ExtractPageTextAndBounds(actualPdf, pageNum);
                        var textCmp = ComparePageTextAndContentBounds(actText, refText);

                        var refPixels = refBmp.Pixels;
                        var actPixels = alignedActual.Pixels;
                        var pix = ComputePixelMetrics(actPixels, refPixels, refBmp.Width, refBmp.Height, resized);

                        string pageDiffPath = "";
                        if (!string.IsNullOrEmpty(diffPngExplicit) && pageNum == 1)
                            pageDiffPath = diffPngExplicit;
                        else if (!string.IsNullOrEmpty(diffDir))
                            pageDiffPath = Path.Combine(diffDir, $"diff_page_{pageNum}.png");

                        if (!string.IsNullOrEmpty(pageDiffPath))
                        {
                            string parentDir = Path.GetDirectoryName(Path.GetFullPath(pageDiffPath));
                            if (!string.IsNullOrEmpty(parentDir))
                                Directory.CreateDirectory(parentDir);

                            string legend = string.Format(
                                CultureInfo.InvariantCulture,
                                "REF ONLY=RED | ACTUAL ONLY=BLUE | COLOR DIFF=ORANGE | MATCH=GRAY | P{0} SSIM={1:0.0000} INK_SSIM={2:0.0000} DIFF={3:0.00}% TXT={4:0.0}% DRIFT={5:0.00}mm",
                                pageNum, pix.Ssim, pix.InkSsim, pix.PixelDiffPct, textCmp.Recall * 100.0, textCmp.MaxBboxDriftMm);
                            SaveDiffMapPng(actPixels, refPixels, refBmp.Width, refBmp.Height, legend, pageDiffPath);
                        }

                        sumSsim += pix.Ssim;
                        if (pix.Ssim < minSsim) minSsim = pix.Ssim;
                        sumInkSsim += pix.InkSsim;
                        if (pix.InkSsim < minInkSsim) minInkSsim = pix.InkSsim;
                        if (pix.PixelDiffPct > maxPixelDiffPct) maxPixelDiffPct = pix.PixelDiffPct;
                        if (textCmp.RefWordCount == 0) pagesWithoutText.Add(pageNum);
                        else if (textCmp.Recall < minTextRecall) minTextRecall = textCmp.Recall;
                        if (textCmp.RefWordCount > 0 && textCmp.Precision < minTextPrecision) minTextPrecision = textCmp.Precision;
                        if (textCmp.MaxBboxDriftMm > maxBboxDriftMm) maxBboxDriftMm = textCmp.MaxBboxDriftMm;
                        if (textCmp.HasContentDelta && textCmp.ContentBboxDeltaMm > maxContentBboxDeltaMm)
                            maxContentBboxDeltaMm = textCmp.ContentBboxDeltaMm;

                        double pageSizeDeltaMm = Math.Max(Math.Abs(actText.PageWidthMm - refText.PageWidthMm), Math.Abs(actText.PageHeightMm - refText.PageHeightMm));
                        maxPageSizeDeltaMm = Math.Max(maxPageSizeDeltaMm, pageSizeDeltaMm);

                        bool hasRefText = textCmp.RefWordCount > 0;
                        var pageObj = new JObject
                        {
                            ["page"] = pageNum,
                            ["width_px"] = pix.Width,
                            ["height_px"] = pix.Height,
                            ["resized"] = pix.Resized,
                            ["raster_backend"] = pageBackend,
                            ["ref_page_mm"] = new JArray(Math.Round(refText.PageWidthMm, 2), Math.Round(refText.PageHeightMm, 2)),
                            ["actual_page_mm"] = new JArray(Math.Round(actText.PageWidthMm, 2), Math.Round(actText.PageHeightMm, 2)),
                            ["page_size_delta_mm"] = Math.Round(pageSizeDeltaMm, 2),
                            ["ssim"] = Math.Round(pix.Ssim, 6),
                            ["ink_ssim"] = Math.Round(pix.InkSsim, 6),
                            ["pixel_diff_pct"] = Math.Round(pix.PixelDiffPct, 4),
                            ["diff_pixels"] = pix.DiffPixels,
                            ["total_pixels"] = pix.TotalPixels,
                            ["ref_ink_pixels"] = pix.RefInkPixels,
                            ["actual_ink_pixels"] = pix.ActualInkPixels,
                            ["ink_iou"] = Math.Round(pix.InkIoU, 6),
                            ["ink_iou_tol2px"] = Math.Round(pix.InkIoUTol2Px, 6),
                            ["psnr_db"] = Math.Round(pix.PsnrDb, 2),
                            ["ref_word_count"] = textCmp.RefWordCount,
                            ["actual_word_count"] = textCmp.ActualWordCount,
                            ["matched_word_count"] = textCmp.MatchedWordCount,
                            ["text_recall"] = hasRefText ? Math.Round(textCmp.Recall, 6) : (double?)null,
                            ["text_precision"] = hasRefText ? Math.Round(textCmp.Precision, 6) : (double?)null,
                            ["text_f1"] = hasRefText ? Math.Round(textCmp.F1, 6) : (double?)null,
                            ["mean_bbox_drift_mm"] = Math.Round(textCmp.MeanBboxDriftMm, 3),
                            ["max_bbox_drift_mm"] = Math.Round(textCmp.MaxBboxDriftMm, 3),
                            ["mean_width_delta_mm"] = Math.Round(textCmp.MeanWidthDeltaMm, 3),
                            ["content_bbox_delta_mm"] = textCmp.HasContentDelta ? Math.Round(textCmp.ContentBboxDeltaMm, 3) : 0.0,
                            ["ref_content_bbox_mm"] = textCmp.RefContentBbox != null ? new JArray(textCmp.RefContentBbox.Select(v => Math.Round(v, 2))) : new JArray(),
                            ["actual_content_bbox_mm"] = textCmp.ActualContentBbox != null ? new JArray(textCmp.ActualContentBbox.Select(v => Math.Round(v, 2))) : new JArray(),
                            ["missing_texts"] = new JArray(textCmp.MissingTexts),
                            ["extra_texts"] = new JArray(textCmp.ExtraTexts),
                            ["worst_drifted_texts"] = new JArray(textCmp.WorstDrifted),
                            ["diff_png"] = pageDiffPath
                        };
                        pagesArr.Add(pageObj);
                    }
                    finally
                    {
                        if (ownAligned)
                            alignedActual.Dispose();
                    }
                }
            }

            double avgSsim = comparedPages > 0 ? sumSsim / comparedPages : 0.0;
            double avgInkSsim = comparedPages > 0 ? sumInkSsim / comparedPages : 0.0;

            bool textComparable = comparedPages > pagesWithoutText.Count;
            var failures = new JArray();
            if (!pageCountMatch || comparedPages == 0) failures.Add("page_count");
            if (maxPageSizeDeltaMm > maxPageSizeThresh) failures.Add("page_size");
            if (minSsim < minSsimThresh) failures.Add("ssim");
            if (minInkSsim < minInkSsimThresh) failures.Add("ink_ssim");
            if (textComparable && minTextRecall < minTextRecallThresh) failures.Add("text_recall");
            if (maxBboxDriftMm > maxBboxDriftThresh) failures.Add("text_position");

            var warnings = new JArray();
            if (pagesWithoutText.Count > 0)
                warnings.Add($"В эталоне нет текстового слоя (страницы: {string.Join(", ", pagesWithoutText.Take(20))}); текст на них не сверялся.");

            return new JObject
            {
                ["passed"] = failures.Count == 0,
                ["failures"] = failures,
                ["warnings"] = warnings,
                ["raster_backend"] = actualBackendUsed,
                ["actual_pdf"] = actualPdf,
                ["reference_pdf"] = refPdf,
                ["actual_pages"] = actualPagesCount,
                ["reference_pages"] = refPagesCount,
                ["compared_pages"] = comparedPages,
                ["page_count_match"] = pageCountMatch,
                ["summary"] = new JObject
                {
                    ["min_ssim"] = Math.Round(minSsim, 6),
                    ["avg_ssim"] = Math.Round(avgSsim, 6),
                    ["min_ink_ssim"] = Math.Round(minInkSsim, 6),
                    ["avg_ink_ssim"] = Math.Round(avgInkSsim, 6),
                    ["max_pixel_diff_pct"] = Math.Round(maxPixelDiffPct, 4),
                    ["text_comparable"] = textComparable,
                    ["min_text_recall"] = textComparable ? Math.Round(minTextRecall, 6) : (double?)null,
                    ["min_text_precision"] = textComparable ? Math.Round(minTextPrecision, 6) : (double?)null,
                    ["max_page_size_delta_mm"] = Math.Round(maxPageSizeDeltaMm, 2),
                    ["max_bbox_drift_mm"] = Math.Round(maxBboxDriftMm, 3),
                    ["max_content_bbox_delta_mm"] = Math.Round(maxContentBboxDeltaMm, 3)
                },
                ["thresholds"] = new JObject
                {
                    ["dpi"] = dpi,
                    ["max_px"] = maxPx,
                    ["min_ssim"] = minSsimThresh,
                    ["min_ink_ssim"] = minInkSsimThresh,
                    ["min_text_recall"] = minTextRecallThresh,
                    ["max_bbox_drift_mm"] = maxBboxDriftThresh,
                    ["max_page_size_delta_mm"] = maxPageSizeThresh
                },
                ["pages"] = pagesArr
            };
        }

        private static string ResolveRasterBackend(string preference)
        {
            if (preference == "pdfpig" || preference == "pdfpig_skia" || preference == "managed")
                return "pdfpig";

            if (preference == "pdftoppm")
                return FindExecutableOnPath("pdftoppm") != null ? "pdftoppm" : "pdfpig";
            if (preference == "mutool")
                return FindExecutableOnPath("mutool") != null ? "mutool" : "pdfpig";
            if (preference == "gs" || preference == "ghostscript")
                return (FindExecutableOnPath("gs") ?? FindExecutableOnPath("gswin64c")) != null ? "gs" : "pdfpig";

            // Auto probe
            if (FindExecutableOnPath("pdftoppm") != null) return "pdftoppm";
            if (FindExecutableOnPath("mutool") != null) return "mutool";
            if (FindExecutableOnPath("gs") != null || FindExecutableOnPath("gswin64c") != null) return "gs";
            return "pdfpig";
        }

        private static string FindExecutableOnPath(string name)
        {
            try
            {
                string pathEnv = Environment.GetEnvironmentVariable("PATH") ?? "";
                bool isWin = Environment.OSVersion.Platform == PlatformID.Win32NT;
                string[] exts = isWin ? new[] { ".exe", ".cmd", ".bat", "" } : new[] { "" };
                foreach (string rawDir in pathEnv.Split(Path.PathSeparator))
                {
                    string dir = rawDir.Trim();
                    if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir)) continue;
                    foreach (string ext in exts)
                    {
                        string candidate = Path.Combine(dir, name + ext);
                        if (File.Exists(candidate))
                            return candidate;
                    }
                }
            }
            catch { }
            return null;
        }

        private static SKBitmap RasterizePdfPage(string pdfPath, int pageNum, int dpi, int maxPx, string backend, out string backendUsed)
        {
            if (backend == "pdftoppm" || backend == "mutool" || backend == "gs")
            {
                var extBmp = TryRasterizeExternal(pdfPath, pageNum, dpi, maxPx, backend);
                if (extBmp != null)
                {
                    backendUsed = backend;
                    return extBmp;
                }
            }

            backendUsed = "pdfpig_skia";
            return RasterizeWithPdfPigSkia(pdfPath, pageNum, dpi, maxPx);
        }

        private static SKBitmap TryRasterizeExternal(string pdfPath, int pageNum, int dpi, int maxPx, string backend)
        {
            string tempDir = Path.Combine(Path.GetTempPath(), "aidwg_cmp_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(tempDir);
            try
            {
                string exe = null;
                string args = null;
                string outPng = Path.Combine(tempDir, "page.png");

                if (backend == "pdftoppm")
                {
                    exe = FindExecutableOnPath("pdftoppm");
                    string prefix = Path.Combine(tempDir, "out");
                    args = $"-png -r {dpi} -f {pageNum} -l {pageNum} -singlefile \"{pdfPath}\" \"{prefix}\"";
                    outPng = prefix + ".png";
                }
                else if (backend == "mutool")
                {
                    exe = FindExecutableOnPath("mutool");
                    args = $"draw -q -r {dpi} -o \"{outPng}\" \"{pdfPath}\" {pageNum}";
                }
                else if (backend == "gs")
                {
                    exe = FindExecutableOnPath("gs") ?? FindExecutableOnPath("gswin64c");
                    args = $"-dSAFER -dBATCH -dNOPAUSE -sDEVICE=png16m -r{dpi} -dFirstPage={pageNum} -dLastPage={pageNum} -sOutputFile=\"{outPng}\" \"{pdfPath}\"";
                }

                if (string.IsNullOrEmpty(exe))
                    return null;

                var psi = new ProcessStartInfo
                {
                    FileName = exe,
                    Arguments = args,
                    UseShellExecute = false,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    CreateNoWindow = true
                };

                using (var proc = Process.Start(psi))
                {
                    if (proc == null) return null;
                    if (!proc.WaitForExit(30000))
                    {
                        try { proc.Kill(); } catch { }
                        return null;
                    }
                    if (proc.ExitCode != 0 || !File.Exists(outPng))
                        return null;
                }

                var decoded = SKBitmap.Decode(outPng);
                if (decoded == null) return null;

                int maxDim = Math.Max(decoded.Width, decoded.Height);
                if (maxDim > maxPx)
                {
                    double s = (double)maxPx / maxDim;
                    int nw = Math.Max(16, (int)Math.Round(decoded.Width * s));
                    int nh = Math.Max(16, (int)Math.Round(decoded.Height * s));
                    var info = new SKImageInfo(nw, nh, SKColorType.Bgra8888, SKAlphaType.Premul);
                    var sampling = new SKSamplingOptions(SKFilterMode.Linear, SKMipmapMode.None);
                    var resized = decoded.Resize(info, sampling);
                    decoded.Dispose();
                    return resized;
                }

                if (decoded.ColorType != SKColorType.Bgra8888 || decoded.AlphaType != SKAlphaType.Premul)
                {
                    var converted = new SKBitmap(new SKImageInfo(decoded.Width, decoded.Height, SKColorType.Bgra8888, SKAlphaType.Premul));
                    using (var c = new SKCanvas(converted))
                    {
                        c.Clear(SKColors.White);
                        c.DrawBitmap(decoded, 0, 0);
                    }
                    decoded.Dispose();
                    return converted;
                }

                return decoded;
            }
            catch
            {
                return null;
            }
            finally
            {
                try { if (Directory.Exists(tempDir)) Directory.Delete(tempDir, true); } catch { }
            }
        }

        private static SKBitmap RasterizeWithPdfPigSkia(string pdfPath, int pageNum, int dpi, int maxPx)
        {
            using (var doc = PdfDocument.Open(pdfPath))
            {
                Page page = doc.GetPage(pageNum);
                PdfRectangle crop = page.CropBox.Bounds;
                if (crop.Width <= 0 || crop.Height <= 0)
                    crop = page.MediaBox.Bounds;
                double visWpt = crop.Width;
                double visHpt = crop.Height;
                if (visWpt <= 0) visWpt = 595.28;
                if (visHpt <= 0) visHpt = 841.89;

                double scalePtToPx = dpi / 72.0;
                double rawW = visWpt * scalePtToPx;
                double rawH = visHpt * scalePtToPx;
                double maxRaw = Math.Max(rawW, rawH);
                if (maxRaw > maxPx)
                {
                    double clamp = maxPx / maxRaw;
                    scalePtToPx *= clamp;
                    rawW *= clamp;
                    rawH *= clamp;
                }

                int widthPx = Math.Max(16, (int)Math.Round(rawW));
                int heightPx = Math.Max(16, (int)Math.Round(rawH));
                double sx = widthPx / visWpt;
                double sy = heightPx / visHpt;

                var bmp = new SKBitmap(new SKImageInfo(widthPx, heightPx, SKColorType.Bgra8888, SKAlphaType.Premul));
                using (var canvas = new SKCanvas(bmp))
                {
                    canvas.Clear(SKColors.White);

                    // 1. Embedded raster images
                    try
                    {
                        var images = page.GetImages();
                        if (images != null)
                        {
                            foreach (var img in images)
                            {
                                if (img == null) continue;
                                byte[] pngBytes;
                                if (!img.TryGetPng(out pngBytes) || pngBytes == null || pngBytes.Length == 0)
                                    continue;
                                using (var ibmp = SKBitmap.Decode(pngBytes))
                                {
                                    if (ibmp == null) continue;
                                    var b = img.Bounds;
                                    var p1 = ToSkiaPoint(b.Left, b.Bottom, visHpt, sx, sy);
                                    var p2 = ToSkiaPoint(b.Right, b.Top, visHpt, sx, sy);
                                    float left = Math.Min(p1.X, p2.X);
                                    float top = Math.Min(p1.Y, p2.Y);
                                    float right = Math.Max(p1.X, p2.X);
                                    float bottom = Math.Max(p1.Y, p2.Y);
                                    if (right - left >= 0.5f && bottom - top >= 0.5f)
                                        canvas.DrawBitmap(ibmp, new SKRect(left, top, right, bottom));
                                }
                            }
                        }
                    }
                    catch { }

                    // 2. Vector paths
                    var paths = page.ExperimentalAccess.Paths;
                    var strokeWidth = AiDwgCore.Rendering.PdfStrokeWidths.For(page);
                    if (paths != null)
                    {
                        using (var fillPaint = new SKPaint { IsAntialias = true, Style = SKPaintStyle.Fill })
                        using (var strokePaint = new SKPaint { IsAntialias = true, Style = SKPaintStyle.Stroke, StrokeCap = SKStrokeCap.Round, StrokeJoin = SKStrokeJoin.Round })
                        {
                            foreach (var p in paths)
                            {
                                if (p == null || p.IsClipping) continue;
                                if (!p.IsFilled && !p.IsStroked) continue;

                                using (var skPath = new SKPath())
                                {
                                    bool hasGeom = false;
                                    foreach (var sub in p)
                                    {
                                        if (sub?.Commands == null || sub.Commands.Count == 0) continue;
                                        bool subStarted = false;
                                        foreach (var cmd in sub.Commands)
                                        {
                                            if (cmd is PdfSubpath.Move mv)
                                            {
                                                var pt = ToSkiaPoint(mv.Location.X, mv.Location.Y, visHpt, sx, sy);
                                                skPath.MoveTo(pt);
                                                subStarted = true;
                                                hasGeom = true;
                                            }
                                            else if (cmd is PdfSubpath.Line ln)
                                            {
                                                if (!subStarted)
                                                {
                                                    skPath.MoveTo(ToSkiaPoint(ln.From.X, ln.From.Y, visHpt, sx, sy));
                                                    subStarted = true;
                                                }
                                                skPath.LineTo(ToSkiaPoint(ln.To.X, ln.To.Y, visHpt, sx, sy));
                                                hasGeom = true;
                                            }
                                            else if (cmd is PdfSubpath.CubicBezierCurve cb)
                                            {
                                                if (!subStarted)
                                                {
                                                    skPath.MoveTo(ToSkiaPoint(cb.StartPoint.X, cb.StartPoint.Y, visHpt, sx, sy));
                                                    subStarted = true;
                                                }
                                                var p1 = ToSkiaPoint(cb.FirstControlPoint.X, cb.FirstControlPoint.Y, visHpt, sx, sy);
                                                var p2 = ToSkiaPoint(cb.SecondControlPoint.X, cb.SecondControlPoint.Y, visHpt, sx, sy);
                                                var p3 = ToSkiaPoint(cb.EndPoint.X, cb.EndPoint.Y, visHpt, sx, sy);
                                                skPath.CubicTo(p1, p2, p3);
                                                hasGeom = true;
                                            }
                                            else if (cmd is PdfSubpath.Close)
                                            {
                                                if (subStarted)
                                                    skPath.Close();
                                            }
                                        }
                                    }

                                    if (!hasGeom) continue;

                                    if (p.IsFilled)
                                    {
                                        fillPaint.Color = ToSkColor(p.FillColor, SKColors.Black);
                                        canvas.DrawPath(skPath, fillPaint);
                                    }

                                    if (p.IsStroked)
                                    {
                                        strokePaint.Color = ToSkColor(p.StrokeColor, SKColors.Black);
                                        float lwPx = (float)Math.Max(1.0, strokeWidth(p) * ((sx + sy) * 0.5));
                                        strokePaint.StrokeWidth = lwPx;
                                        canvas.DrawPath(skPath, strokePaint);
                                    }
                                }
                            }
                        }
                    }

                    // 3. Text layer (SkiaSharp 3.x non-obsolete SKFont API)
                    var words = page.GetWords();
                    if (words != null)
                    {
                        var typeface = SkiaCanvas.ResolveUiTypeface(bold: false, mono: false);
                        using (var textPaint = new SKPaint { IsAntialias = true, Style = SKPaintStyle.Fill })
                        {
                            foreach (var w in words)
                            {
                                if (w == null || string.IsNullOrWhiteSpace(w.Text)) continue;
                                var letters = w.Letters;
                                SKPoint startPt;
                                double angleDeg = 0.0;
                                float fontSizePx;
                                SKColor col = SKColors.Black;

                                if (letters != null && letters.Count > 0)
                                {
                                    var first = letters[0];
                                    var last = letters[letters.Count - 1];
                                    startPt = ToSkiaPoint(first.StartBaseLine.X, first.StartBaseLine.Y, visHpt, sx, sy);
                                    var endPt = ToSkiaPoint(last.EndBaseLine.X, last.EndBaseLine.Y, visHpt, sx, sy);
                                    double dx = endPt.X - startPt.X;
                                    double dy = endPt.Y - startPt.Y;
                                    if (dx * dx + dy * dy > 0.25)
                                        angleDeg = Math.Atan2(dy, dx) * (180.0 / Math.PI);

                                    double psPt = first.PointSize > 0.5 ? first.PointSize : first.FontSize;
                                    if (psPt <= 0.5)
                                        psPt = Math.Max(1.0, w.BoundingBox.Height);
                                    fontSizePx = (float)Math.Max(2.0, psPt * ((sx + sy) * 0.5));
                                    col = ToSkColor(first.Color, SKColors.Black);
                                }
                                else
                                {
                                    startPt = ToSkiaPoint(w.BoundingBox.Left, w.BoundingBox.Bottom, visHpt, sx, sy);
                                    fontSizePx = (float)Math.Max(2.0, w.BoundingBox.Height * sy);
                                }

                                textPaint.Color = col;
                                using (var font = new SKFont(typeface, fontSizePx))
                                {
                                    canvas.Save();
                                    canvas.Translate(startPt.X, startPt.Y);
                                    if (Math.Abs(angleDeg) > 0.1)
                                        canvas.RotateDegrees((float)angleDeg);
                                    canvas.DrawText(w.Text, 0, 0, SKTextAlign.Left, font, textPaint);
                                    canvas.Restore();
                                }
                            }
                        }
                    }
                }
                return bmp;
            }
        }

        // PdfPig already applies /Rotate and the crop box: coordinates start at the lower left corner of the visible page.
        private static SKPoint ToSkiaPoint(double px, double py, double visHpt, double sx, double sy) =>
            new SKPoint((float)(px * sx), (float)((visHpt - py) * sy));

        private static SKColor ToSkColor(IColor col, SKColor fallback)
        {
            if (col == null) return fallback;
            try
            {
                var rgb = col.ToRGBValues();
                byte r = (byte)ClampInt((int)Math.Round(rgb.r * 255.0), 0, 255);
                byte g = (byte)ClampInt((int)Math.Round(rgb.g * 255.0), 0, 255);
                byte b = (byte)ClampInt((int)Math.Round(rgb.b * 255.0), 0, 255);
                return new SKColor(r, g, b, 255);
            }
            catch
            {
                return fallback;
            }
        }

        private static PixelMetrics ComputePixelMetrics(SKColor[] act, SKColor[] refPx, int width, int height, bool resized)
        {
            int n = width * height;
            var actLum = new double[n];
            var refLum = new double[n];
            var actInk = new bool[n];
            var refInk = new bool[n];

            double sumSqErr = 0.0;
            int diffPixels = 0;
            int refInkCount = 0;
            int actInkCount = 0;
            int exactInter = 0;
            int exactUnion = 0;

            for (int i = 0; i < n; i++)
            {
                var a = act[i];
                var r = refPx[i];
                double al = 0.299 * a.Red + 0.587 * a.Green + 0.114 * a.Blue;
                double rl = 0.299 * r.Red + 0.587 * r.Green + 0.114 * r.Blue;
                actLum[i] = al;
                refLum[i] = rl;

                double dl = al - rl;
                sumSqErr += dl * dl;

                int maxRgbDiff = Math.Max(Math.Abs(a.Red - r.Red), Math.Max(Math.Abs(a.Green - r.Green), Math.Abs(a.Blue - r.Blue)));
                if (maxRgbDiff > 20)
                    diffPixels++;

                bool ai = al < 240.0;
                bool ri = rl < 240.0;
                actInk[i] = ai;
                refInk[i] = ri;
                if (ai) actInkCount++;
                if (ri) refInkCount++;
                if (ai && ri) exactInter++;
                if (ai || ri) exactUnion++;
            }

            // ±2px neighborhood ink overlap
            int refCoveredByAct = 0;
            int actCoveredByRef = 0;
            for (int y = 0; y < height; y++)
            {
                int row = y * width;
                for (int x = 0; x < width; x++)
                {
                    int idx = row + x;
                    if (refInk[idx] && HasInkInRadius(actInk, width, height, x, y, 2))
                        refCoveredByAct++;
                    if (actInk[idx] && HasInkInRadius(refInk, width, height, x, y, 2))
                        actCoveredByRef++;
                }
            }
            int tolDenom = refInkCount + actInkCount;
            double inkIoUTol2 = tolDenom == 0 ? 1.0 : (double)(refCoveredByAct + actCoveredByRef) / tolDenom;
            double inkIoU = exactUnion == 0 ? 1.0 : (double)exactInter / exactUnion;

            // Windowed 8x8 SSIM and ink-region SSIM
            const int win = 8;
            double ssimSum = 0.0;
            int ssimBlocks = 0;
            double inkSsimSum = 0.0;
            int inkSsimBlocks = 0;

            for (int by = 0; by < height; by += win)
            {
                int maxY = Math.Min(height, by + win);
                for (int bx = 0; bx < width; bx += win)
                {
                    int maxX = Math.Min(width, bx + win);
                    int cnt = 0;
                    double sumA = 0.0, sumR = 0.0;
                    bool hasInk = false;

                    for (int y = by; y < maxY; y++)
                    {
                        int row = y * width;
                        for (int x = bx; x < maxX; x++)
                        {
                            double av = actLum[row + x];
                            double rv = refLum[row + x];
                            sumA += av;
                            sumR += rv;
                            if (!hasInk && (av < 245.0 || rv < 245.0))
                                hasInk = true;
                            cnt++;
                        }
                    }

                    if (cnt == 0) continue;
                    double muA = sumA / cnt;
                    double muR = sumR / cnt;
                    double varA = 0.0, varR = 0.0, cov = 0.0;
                    for (int y = by; y < maxY; y++)
                    {
                        int row = y * width;
                        for (int x = bx; x < maxX; x++)
                        {
                            double da = actLum[row + x] - muA;
                            double dr = refLum[row + x] - muR;
                            varA += da * da;
                            varR += dr * dr;
                            cov += da * dr;
                        }
                    }

                    double denomCount = cnt > 1 ? (cnt - 1) : 1;
                    varA /= denomCount;
                    varR /= denomCount;
                    cov /= denomCount;

                    double num = (2.0 * muA * muR + SsimC1) * (2.0 * cov + SsimC2);
                    double den = (muA * muA + muR * muR + SsimC1) * (varA + varR + SsimC2);
                    double blockSsim = den > 1e-12 ? num / den : 1.0;
                    if (blockSsim < 0.0) blockSsim = 0.0;
                    if (blockSsim > 1.0) blockSsim = 1.0;

                    ssimSum += blockSsim;
                    ssimBlocks++;
                    if (hasInk)
                    {
                        inkSsimSum += blockSsim;
                        inkSsimBlocks++;
                    }
                }
            }

            double mse = n > 0 ? sumSqErr / n : 0.0;
            double psnr = mse <= 1e-9 ? 99.9 : Math.Min(99.9, 10.0 * Math.Log10((255.0 * 255.0) / mse));

            return new PixelMetrics
            {
                Resized = resized,
                Width = width,
                Height = height,
                Ssim = ssimBlocks > 0 ? ssimSum / ssimBlocks : 1.0,
                InkSsim = inkSsimBlocks > 0 ? inkSsimSum / inkSsimBlocks : 1.0,
                PixelDiffPct = n > 0 ? (diffPixels * 100.0) / n : 0.0,
                InkIoU = inkIoU,
                InkIoUTol2Px = inkIoUTol2,
                PsnrDb = psnr,
                DiffPixels = diffPixels,
                TotalPixels = n,
                RefInkPixels = refInkCount,
                ActualInkPixels = actInkCount
            };
        }

        private static bool HasInkInRadius(bool[] mask, int width, int height, int cx, int cy, int r)
        {
            int y0 = Math.Max(0, cy - r);
            int y1 = Math.Min(height - 1, cy + r);
            int x0 = Math.Max(0, cx - r);
            int x1 = Math.Min(width - 1, cx + r);
            for (int y = y0; y <= y1; y++)
            {
                int row = y * width;
                for (int x = x0; x <= x1; x++)
                {
                    if (mask[row + x])
                        return true;
                }
            }
            return false;
        }

        private static void SaveDiffMapPng(SKColor[] act, SKColor[] refPx, int width, int height, string legend, string outputPath)
        {
            const int bannerH = 32;
            var outPixels = new SKColor[width * (height + bannerH)];
            var bannerBg = new SKColor(28, 32, 38, 255);
            for (int i = 0; i < width * bannerH; i++)
                outPixels[i] = bannerBg;

            var colWhite = new SKColor(255, 255, 255, 255);
            var colRefOnly = new SKColor(224, 32, 32, 255);     // #E02020
            var colActOnly = new SKColor(24, 112, 232, 255);    // #1870E8
            var colColorDiff = new SKColor(240, 140, 0, 255);   // #F08C00
            var colMatch = new SKColor(184, 184, 184, 255);     // #B8B8B8

            int offset = width * bannerH;
            int n = width * height;
            for (int i = 0; i < n; i++)
            {
                var a = act[i];
                var r = refPx[i];
                double al = 0.299 * a.Red + 0.587 * a.Green + 0.114 * a.Blue;
                double rl = 0.299 * r.Red + 0.587 * r.Green + 0.114 * r.Blue;
                bool aWhite = al >= 242.0;
                bool rWhite = rl >= 242.0;

                if (aWhite && rWhite)
                    outPixels[offset + i] = colWhite;
                else if (!rWhite && aWhite)
                    outPixels[offset + i] = colRefOnly;
                else if (!aWhite && rWhite)
                    outPixels[offset + i] = colActOnly;
                else
                {
                    int delta = Math.Max(Math.Abs(a.Red - r.Red), Math.Max(Math.Abs(a.Green - r.Green), Math.Abs(a.Blue - r.Blue)));
                    outPixels[offset + i] = delta > 35 ? colColorDiff : colMatch;
                }
            }

            using (var bmp = new SKBitmap(new SKImageInfo(width, height + bannerH, SKColorType.Bgra8888, SKAlphaType.Premul)))
            {
                bmp.Pixels = outPixels;
                using (var canvas = new SKCanvas(bmp))
                using (var paint = new SKPaint { IsAntialias = true, Color = SKColors.White, Style = SKPaintStyle.Fill })
                using (var font = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: true), 12f))
                {
                    canvas.DrawText(legend, 10, 20, SKTextAlign.Left, font, paint);
                }

                using (var img = SKImage.FromBitmap(bmp))
                using (var data = img.Encode(SKEncodedImageFormat.Png, 95))
                using (var fs = File.Open(outputPath, FileMode.Create, FileAccess.Write))
                {
                    data.SaveTo(fs);
                }
            }
        }

        private static PageTextAndBounds ExtractPageTextAndBounds(string pdfPath, int pageNum)
        {
            var res = new PageTextAndBounds();
            double minX = double.PositiveInfinity, minY = double.PositiveInfinity;
            double maxX = double.NegativeInfinity, maxY = double.NegativeInfinity;

            void IncludePt(double vx, double vy)
            {
                if (double.IsNaN(vx) || double.IsNaN(vy) || double.IsInfinity(vx) || double.IsInfinity(vy))
                    return;
                if (vx < minX) minX = vx;
                if (vy < minY) minY = vy;
                if (vx > maxX) maxX = vx;
                if (vy > maxY) maxY = vy;
            }

            using (var doc = PdfDocument.Open(pdfPath))
            {
                Page page = doc.GetPage(pageNum);
                PdfRectangle crop = page.CropBox.Bounds;
                if (crop.Width <= 0 || crop.Height <= 0)
                    crop = page.MediaBox.Bounds;
                double visWpt = crop.Width;
                double visHpt = crop.Height;
                res.PageWidthMm = visWpt * PtToMm;
                res.PageHeightMm = visHpt * PtToMm;

                // Words
                var words = page.GetWords();
                if (words != null)
                {
                    foreach (var w in words)
                    {
                        if (w == null || string.IsNullOrWhiteSpace(w.Text)) continue;
                        double x1, y1, x2, y2, x3, y3, x4, y4;
                        var b = w.BoundingBox;
                        x1 = b.Left; y1 = b.Bottom;
                        x2 = b.Right; y2 = b.Bottom;
                        x3 = b.Right; y3 = b.Top;
                        x4 = b.Left; y4 = b.Top;
                        double wMinX = Math.Min(Math.Min(x1, x2), Math.Min(x3, x4)) * PtToMm;
                        double wMaxX = Math.Max(Math.Max(x1, x2), Math.Max(x3, x4)) * PtToMm;
                        double wMinY = Math.Min(Math.Min(y1, y2), Math.Min(y3, y4)) * PtToMm;
                        double wMaxY = Math.Max(Math.Max(y1, y2), Math.Max(y3, y4)) * PtToMm;

                        string text = w.Text.Trim();
                        res.Words.Add(new WordBoxMm
                        {
                            Text = text,
                            NormText = NormalizeWord(text),
                            MinX = wMinX,
                            MinY = wMinY,
                            MaxX = wMaxX,
                            MaxY = wMaxY
                        });

                        IncludePt(wMinX, wMinY);
                        IncludePt(wMaxX, wMaxY);
                    }
                }

                // Paths for content bounding box
                var paths = page.ExperimentalAccess.Paths;
                if (paths != null)
                {
                    foreach (var p in paths)
                    {
                        if (p == null || p.IsClipping || (!p.IsFilled && !p.IsStroked)) continue;
                        foreach (var sub in p)
                        {
                            if (sub?.Commands == null) continue;
                            foreach (var cmd in sub.Commands)
                            {
                                double vx, vy;
                                if (cmd is PdfSubpath.Move mv)
                                {
                                    vx = mv.Location.X; vy = mv.Location.Y;
                                    IncludePt(vx * PtToMm, vy * PtToMm);
                                }
                                else if (cmd is PdfSubpath.Line ln)
                                {
                                    vx = ln.From.X; vy = ln.From.Y;
                                    IncludePt(vx * PtToMm, vy * PtToMm);
                                    vx = ln.To.X; vy = ln.To.Y;
                                    IncludePt(vx * PtToMm, vy * PtToMm);
                                }
                                else if (cmd is PdfSubpath.CubicBezierCurve cb)
                                {
                                    vx = cb.StartPoint.X; vy = cb.StartPoint.Y;
                                    IncludePt(vx * PtToMm, vy * PtToMm);
                                    vx = cb.EndPoint.X; vy = cb.EndPoint.Y;
                                    IncludePt(vx * PtToMm, vy * PtToMm);
                                }
                            }
                        }
                    }
                }
            }

            if (!double.IsInfinity(minX) && !double.IsInfinity(maxX))
            {
                res.HasContentBounds = true;
                res.MinX = minX;
                res.MinY = minY;
                res.MaxX = maxX;
                res.MaxY = maxY;
            }
            return res;
        }

        private static string NormalizeWord(string s)
        {
            if (string.IsNullOrWhiteSpace(s)) return "";
            return s.Trim().ToUpperInvariant();
        }

        private static TextComparison ComparePageTextAndContentBounds(PageTextAndBounds actual, PageTextAndBounds reference)
        {
            var cmp = new TextComparison
            {
                RefWordCount = reference.Words.Count,
                ActualWordCount = actual.Words.Count
            };

            if (reference.HasContentBounds)
                cmp.RefContentBbox = new[] { reference.MinX, reference.MinY, reference.MaxX, reference.MaxY };
            if (actual.HasContentBounds)
                cmp.ActualContentBbox = new[] { actual.MinX, actual.MinY, actual.MaxX, actual.MaxY };
            if (reference.HasContentBounds && actual.HasContentBounds)
            {
                double d1 = Math.Abs(actual.MinX - reference.MinX);
                double d2 = Math.Abs(actual.MinY - reference.MinY);
                double d3 = Math.Abs(actual.MaxX - reference.MaxX);
                double d4 = Math.Abs(actual.MaxY - reference.MaxY);
                cmp.HasContentDelta = true;
                cmp.ContentBboxDeltaMm = Math.Max(Math.Max(d1, d2), Math.Max(d3, d4));
            }

            var refGroups = reference.Words
                .Where(w => !string.IsNullOrEmpty(w.NormText))
                .GroupBy(w => w.NormText)
                .ToDictionary(g => g.Key, g => g.ToList());
            var actGroups = actual.Words
                .Where(w => !string.IsNullOrEmpty(w.NormText))
                .GroupBy(w => w.NormText)
                .ToDictionary(g => g.Key, g => g.ToList());

            var drifted = new List<(double drift, double widthDelta, string text, WordBoxMm rw, WordBoxMm aw)>();
            double sumDrift = 0.0;
            double sumWidthDelta = 0.0;
            int matched = 0;

            foreach (var kv in refGroups)
            {
                var rList = kv.Value;
                List<WordBoxMm> aList;
                if (!actGroups.TryGetValue(kv.Key, out aList) || aList.Count == 0)
                {
                    foreach (var rw in rList)
                    {
                        if (cmp.MissingTexts.Count < 30)
                            cmp.MissingTexts.Add(rw.Text);
                    }
                    continue;
                }

                // Closest pairs first, so the result does not depend on the order of words in the file.
                var pairs = new List<(double dist, int r, int a)>(rList.Count * aList.Count);
                for (int ri = 0; ri < rList.Count; ri++)
                    for (int ai = 0; ai < aList.Count; ai++)
                    {
                        double dx = aList[ai].CenterX - rList[ri].CenterX, dy = aList[ai].CenterY - rList[ri].CenterY;
                        pairs.Add((Math.Sqrt(dx * dx + dy * dy), ri, ai));
                    }
                pairs.Sort((x, y) => x.dist.CompareTo(y.dist));
                var usedR = new bool[rList.Count];
                var usedA = new bool[aList.Count];
                foreach (var (dist, ri, ai) in pairs)
                {
                    if (usedR[ri] || usedA[ai]) continue;
                    usedR[ri] = usedA[ai] = true;
                    WordBoxMm rw = rList[ri], aw = aList[ai];
                    double wDelta = Math.Abs(aw.Width - rw.Width);
                    matched++;
                    sumDrift += dist;
                    sumWidthDelta += wDelta;
                    if (dist > cmp.MaxBboxDriftMm)
                        cmp.MaxBboxDriftMm = dist;
                    drifted.Add((dist, wDelta, rw.Text, rw, aw));
                }
                for (int ri = 0; ri < rList.Count; ri++)
                    if (!usedR[ri] && cmp.MissingTexts.Count < 30)
                        cmp.MissingTexts.Add(rList[ri].Text);

                for (int i = 0; i < aList.Count; i++)
                {
                    if (!usedA[i] && cmp.ExtraTexts.Count < 30)
                        cmp.ExtraTexts.Add(aList[i].Text);
                }
            }

            foreach (var kv in actGroups)
            {
                if (refGroups.ContainsKey(kv.Key)) continue;
                foreach (var aw in kv.Value)
                {
                    if (cmp.ExtraTexts.Count < 30)
                        cmp.ExtraTexts.Add(aw.Text);
                }
            }

            cmp.MatchedWordCount = matched;
            cmp.Recall = cmp.RefWordCount > 0 ? (double)matched / cmp.RefWordCount : (cmp.ActualWordCount == 0 ? 1.0 : 0.0);
            cmp.Precision = cmp.ActualWordCount > 0 ? (double)matched / cmp.ActualWordCount : (cmp.RefWordCount == 0 ? 1.0 : 0.0);
            cmp.F1 = (cmp.Recall + cmp.Precision) > 1e-9 ? (2.0 * cmp.Recall * cmp.Precision) / (cmp.Recall + cmp.Precision) : 0.0;
            cmp.MeanBboxDriftMm = matched > 0 ? sumDrift / matched : 0.0;
            cmp.MeanWidthDeltaMm = matched > 0 ? sumWidthDelta / matched : 0.0;

            foreach (var d in drifted.OrderByDescending(x => x.drift).Take(10))
            {
                cmp.WorstDrifted.Add(new JObject
                {
                    ["text"] = d.text,
                    ["drift_mm"] = Math.Round(d.drift, 3),
                    ["width_delta_mm"] = Math.Round(d.widthDelta, 3),
                    ["ref_bbox_mm"] = new JArray(Math.Round(d.rw.MinX, 2), Math.Round(d.rw.MinY, 2), Math.Round(d.rw.MaxX, 2), Math.Round(d.rw.MaxY, 2)),
                    ["actual_bbox_mm"] = new JArray(Math.Round(d.aw.MinX, 2), Math.Round(d.aw.MinY, 2), Math.Round(d.aw.MaxX, 2), Math.Round(d.aw.MaxY, 2))
                });
            }

            return cmp;
        }

        private static int ClampInt(int val, int min, int max)
        {
            if (val < min) return min;
            if (val > max) return max;
            return val;
        }
    }
}
