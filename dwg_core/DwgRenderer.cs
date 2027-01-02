using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore
{
    internal sealed class RenderHandleBadge
    {
        public string Handle;
        public XY WorldAnchor;
        public bool Highlighted;
        public Box2D WorldBox;
    }

    internal static class DwgRenderer
    {
        [ThreadStatic]
        private static bool _monochromePlotActive;
        [ThreadStatic]
        private static DwgPlotStyleTable.PlotStyleFile _activePlotStyle;
        [ThreadStatic]
        private static bool _respectPlotFlag;
        [ThreadStatic]
        private static RenderLimitScope _activeLimitScope;
        [ThreadStatic]
        private static string _activeFieldLayoutName;
        [ThreadStatic]
        private static CadDocument _activeFieldDocument;
        [ThreadStatic]
        private static double _activeAnnoHeightMul = 1.0;
        [ThreadStatic]
        private static XY? _activeAnnoMTextPos;
        [ThreadStatic]
        private static double? _activeAnnoMTextRot;

        internal sealed class RenderLimitScope : IDisposable
        {
            private readonly RenderLimitScope _prev;
            public readonly int MaxEntities;
            public bool LimitReached;
            public int SkippedCount;
            public RenderLimitScope(int maxEntities = 250000)
            {
                MaxEntities = Math.Max(1, maxEntities);
                _prev = _activeLimitScope;
                _activeLimitScope = this;
            }
            public void Dispose()
            {
                _activeLimitScope = _prev;
            }
        }

        internal sealed class PlotStyleScope : IDisposable
        {
            private readonly bool _prev;
            private readonly bool _prevPlotFlag;
            private readonly DwgPlotStyleTable.PlotStyleFile _prevPlotStyle;
            public PlotStyleScope(JObject req, bool respectPlotFlag = false)
            {
                _prev = _monochromePlotActive;
                _prevPlotFlag = _respectPlotFlag;
                _prevPlotStyle = _activePlotStyle;
                _respectPlotFlag = respectPlotFlag;
                string ps = (req?.Value<string>("plot_style") ?? "").Trim().ToLowerInvariant();
                if (ps == "monochrome" || ps == "gost_bw" || ps == "bw" || ps == "black_white")
                    _monochromePlotActive = true;
                else if (ps == "color")
                    _monochromePlotActive = false;
                string psp = (req?.Value<string>("plot_style_path") ?? "").Trim();
                if (!string.IsNullOrEmpty(psp))
                {
                    string drawingPath = req?.Value<string>("file_path") ?? req?.Value<string>("host_file_path") ?? "";
                    string resolved = DwgPlotStyleTable.ResolvePath(psp, drawingPath);
                    _activePlotStyle = DwgPlotStyleTable.Load(resolved);
                }
            }
            public PlotStyleScope(bool monochrome, bool respectPlotFlag = true)
            {
                _prev = _monochromePlotActive;
                _prevPlotFlag = _respectPlotFlag;
                _prevPlotStyle = _activePlotStyle;
                _respectPlotFlag = respectPlotFlag;
                _monochromePlotActive = monochrome;
                // Keep an already active .ctb/.stb table inherited from an outer scope.
            }
            public PlotStyleScope(bool monochrome, DwgPlotStyleTable.PlotStyleFile sheetStyle, bool respectPlotFlag = true)
            {
                _prev = _monochromePlotActive;
                _prevPlotFlag = _respectPlotFlag;
                _prevPlotStyle = _activePlotStyle;
                _respectPlotFlag = respectPlotFlag;
                _monochromePlotActive = monochrome;
                // Explicitly isolate per-sheet .ctb/.stb (including clearing to null when sheet has none).
                _activePlotStyle = sheetStyle;
            }
            public void Dispose()
            {
                _monochromePlotActive = _prev;
                _respectPlotFlag = _prevPlotFlag;
                _activePlotStyle = _prevPlotStyle;
            }
        }

        internal static bool IsMonochromeStyleSheet(string styleSheet)
        {
            if (string.IsNullOrWhiteSpace(styleSheet)) return false;
            string s = styleSheet.Trim().ToLowerInvariant();
            return s.Contains("monochrome") || s.Contains("grayscale") || s.Contains("greyscale") ||
                   s.Contains("black") || s == "bw.ctb" || s.Contains("_bw");
        }

        private static List<string> ExtractSupportDirs(JObject req)
        {
            var dirs = new List<string>();
            if (req == null) return dirs;
            void AddFrom(JToken tok)
            {
                if (tok is JArray arr)
                {
                    foreach (var it in arr)
                    {
                        string s = (it?.ToString() ?? "").Trim();
                        if (!string.IsNullOrEmpty(s) && !dirs.Contains(s, StringComparer.OrdinalIgnoreCase))
                            dirs.Add(s);
                    }
                }
            }
            AddFrom(req["support_dirs"]);
            AddFrom(req["style_search_paths"]);
            return dirs;
        }

        public static JObject Render(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var requestedLayout = (req.Value<string>("layout") ?? "").Trim();
            var outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            int maxPx = Math.Max(600, Math.Min(3200, req.Value<int?>("max_px") ?? 1600));
            int maxLayouts = Math.Max(1, Math.Min(24, req.Value<int?>("max_layouts") ?? 8));
            int maxEntities = Math.Max(1, req.Value<int?>("max_entities") ?? 250000);
            int timeBudgetMs = Math.Max(0, req.Value<int?>("time_budget_ms") ?? 0);
            bool showGrid = req.Value<bool?>("show_grid") ?? false;
            bool showHandles = req.Value<bool?>("show_handles") ?? false;
            var highlightHandles = new HashSet<ulong>();
            if (req["highlight_handles"] is JArray hhArr)
            {
                foreach (var hv in hhArr)
                    if (DwgHelpers.TryParseHandle(hv?.ToString(), out ulong h))
                        highlightHandles.Add(h);
            }

            if (string.IsNullOrEmpty(outputDir))
                outputDir = Path.GetTempPath();
            Directory.CreateDirectory(outputDir);

            var warnings = new List<string>();
            var supportDirs = ExtractSupportDirs(req);
            using (new PlotStyleScope(req, respectPlotFlag: true))
            using (new TrueTypeFontData.FontSearchScope(path, supportDirs))
            using (var limitScope = new RenderLimitScope(maxEntities))
            using (var report = new DrawReport())
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var allLayouts = DwgHelpers.GetLayouts(doc);
            var targets = SelectTargetLayouts(allLayouts, requestedLayout, maxLayouts);

            var renderedArr = new JArray();
            var swBudget = System.Diagnostics.Stopwatch.StartNew();
            bool truncatedByTime = false;
            int idx = 0;
            foreach (var lay in targets)
            {
                if (timeBudgetMs > 0 && renderedArr.Count > 0 && swBudget.ElapsedMilliseconds >= timeBudgetMs)
                {
                    truncatedByTime = true;
                    break;
                }
                idx++;
                var bounds = CollectLayoutBounds(doc, lay, out int leftOut);
                if (leftOut > 0) warnings.Add(LeftOutWarning(lay, leftOut));
                bounds = NormalizeAndPadBounds(bounds, lay.IsPaperSpace ? 0.025 : 0.045);

                ComputeImageDimensions(bounds, maxPx, out int imgW, out int imgH);
                int marginPx = showGrid ? 46 : 24;
                double unitsPerMm = lay.IsPaperSpace ? PaperUnitsPerMm(lay) : EstimateUnitsPerMm(bounds);

                string safeName = SanitizeFileName(lay.Name, $"layout_{idx}");
                string outPng = Path.Combine(outputDir, $"dwg_render_{idx}_{safeName}.png");

                int drawnCount = 0;
                var badges = (showHandles || highlightHandles.Count > 0) ? new List<RenderHandleBadge>() : null;

                using (var canvas = new SkiaCanvas(imgW, imgH, bounds, marginPx, unitsPerMm))
                {
                    if (showGrid)
                        DrawCoordinateGridOverlay(canvas, bounds);

                    RenderLayoutToCanvas(doc, lay, canvas, bounds, highlightHandles.Count > 0 ? highlightHandles : null, badges, ref drawnCount);

                    if (badges != null && badges.Count > 0)
                        DrawHandleBadgesOverlay(canvas, badges, showAllHandles: showHandles);

                    DrawHeaderWatermark(canvas.RawCanvas, $"Лист: {lay.Name} ({doc.Header.Version})");
                    canvas.SavePng(outPng);
                }

                renderedArr.Add(new JObject
                {
                    ["layout"] = lay.Name,
                    ["is_paper_space"] = lay.IsPaperSpace,
                    ["image_path"] = outPng,
                    ["width"] = imgW,
                    ["height"] = imgH,
                    ["entities_drawn"] = drawnCount,
                    ["bbox"] = new JArray(
                        Math.Round(bounds.MinX, 2),
                        Math.Round(bounds.MinY, 2),
                        Math.Round(bounds.MaxX, 2),
                        Math.Round(bounds.MaxY, 2))
                });
            }

            // Layouts without any object are not lost content: they are named, but do not make the result incomplete.
            var renderedNames = new HashSet<string>(renderedArr.Select(o => o.Value<string>("layout")), StringComparer.OrdinalIgnoreCase);
            var notRendered = string.IsNullOrEmpty(requestedLayout)
                ? allLayouts.Where(l => !renderedNames.Contains(l.Name)).ToList()
                : targets.Where(l => !renderedNames.Contains(l.Name)).ToList();
            var emptyLayouts = notRendered.Where(l => !HasDrawableContent(doc, l)).Select(l => l.Name).ToList();
            int skippedLayouts = notRendered.Count - emptyLayouts.Count;
            bool limitReached = truncatedByTime || limitScope.LimitReached || skippedLayouts > 0;
            int skippedCount = limitScope.SkippedCount + skippedLayouts;
            if (!report.IsEmpty) warnings.Add("Объекты чертежа " + report.Describe());
            bool complete = !limitReached && skippedCount == 0 && report.IsEmpty;

            return new JObject
            {
                ["engine"] = "AiDwgCore Vision Renderer v2 (ACadSharp)",
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["rendered_count"] = renderedArr.Count,
                ["truncated_by_time_budget"] = truncatedByTime,
                ["limit_reached"] = limitReached,
                ["skipped_count"] = skippedCount,
                ["complete"] = complete,
                ["undrawn_entities"] = report.ToJson(),
                ["available_layouts"] = new JArray(allLayouts.Select(l => l.Name)),
                ["empty_layouts"] = new JArray(emptyLayouts),
                // Sheets with content that are not in "images", for example a sheet with a single viewport.
                ["skipped_layouts"] = new JArray(notRendered.Select(l => l.Name).Except(emptyLayouts)),
                ["images"] = renderedArr,
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            }
        }

        /// <summary>
        /// Zoom-renders a targeted region of a layout (by bbox, entity handle(s), text query, or SPDS axes)
        /// with optional coordinate grid and [#HANDLE] overlays for the AI Vision self-verification loop.
        /// </summary>
        public static JObject RenderRegion(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var requestedLayout = (req.Value<string>("layout") ?? "").Trim();
            var outputPath = (req.Value<string>("output_path") ?? "").Trim();
            var outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            int maxPx = Math.Max(600, Math.Min(3200, req.Value<int?>("max_px") ?? 1600));
            int maxEntities = Math.Max(1, req.Value<int?>("max_entities") ?? 250000);
            bool showGrid = req.Value<bool?>("show_grid") ?? true;
            bool showHandles = req.Value<bool?>("show_handles") ?? false;
            double padding = req.Value<double?>("padding") ?? -1.0;

            var warnings = new List<string>();
            var supportDirs = ExtractSupportDirs(req);
            using (new TrueTypeFontData.FontSearchScope(path, supportDirs))
            using (new PlotStyleScope(req, respectPlotFlag: true))
            using (var limitScope = new RenderLimitScope(maxEntities))
            using (var report = new DrawReport())
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var allLayouts = DwgHelpers.GetLayouts(doc);

            LayoutSlice targetLay = null;
            if (!string.IsNullOrEmpty(requestedLayout))
            {
                targetLay = allLayouts.FirstOrDefault(l => l.Name.Equals(requestedLayout, StringComparison.OrdinalIgnoreCase));
            }

            var highlightHandles = new HashSet<ulong>();
            if (req["highlight_handles"] is JArray hhArr)
            {
                foreach (var hv in hhArr)
                    if (DwgHelpers.TryParseHandle(hv?.ToString(), out ulong h))
                        highlightHandles.Add(h);
            }

            var targetHandles = new HashSet<ulong>();
            string singleHandle = (req.Value<string>("around_handle") ?? req.Value<string>("handle") ?? "").Trim();
            if (!string.IsNullOrEmpty(singleHandle) && DwgHelpers.TryParseHandle(singleHandle, out ulong sh))
            {
                targetHandles.Add(sh);
                highlightHandles.Add(sh);
            }
            if (req["handles"] is JArray thArr)
            {
                foreach (var hv in thArr)
                {
                    if (DwgHelpers.TryParseHandle(hv?.ToString(), out ulong h))
                    {
                        targetHandles.Add(h);
                        highlightHandles.Add(h);
                    }
                }
            }

            // If layout wasn't explicitly specified and handles were given, locate the layout containing those handles
            if (targetLay == null && targetHandles.Count > 0)
            {
                foreach (var l in allLayouts)
                {
                    if (l.Block.Entities.Any(e => e != null && targetHandles.Contains(e.Handle)))
                    {
                        targetLay = l;
                        break;
                    }
                }
            }

            if (targetLay == null)
            {
                targetLay = allLayouts.FirstOrDefault(l => !l.IsPaperSpace && l.Block.Entities.Count > 0)
                            ?? allLayouts.FirstOrDefault();
            }
            if (targetLay == null)
                throw new InvalidOperationException("В чертеже не найдено ни одного листа для рендеринга.");

            Box2D region = Box2D.Empty;
            string focusMode = "full_extents";

            // 1. Explicit bbox: [minX, minY, maxX, maxY] OR center:[x,y] + radius / width / height
            if (req["bbox"] is JArray bbArr && bbArr.Count >= 4)
            {
                double x1 = bbArr[0].Value<double>();
                double y1 = bbArr[1].Value<double>();
                double x2 = bbArr[2].Value<double>();
                double y2 = bbArr[3].Value<double>();
                region = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                focusMode = "bbox";
            }
            else if (req["center"] is JArray ctrArr && ctrArr.Count >= 2)
            {
                double cx = ctrArr[0].Value<double>();
                double cy = ctrArr[1].Value<double>();
                double defaultRad = targetLay.IsPaperSpace ? 40.0 : (doc.Header.InsUnits == ACadSharp.Types.Units.UnitsType.Meters ? 2.5 : 1500.0);
                double rx = req.Value<double?>("radius") ?? (req.Value<double?>("width") is double rw ? rw * 0.5 : (req.Value<double?>("size") is double rs ? rs * 0.5 : defaultRad));
                double ry = req.Value<double?>("radius") ?? (req.Value<double?>("height") is double rh ? rh * 0.5 : (req.Value<double?>("size") is double rs2 ? rs2 * 0.5 : rx));
                rx = Math.Max(1e-4, Math.Abs(rx));
                ry = Math.Max(1e-4, Math.Abs(ry));
                region = new Box2D(cx - rx, cy - ry, cx + rx, cy + ry);
                focusMode = "center";
            }
            // 2. Around handle(s)
            else if (targetHandles.Count > 0)
            {
                foreach (var ent in targetLay.Block.Entities)
                {
                    if (ent == null) continue;
                    if (targetHandles.Contains(ent.Handle))
                    {
                        region.Include(GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity));
                    }
                    else if (ent is Insert ins && ins.Attributes != null)
                    {
                        foreach (var att in ins.Attributes)
                        {
                            if (att != null && targetHandles.Contains(att.Handle))
                                region.Include(GeometryMath2D.ComputeEntityBounds(att, Xform2D.Identity));
                        }
                    }
                }
                focusMode = "handles";
            }
            // 3. By coordination axes labels (e.g. ["А", "В", "1", "3"]) or text query
            else if (req["axes"] is JArray axArr && axArr.Count >= 2)
            {
                var wanted = new HashSet<string>(
                    axArr.Select(a => (a?.ToString() ?? "").Trim()),
                    StringComparer.OrdinalIgnoreCase);
                region = FindAxesIntersectionBounds(targetLay.Block.Entities, wanted);
                focusMode = "axes";
            }
            else if (!string.IsNullOrWhiteSpace(req.Value<string>("query_text")))
            {
                string q = req.Value<string>("query_text").Trim();
                region = FindTextQueryBounds(targetLay.Block.Entities, q, highlightHandles);
                focusMode = "query_text";
            }

            if (!region.IsValid)
            {
                region = CollectLayoutBounds(doc, targetLay);
                focusMode = "full_extents_fallback";
            }

            if (region.IsValid)
            {
                bool explicitWindow = (focusMode == "bbox" || focusMode == "center");
                double minSpan;
                if (explicitWindow)
                {
                    // Never forcibly inflate an explicit bbox/center zoom to 600 units (breaks meter-scale topobases and fine mm bolt details!)
                    minSpan = 1e-4;
                }
                else if (targetLay.IsPaperSpace)
                {
                    minSpan = 35.0;
                }
                else if (doc.Header.InsUnits == ACadSharp.Types.Units.UnitsType.Meters)
                {
                    minSpan = 1.5;
                }
                else if (doc.Header.InsUnits == ACadSharp.Types.Units.UnitsType.Centimeters)
                {
                    minSpan = 150.0;
                }
                else
                {
                    double rawSpan = Math.Max(region.Width, region.Height);
                    // For unitless meter drawings (e.g. 2m bench) or tiny mm parts (e.g. 30mm bolt), adapt minSpan to entity size instead of jumping to 600!
                    minSpan = (rawSpan > 0.05 && rawSpan < 150.0)
                        ? Math.Max(0.5, rawSpan * 4.0)
                        : 600.0;
                }

                if (region.Width < minSpan)
                {
                    double grow = (minSpan - region.Width) * 0.5;
                    region.MinX -= grow; region.MaxX += grow;
                }
                if (region.Height < minSpan)
                {
                    double grow = (minSpan - region.Height) * 0.5;
                    region.MinY -= grow; region.MaxY += grow;
                }

                double pad = padding >= 0
                    ? padding
                    : Math.Max(region.Width, region.Height) * (explicitWindow ? 0.06 : 0.15);
                if (pad > 0)
                    region = region.Inflate(pad);
            }
            else
            {
                region = new Box2D(0, 0, 420, 297);
            }

            ComputeImageDimensions(region, maxPx, out int imgW, out int imgH);
            int marginPx = showGrid ? 48 : 24;
            double unitsPerMm = targetLay.IsPaperSpace ? PaperUnitsPerMm(targetLay) : EstimateUnitsPerMm(region);

            if (string.IsNullOrEmpty(outputPath))
            {
                if (string.IsNullOrEmpty(outputDir)) outputDir = Path.GetTempPath();
                Directory.CreateDirectory(outputDir);
                outputPath = Path.Combine(outputDir, $"dwg_region_{SanitizeFileName(targetLay.Name, "view")}_{Guid.NewGuid():N}.png");
            }
            else
            {
                var dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            }

            int drawnCount = 0;
            var badges = (showHandles || highlightHandles.Count > 0) ? new List<RenderHandleBadge>() : null;

            using (var canvas = new SkiaCanvas(imgW, imgH, region, marginPx, unitsPerMm))
            {
                if (showGrid)
                    DrawCoordinateGridOverlay(canvas, region);

                RenderLayoutToCanvas(doc, targetLay, canvas, region, highlightHandles, badges, ref drawnCount);

                if (badges != null && badges.Count > 0)
                    DrawHandleBadgesOverlay(canvas, badges, showAllHandles: showHandles);

                double regionSpan = Math.Max(region.Width, region.Height);
                int hDec = regionSpan < 20.0 ? 2 : (regionSpan < 200.0 ? 1 : 0);
                string Fmt(double v) => Math.Round(v, hDec).ToString(CultureInfo.InvariantCulture);
                DrawHeaderWatermark(
                    canvas.RawCanvas,
                    $"Фрагмент: {targetLay.Name} [{Fmt(region.MinX)}, {Fmt(region.MinY)} .. {Fmt(region.MaxX)}, {Fmt(region.MaxY)}]");
                canvas.SavePng(outputPath);
            }

            bool limitReached = limitScope.LimitReached;
            int skippedCount = limitScope.SkippedCount;
            if (!report.IsEmpty) warnings.Add("Объекты чертежа " + report.Describe());
            bool complete = !limitReached && skippedCount == 0 && report.IsEmpty;

            return new JObject
            {
                ["engine"] = "AiDwgCore Vision Region Renderer v2",
                ["layout"] = targetLay.Name,
                ["is_paper_space"] = targetLay.IsPaperSpace,
                ["focus_mode"] = focusMode,
                ["image_path"] = outputPath,
                ["width"] = imgW,
                ["height"] = imgH,
                ["entities_drawn"] = drawnCount,
                ["limit_reached"] = limitReached,
                ["skipped_count"] = skippedCount,
                ["complete"] = complete,
                ["undrawn_entities"] = report.ToJson(),
                ["bbox"] = new JArray(
                    Math.Round(region.MinX, 2),
                    Math.Round(region.MinY, 2),
                    Math.Round(region.MaxX, 2),
                    Math.Round(region.MaxY, 2)),
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            }
        }

        /// <summary>
        /// Direct standalone vector export of PaperSpace / ModelSpace layouts to PDF 1.4 and/or SVG 1.1
        /// with exact GOST 2.301 millimeter dimensions, GOST 2.303 linetypes/weights, and Cyrillic text.
        /// </summary>
        private static JObject WithLayout(JObject item, string layout)
        {
            var o = new JObject { ["layout"] = layout };
            foreach (var p in item.Properties()) o[p.Name] = p.Value.DeepClone();
            return o;
        }

        public static JObject ExportVector(JObject req)
        {
            var path = req.Value<string>("file_path") ?? "";
            var format = (req.Value<string>("format") ?? "pdf").Trim().ToLowerInvariant();
            var requestedLayout = (req.Value<string>("layout") ?? "").Trim();
            var outputPath = (req.Value<string>("output_path") ?? "").Trim();
            var outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            var paperFormatSpec = (req.Value<string>("paper_format") ?? "").Trim();
            double scaleDenom = GostStandards.ParseScaleDenominator(req.Value<string>("scale"), 0.0);
            bool respectPlotSettings = req.Value<bool?>("respect_plot_settings") ?? true;
            bool strictMode = req.Value<bool?>("strict") ?? false;
            int? explicitRotDeg = req["rotation_deg"] != null ? (int?)req.Value<int>("rotation_deg") : null;
            string explicitPlotStylePath = (req.Value<string>("plot_style_path") ?? "").Trim();
            var styleSearchPaths = new List<string>();
            if (req["style_search_paths"] is JArray sspArr)
            {
                foreach (var sp in sspArr)
                {
                    string s = (sp?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(s)) styleSearchPaths.Add(s);
                }
            }
            if (req["support_dirs"] is JArray supArr)
            {
                foreach (var sp in supArr)
                {
                    string s = (sp?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(s) && !styleSearchPaths.Contains(s, StringComparer.OrdinalIgnoreCase))
                        styleSearchPaths.Add(s);
                }
            }
            string outputMode = (req.Value<string>("output_mode") ?? "merged").Trim().ToLowerInvariant();
            if (outputMode != "merged" && outputMode != "per_layout" && outputMode != "both")
                throw new ArgumentException($"Неподдерживаемый output_mode '{outputMode}'. Укажите 'merged', 'per_layout' или 'both'.");
            bool wantMerged = outputMode == "merged" || outputMode == "both";
            bool wantPerLayout = outputMode == "per_layout" || outputMode == "both";
            string explicitPlotStyle = (req.Value<string>("plot_style") ?? "").Trim().ToLowerInvariant();

            var requestedLayoutsList = new List<string>();
            if (req["layouts"] is JArray layArr)
            {
                foreach (var lv in layArr)
                {
                    string ln = (lv?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(ln)) requestedLayoutsList.Add(ln);
                }
            }

            bool wantPdf = format == "pdf" || format == "both";
            bool wantSvg = format == "svg" || format == "both";
            if (!wantPdf && !wantSvg)
                throw new ArgumentException($"Неподдерживаемый векторный формат '{format}'. Укажите 'pdf', 'svg' или 'both'.");

            var warnings = new List<string>();
            var boundaryGuard = FileBoundaryGuard.FromRequest(req);
            if (!boundaryGuard.IsReadAllowed(path, "", out string srcErr))
                throw new UnauthorizedAccessException(srcErr);
            foreach (var ssp in styleSearchPaths)
            {
                if (!boundaryGuard.IsReadAllowed(ssp, "", out string sspErr))
                    throw new UnauthorizedAccessException(sspErr);
            }
            if (!string.IsNullOrEmpty(explicitPlotStylePath) &&
                !boundaryGuard.IsReadAllowed(explicitPlotStylePath, Path.GetDirectoryName(Path.GetFullPath(path)), out string pspErr))
                throw new UnauthorizedAccessException(pspErr);
            using (new TrueTypeFontData.FontSearchScope(path, styleSearchPaths))
            using (new PlotStyleScope(req, respectPlotFlag: true))
            using (new DrawReport())
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var allLayouts = DwgHelpers.GetLayouts(doc);

            List<LayoutSlice> targets;
            if (requestedLayoutsList.Count > 0)
            {
                targets = new List<LayoutSlice>();
                foreach (string reqLn in requestedLayoutsList)
                {
                    var found = allLayouts.FirstOrDefault(l => l.Name.Equals(reqLn, StringComparison.OrdinalIgnoreCase));
                    if (found == null)
                        throw new ArgumentException($"Лист '{reqLn}' не найден в чертеже.");
                    if (!targets.Contains(found)) targets.Add(found);
                }
            }
            else if (!string.IsNullOrEmpty(requestedLayout))
            {
                var found = allLayouts.FirstOrDefault(l => l.Name.Equals(requestedLayout, StringComparison.OrdinalIgnoreCase));
                if (found == null)
                    throw new ArgumentException($"Лист '{requestedLayout}' не найден в чертеже.");
                targets = new List<LayoutSlice> { found };
            }
            else
            {
                // Prefer non-empty Paper Space sheets for multi-page GOST PDF; fallback to Model
                var paperSheets = allLayouts
                    .Where(l => l.IsPaperSpace && l.Block.Entities.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper)) >= 2)
                    .ToList();
                targets = paperSheets.Count > 0
                    ? paperSheets
                    : SelectTargetLayouts(allLayouts, "", 1);
            }

            if (string.IsNullOrEmpty(outputDir))
                outputDir = !string.IsNullOrEmpty(outputPath)
                    ? (Path.GetDirectoryName(Path.GetFullPath(outputPath)) ?? Path.GetTempPath())
                    : Path.GetTempPath();
            Directory.CreateDirectory(outputDir);

            string baseSlug = !string.IsNullOrEmpty(outputPath)
                ? Path.GetFileNameWithoutExtension(outputPath)
                : Path.GetFileNameWithoutExtension(path);
            if (string.IsNullOrWhiteSpace(baseSlug)) baseSlug = "drawing_export";

            string pdfOutPath = null;
            var svgFiles = new JArray();
            var pagePdfs = new JArray();
            var pagesMeta = new JArray();

            PdfDocumentBuilder pdfBuilder = (wantPdf && wantMerged) ? new PdfDocumentBuilder() : null;

            int pageIdx = 0;
            var protocolArr = new JArray();
            var undrawnAll = new JArray();
            var reqSpecJson = new JObject
            {
                ["paper_format"] = paperFormatSpec,
                ["scale"] = req.Value<string>("scale") ?? "",
                ["rotation_deg"] = explicitRotDeg.HasValue ? (JToken)explicitRotDeg.Value : JValue.CreateNull(),
                ["plot_style"] = explicitPlotStyle,
                ["plot_style_path"] = explicitPlotStylePath,
                ["respect_plot_settings"] = respectPlotSettings,
                ["strict"] = strictMode
            };
            foreach (var lay in targets)
            {
                pageIdx++;
                var bounds = CollectLayoutBounds(doc, lay, out int leftOut);
                var plan = ResolvePlotPlan(doc, lay, bounds, path, paperFormatSpec, scaleDenom,
                    explicitRotDeg, explicitPlotStyle, explicitPlotStylePath, styleSearchPaths,
                    respectPlotSettings, strictMode, boundaryGuard);
                if (leftOut > 0 && !plan.PlotSource.Contains("window") && !plan.PlotSource.Contains("limits"))
                    plan.Warnings.Add(LeftOutWarning(lay, leftOut));
                var exportView = plan.ExportView;
                var pageMm = plan.PageMm;
                double unitsPerMm = plan.UnitsPerMm;
                string plotSource = plan.PlotSource;
                bool useMono = plan.Monochrome;

                // Record unresolved XRef dependencies from context (and proactively check BlockRecords).
                if (xrefCtx?.AllRecords != null)
                {
                    foreach (var xr in xrefCtx.AllRecords)
                    {
                        if (xr != null && (xr.Status == "missing" || xr.Status == "error" || xr.Status == "circular" || xr.Status == "blocked_by_boundary"))
                            plan.MissingDependencies.Add($"xref_{xr.Status}:{xr.BlockName}");
                    }
                }
                if (strictMode && (plan.UnsupportedPlotType || plan.MissingDependencies.Count > 0))
                {
                    throw new InvalidOperationException(
                        $"Строгий режим печати заблокировал лист '{lay.Name}': " +
                        string.Join("; ", plan.MissingDependencies.Concat(plan.Warnings)));
                }
                foreach (var pw in plan.Warnings) warnings.Add($"[{lay.Name}] {pw}");

                int drawnPdf = 0;
                string perLayoutPdfPath = null;
                var report = new DrawReport();
                using (new PlotStyleScope(useMono, plan.LoadedStyleTable, respectPlotFlag: true))
                {
                    if (pdfBuilder != null)
                    {
                        using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm, plan.ContentRotationDeg))
                        {
                            RenderLayoutToCanvas(doc, lay, pdfCanvas, exportView, null, null, ref drawnPdf, plotClipBox: plan.ClipBox);
                            pdfBuilder.AddPage(lay.Name, pageMm.WidthMm, pageMm.HeightMm, pdfCanvas.BuildContentBytes());
                        }
                    }

                    if (wantPdf && wantPerLayout)
                    {
                        perLayoutPdfPath = Path.Combine(outputDir, $"{baseSlug}_{pageIdx:00}_{SanitizeFileName(lay.Name, $"sheet_{pageIdx}")}.pdf");
                        var singleBuilder = new PdfDocumentBuilder { DocumentTitle = lay.Name };
                        int singleDrawn = 0;
                        using (var singleCanvas = new PdfVectorCanvas(singleBuilder, exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm, plan.ContentRotationDeg))
                        {
                            RenderLayoutToCanvas(doc, lay, singleCanvas, exportView, null, null, ref singleDrawn, plotClipBox: plan.ClipBox);
                            singleBuilder.AddPage(lay.Name, pageMm.WidthMm, pageMm.HeightMm, singleCanvas.BuildContentBytes());
                        }
                        singleBuilder.Save(perLayoutPdfPath);
                        drawnPdf = Math.Max(drawnPdf, singleDrawn);
                        pagePdfs.Add(new JObject
                        {
                            ["file_path"] = perLayoutPdfPath,
                            ["file_name"] = Path.GetFileName(perLayoutPdfPath),
                            ["layout"] = lay.Name,
                            ["format"] = pageMm.FormatName,
                            ["width_mm"] = Math.Round(pageMm.WidthMm, 1),
                            ["height_mm"] = Math.Round(pageMm.HeightMm, 1),
                            ["plot_source"] = plotSource,
                            ["style_sheet"] = plan.StyleSheet,
                            ["style_sheet_source"] = plan.StyleSheetSource,
                            ["monochrome"] = useMono,
                            ["content_rotation_deg"] = plan.ContentRotationDeg,
                            ["units_per_mm"] = Math.Round(unitsPerMm, 6),
                            ["physical_scale_ratio"] = plan.PhysicalScaleRatio(),
                            ["size_bytes"] = new FileInfo(perLayoutPdfPath).Length
                        });
                    }
                }

                string svgOut = null;
                int drawnSvg = 0;
                if (wantSvg)
                {
                    svgOut = (!wantPdf && targets.Count == 1 && !string.IsNullOrEmpty(outputPath))
                        ? outputPath
                        : Path.Combine(outputDir, targets.Count == 1
                            ? $"{baseSlug}.svg"
                            : $"{baseSlug}_{pageIdx}_{SanitizeFileName(lay.Name, "sheet")}.svg");

                    using (new PlotStyleScope(useMono, plan.LoadedStyleTable, respectPlotFlag: true))
                    using (var svgCanvas = new SvgVectorCanvas(exportView, pageMm.WidthMm, pageMm.HeightMm, unitsPerMm, plan.ContentRotationDeg))
                    {
                        RenderLayoutToCanvas(doc, lay, svgCanvas, exportView, null, null, ref drawnSvg, plotClipBox: plan.ClipBox);
                        svgCanvas.SaveToFile(svgOut);
                    }
                    svgFiles.Add(svgOut);
                }

                report.Dispose();
                plan.Undrawn = report.ToJson();
                if (!report.IsEmpty)
                {
                    string lost = $"Лист '{lay.Name}': объекты " + report.Describe();
                    plan.Warnings.Add(lost);
                    warnings.Add($"[{lay.Name}] {lost}");
                    foreach (var u in plan.Undrawn) undrawnAll.Add(WithLayout((JObject)u, lay.Name));
                    if (strictMode)
                        throw new InvalidOperationException($"Строгий режим печати заблокировал лист '{lay.Name}': {lost}");
                }

                int totalDrawn = Math.Max(drawnPdf, drawnSvg);
                if (strictMode && totalDrawn == 0)
                {
                    throw new InvalidOperationException($"Строгий режим печати: лист '{lay.Name}' дал пустой вывод (0 объектов).");
                }
                protocolArr.Add(plan.ToProtocolJson(lay, path, totalDrawn, reqSpecJson));

                pagesMeta.Add(new JObject
                {
                    ["page"] = pageIdx,
                    ["layout"] = lay.Name,
                    ["is_paper_space"] = lay.IsPaperSpace,
                    ["format"] = pageMm.FormatName,
                    ["width_mm"] = Math.Round(pageMm.WidthMm, 1),
                    ["height_mm"] = Math.Round(pageMm.HeightMm, 1),
                    ["plot_source"] = plotSource,
                    ["style_sheet"] = plan.StyleSheet,
                    ["style_sheet_source"] = plan.StyleSheetSource,
                    ["monochrome"] = useMono,
                    ["content_rotation_deg"] = plan.ContentRotationDeg,
                    ["units_per_mm"] = Math.Round(unitsPerMm, 6),
                    ["physical_scale_ratio"] = plan.PhysicalScaleRatio(),
                    ["entities_drawn"] = totalDrawn,
                    ["pdf_path"] = perLayoutPdfPath,
                    ["svg_path"] = svgOut
                });
            }

            if (pdfBuilder != null)
            {
                pdfOutPath = (!string.IsNullOrEmpty(outputPath) && outputPath.EndsWith(".pdf", StringComparison.OrdinalIgnoreCase))
                    ? outputPath
                    : Path.Combine(outputDir, $"{baseSlug}.pdf");
                pdfBuilder.Save(pdfOutPath);
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Standalone Vector Exporter (PDF 1.4 / SVG 1.1)",
                ["format"] = format,
                ["output_mode"] = outputMode,
                ["output_path"] = pdfOutPath ?? (pagePdfs.Count > 0 ? pagePdfs[0].Value<string>("file_path") : (svgFiles.Count > 0 ? svgFiles[0].ToString() : "")),
                ["pdf_path"] = pdfOutPath,
                ["output_dir"] = Path.GetFullPath(outputDir),
                ["page_pdfs"] = pagePdfs,
                ["svg_paths"] = svgFiles,
                ["page_count"] = pagesMeta.Count,
                ["pages"] = pagesMeta,
                ["plot_protocol"] = protocolArr,
                ["strict"] = strictMode,
                ["complete"] = undrawnAll.Count == 0,
                ["undrawn_entities"] = undrawnAll,
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            }
        }

        /// <summary>False for a sheet nobody has used: no objects and no viewport that shows the model.</summary>
        private static bool HasDrawableContent(CadDocument doc, LayoutSlice lay)
        {
            if (lay?.Block?.Entities == null) return false;
            bool model = doc?.ModelSpace?.Entities != null && doc.ModelSpace.Entities.Any(e => e != null && !e.IsInvisible);
            return lay.Block.Entities.Any(e => e != null && !e.IsInvisible &&
                (!(e is Viewport vp) || (model && !vp.RepresentsPaper && !vp.Status.HasFlag(ViewportStatusFlags.ViewportOff))));
        }

        internal static List<LayoutSlice> SelectTargetLayouts(List<LayoutSlice> allLayouts, string requestedLayout, int maxLayouts)
        {
            var targets = new List<LayoutSlice>();
            if (!string.IsNullOrEmpty(requestedLayout))
            {
                var found = allLayouts.FirstOrDefault(l =>
                    l.Name.Equals(requestedLayout, StringComparison.OrdinalIgnoreCase));
                if (found != null) targets.Add(found);
            }
            else
            {
                int DrawableCount(LayoutSlice l) =>
                    l.Block.Entities.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper) && !e.IsInvisible);

                var modelLay = allLayouts.FirstOrDefault(l => !l.IsPaperSpace && DrawableCount(l) > 0);
                var nonEmptyPaper = allLayouts.Where(l => l.IsPaperSpace && DrawableCount(l) >= 2).ToList();

                foreach (var pl in nonEmptyPaper)
                    if (targets.Count < maxLayouts) targets.Add(pl);

                if (modelLay != null && targets.Count < maxLayouts)
                    targets.Add(modelLay);
            }

            if (targets.Count == 0 && allLayouts.Count > 0)
                targets.Add(allLayouts[0]);

            return targets;
        }

        internal static Box2D CollectLayoutBounds(CadDocument doc, LayoutSlice lay)
        {
            return CollectLayoutBounds(doc, lay, out _);
        }

        /// <param name="leftOut">Objects far away from the rest that the box does not cover.</param>
        internal static Box2D CollectLayoutBounds(CadDocument doc, LayoutSlice lay, out int leftOut)
        {
            return CollectLayoutBoundsDetailed(doc, lay, allowOutlierTrim: true, out _, out _, out leftOut);
        }

        internal static string LeftOutWarning(LayoutSlice lay, int count) =>
            $"Лист '{lay.Name}': {count} объект(ов) далеко от остального чертежа не попали в изображаемую область.";

        /// <summary>
        /// Computes layout world bounds while skipping Defpoints helper dots and trimming extreme stray
        /// outlier entities (e.g. forgotten points/notes at (0,0) or kilometers away from the real drawing)
        /// that would otherwise turn >60% of the rendered sheet into empty white space.
        /// </summary>
        internal static Box2D CollectLayoutBoundsDetailed(
            CadDocument doc,
            LayoutSlice lay,
            bool allowOutlierTrim,
            out Box2D fullBoundsOut,
            out bool wasTrimmedOut,
            out int trimmedOutliersCountOut)
        {
            fullBoundsOut = Box2D.Empty;
            wasTrimmedOut = false;
            trimmedOutliersCountOut = 0;

            if (lay?.Block?.Entities == null) return Box2D.Empty;

            var primaryBoxes = new List<(Box2D box, bool mandatory)>();
            var defpointsBoxes = new List<Box2D>();

            foreach (var ent in lay.Block.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                if (ent is Viewport vp && vp.RepresentsPaper) continue;
                if (ent is XLine || ent is Ray) continue;
                if (!IsLayerVisible(ent.Layer, null)) continue;

                var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                if (!b.IsValid) continue;
                // Skip degenerate single entities with astronomical corrupted span (> 1e7 world units)
                if (b.Width > 1e7 || b.Height > 1e7)
                {
                    trimmedOutliersCountOut++;
                    continue;
                }

                bool isViewport = ent is Viewport;
                bool isDefpoints = ent.Layer != null &&
                                   ent.Layer.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase);
                if (isDefpoints && !isViewport)
                    defpointsBoxes.Add(b);
                else
                    primaryBoxes.Add((b, isViewport));
            }

            List<(Box2D box, bool mandatory)> activeBoxes = primaryBoxes.Count > 0
                ? primaryBoxes
                : defpointsBoxes.Select(b => (box: b, mandatory: false)).ToList();
            if (activeBoxes.Count == 0) return Box2D.Empty;

            var fullBox = Box2D.Empty;
            foreach (var item in activeBoxes) fullBox.Include(item.box);
            fullBoundsOut = fullBox;

            if (!allowOutlierTrim || activeBoxes.Count < 5 || !fullBox.IsValid)
                return fullBox;

            // Compute robust core quantiles (P15..P85 & IQR) of entity centers so up to ~14% disjoint
            // stray garbage entities at (0,0) or far off-sheet cannot hijack the viewport, while
            // PaperSpace Viewports, enclosing sheet/site borders, and multi-sheet layouts are NEVER cropped!
            int n = activeBoxes.Count;
            var xs = new double[n];
            var ys = new double[n];
            var ws = new double[n];
            var hs = new double[n];
            var mandatoryBox = Box2D.Empty;
            for (int i = 0; i < n; i++)
            {
                var b = activeBoxes[i].box;
                xs[i] = b.Center.X;
                ys[i] = b.Center.Y;
                ws[i] = b.Width;
                hs[i] = b.Height;
                if (activeBoxes[i].mandatory)
                    mandatoryBox.Include(b);
            }
            Array.Sort(xs);
            Array.Sort(ys);
            Array.Sort(ws);
            Array.Sort(hs);

            double Quantile(double[] sorted, double q)
            {
                int idx = (int)Math.Round(q * (sorted.Length - 1));
                if (idx < 0) idx = 0;
                if (idx >= sorted.Length) idx = sorted.Length - 1;
                return sorted[idx];
            }

            double q15x = Quantile(xs, 0.15), q25x = Quantile(xs, 0.25), q75x = Quantile(xs, 0.75), q85x = Quantile(xs, 0.85);
            double q15y = Quantile(ys, 0.15), q25y = Quantile(ys, 0.25), q75y = Quantile(ys, 0.75), q85y = Quantile(ys, 0.85);
            double medW = Math.Max(1.0, Quantile(ws, 0.50));
            double medH = Math.Max(1.0, Quantile(hs, 0.50));

            // Expand core anchor to always cover mandatory PaperSpace Viewports (prevents stamp text cluster
            // in the bottom-right corner from ever trimming away an A0/A1 sheet viewport!)
            double coreMinX = mandatoryBox.IsValid ? Math.Min(q15x, mandatoryBox.MinX) : q15x;
            double coreMaxX = mandatoryBox.IsValid ? Math.Max(q85x, mandatoryBox.MaxX) : q85x;
            double coreMinY = mandatoryBox.IsValid ? Math.Min(q15y, mandatoryBox.MinY) : q15y;
            double coreMaxY = mandatoryBox.IsValid ? Math.Max(q85y, mandatoryBox.MaxY) : q85y;
            var coreAnchorBox = new Box2D(coreMinX, coreMinY, coreMaxX, coreMaxY);

            double coreSpanX = coreMaxX - coreMinX;
            double coreSpanY = coreMaxY - coreMinY;
            double fenceX = Math.Max(Math.Max(q75x - q25x, coreSpanX * 0.65), medW * 6.0);
            double fenceY = Math.Max(Math.Max(q75y - q25y, coreSpanY * 0.65), medH * 6.0);
            double maxFence = Math.Max(fenceX, fenceY);
            fenceX = Math.Max(fenceX, maxFence * 0.25);
            fenceY = Math.Max(fenceY, maxFence * 0.25);

            var fenceBox = new Box2D(
                coreMinX - 3.0 * fenceX,
                coreMinY - 3.0 * fenceY,
                coreMaxX + 3.0 * fenceX,
                coreMaxY + 3.0 * fenceY);

            var inlierBox = Box2D.Empty;
            int inlierCount = 0;
            for (int i = 0; i < n; i++)
            {
                var b = activeBoxes[i].box;
                var c = b.Center;
                bool isMandatory = activeBoxes[i].mandatory;
                bool centerInFence = fenceBox.Contains(c.X, c.Y);
                // Keep legitimate enclosing borders/sheet frames/site perimeters that surround the core drawing!
                bool enclosesCore = b.Contains(coreAnchorBox.Center.X, coreAnchorBox.Center.Y);
                if (isMandatory || centerInFence || enclosesCore)
                {
                    inlierBox.Include(b);
                    inlierCount++;
                }
            }

            int trimmed = n - inlierCount;
            double inlierRatio = (double)inlierCount / n;
            bool enoughInliers = (inlierCount >= 4) &&
                                 (inlierRatio >= 0.85 || (trimmed <= 2 && inlierRatio >= 0.75));
            bool hugeEmptyReduction = inlierBox.IsValid && fullBox.Area > 1e-6 &&
                                      (inlierBox.Area < fullBox.Area * 0.42 ||
                                       inlierBox.Width < fullBox.Width * 0.50 ||
                                       inlierBox.Height < fullBox.Height * 0.50);

            if (trimmed > 0 && enoughInliers && hugeEmptyReduction)
            {
                wasTrimmedOut = true;
                trimmedOutliersCountOut += trimmed;
                return inlierBox;
            }

            return fullBox;
        }

        internal static Box2D NormalizeAndPadBounds(Box2D bounds, double padRatio)
        {
            if (!bounds.IsValid)
                return new Box2D(0, 0, 420, 297);

            double w = bounds.Width;
            double h = bounds.Height;
            // A drawing in metres or inches may be smaller than one unit: only its proportions matter here.
            double larger = Math.Max(w, h);
            double pad = larger > 1e-9 ? larger * 0.05 : 50.0;
            if (w < larger * 0.02 || larger <= 1e-9) { bounds.MinX -= pad; bounds.MaxX += pad; w = bounds.Width; }
            if (h < larger * 0.02 || larger <= 1e-9) { bounds.MinY -= pad; bounds.MaxY += pad; h = bounds.Height; }

            return bounds.Inflate(w * padRatio, h * padRatio);
        }

        internal static JObject DescribeLayoutPlotSettings(LayoutSlice lay)
        {
            if (lay?.LayoutObj == null) return null;
            var ps = lay.LayoutObj;
            var paper = PlotPaper.FromLayout(ps);
            string styleSheet = (ps.StyleSheet ?? "").Trim();
            var info = new JObject
            {
                ["tab_order"] = ps.TabOrder,
                ["paper_size"] = (ps.PaperSize ?? "").Trim(),
                ["paper_units"] = ps.PaperUnits.ToString(),
                ["paper_width_mm"] = Math.Round(paper.RawWidthMm, 2),
                ["paper_height_mm"] = Math.Round(paper.RawHeightMm, 2),
                ["rotation"] = ps.PaperRotation.ToString(),
                ["effective_width_mm"] = Math.Round(paper.WidthMm, 2),
                ["effective_height_mm"] = Math.Round(paper.HeightMm, 2),
                ["plot_type"] = ps.PlotType.ToString(),
                ["style_sheet"] = styleSheet,
                ["monochrome_stylesheet"] = IsMonochromeStyleSheet(styleSheet),
                ["system_printer"] = (ps.SystemPrinterName ?? "").Trim(),
                ["scale_numerator"] = ps.NumeratorScale,
                ["scale_denominator"] = ps.DenominatorScale,
                ["is_fit"] = IsPlotScaleToFit(ps, out _),
                ["centered"] = (ps.Flags & PlotFlags.PlotCentered) != 0,
                ["plot_origin_mm"] = new JArray(Math.Round(paper.OriginXmm, 3), Math.Round(paper.OriginYmm, 3)),
                ["margins_mm"] = new JObject
                {
                    ["left"] = Math.Round(paper.MarginLeftMm, 3),
                    ["bottom"] = Math.Round(paper.MarginBottomMm, 3),
                    ["right"] = Math.Round(paper.MarginRightMm, 3),
                    ["top"] = Math.Round(paper.MarginTopMm, 3)
                },
                ["has_valid_setup"] = lay.IsPaperSpace && paper.IsValid
            };
            if (ps.PlotType == PlotType.Window &&
                Math.Abs(ps.WindowUpperLeftX - ps.WindowLowerLeftX) > 1e-6 && Math.Abs(ps.WindowUpperLeftY - ps.WindowLowerLeftY) > 1e-6)
            {
                info["window_bounds"] = new JArray(
                    Math.Round(Math.Min(ps.WindowLowerLeftX, ps.WindowUpperLeftX), 2), Math.Round(Math.Min(ps.WindowLowerLeftY, ps.WindowUpperLeftY), 2),
                    Math.Round(Math.Max(ps.WindowLowerLeftX, ps.WindowUpperLeftX), 2), Math.Round(Math.Max(ps.WindowLowerLeftY, ps.WindowUpperLeftY), 2));
            }
            return info;
        }

        internal sealed class SheetPlotPlan
        {
            public Box2D ExportView;
            public Box2D? ClipBox;
            public Box2D PlotArea;
            public PaperSizeMm PageMm;
            public double UnitsPerMm = 1.0;
            public int PaperRotationDeg;
            public int ContentRotationDeg;
            public string PlotSource = "fallback_bounds";
            public string PlotTypeName = "Unknown";
            public string ScaleSource = "fit";
            public bool IsFit;
            public bool Centered;
            public bool UnsupportedPlotType;
            public double MarginLeftMm, MarginBottomMm, MarginRightMm, MarginTopMm;
            public double PlotOriginXmm, PlotOriginYmm;
            public string PaperUnits = "Millimeters";
            public string StyleSheet = "";
            public string StyleSheetSource = "none";
            public string StyleSheetPath = "";
            public bool Monochrome;
            public DwgPlotStyleTable.PlotStyleFile LoadedStyleTable;
            public List<string> OverridesApplied = new List<string>();
            public List<string> MissingDependencies = new List<string>();
            public List<string> Warnings = new List<string>();
            public List<string> NonPlottableLayers = new List<string>();
            /// <summary>Objects of the sheet that were not drawn or drawn in part (see DrawReport).</summary>
            public JArray Undrawn = new JArray();

            public string PhysicalScaleRatio()
            {
                // A sheet in inches is measured in inches: one drawing unit per paper inch is 1:1.
                double ratio = UnitsPerMm * (PaperUnits == nameof(PlotPaperUnits.Inches) ? 25.4 : 1.0);
                if (ratio <= 1e-9) return "";
                if (Math.Abs(ratio - 1.0) < 1e-4) return "1:1";
                if (ratio > 1.0)
                    return $"1:{Math.Round(ratio, 4).ToString(CultureInfo.InvariantCulture)}";
                return $"{Math.Round(1.0 / ratio, 4).ToString(CultureInfo.InvariantCulture)}:1";
            }

            public JObject ToProtocolJson(
                LayoutSlice lay,
                string sourceFile,
                int entitiesDrawn,
                JObject requestedSpec)
            {
                var deps = new JArray(MissingDependencies);
                var warns = new JArray(Warnings);
                var ovs = new JArray(OverridesApplied);
                var nonPlot = new JArray(NonPlottableLayers);
                return new JObject
                {
                    ["layout"] = lay?.Name ?? "",
                    ["is_paper_space"] = lay?.IsPaperSpace ?? false,
                    ["tab_order"] = lay?.LayoutObj?.TabOrder ?? 0,
                    ["source_file"] = sourceFile ?? "",
                    ["requested"] = requestedSpec ?? new JObject(),
                    ["plot_source"] = PlotSource,
                    ["plot_type"] = PlotTypeName,
                    ["unsupported_plot_type"] = UnsupportedPlotType,
                    ["is_fit"] = IsFit,
                    ["scale_source"] = ScaleSource,
                    ["units_per_mm"] = Math.Round(UnitsPerMm, 6),
                    ["physical_scale_ratio"] = PhysicalScaleRatio(),
                    ["page_format"] = PageMm.FormatName ?? "Custom",
                    ["page_width_mm"] = Math.Round(PageMm.WidthMm, 2),
                    ["page_height_mm"] = Math.Round(PageMm.HeightMm, 2),
                    ["paper_units"] = PaperUnits,
                    ["paper_rotation_deg"] = PaperRotationDeg,
                    ["content_rotation_deg"] = ContentRotationDeg,
                    ["centered"] = Centered,
                    ["undrawn_entities"] = Undrawn,
                    ["plot_origin_mm"] = new JArray(Math.Round(PlotOriginXmm, 3), Math.Round(PlotOriginYmm, 3)),
                    ["margins_mm"] = new JObject
                    {
                        ["left"] = Math.Round(MarginLeftMm, 3),
                        ["bottom"] = Math.Round(MarginBottomMm, 3),
                        ["right"] = Math.Round(MarginRightMm, 3),
                        ["top"] = Math.Round(MarginTopMm, 3)
                    },
                    ["plot_area"] = PlotArea.IsValid
                        ? new JArray(Math.Round(PlotArea.MinX, 3), Math.Round(PlotArea.MinY, 3),
                                     Math.Round(PlotArea.MaxX, 3), Math.Round(PlotArea.MaxY, 3))
                        : null,
                    ["export_view"] = new JArray(Math.Round(ExportView.MinX, 3), Math.Round(ExportView.MinY, 3),
                                                 Math.Round(ExportView.MaxX, 3), Math.Round(ExportView.MaxY, 3)),
                    ["style_sheet"] = StyleSheet,
                    ["style_sheet_source"] = StyleSheetSource,
                    ["style_sheet_path"] = StyleSheetPath,
                    ["monochrome"] = Monochrome,
                    ["non_plottable_layers_excluded"] = nonPlot,
                    ["overrides_applied"] = ovs,
                    ["entities_drawn"] = entitiesDrawn,
                    ["empty_output"] = entitiesDrawn == 0,
                    ["missing_dependencies"] = deps,
                    ["warnings"] = warns
                };
            }
        }

        private static string FindStyleSheetFile(string styleName, string drawingPath, IList<string> searchPaths, FileBoundaryGuard boundaryGuard = null)
        {
            if (string.IsNullOrWhiteSpace(styleName)) return "";
            string trimmed = styleName.Trim();
            string baseDir = !string.IsNullOrEmpty(drawingPath) ? (Path.GetDirectoryName(Path.GetFullPath(drawingPath)) ?? "") : "";
            string resolved = DwgPlotStyleTable.ResolvePath(trimmed, drawingPath);
            if (!string.IsNullOrEmpty(resolved))
            {
                if (boundaryGuard != null && !boundaryGuard.IsReadAllowed(resolved, baseDir, out string bErr))
                    throw new UnauthorizedAccessException(bErr);
                if (File.Exists(resolved))
                    return Path.GetFullPath(resolved);
            }
            if (searchPaths != null)
            {
                string fileName = Path.GetFileName(trimmed);
                foreach (var dir in searchPaths)
                {
                    if (string.IsNullOrWhiteSpace(dir)) continue;
                    if (boundaryGuard != null && !boundaryGuard.IsReadAllowed(dir.Trim(), "", out string dErr))
                        throw new UnauthorizedAccessException(dErr);
                    try
                    {
                        string cand = Path.Combine(dir.Trim(), fileName);
                        if (boundaryGuard != null && !boundaryGuard.IsReadAllowed(cand, "", out string cErr))
                            throw new UnauthorizedAccessException(cErr);
                        if (File.Exists(cand)) return Path.GetFullPath(cand);
                    }
                    catch (UnauthorizedAccessException) { throw; }
                    catch { }
                }
            }
            return "";
        }

        internal static void ResolveSheetPlotStyle(
            LayoutSlice lay,
            string drawingPath,
            string explicitPlotStyle,
            string explicitPlotStylePath,
            IList<string> styleSearchPaths,
            bool respectPlotSettings,
            bool strict,
            SheetPlotPlan plan,
            FileBoundaryGuard boundaryGuard = null)
        {
            string ps = (explicitPlotStyle ?? "").Trim().ToLowerInvariant();
            string psp = (explicitPlotStylePath ?? "").Trim();
            string layoutStyle = (lay?.LayoutObj?.StyleSheet ?? "").Trim();
            bool hasLayoutStyle = respectPlotSettings &&
                                  !string.IsNullOrEmpty(layoutStyle) &&
                                  !layoutStyle.Equals("None", StringComparison.OrdinalIgnoreCase);

            plan.StyleSheet = !string.IsNullOrEmpty(psp) ? Path.GetFileName(psp) : layoutStyle;

            // 1. Explicit plot_style_path override (missing explicit file is always an error).
            if (!string.IsNullOrEmpty(psp))
            {
                string found = FindStyleSheetFile(psp, drawingPath, styleSearchPaths, boundaryGuard);
                if (string.IsNullOrEmpty(found))
                    throw new FileNotFoundException($"Указанная таблица стилей печати не найдена: '{psp}'.", psp);
                var loaded = DwgPlotStyleTable.Load(found);
                plan.StyleSheetPath = found;
                plan.OverridesApplied.Add("plot_style_path");
                plan.LoadedStyleTable = loaded;
                plan.StyleSheetSource = loaded.Kind == "stb" ? "stb_file" : "ctb_file";
                if (ps == "monochrome" || ps == "gost_bw" || ps == "bw" || ps == "black_white")
                {
                    plan.Monochrome = true;
                    plan.OverridesApplied.Add("plot_style");
                }
                else if (ps == "color")
                {
                    plan.Monochrome = false;
                    plan.OverridesApplied.Add("plot_style");
                }
                return;
            }

            // 2. Explicit plot_style preset ("monochrome" / "color").
            if (ps == "monochrome" || ps == "gost_bw" || ps == "bw" || ps == "black_white")
            {
                plan.Monochrome = true;
                plan.StyleSheetSource = "explicit_preset";
                plan.OverridesApplied.Add("plot_style");
                return;
            }
            if (ps == "color")
            {
                plan.Monochrome = false;
                plan.StyleSheetSource = "explicit_preset";
                plan.OverridesApplied.Add("plot_style");
                return;
            }

            // 3. Layout's saved StyleSheet (.ctb / .stb).
            if (hasLayoutStyle)
            {
                string found = FindStyleSheetFile(layoutStyle, drawingPath, styleSearchPaths, boundaryGuard);
                if (!string.IsNullOrEmpty(found))
                {
                    try
                    {
                        var loaded = DwgPlotStyleTable.Load(found);
                        plan.StyleSheetPath = found;
                        plan.LoadedStyleTable = loaded;
                        plan.StyleSheetSource = loaded.Kind == "stb" ? "stb_file" : "ctb_file";
                        plan.Monochrome = false; // Real CTB/STB controls colors/weights per pen or named style.
                        return;
                    }
                    catch (Exception ex)
                    {
                        plan.StyleSheetSource = "missing_file_fallback_color";
                        plan.MissingDependencies.Add($"plot_style_invalid:{layoutStyle}");
                        plan.Warnings.Add($"Лист '{lay?.Name}': не удалось загрузить таблицу стилей '{layoutStyle}' ({ex.Message}); применена цветная печать без таблицы перьев.");
                        return;
                    }
                }

                // File not found in drawing dir or explicit search paths.
                plan.MissingDependencies.Add($"plot_style_missing:{layoutStyle}");
                if (IsMonochromeStyleSheet(layoutStyle))
                {
                    plan.Monochrome = true;
                    plan.StyleSheetSource = "name_heuristic_missing_file";
                    plan.Warnings.Add($"Лист '{lay?.Name}': файл таблицы стилей '{layoutStyle}' не найден; применена эвристика монохромной печати по имени (толщины перьев CTB не применены).");
                }
                else
                {
                    plan.Monochrome = false;
                    plan.StyleSheetSource = "missing_file_fallback_color";
                    plan.Warnings.Add($"Лист '{lay?.Name}': файл таблицы стилей '{layoutStyle}' не найден; применена цветная печать без таблицы перьев.");
                }
                return;
            }

            plan.StyleSheetSource = "none";
            plan.Monochrome = false;
        }

        private static bool IsPlotScaleToFit(PlotSettings ps, out bool hasCustomScale)
        {
            hasCustomScale = ps.NumeratorScale > 1e-9 && ps.DenominatorScale > 1e-9;
            bool useStd = (ps.Flags & PlotFlags.UseStandardScale) != 0;
            if (useStd && ps.ScaledFit == ScaledType.ScaledToFit)
                return true;
            if (!useStd && hasCustomScale)
                return false;
            if (useStd && ps.ScaledFit != ScaledType.ScaledToFit && hasCustomScale)
                return false;
            return !hasCustomScale;
        }

        private static int PlotRotationToDegrees(PlotRotation rot) => rot switch
        {
            PlotRotation.Degrees90 => 90,
            PlotRotation.Degrees180 => 180,
            PlotRotation.Degrees270 => 270,
            _ => 0
        };

        internal static SheetPlotPlan ResolvePlotPlan(
            CadDocument doc,
            LayoutSlice lay,
            Box2D rawBounds,
            string drawingPath,
            string paperFormatSpec,
            double scaleDenom,
            int? explicitRotationDeg,
            string explicitPlotStyle,
            string explicitPlotStylePath,
            IList<string> styleSearchPaths,
            bool respectPlotSettings,
            bool strict,
            FileBoundaryGuard boundaryGuard = null)
        {
            var plan = new SheetPlotPlan();
            if (lay?.Block?.Entities != null)
            {
                var nonPlot = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (var e in lay.Block.Entities)
                    if (e?.Layer != null && !e.Layer.PlotFlag) nonPlot.Add(e.Layer.Name);
                if (lay.IsPaperSpace && doc?.ModelSpace?.Entities != null)
                {
                    foreach (var e in doc.ModelSpace.Entities)
                        if (e?.Layer != null && !e.Layer.PlotFlag) nonPlot.Add(e.Layer.Name);
                }
                plan.NonPlottableLayers = nonPlot.OrderBy(n => n, StringComparer.OrdinalIgnoreCase).ToList();
            }

            // Collect raster image missing dependencies (respecting boundary guard).
            if (lay?.Block?.Entities != null)
            {
                string drawDir = !string.IsNullOrEmpty(drawingPath) ? (Path.GetDirectoryName(Path.GetFullPath(drawingPath)) ?? "") : "";
                foreach (var img in lay.Block.Entities.OfType<RasterImage>())
                {
                    string fn = img.Definition?.FileName ?? "";
                    if (!string.IsNullOrWhiteSpace(fn))
                    {
                        string resolvedImg = DwgPlotStyleTable.ResolvePath(fn, drawingPath);
                        if (boundaryGuard != null && !string.IsNullOrEmpty(resolvedImg) &&
                            !boundaryGuard.IsReadAllowed(resolvedImg, drawDir, out _))
                        {
                            plan.MissingDependencies.Add($"raster_blocked_by_boundary:{fn}");
                            plan.Warnings.Add($"Лист '{lay?.Name}': растровое изображение '{fn}' за пределами разрешённых каталогов; печать выполнена без него.");
                        }
                        else if (string.IsNullOrEmpty(resolvedImg) || !File.Exists(resolvedImg))
                        {
                            plan.MissingDependencies.Add($"raster_missing:{fn}");
                            plan.Warnings.Add($"Лист '{lay?.Name}': растровое изображение '{fn}' не найдено; печать выполнена без него.");
                        }
                    }
                }
            }

            // Detect custom PC3/PMP plotter configuration (ignored by standalone renderer).
            string cfgPrinter = (lay?.LayoutObj?.SystemPrinterName ?? "").Trim();
            if (respectPlotSettings && !string.IsNullOrEmpty(cfgPrinter) &&
                (cfgPrinter.IndexOf(".pc3", StringComparison.OrdinalIgnoreCase) >= 0 ||
                 cfgPrinter.IndexOf(".pmp", StringComparison.OrdinalIgnoreCase) >= 0))
            {
                plan.MissingDependencies.Add($"pc3_unsupported:{cfgPrinter}");
                plan.Warnings.Add($"Лист '{lay?.Name}': файл конфигурации плоттера '{cfgPrinter}' (PC3/PMP) не читается автономным движком; возможны отличия полей и границ обрезки.");
            }

            // Detect referenced SHX fonts (substituted with system TrueType ISOCPEUR/Arial).
            var shxFonts = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            void CollectShxFromBlock(BlockRecord blk)
            {
                if (blk?.Entities == null) return;
                foreach (var ent in blk.Entities)
                {
                    TextStyle ts = null;
                    if (ent is TextEntity te) ts = te.Style;
                    else if (ent is MText mt) ts = mt.Style;
                    else if (ent is Insert ins && ins.Attributes != null)
                    {
                        foreach (var att in ins.Attributes)
                        {
                            var ats = att?.Style;
                            if (ats == null) continue;
                            if (!string.IsNullOrWhiteSpace(ats.Filename) && ats.Filename.Trim().EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                                shxFonts.Add(ats.Filename.Trim());
                            if (!string.IsNullOrWhiteSpace(ats.BigFontFilename) && ats.BigFontFilename.Trim().EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                                shxFonts.Add(ats.BigFontFilename.Trim());
                        }
                    }
                    if (ts == null) continue;
                    if (!string.IsNullOrWhiteSpace(ts.Filename) && ts.Filename.Trim().EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                        shxFonts.Add(ts.Filename.Trim());
                    if (!string.IsNullOrWhiteSpace(ts.BigFontFilename) && ts.BigFontFilename.Trim().EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                        shxFonts.Add(ts.BigFontFilename.Trim());
                }
            }
            CollectShxFromBlock(lay?.Block);
            if (lay?.IsPaperSpace == true && lay.Block?.Entities?.OfType<Viewport>().Any(v => !v.RepresentsPaper && !v.IsInvisible) == true)
                CollectShxFromBlock(doc?.ModelSpace);
            foreach (var sf in shxFonts.OrderBy(s => s, StringComparer.OrdinalIgnoreCase))
            {
                if (ShxFont.TryResolve(sf) != null)
                    continue; // Native vector SHX font resolved on disk — no TrueType substitution needed!
                plan.MissingDependencies.Add($"shx_substituted:{sf}");
                plan.Warnings.Add($"Лист '{lay?.Name}': SHX-шрифт '{sf}' не найден на диске и заменён на системный TrueType; возможны отличия ширин строк и переносов.");
            }

            bool hasSavedPlot = false;
            var ps = lay?.LayoutObj;
            if (ps != null && respectPlotSettings)
            {
                var paper = PlotPaper.FromLayout(ps);
                double effW = paper.WidthMm;
                double effH = paper.HeightMm;
                double mmPerPaperUnit = paper.MmPerPaperUnit;

                var winBox = new Box2D(
                    Math.Min(ps.WindowLowerLeftX, ps.WindowUpperLeftX), Math.Min(ps.WindowLowerLeftY, ps.WindowUpperLeftY),
                    Math.Max(ps.WindowLowerLeftX, ps.WindowUpperLeftX), Math.Max(ps.WindowLowerLeftY, ps.WindowUpperLeftY));
                bool hasValidWindow = winBox.IsValid && winBox.Width > 1e-6 && winBox.Height > 1e-6;

                string paperSizeName = (ps.PaperSize ?? "").Trim();
                string sysPrinter = (ps.SystemPrinterName ?? "").Trim();
                bool modelConfigured = !lay.IsPaperSpace &&
                                       ((ps.PlotType == PlotType.Window && hasValidWindow) ||
                                        !string.IsNullOrEmpty(paperSizeName) || !string.IsNullOrEmpty(sysPrinter));

                bool looksLikeUnconfiguredDefaultA4 =
                    lay.IsPaperSpace &&
                    ps.PlotType == PlotType.LayoutInformation &&
                    Math.Abs(effW - 210.0) < 1.5 && Math.Abs(effH - 297.0) < 1.5 &&
                    string.IsNullOrEmpty(paperSizeName) &&
                    string.IsNullOrEmpty(sysPrinter) &&
                    rawBounds.IsValid &&
                    (rawBounds.Width > effW * 1.25 || rawBounds.Height > effH * 1.25);

                if (paper.IsValid && (lay.IsPaperSpace || modelConfigured) && !looksLikeUnconfiguredDefaultA4)
                {
                    hasSavedPlot = true;
                    plan.PaperUnits = ps.PaperUnits.ToString();
                    plan.PlotTypeName = ps.PlotType.ToString();
                    plan.PaperRotationDeg = paper.RotationDeg;
                    // AutoCAD paper rotation 90° puts landscape layout upright on swapped page;
                    // 180° flips upside-down; 270° is 180° opposite of 90°.
                    plan.ContentRotationDeg = (paper.RotationDeg == 180 || paper.RotationDeg == 270) ? 180 : 0;
                    if (paper.StoredInInches)
                        plan.Warnings.Add($"Лист '{lay.Name}': размер бумаги {ps.PaperWidth.ToString(CultureInfo.InvariantCulture)}x{ps.PaperHeight.ToString(CultureInfo.InvariantCulture)} записан в дюймах вместо миллиметров; пересчитан в миллиметры.");

                    double maxMargin = Math.Min(effW, effH) * 0.25;
                    plan.MarginLeftMm = Math.Min(maxMargin, paper.MarginLeftMm);
                    plan.MarginBottomMm = Math.Min(maxMargin, paper.MarginBottomMm);
                    plan.MarginRightMm = Math.Min(maxMargin, paper.MarginRightMm);
                    plan.MarginTopMm = Math.Min(maxMargin, paper.MarginTopMm);
                    plan.Centered = (ps.Flags & PlotFlags.PlotCentered) != 0;
                    plan.PlotOriginXmm = paper.OriginXmm;
                    plan.PlotOriginYmm = paper.OriginYmm;

                    string matchedFmt = MatchClosestGostPaper(effW, effH).FormatName;
                    if (string.IsNullOrEmpty(matchedFmt)) matchedFmt = "Custom";
                    plan.PageMm = new PaperSizeMm
                    {
                        FormatName = matchedFmt,
                        WidthMm = effW,
                        HeightMm = effH,
                        IsLandscape = effW >= effH
                    };

                    // Apply explicit paper_format override WITHOUT discarding Window/origin/rotation/style!
                    if (!string.IsNullOrEmpty(paperFormatSpec))
                    {
                        plan.PageMm = GostStandards.ResolvePaperSize(paperFormatSpec, effW >= effH);
                        effW = plan.PageMm.WidthMm;
                        effH = plan.PageMm.HeightMm;
                        plan.OverridesApplied.Add("paper_format");
                    }

                    // Apply explicit rotation_deg override (0/90/180/270 CCW content rotation)
                    if (explicitRotationDeg.HasValue)
                    {
                        int reqRot = ((explicitRotationDeg.Value % 360) + 360) % 360;
                        if (reqRot != 0 && reqRot != 90 && reqRot != 180 && reqRot != 270)
                            throw new ArgumentException($"Неподдерживаемый rotation_deg '{explicitRotationDeg.Value}'. Укажите 0, 90, 180 или 270.");
                        plan.ContentRotationDeg = reqRot;
                        if (reqRot == 90 || reqRot == 270)
                        {
                            double tw = plan.PageMm.WidthMm;
                            plan.PageMm = new PaperSizeMm
                            {
                                FormatName = plan.PageMm.FormatName,
                                WidthMm = plan.PageMm.HeightMm,
                                HeightMm = tw,
                                IsLandscape = plan.PageMm.HeightMm >= tw
                            };
                        }
                        plan.OverridesApplied.Add("rotation_deg");
                    }

                    bool isFit = IsPlotScaleToFit(ps, out bool hasCustomScale);
                    double fixedUnitsPerMm = hasCustomScale ? (ps.DenominatorScale / ps.NumeratorScale) / mmPerPaperUnit : 0.0;
                    // Never mix a ModelSpace/viewport scale into a PaperSpace LayoutInformation plot!
                    bool canOverrideScale = scaleDenom > 1e-6 &&
                                            !(lay.IsPaperSpace && ps.PlotType == PlotType.LayoutInformation);
                    if (canOverrideScale)
                    {
                        isFit = false;
                        fixedUnitsPerMm = scaleDenom;
                        plan.ScaleSource = "explicit_scale";
                        plan.OverridesApplied.Add("scale");
                    }
                    else if (scaleDenom > 1e-6)
                    {
                        plan.ScaleSource = hasCustomScale ? "plot_settings_layout_scale" : "paper_space_1to1";
                        plan.Warnings.Add($"Параметр scale='1:{scaleDenom.ToString(CultureInfo.InvariantCulture)}' не применён к PaperSpace Layout (используется масштаб листа {plan.PhysicalScaleRatio()}).");
                    }
                    else
                    {
                        plan.ScaleSource = isFit ? "plot_settings_fit" : "plot_settings_fixed";
                    }
                    plan.IsFit = isFit;

                    // Compute drawing-space canvas dimensions (swapped back when content rotates 90/270°).
                    bool canvasSwapped = plan.ContentRotationDeg == 90 || plan.ContentRotationDeg == 270;
                    double canvasWmm = canvasSwapped ? plan.PageMm.HeightMm : plan.PageMm.WidthMm;
                    double canvasHmm = canvasSwapped ? plan.PageMm.WidthMm : plan.PageMm.HeightMm;
                    double printableW = Math.Max(1.0, canvasWmm - plan.MarginLeftMm - plan.MarginRightMm);
                    double printableH = Math.Max(1.0, canvasHmm - plan.MarginBottomMm - plan.MarginTopMm);

                    void PlaceArea(Box2D areaBox)
                    {
                        plan.PlotArea = areaBox;
                        double upm = isFit
                            ? Math.Max(1e-6, Math.Max(areaBox.Width / printableW, areaBox.Height / printableH))
                            : Math.Max(1e-6, fixedUnitsPerMm);
                        plan.UnitsPerMm = upm;
                        double viewW = canvasWmm * upm;
                        double viewH = canvasHmm * upm;
                        if (plan.Centered)
                        {
                            double cx = areaBox.Center.X - (plan.MarginLeftMm - plan.MarginRightMm) * 0.5 * upm;
                            double cy = areaBox.Center.Y - (plan.MarginBottomMm - plan.MarginTopMm) * 0.5 * upm;
                            plan.ExportView = new Box2D(cx - viewW * 0.5, cy - viewH * 0.5, cx + viewW * 0.5, cy + viewH * 0.5);
                        }
                        else
                        {
                            double minX = areaBox.MinX - (plan.MarginLeftMm + plan.PlotOriginXmm) * upm;
                            double minY = areaBox.MinY - (plan.MarginBottomMm + plan.PlotOriginYmm) * upm;
                            plan.ExportView = new Box2D(minX, minY, minX + viewW, minY + viewH);
                        }
                    }

                    if (ps.PlotType == PlotType.Window && hasValidWindow)
                    {
                        var plotWindow = LocatePlotWindow(doc, lay, winBox, rawBounds);
                        if (plotWindow.HasValue)
                        {
                            PlaceArea(plotWindow.Value);
                            plan.ClipBox = plotWindow.Value;
                            plan.PlotSource = "plot_settings_window";
                        }
                        else
                        {
                            // Keep the saved scale if the drawing fits the sheet at it, otherwise fit.
                            if (!isFit && (rawBounds.Width > canvasWmm * fixedUnitsPerMm * 1.001 ||
                                           rawBounds.Height > canvasHmm * fixedUnitsPerMm * 1.001))
                            {
                                isFit = true;
                                plan.IsFit = true;
                                plan.ScaleSource = "fit_to_paper";
                            }
                            plan.Centered = true;
                            plan.MarginLeftMm = plan.MarginRightMm = plan.MarginBottomMm = plan.MarginTopMm = 0.0;
                            printableW = canvasWmm;
                            printableH = canvasHmm;
                            PlaceArea(rawBounds);
                            plan.PlotSource = "plot_settings_window_outside_content_fallback_extents";
                            plan.Warnings.Add($"Лист '{lay.Name}': сохранённое окно печати не содержит ни одного объекта чертежа; напечатаны границы чертежа.");
                        }
                    }
                    else if (ps.PlotType == PlotType.DrawingExtents)
                    {
                        var extBox = rawBounds.IsValid ? rawBounds : new Box2D(0, 0, canvasWmm, canvasHmm);
                        PlaceArea(extBox);
                        plan.PlotSource = "plot_settings_extents";
                    }
                    else if (ps.PlotType == PlotType.DrawingLimits)
                    {
                        var limBox = new Box2D(ps.MinLimits.X, ps.MinLimits.Y, ps.MaxLimits.X, ps.MaxLimits.Y);
                        if (limBox.IsValid && limBox.Width > 1e-6 && limBox.Height > 1e-6 &&
                            (!rawBounds.IsValid || BoxesOverlapOrClose(limBox, rawBounds)))
                        {
                            PlaceArea(limBox);
                        }
                        else
                        {
                            plan.Warnings.Add("DrawingLimits вне границ чертежа или не заданы; использованы границы геометрии.");
                            PlaceArea(rawBounds.IsValid ? rawBounds : new Box2D(0, 0, canvasWmm, canvasHmm));
                        }
                        plan.PlotSource = "plot_settings_limits";
                    }
                    else if (ps.PlotType == PlotType.View && NamedPlanView(doc, ps.PlotViewName) is Box2D namedView)
                    {
                        PlaceArea(namedView);
                        plan.ClipBox = namedView;
                        plan.PlotSource = "plot_settings_view";
                    }
                    else if (ps.PlotType == PlotType.View || ps.PlotType == PlotType.LastScreenDisplay)
                    {
                        plan.UnsupportedPlotType = true;
                        if (plan.ScaleSource != "explicit_scale")
                        {
                            isFit = true;
                            plan.IsFit = true;
                            plan.Centered = true;
                            plan.ScaleSource = "fit_to_paper";
                        }
                        plan.Warnings.Add($"PlotType.{ps.PlotType} не поддерживается автономно; выполнено вписывание по границам.");
                        PlaceArea(rawBounds.IsValid ? rawBounds : new Box2D(0, 0, canvasWmm, canvasHmm));
                        plan.PlotSource = "plot_settings_unsupported_fallback_extents";
                    }
                    else
                    {
                        // PlotType.LayoutInformation: in AutoCAD, "Fit to paper" is disabled for Layout plots;
                        // always honor the layout's paper scale (1:1 mm when Numerator=1, Denominator=1).
                        plan.IsFit = false;
                        if (plan.ScaleSource != "explicit_scale")
                            plan.ScaleSource = hasCustomScale ? "plot_settings_layout_scale" : "paper_space_1to1";
                        double upm = Math.Max(1e-6, fixedUnitsPerMm > 0 ? fixedUnitsPerMm : 1.0 / mmPerPaperUnit);
                        plan.UnitsPerMm = upm;
                        // The layout origin is the corner of the printable area moved by the plot offset,
                        // so the paper corner lies at minus (margin + offset).
                        double originX = -(plan.MarginLeftMm + plan.PlotOriginXmm) * upm;
                        double originY = -(plan.MarginBottomMm + plan.PlotOriginYmm) * upm;
                        var paperBox = new Box2D(originX, originY, originX + canvasWmm * upm, originY + canvasHmm * upm);

                        if (!rawBounds.IsValid || paperBox.Intersects(rawBounds))
                        {
                            plan.ExportView = paperBox;
                            plan.PlotArea = paperBox;
                            double over = Math.Max(
                                Math.Max(paperBox.MinX - rawBounds.MinX, rawBounds.MaxX - paperBox.MaxX),
                                Math.Max(paperBox.MinY - rawBounds.MinY, rawBounds.MaxY - paperBox.MaxY)) / upm;
                            if (rawBounds.IsValid && over > 1.0)
                                plan.Warnings.Add($"Лист '{lay.Name}': объекты выходят за край бумаги до {over.ToString("0.#", CultureInfo.InvariantCulture)} мм; эта часть не печатается, как и в AutoCAD.");
                        }
                        else
                        {
                            isFit = true;
                            plan.IsFit = true;
                            plan.Centered = true;
                            plan.ScaleSource = "fit_to_paper";
                            PlaceArea(rawBounds);
                            plan.Warnings.Add($"Лист '{lay.Name}': все объекты лежат вне области бумаги; напечатаны границы чертежа, вписанные в лист.");
                        }
                        plan.PlotSource = "plot_settings_layout";
                    }
                }
            }

            if (!hasSavedPlot)
            {
                ResolveExportPageSizeAndBounds(lay, rawBounds, paperFormatSpec, scaleDenom,
                    out plan.ExportView, out plan.PageMm, out plan.UnitsPerMm, out plan.PlotSource);
                if (rawBounds.IsValid && lay?.IsPaperSpace != true)
                {
                    string size = string.Format(CultureInfo.InvariantCulture, "{0:0.#}x{1:0.#} мм", plan.PageMm.WidthMm, plan.PageMm.HeightMm);
                    if (scaleDenom <= 1e-6 && string.IsNullOrEmpty(paperFormatSpec))
                        plan.Warnings.Add($"Лист '{lay?.Name}': в файле нет настроек бумаги; чертёж вписан в лист {size}. Формат и масштаб можно задать параметрами paper_format и scale.");
                    double needW = rawBounds.Width / plan.UnitsPerMm, needH = rawBounds.Height / plan.UnitsPerMm;
                    if (needW > plan.PageMm.WidthMm + 0.5 || needH > plan.PageMm.HeightMm + 0.5)
                        plan.Warnings.Add(string.Format(CultureInfo.InvariantCulture,
                            "Лист '{0}': чертёж в заданном масштабе занимает {1:0.#}x{2:0.#} мм и не помещается на лист {3}; края обрезаны.", lay?.Name, needW, needH, size));
                }
                plan.PlotArea = rawBounds.IsValid ? rawBounds : plan.ExportView;
                plan.IsFit = scaleDenom <= 1e-6 && !(lay?.IsPaperSpace ?? false);
                plan.ScaleSource = scaleDenom > 1e-6 ? "explicit_scale" : ((lay?.IsPaperSpace ?? false) ? "paper_space_1to1" : "fallback_fit");
                if (!string.IsNullOrEmpty(paperFormatSpec)) plan.OverridesApplied.Add("paper_format");
                if (scaleDenom > 1e-6) plan.OverridesApplied.Add("scale");
                if (explicitRotationDeg.HasValue)
                {
                    int reqRot = ((explicitRotationDeg.Value % 360) + 360) % 360;
                    if (reqRot != 0 && reqRot != 90 && reqRot != 180 && reqRot != 270)
                        throw new ArgumentException($"Неподдерживаемый rotation_deg '{explicitRotationDeg.Value}'. Укажите 0, 90, 180 или 270.");
                    plan.ContentRotationDeg = reqRot;
                    if (reqRot == 90 || reqRot == 270)
                    {
                        double tw = plan.PageMm.WidthMm;
                        plan.PageMm = new PaperSizeMm
                        {
                            FormatName = plan.PageMm.FormatName,
                            WidthMm = plan.PageMm.HeightMm,
                            HeightMm = tw,
                            IsLandscape = plan.PageMm.HeightMm >= tw
                        };
                    }
                    plan.OverridesApplied.Add("rotation_deg");
                }
                if (respectPlotSettings && lay?.IsPaperSpace == true)
                    plan.Warnings.Add("Настройки печати листа не заданы или неполны; использовано автоопределение формата по границам.");
            }

            ResolveSheetPlotStyle(lay, drawingPath, explicitPlotStyle, explicitPlotStylePath,
                styleSearchPaths, respectPlotSettings, strict, plan, boundaryGuard);
            return plan;
        }

        /// <summary>Area of a saved view looked at from above and not turned, otherwise null.</summary>
        private static Box2D? NamedPlanView(CadDocument doc, string name)
        {
            var v = string.IsNullOrEmpty(name) ? null
                : doc.Views?.FirstOrDefault(x => string.Equals(x.Name, name, StringComparison.OrdinalIgnoreCase));
            if (v == null || v.Width <= 1e-9 || v.Height <= 1e-9 || Math.Abs(v.Angle) > 1e-9 ||
                v.Direction.Z <= 0 || Math.Abs(v.Direction.X) > 1e-9 || Math.Abs(v.Direction.Y) > 1e-9)
                return null;
            double cx = v.Center.X + v.Target.X, cy = v.Center.Y + v.Target.Y;
            return new Box2D(cx - v.Width / 2, cy - v.Height / 2, cx + v.Width / 2, cy + v.Height / 2);
        }

        /// <summary>
        /// The saved plot window in world coordinates, or null when it contains none of the drawing.
        /// Files store it either in world or in display coordinates (relative to the target of the active view).
        /// </summary>
        private static Box2D? LocatePlotWindow(CadDocument doc, LayoutSlice lay, Box2D window, Box2D content)
        {
            if (!content.IsValid || window.Intersects(content)) return window;
            if (!lay.IsPaperSpace)
            {
                var view = doc?.VPorts?.FirstOrDefault(v => v != null && v.Name.Equals("*Active", StringComparison.OrdinalIgnoreCase));
                if (view != null && Math.Abs(view.TwistAngle) < 1e-9)
                {
                    var moved = new Box2D(window.MinX + view.Target.X, window.MinY + view.Target.Y,
                                          window.MaxX + view.Target.X, window.MaxY + view.Target.Y);
                    if (moved.Intersects(content)) return moved;
                }
            }
            return null;
        }

        private static bool BoxesOverlapOrClose(Box2D a, Box2D b)
        {
            if (!a.IsValid || !b.IsValid) return false;
            double tol = Math.Max(10.0, Math.Max(a.Width, a.Height) * 0.1);
            return a.MaxX + tol >= b.MinX && b.MaxX + tol >= a.MinX &&
                   a.MaxY + tol >= b.MinY && b.MaxY + tol >= a.MinY;
        }

        internal static void ResolveExportPageSizeAndBounds(
            LayoutSlice lay,
            Box2D rawBounds,
            string paperFormatSpec,
            double scaleDenom,
            out Box2D exportView,
            out PaperSizeMm pageMm,
            out double unitsPerMm,
            out string plotSource)
        {
            plotSource = !string.IsNullOrEmpty(paperFormatSpec) ? "explicit_paper_format" : "fallback_bounds";

            if (!rawBounds.IsValid)
                rawBounds = new Box2D(0, 0, 420, 297);

            if (lay != null && lay.IsPaperSpace)
            {
                unitsPerMm = 1.0;
                if (!string.IsNullOrEmpty(paperFormatSpec))
                {
                    pageMm = GostStandards.ResolvePaperSize(paperFormatSpec, rawBounds.Width >= rawBounds.Height);
                }
                else
                {
                    pageMm = MatchClosestGostPaper(rawBounds.Width, rawBounds.Height);
                }

                // If Paper Space bounds match a standard GOST outer sheet within 3%, export exact 1:1 without shrink padding!
                if (Math.Abs(rawBounds.Width - pageMm.WidthMm) <= pageMm.WidthMm * 0.03 &&
                    Math.Abs(rawBounds.Height - pageMm.HeightMm) <= pageMm.HeightMm * 0.03)
                {
                    exportView = new Box2D(
                        rawBounds.Center.X - pageMm.WidthMm * 0.5,
                        rawBounds.Center.Y - pageMm.HeightMm * 0.5,
                        rawBounds.Center.X + pageMm.WidthMm * 0.5,
                        rawBounds.Center.Y + pageMm.HeightMm * 0.5);
                    return;
                }

                exportView = rawBounds.Inflate(rawBounds.Width * 0.015, rawBounds.Height * 0.015);
                return;
            }

            // ModelSpace export
            exportView = rawBounds.Inflate(rawBounds.Width * 0.03, rawBounds.Height * 0.03);
            bool land = exportView.Width >= exportView.Height;

            if (scaleDenom > 1e-6)
            {
                unitsPerMm = scaleDenom;
                double reqW = exportView.Width / scaleDenom;
                double reqH = exportView.Height / scaleDenom;
                pageMm = !string.IsNullOrEmpty(paperFormatSpec)
                    ? GostStandards.ResolvePaperSize(paperFormatSpec, land)
                    : MatchSmallestFittingPaper(reqW, reqH, land, IsImperial(lay));

                // Center ModelSpace at exact requested GOST scale on the sheet!
                exportView = new Box2D(
                    rawBounds.Center.X - pageMm.WidthMm * scaleDenom * 0.5,
                    rawBounds.Center.Y - pageMm.HeightMm * scaleDenom * 0.5,
                    rawBounds.Center.X + pageMm.WidthMm * scaleDenom * 0.5,
                    rawBounds.Center.Y + pageMm.HeightMm * scaleDenom * 0.5);
                return;
            }

            pageMm = GostStandards.ResolvePaperSize(!string.IsNullOrEmpty(paperFormatSpec) ? paperFormatSpec : IsImperial(lay) ? "ANSI_B" : "A3", land);
            unitsPerMm = Math.Max(1e-6, Math.Max(exportView.Width / pageMm.WidthMm, exportView.Height / pageMm.HeightMm));
        }

        private static PaperSizeMm MatchClosestGostPaper(double wMm, double hMm)
        {
            string[] formats = {
                "A4", "A3", "A2", "A1", "A0", "A4x3", "A4x4", "A3x3", "A3x4", "A2x3",
                "ANSI_A", "ANSI_B", "ANSI_C", "ANSI_D", "ANSI_E",
                "ARCH_A", "ARCH_B", "ARCH_C", "ARCH_D", "ARCH_E"
            };
            PaperSizeMm best = GostStandards.ResolvePaperSize("A3", wMm >= hMm);
            double bestErr = double.PositiveInfinity;

            foreach (var f in formats)
            {
                foreach (bool land in new[] { true, false })
                {
                    var cand = GostStandards.ResolvePaperSize(f, land);
                    double err = Math.Abs(cand.WidthMm - wMm) + Math.Abs(cand.HeightMm - hMm);
                    if (err < bestErr)
                    {
                        bestErr = err;
                        best = cand;
                    }
                }
            }

            if (bestErr > Math.Max(wMm, hMm) * 0.18)
            {
                return GostStandards.ResolvePaperSize("Custom", wMm >= hMm, Math.Round(wMm, 1), Math.Round(hMm, 1));
            }
            return best;
        }

        private static bool IsImperial(LayoutSlice lay)
        {
            var h = lay?.LayoutObj?.Document?.Header;
            return h != null && h.MeasurementUnits == ACadSharp.Header.MeasurementUnits.English &&
                   h.InsUnits != ACadSharp.Types.Units.UnitsType.Millimeters &&
                   h.InsUnits != ACadSharp.Types.Units.UnitsType.Centimeters &&
                   h.InsUnits != ACadSharp.Types.Units.UnitsType.Meters;
        }

        private static PaperSizeMm MatchSmallestFittingPaper(double reqW, double reqH, bool land, bool imperial)
        {
            string[] formats = imperial
                ? new[] { "ANSI_A", "ANSI_B", "ANSI_C", "ANSI_D", "ANSI_E" }
                : new[] { "A4", "A3", "A2", "A1", "A0", "A3x3", "A2x3", "A1x3" };
            foreach (var f in formats)
            {
                var cand = GostStandards.ResolvePaperSize(f, land);
                if (cand.WidthMm >= reqW && cand.HeightMm >= reqH)
                    return cand;
            }
            // Larger than every standard sheet: keep the whole drawing instead of cutting it.
            return GostStandards.ResolvePaperSize("Custom", land, Math.Ceiling(reqW), Math.Ceiling(reqH));
        }

        internal static void ComputeImageDimensions(Box2D bounds, int maxPx, out int imgW, out int imgH)
        {
            double aspect = bounds.Width / Math.Max(1e-6, bounds.Height);
            if (aspect >= 1.0)
            {
                imgW = maxPx;
                imgH = Math.Max(420, (int)Math.Round(maxPx / Math.Min(aspect, 4.0)));
            }
            else
            {
                imgH = maxPx;
                imgW = Math.Max(420, (int)Math.Round(maxPx * Math.Max(aspect, 0.25)));
            }
        }

        /// <summary>Paper units in one millimetre: 1 for metric sheets, 1/25.4 for sheets set up in inches.</summary>
        internal static double PaperUnitsPerMm(LayoutSlice lay)
        {
            var paper = PlotPaper.FromLayout(lay?.LayoutObj);
            return paper.IsValid ? 1.0 / paper.MmPerPaperUnit : 1.0;
        }

        internal static double EstimateUnitsPerMm(Box2D bounds)
        {
            double span = Math.Max(bounds.Width, bounds.Height);
            if (span < 200.0) return Math.Max(1e-4, span / 420.0);
            if (span <= 1500.0) return 1.0;
            return Math.Max(1.0, span / 420.0);
        }

        internal static bool IsLayerVisible(Layer lyr, HashSet<string> vpFrozenLayers)
        {
            if (lyr == null) return true;
            if (!lyr.IsOn) return false;
            if (lyr.Flags.HasFlag(LayerFlags.Frozen)) return false;
            if (lyr.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase)) return false;
            if (_respectPlotFlag && !lyr.PlotFlag) return false;
            if (vpFrozenLayers != null && vpFrozenLayers.Contains(lyr.Name)) return false;
            return true;
        }

        private static readonly ConditionalWeakTable<CadDocument, Dictionary<ulong, string>> _plotStyleNameMapCache =
            new ConditionalWeakTable<CadDocument, Dictionary<ulong, string>>();

        private static Dictionary<ulong, string> GetPlotStyleNameMap(CadDocument doc)
        {
            if (doc == null) return null;
            if (_plotStyleNameMapCache.TryGetValue(doc, out var cached))
                return cached;

            var map = new Dictionary<ulong, string>();
            try
            {
                if (doc.RootDictionary != null && doc.RootDictionary.TryGetEntry("ACAD_PLOTSTYLENAME", out CadDictionary psDict) && psDict != null)
                {
                    foreach (var entry in psDict)
                    {
                        if (entry != null && entry.Handle != 0 && !string.IsNullOrWhiteSpace(entry.Name))
                            map[entry.Handle] = entry.Name.Trim();
                    }
                }
            }
            catch { }

            try { _plotStyleNameMapCache.Add(doc, map); } catch { }
            return map;
        }

        internal static string ResolveNamedPlotStyle(CadDocument doc, Entity ent, Layer layer, string parentPlotStyleName = null)
        {
            if (ent == null) return "Normal";
            var map = GetPlotStyleNameMap(doc ?? ent.Document ?? layer?.Document);
            if (ent.PlotStyle == PlotStyleType.ByBlock && !string.IsNullOrWhiteSpace(parentPlotStyleName))
                return parentPlotStyleName;
            if (ent.PlotStyle == PlotStyleType.ByLayer || ent.PlotStyle == PlotStyleType.ByBlock)
            {
                if (layer != null && layer.PlotStyleName != 0 && map != null && map.TryGetValue(layer.PlotStyleName, out var lName))
                    return lName;
                if (ent.Layer != null && ent.Layer.PlotStyleName != 0 && map != null && map.TryGetValue(ent.Layer.PlotStyleName, out var eName))
                    return eName;
            }
            // Also check XData "ACAD_PLOTSTYLENAME" / explicit string override if attached
            if (ent.ExtendedData != null && ent.ExtendedData.TryGet("ACAD_PLOTSTYLENAME", out var xps) && xps?.Records != null)
            {
                foreach (var rec in xps.Records)
                {
                    if (rec is ACadSharp.XData.ExtendedDataString s && !string.IsNullOrWhiteSpace(s.Value))
                        return s.Value.Trim();
                }
            }
            return "Normal";
        }

        internal static byte ResolveEntityAlpha(Entity ent, Layer layer, byte? parentAlpha = null)
        {
            if (ent == null) return 255;
            var tr = ent.Transparency;
            if (tr.IsByBlock)
            {
                if (parentAlpha.HasValue) return parentAlpha.Value;
                return ResolveLayerAlpha(layer ?? ent.Layer);
            }
            if (tr.IsByLayer)
            {
                return ResolveLayerAlpha(layer ?? ent.Layer);
            }
            // Explicit transparency percentage (0 = opaque, 90 = 90% transparent)
            int pct = Math.Max(0, Math.Min(90, (int)tr.Value));
            if (pct == 0) return 255;
            return (byte)Math.Max(15, Math.Min(255, (int)Math.Round(255.0 * (100 - pct) / 100.0)));
        }

        private static byte ResolveLayerAlpha(Layer layer)
        {
            if (layer?.ExtendedData == null) return 255;
            if (layer.ExtendedData.TryGet("AcCmTransparency", out var xd) && xd?.Records != null)
            {
                foreach (var rec in xd.Records)
                {
                    if (rec is ACadSharp.XData.ExtendedDataInteger32 i32)
                    {
                        uint raw = unchecked((uint)i32.Value);
                        if ((raw & 0xFF000000u) == 0x02000000u)
                        {
                            byte a = (byte)(raw & 0xFFu);
                            return a < 15 ? (byte)15 : a;
                        }
                    }
                }
            }
            return 255;
        }

        // Resolve ByBlock per insertion, before display overrides such as selection or XRef fade.
        internal readonly struct BlockStroke
        {
            public readonly RgbColor Color;
            public readonly double WeightMm;
            public readonly LineType LineType;
            public readonly ACadSharp.Color EffectiveColor;
            public readonly int AciIndex;
            public readonly string PlotStyleName;

            public BlockStroke(Entity entity, Layer layer, BlockStroke? parent, RgbColor? forced, ICanvas2D canvas)
            {
                ACadSharp.Color cadColor = entity.Color;
                if (cadColor.IsByBlock && parent.HasValue) cadColor = parent.Value.EffectiveColor;
                if (cadColor.IsByLayer || cadColor.IsByBlock)
                    cadColor = layer?.Color ?? entity.Layer?.Color ?? new ACadSharp.Color(7);
                EffectiveColor = cadColor;
                AciIndex = (!cadColor.IsTrueColor && cadColor.Index >= 1 && cadColor.Index <= 255) ? cadColor.Index : 0;

                byte alpha = ResolveEntityAlpha(entity, layer, parent.HasValue ? (byte?)parent.Value.Color.A : null);
                var baseCol = ResolveEntityColor(entity, layer, forced, parent?.Color, canvas);
                Color = forced.HasValue ? baseCol : new RgbColor(baseCol.R, baseCol.G, baseCol.B, alpha);
                WeightMm = GostStandards.ResolveLineWeightMm(entity, layer, parent?.WeightMm);
                PlotStyleName = (_activePlotStyle != null && _activePlotStyle.Kind == "stb")
                    ? ResolveNamedPlotStyle(entity.Document ?? layer?.Document, entity, layer, parent?.PlotStyleName)
                    : null;

                if (_activePlotStyle != null && !forced.HasValue)
                {
                    if (_activePlotStyle.Kind == "stb")
                    {
                        if (_activePlotStyle.TryResolveNamedPen(PlotStyleName, Color, out var penColor, out var penWeightMm))
                        {
                            Color = new RgbColor(penColor.R, penColor.G, penColor.B, alpha);
                            if (penWeightMm.HasValue) WeightMm = Math.Max(0.0, penWeightMm.Value);
                        }
                    }
                    else if (AciIndex > 0 &&
                             _activePlotStyle.TryResolvePen(AciIndex, Color, out var penColor, out var penWeightMm))
                    {
                        Color = new RgbColor(penColor.R, penColor.G, penColor.B, alpha);
                        if (penWeightMm.HasValue) WeightMm = Math.Max(0.0, penWeightMm.Value);
                    }
                }
                var lt = entity.LineType;
                if (lt == null || lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                    lt = layer?.LineType;
                if (lt != null && lt.Name.Equals("ByBlock", StringComparison.OrdinalIgnoreCase))
                    lt = parent?.LineType ?? layer?.LineType;
                LineType = lt;
            }
        }

        internal static RgbColor ResolveEntityColor(Entity ent, Layer effectiveLayer, RgbColor? colorOverride = null,
            RgbColor? blockColor = null, ICanvas2D canvas = null)
        {
            if (colorOverride.HasValue)
                return colorOverride.Value;

            bool dark = canvas is SkiaCanvas raster && raster.HasDarkBackground;
            if (_monochromePlotActive)
                return dark ? RgbColor.White : new RgbColor(18, 20, 24);

            ACadSharp.Color c = ent.Color;
            if (c.IsByBlock && blockColor.HasValue)
                return blockColor.Value;
            if (c.IsByLayer || c.IsByBlock)
                c = effectiveLayer?.Color ?? ent.Layer?.Color ?? new ACadSharp.Color(7);

            if (c.IsTrueColor)
            {
                if (dark && c.R < 30 && c.G < 30 && c.B < 30)
                    return RgbColor.White;
                if (!dark && c.R > 225 && c.G > 225 && c.B > 225)
                    return new RgbColor(28, 30, 36);
                return new RgbColor(c.R, c.G, c.B);
            }

            if (dark && c.Index == 7) return RgbColor.White;

            // Keep the existing paper palette for 1..9 and use ACadSharp's indexed RGB table for the rest.
            if (c.Index >= 10 && c.Index <= 255)
            {
                var rgb = ACadSharp.Color.GetIndexRGB((byte)c.Index);
                // Keep palette lookups exact outside rendering. Avoid invisible white strokes on paper.
                if (canvas != null && !dark && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                    return new RgbColor(28, 30, 36);
                return new RgbColor(rgb[0], rgb[1], rgb[2]);
            }

            switch (c.Index)
            {
                case 1: return new RgbColor(195, 28, 28);   // Red
                case 2: return new RgbColor(165, 112, 0);   // Yellow -> readable dark gold on white paper
                case 3: return new RgbColor(18, 130, 48);   // Green
                case 4: return new RgbColor(0, 128, 152);   // Cyan
                case 5: return new RgbColor(24, 68, 185);   // Blue
                case 6: return new RgbColor(152, 32, 142);  // Magenta
                case 8: return new RgbColor(108, 114, 124); // Dark gray
                case 9: return new RgbColor(148, 154, 164); // Light gray
                default: return new RgbColor(24, 27, 33);   // White/Black -> crisp dark ink
            }
        }

        internal static RgbColor ResolveLayerColor(Layer effectiveLayer, RgbColor? colorOverride, ICanvas2D canvas)
        {
            if (colorOverride.HasValue)
                return colorOverride.Value;
            bool dark = canvas is SkiaCanvas raster && raster.HasDarkBackground;
            if (_monochromePlotActive)
                return dark ? RgbColor.White : new RgbColor(18, 20, 24);
            ACadSharp.Color c = effectiveLayer?.Color ?? new ACadSharp.Color(7);
            if (c.IsTrueColor)
            {
                if (dark && c.R < 30 && c.G < 30 && c.B < 30) return RgbColor.White;
                if (!dark && c.R > 225 && c.G > 225 && c.B > 225) return new RgbColor(28, 30, 36);
                return new RgbColor(c.R, c.G, c.B);
            }
            if (dark && c.Index == 7) return RgbColor.White;
            RgbColor res;
            if (c.Index >= 10 && c.Index <= 255)
            {
                var rgb = ACadSharp.Color.GetIndexRGB((byte)c.Index);
                res = (canvas != null && !dark && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                    ? new RgbColor(28, 30, 36)
                    : new RgbColor(rgb[0], rgb[1], rgb[2]);
            }
            else
            {
                switch (c.Index)
                {
                    case 1: res = new RgbColor(195, 28, 28); break;
                    case 2: res = new RgbColor(165, 112, 0); break;
                    case 3: res = new RgbColor(18, 130, 48); break;
                    case 4: res = new RgbColor(0, 128, 152); break;
                    case 5: res = new RgbColor(24, 68, 185); break;
                    case 6: res = new RgbColor(152, 32, 142); break;
                    case 8: res = new RgbColor(108, 114, 124); break;
                    case 9: res = new RgbColor(148, 154, 164); break;
                    default: res = new RgbColor(24, 27, 33); break;
                }
            }
            if (_activePlotStyle != null && _activePlotStyle.Kind != "stb" && c.Index >= 1 && c.Index <= 255 &&
                _activePlotStyle.TryResolvePen(c.Index, res, out var penColor, out _))
            {
                res = penColor;
            }
            return res;
        }

        private static bool TryExtractViewportClipPolygon(Entity boundary, double tolerance, out List<XY> poly, out Box2D polyBounds)
        {
            poly = null;
            polyBounds = Box2D.Empty;
            if (boundary == null) return false;

            var pts = new List<XY>();
            if (boundary is LwPolyline || boundary is Polyline2D)
            {
                pts = CurveFlattening.PathPoints(boundary, true, tolerance);
                if (pts.Count > 0) pts.RemoveAt(pts.Count - 1);
            }
            else if (boundary is Circle cir && cir.Radius > 1e-6)
                pts = CurveFlattening.Sweep(new XY(cir.Center.X, cir.Center.Y), cir.Radius, 0, 2 * Math.PI, tolerance);
            else if (boundary is Ellipse el)
                pts = CurveFlattening.Ellipse(el, Xform2D.Identity, tolerance);
            else if (boundary is Spline spl)
                pts = CurveFlattening.Spline(spl, tolerance);

            if (pts.Count < 3) return false;
            foreach (var p in pts) polyBounds.Include(p);
            if (!polyBounds.IsValid || polyBounds.Width < 1e-4 || polyBounds.Height < 1e-4)
                return false;
            poly = pts;
            return true;
        }

        internal static void RenderLayoutToCanvas(
            CadDocument doc,
            LayoutSlice lay,
            ICanvas2D canvas,
            Box2D viewFilter,
            HashSet<ulong> highlightHandles,
            List<RenderHandleBadge> badgesOut,
            ref int drawnCount,
            RgbColor? forcedColor = null,
            HashSet<string> extraHiddenLayers = null,
            Box2D? plotClipBox = null)
        {
            if (lay?.Block?.Entities == null) return;

            bool pushedPlotClip = plotClipBox.HasValue && plotClipBox.Value.IsValid;
            if (pushedPlotClip)
                canvas.PushClipRect(plotClipBox.Value);
            string prevActiveLayout = _activeFieldLayoutName;
            CadDocument prevActiveDoc = _activeFieldDocument;
            try
            {

            double globalLtScale = (doc?.Header != null && doc.Header.LineTypeScale > 1e-6)
                ? doc.Header.LineTypeScale
                : 1.0;

            // Intersect clipBox and viewFilter when both are valid so XCLIP'd XRefs / large blocks cull tightly!
            Box2D IntersectFilters(Box2D a, Box2D b)
            {
                if (!a.IsValid) return b;
                if (!b.IsValid) return a;
                double ix1 = Math.Max(a.MinX, b.MinX), iy1 = Math.Max(a.MinY, b.MinY);
                double ix2 = Math.Min(a.MaxX, b.MaxX), iy2 = Math.Min(a.MaxY, b.MaxY);
                return (ix2 >= ix1 && iy2 >= iy1) ? new Box2D(ix1, iy1, ix2, iy2) : Box2D.Empty;
            }

            bool annoAllVisible = AnnotativeScaleContext.ResolveAnnoAllVisible(doc);
            Scale modelAnnoScale = AnnotativeScaleContext.ResolveModelAnnotationScale(doc);
            _activeFieldLayoutName = lay.Name;
            _activeFieldDocument = doc;

            // 1. If PaperSpace layout, first project & clip ModelSpace inside every active Viewport!
            if (lay.IsPaperSpace && doc?.ModelSpace?.Entities != null && doc.ModelSpace.Entities.Count > 0)
            {
                foreach (var ent in lay.Block.Entities)
                {
                    if (!(ent is Viewport vp) || vp.RepresentsPaper || vp.IsInvisible ||
                        vp.Status.HasFlag(ViewportStatusFlags.ViewportOff))
                        continue;
                    if (vp.Status.HasFlag(ViewportStatusFlags.PerspectiveMode))
                        DrawReport.Add(vp, "perspective_view_drawn_as_parallel");
                    if (!Xform2D.TryFromViewport(vp, out Xform2D modelToPaper, out Box2D clipRect))
                        continue;

                    bool hasNonRectClip = TryExtractViewportClipPolygon(vp.Boundary, canvas.CurveTolerance, out var vpClipPoly, out var vpClipPolyBox);
                    Box2D cullBox = hasNonRectClip ? vpClipPolyBox : clipRect;

                    if (viewFilter.IsValid && !cullBox.Intersects(viewFilter))
                        continue;

                    // Intersect viewport clip with zoomed viewFilter so deep-zoom tiles on huge A0 PaperSpace sheets
                    // frustum-cull ModelSpace entities outside the visible sub-window (10x faster!).
                    Box2D effectiveFilter = IntersectFilters(cullBox, viewFilter);
                    if (!effectiveFilter.IsValid)
                        continue;

                    HashSet<string> vpFrozen = null;
                    if (vp.FrozenLayers != null && vp.FrozenLayers.Count > 0)
                    {
                        vpFrozen = new HashSet<string>(
                            vp.FrozenLayers.Where(fl => fl != null).Select(fl => fl.Name),
                            StringComparer.OrdinalIgnoreCase);
                    }
                    if (extraHiddenLayers != null && extraHiddenLayers.Count > 0)
                    {
                        if (vpFrozen == null)
                            vpFrozen = new HashSet<string>(extraHiddenLayers, StringComparer.OrdinalIgnoreCase);
                        else
                            foreach (var hl in extraHiddenLayers) vpFrozen.Add(hl);
                    }

                    // PSLTSCALE 1: dashes seen through a viewport keep their length on paper, whatever its scale is.
                    double vpLtScale = doc.Header.PaperSpaceLineTypeScaling == ACadSharp.Header.SpaceLineTypeScaling.Normal
                        ? globalLtScale / modelToPaper.ScaleApprox
                        : globalLtScale;
                    Scale vpAnnoScale = AnnotativeScaleContext.ResolveViewportAnnotationScale(vp, doc);
                    if (hasNonRectClip)
                        canvas.PushClipPolygon(vpClipPoly);
                    else
                        canvas.PushClipRect(clipRect);
                    try
                    {
                        using (AnnotativeScaleContext.EnterScope(vpAnnoScale, annoAllVisible))
                        {
                            // Badges still need precise projected bounds, but only for the visible candidates.
                            var vpEntities = FilterBlockEntitiesByView(doc.ModelSpace, modelToPaper, effectiveFilter,
                                out bool usedSpatialIndex);

                            DrawEntitySequence(
                                vpEntities,
                                canvas,
                                modelToPaper,
                                null,
                                vpFrozen,
                                effectiveFilter,
                                vpLtScale,
                                highlightHandles,
                                badgesOut,
                                0,
                                ref drawnCount,
                                forcedColor,
                                skipTopLevelFrustumBounds: usedSpatialIndex);
                        }
                    }
                    finally
                    {
                        canvas.PopClip();
                    }

                    // Draw subtle viewport border if its layer is visible & plottable (and not already drawn via vp.Boundary)
                    if (!hasNonRectClip && vp.Layer != null && vp.Layer.PlotFlag && IsLayerVisible(vp.Layer, null))
                    {
                        var vpRing = new[]
                        {
                            new XY(clipRect.MinX, clipRect.MinY),
                            new XY(clipRect.MaxX, clipRect.MinY),
                            new XY(clipRect.MaxX, clipRect.MaxY),
                            new XY(clipRect.MinX, clipRect.MaxY)
                        };
                        canvas.DrawPolyline(vpRing, true, forcedColor ?? new RgbColor(180, 185, 195), 0.13);
                    }
                }
            }

            // 2. Render entities directly in the layout (R-Tree accelerated for large ModelSpace/sheets!)
            using (AnnotativeScaleContext.EnterScope(lay.IsPaperSpace ? null : modelAnnoScale, annoAllVisible))
            {
                var layEntities = FilterBlockEntitiesByView(lay.Block, Xform2D.Identity, viewFilter,
                    out bool layUsedSpatialIndex);

                DrawEntitySequence(
                    layEntities,
                    canvas,
                    Xform2D.Identity,
                    null,
                    extraHiddenLayers,
                    viewFilter,
                    globalLtScale,
                    highlightHandles,
                    badgesOut,
                    0,
                    ref drawnCount,
                    forcedColor,
                    skipTopLevelFrustumBounds: layUsedSpatialIndex);
            }
            }
            finally
            {
                _activeFieldLayoutName = prevActiveLayout;
                _activeFieldDocument = prevActiveDoc;
                if (pushedPlotClip)
                    canvas.PopClip();
            }
        }

        private static IEnumerable<Entity> ApplyDrawOrder(BlockRecord block, IEnumerable<Entity> entities)
        {
            var sortTbl = block?.SortEntitiesTable;
            if (sortTbl == null) return entities;

            Dictionary<Entity, ulong> sortByEntity = null;
            Dictionary<ulong, ulong> sortByHandle = null;
            foreach (var sorter in sortTbl)
            {
                if (sorter?.Entity == null) continue;
                if (sortByEntity == null)
                {
                    sortByEntity = new Dictionary<Entity, ulong>();
                    sortByHandle = new Dictionary<ulong, ulong>();
                }
                sortByEntity[sorter.Entity] = sorter.SortHandle;
                if (sorter.Entity.Handle != 0)
                    sortByHandle[sorter.Entity.Handle] = sorter.SortHandle;
            }
            if (sortByEntity == null || sortByEntity.Count == 0)
                return entities;

            // AutoCAD AcDbSortentsTable rule: entities listed in SortEntitiesTable sort by their
            // assigned SortHandle; unlisted entities fall back to their own Entity.Handle.
            // Use stable ordering by original index on ties so equal handles preserve insertion order.
            var list = entities as IList<Entity> ?? entities.ToList();
            if (list.Count <= 1) return list;

            var keyed = new List<(Entity ent, ulong key, int idx)>(list.Count);
            for (int i = 0; i < list.Count; i++)
            {
                var e = list[i];
                ulong k = 0;
                if (e != null)
                {
                    if (!sortByEntity.TryGetValue(e, out k))
                    {
                        if (e.Handle == 0 || !sortByHandle.TryGetValue(e.Handle, out k))
                            k = e.Handle;
                    }
                }
                keyed.Add((e, k, i));
            }
            keyed.Sort((a, b) =>
            {
                int cmp = a.key.CompareTo(b.key);
                return cmp != 0 ? cmp : a.idx.CompareTo(b.idx);
            });
            var ordered = new List<Entity>(keyed.Count);
            for (int i = 0; i < keyed.Count; i++) ordered.Add(keyed[i].ent);
            return ordered;
        }

        internal static IEnumerable<Entity> FilterBlockEntitiesByView(
            BlockRecord block,
            Xform2D blockToCanvasXf,
            Box2D viewFilter,
            out bool usedSpatialIndex)
        {
            usedSpatialIndex = false;
            if (block?.Entities == null) return Array.Empty<Entity>();
            if (!viewFilter.IsValid || block.Entities.Count < 120)
                return ApplyDrawOrder(block, block.Entities);
            if (!blockToCanvasXf.TryInvert(out Xform2D canvasToBlock))
                return ApplyDrawOrder(block, block.Entities);

            var paddedFilter = viewFilter.Inflate(viewFilter.Width * 0.05, viewFilter.Height * 0.05);
            var localQuery = canvasToBlock.TransformBox(paddedFilter);
            var spIdx = GeometryMath2D.GetOrBuildBlockSpatialIndex(block);
            if (spIdx == null)
                return ApplyDrawOrder(block, block.Entities);

            var visIdxs = spIdx.QueryOrderedIndices(localQuery);
            var filtered = new List<Entity>(visIdxs.Count);
            for (int vi = 0; vi < visIdxs.Count; vi++)
                filtered.Add(spIdx.Entries[visIdxs[vi]].Entity);
            foreach (var ent in block.Entities)
            {
                if (ent is Ray || ent is XLine)
                    filtered.Add(ent);
            }
            usedSpatialIndex = true;
            return ApplyDrawOrder(block, filtered);
        }

        internal static void DrawEntitySequence(
            IEnumerable<Entity> entities,
            ICanvas2D canvas,
            Xform2D xf,
            Layer parentLayer,
            HashSet<string> vpFrozenLayers,
            Box2D viewFilter,
            double globalLtScale,
            HashSet<ulong> highlightHandles,
            List<RenderHandleBadge> badgesOut,
            int depth,
            ref int drawn,
            RgbColor? forcedColor = null,
            double colorFade = 0.0,
            CadDocument hostDocForXref = null,
            string currentXrefName = null,
            string currentHostDir = null,
            bool skipTopLevelFrustumBounds = false,
            BlockStroke? parentStroke = null)
        {
            int entityCap = _activeLimitScope != null ? _activeLimitScope.MaxEntities : 250000;
            if (entities == null) return;
            if (depth > 7 || drawn >= entityCap)
            {
                if (_activeLimitScope != null)
                {
                    _activeLimitScope.LimitReached = true;
                    foreach (var _e in entities)
                    {
                        if (_e != null && !_e.IsInvisible && !(_e is Viewport))
                            _activeLimitScope.SkippedCount++;
                    }
                }
                return;
            }

            string currentLayerTag = null;
            double scaleApprox = xf.ScaleApprox;
            // Bounds are computed for the plan view: they cannot be used to cull a side or isometric view.
            if (xf.IsTilted) skipTopLevelFrustumBounds = true;

            foreach (var ent in entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                if (ent is Viewport) continue;
                if (ent is AttributeDefinition attDef && depth > 0 &&
                    (!attDef.Flags.HasFlag(AttributeFlags.Constant) || attDef.IsInvisible))
                    continue;

                if (drawn >= entityCap)
                {
                    if (_activeLimitScope != null)
                    {
                        _activeLimitScope.LimitReached = true;
                        _activeLimitScope.SkippedCount++;
                    }
                    continue;
                }

                var effLayer = (ent.Layer != null && !ent.Layer.Name.Equals("0", StringComparison.OrdinalIgnoreCase))
                    ? ent.Layer
                    : (parentLayer ?? ent.Layer);

                // Respect host document layer overrides for XRef-dependent layers ("XrefName|LayerName")
                if (!string.IsNullOrEmpty(currentXrefName) && hostDocForXref != null && effLayer != null)
                {
                    var hostOv = XrefResolver.FindHostXrefLayerOverride(hostDocForXref, currentXrefName, effLayer.Name);
                    if (hostOv != null)
                        effLayer = hostOv;
                }

                if (!IsLayerVisible(effLayer, vpFrozenLayers))
                    continue;

                if (!string.IsNullOrEmpty(currentXrefName) && vpFrozenLayers != null)
                {
                    string rawName = effLayer?.Name ?? "0";
                    string fullXrefLayer = rawName.Contains("|") ? rawName : (currentXrefName + "|" + rawName);
                    if (vpFrozenLayers.Contains(fullXrefLayer))
                        continue;
                }

                if (depth == 0)
                {
                    string lName = effLayer?.Name ?? "0";
                    if (lName != currentLayerTag)
                    {
                        canvas.BeginLayer(lName);
                        currentLayerTag = lName;
                    }
                }

                // Fast frustum culling at top level when zooming into a region (skipped when already pre-filtered via R-Tree!)
                Box2D entBounds = Box2D.Empty;
                if (depth == 0 && ((!skipTopLevelFrustumBounds && viewFilter.IsValid) || badgesOut != null))
                {
                    entBounds = GeometryMath2D.ComputeEntityBounds(ent, xf);
                    if (viewFilter.IsValid && !xf.IsTilted && entBounds.IsValid && !entBounds.Intersects(viewFilter, viewFilter.Width * 0.05))
                        continue;
                }

                bool isHighlighted = highlightHandles != null && highlightHandles.Contains(ent.Handle);
                var stroke = new BlockStroke(ent, effLayer, parentStroke, forcedColor, canvas);
                RgbColor col = isHighlighted ? new RgbColor(225, 0, 120) : stroke.Color;

                if (!isHighlighted && colorFade > 0.01)
                {
                    col = ApplyWhiteFade(col, colorFade);
                }

                double lwMm = stroke.WeightMm * (isHighlighted ? 2.2 : 1.0);
                if (colorFade > 0.01) lwMm = Math.Max(0.13, lwMm * 0.78);

                double[] dashWorld = GostStandards.ResolveDashPatternUnits(ent, stroke.LineType, globalLtScale);
                if (dashWorld != null && Math.Abs(scaleApprox - 1.0) > 1e-4)
                {
                    dashWorld = dashWorld.Select(d => d * scaleApprox).ToArray();
                }

                if (badgesOut != null && depth == 0 && ent.Handle != 0 && entBounds.IsValid)
                {
                    badgesOut.Add(new RenderHandleBadge
                    {
                        Handle = DwgHelpers.FormatHandle(ent.Handle),
                        WorldAnchor = entBounds.Center,
                        Highlighted = isHighlighted,
                        WorldBox = entBounds
                    });
                }

                AnnotativeScaleContext.EvaluateEntity(
                    ent,
                    out bool annoVisible,
                    out double annoHeightMul,
                    out Xform2D? annoBlockXf,
                    out XY? annoMTextPos,
                    out double? annoMTextRot);
                if (!annoVisible)
                    continue;

                double prevAnnoH = _activeAnnoHeightMul;
                XY? prevAnnoMtPos = _activeAnnoMTextPos;
                double? prevAnnoMtRot = _activeAnnoMTextRot;
                _activeAnnoHeightMul = annoHeightMul;
                _activeAnnoMTextPos = annoMTextPos;
                _activeAnnoMTextRot = annoMTextRot;
                try
                {
                    DrawSingleEntity(
                        ent, canvas, xf, effLayer, vpFrozenLayers, viewFilter, globalLtScale,
                        highlightHandles, badgesOut, col, lwMm, dashWorld, depth, ref drawn, forcedColor, stroke,
                        colorFade, hostDocForXref, currentXrefName, currentHostDir);
                }
                finally
                {
                    _activeAnnoHeightMul = prevAnnoH;
                    _activeAnnoMTextPos = prevAnnoMtPos;
                    _activeAnnoMTextRot = prevAnnoMtRot;
                }
            }

            if (depth == 0)
                canvas.EndLayer();
        }

        private static RgbColor ApplyWhiteFade(RgbColor c, double fade)
        {
            double f = Math.Max(0.0, Math.Min(0.88, fade));
            byte r = (byte)Math.Round(c.R + (255 - c.R) * f);
            byte g = (byte)Math.Round(c.G + (255 - c.G) * f);
            byte b = (byte)Math.Round(c.B + (255 - c.B) * f);
            return new RgbColor(r, g, b, c.A);
        }

        /// <summary>Clip boundary of an image in drawing units: pixel coordinates counted from the top left corner.</summary>
        private static List<XY> RasterClipPolygon(RasterImage ri, double w, double h)
        {
            var b = ri.ClipBoundaryVertices;
            if (!ri.ClippingState || ri.ClipMode == ClipMode.Inside || b == null || b.Count < 2) return null;
            var px = b.Count > 2 ? b.ToList() : new List<XY>
            {
                b[0], new XY(b[1].X, b[0].Y), b[1], new XY(b[0].X, b[1].Y)
            };
            return px.Select(p =>
            {
                double u = p.X + 0.5, v = h - (p.Y + 0.5);
                return new XY(ri.InsertPoint.X + ri.UVector.X * u + ri.VVector.X * v,
                    ri.InsertPoint.Y + ri.UVector.Y * u + ri.VVector.Y * v);
            }).ToList();
        }

        /// <summary>ATTMODE 0 hides all attributes, 1 hides those with the invisible flag, 2 shows all.</summary>
        private static bool IsAttributeHidden(AttributeBase att, CadDocument doc)
        {
            var mode = doc?.Header?.AttributeVisibility ?? ACadSharp.Header.AttributeVisibilityMode.Normal;
            if (mode == ACadSharp.Header.AttributeVisibilityMode.All) return false;
            return mode == ACadSharp.Header.AttributeVisibilityMode.None || att.Flags.HasFlag(AttributeFlags.Hidden);
        }

        /// <summary>Objects without a printed image, or empty ones: nothing is lost when they are skipped.</summary>
        private static bool IsNonPrintingEntity(Entity ent) =>
            ent is LwPolyline || ent is Polyline2D || ent is Leader || ent is Wipeout || ent is Viewport ||
            ent is AttributeEntity || ent.GetType().Name == "Light";

        private static void DrawStrokedCurve(
            IList<XY> worldPts,
            bool closed,
            Entity ent,
            BlockStroke stroke,
            double globalLtScale,
            double xfScale,
            ICanvas2D canvas,
            RgbColor col,
            double lwMm,
            double[] dashWorld)
        {
            if (ComplexLinetypeRenderer.IsComplex(stroke.LineType))
            {
                ComplexLinetypeRenderer.DrawComplexPolyline(
                    worldPts, closed, stroke.LineType, ent?.LineTypeScale ?? 1.0, globalLtScale, xfScale, canvas, col, lwMm, dashWorld);
                return;
            }
            canvas.DrawPolyline(worldPts, closed, col, lwMm, dashWorld);
        }

        private static void DrawSingleEntity(
            Entity ent,
            ICanvas2D canvas,
            Xform2D xf,
            Layer effLayer,
            HashSet<string> vpFrozenLayers,
            Box2D viewFilter,
            double globalLtScale,
            HashSet<ulong> highlightHandles,
            List<RenderHandleBadge> badgesOut,
            RgbColor col,
            double lwMm,
            double[] dashWorld,
            int depth,
            ref int drawn,
            RgbColor? forcedColor,
            BlockStroke stroke,
            double colorFade = 0.0,
            CadDocument hostDocForXref = null,
            string currentXrefName = null,
            string currentHostDir = null)
        {
            xf = Xform2D.ForEntityPlane(ent, xf);
            double scaleApprox = xf.ScaleApprox;
            double curveTol = CurveFlattening.Local(canvas.CurveTolerance, xf);
            int drawnBefore = drawn;

            if (ent is Line ln)
            {
                var pts = new[]
                {
                    xf.Apply(ln.StartPoint),
                    xf.Apply(ln.EndPoint)
                };
                DrawStrokedCurve(pts, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                drawn++;
            }
            else if (ent is LwPolyline || ent is Polyline2D)
            {
                var verts = PolylineVertices(ent, out bool closed);
                if (verts.Count >= 2)
                {
                    double widest = verts.Max(v => Math.Max(v.StartWidth, v.EndWidth)) * scaleApprox / canvas.UnitsPerMm;
                    if (widest > Math.Max(lwMm, 0.05) && !ComplexLinetypeRenderer.IsComplex(stroke.LineType))
                        DrawWidePolyline(verts, closed, canvas, xf, col, lwMm, dashWorld);
                    else
                    {
                        var worldPts = new List<XY>(verts.Count * 2) { xf.Apply(verts[0].P) };
                        for (int i = 0; i < (closed ? verts.Count : verts.Count - 1); i++)
                        {
                            var sub = CurveFlattening.Bulge(verts[i].P, verts[(i + 1) % verts.Count].P, verts[i].Bulge, curveTol);
                            for (int k = 1; k < sub.Count; k++) worldPts.Add(xf.Apply(sub[k]));
                        }
                        DrawStrokedCurve(worldPts, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    }
                    drawn++;
                }
            }
            else if (ent is Polyline3D p3 && p3.Vertices != null)
            {
                var pts = p3.Vertices.Select(v => xf.Apply(v.Location)).ToList();
                if (pts.Count >= 2)
                {
                    DrawStrokedCurve(pts, p3.IsClosed, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    drawn++;
                }
            }
            else if (ent is Arc arc)
            {
                double pxPerLocal = (canvas is SkiaCanvas skA ? skA.PixelsPerWorldUnit : 0.0) * scaleApprox;
                double rPx = pxPerLocal > 0 ? arc.Radius * pxPerLocal : 100.0;
                if (pxPerLocal > 0 && rPx < 0.65)
                {
                    var p0 = xf.Apply(arc.Center.X + arc.Radius * Math.Cos(arc.StartAngle),
                                      arc.Center.Y + arc.Radius * Math.Sin(arc.StartAngle));
                    var p1 = xf.Apply(arc.Center.X + arc.Radius * Math.Cos(arc.EndAngle),
                                      arc.Center.Y + arc.Radius * Math.Sin(arc.EndAngle));
                    DrawStrokedCurve(new[] { p0, p1 }, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                }
                else
                {
                    var sampled = CurveFlattening.Arc(new XY(arc.Center.X, arc.Center.Y), arc.Radius, arc.StartAngle, arc.EndAngle, true, curveTol);
                    var pts = new XY[sampled.Count];
                    for (int i = 0; i < sampled.Count; i++) pts[i] = xf.Apply(sampled[i]);
                    DrawStrokedCurve(pts, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                }
                drawn++;
            }
            else if (ent is Circle cir)
            {
                double pxPerLocal = (canvas is SkiaCanvas skC ? skC.PixelsPerWorldUnit : 0.0) * scaleApprox;
                double rPx = pxPerLocal > 0 ? cir.Radius * pxPerLocal : 100.0;
                if (pxPerLocal > 0 && rPx < 0.65)
                {
                    var p0 = xf.Apply(cir.Center.X - cir.Radius, cir.Center.Y);
                    var p1 = xf.Apply(cir.Center.X + cir.Radius, cir.Center.Y);
                    DrawStrokedCurve(new[] { p0, p1 }, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                }
                else
                {
                    var sampled = CurveFlattening.Sweep(new XY(cir.Center.X, cir.Center.Y), cir.Radius, 0, 2.0 * Math.PI, curveTol);
                    var pts = new XY[sampled.Count];
                    for (int i = 0; i < sampled.Count; i++) pts[i] = xf.Apply(sampled[i]);
                    DrawStrokedCurve(pts, true, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                }
                drawn++;
            }
            else if (ent is Ellipse el)
            {
                double pxPerLocal = (canvas is SkiaCanvas skE ? skE.PixelsPerWorldUnit : 0.0) * scaleApprox;
                double rMaj = Math.Sqrt(el.MajorAxisEndPoint.X * el.MajorAxisEndPoint.X + el.MajorAxisEndPoint.Y * el.MajorAxisEndPoint.Y);
                double rPx = pxPerLocal > 0 ? rMaj * pxPerLocal : 100.0;
                if (pxPerLocal > 0 && rPx < 0.65)
                {
                    var p0 = xf.Apply(el.Center.X - el.MajorAxisEndPoint.X, el.Center.Y - el.MajorAxisEndPoint.Y);
                    var p1 = xf.Apply(el.Center.X + el.MajorAxisEndPoint.X, el.Center.Y + el.MajorAxisEndPoint.Y);
                    DrawStrokedCurve(new[] { p0, p1 }, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    drawn++;
                }
                else
                {
                    var pts = CurveFlattening.Ellipse(el, xf, canvas.CurveTolerance);
                    DrawStrokedCurve(pts, el.IsFullEllipse, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    drawn++;
                }
            }
            else if (ent is Spline spl3 && xf.IsTilted)
            {
                // Projection is affine, so the projected curve is the spline of the projected points.
                var flat = (Spline)spl3.Clone();
                XYZ Flat(XYZ p) { var q = xf.Apply(p); return new XYZ(q.X, q.Y, 0); }
                for (int i = 0; i < flat.ControlPoints.Count; i++) flat.ControlPoints[i] = Flat(spl3.ControlPoints[i]);
                for (int i = 0; i < flat.FitPoints.Count; i++) flat.FitPoints[i] = Flat(spl3.FitPoints[i]);
                var pts = CurveFlattening.Spline(flat, canvas.CurveTolerance);
                if (pts != null && pts.Count >= 2)
                {
                    DrawStrokedCurve(pts, spl3.IsClosed, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    drawn++;
                }
            }
            else if (ent is Spline spl)
            {
                double pxPerLocal = (canvas is SkiaCanvas skS ? skS.PixelsPerWorldUnit : 0.0) * scaleApprox;
                double spanPx = 200.0;
                if (pxPerLocal > 0 && spl.ControlPoints != null && spl.ControlPoints.Count >= 2)
                {
                    double minX = double.PositiveInfinity, maxX = double.NegativeInfinity;
                    double minY = double.PositiveInfinity, maxY = double.NegativeInfinity;
                    foreach (var cp in spl.ControlPoints)
                    {
                        if (cp.X < minX) minX = cp.X;
                        if (cp.X > maxX) maxX = cp.X;
                        if (cp.Y < minY) minY = cp.Y;
                        if (cp.Y > maxY) maxY = cp.Y;
                    }
                    spanPx = Math.Max(maxX - minX, maxY - minY) * pxPerLocal;
                }

                if (pxPerLocal > 0 && spanPx < 2.2 && spl.ControlPoints != null && spl.ControlPoints.Count >= 2)
                {
                    var first = spl.ControlPoints[0];
                    var last = spl.ControlPoints[spl.ControlPoints.Count - 1];
                    DrawStrokedCurve(new[] { xf.Apply(first.X, first.Y), xf.Apply(last.X, last.Y) }, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                    drawn++;
                }
                else
                {
                    XY[] cachedLocal = GetOrSampleSpline(spl, curveTol);
                    if (cachedLocal != null && cachedLocal.Length >= 2)
                    {
                        var pts = new XY[cachedLocal.Length];
                        for (int i = 0; i < cachedLocal.Length; i++) pts[i] = xf.Apply(cachedLocal[i]);
                        DrawStrokedCurve(pts, spl.IsClosed, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                        drawn++;
                    }
                }
            }
            else if (ent is Solid sol)
            {
                // Note: DXF SOLID vertex order is 1 - 2 - 4 - 3 (bow-tie swap on 3 & 4!)
                var ring = new List<XY>
                {
                    xf.Apply(sol.FirstCorner.X, sol.FirstCorner.Y),
                    xf.Apply(sol.SecondCorner.X, sol.SecondCorner.Y),
                    xf.Apply(sol.FourthCorner.X, sol.FourthCorner.Y),
                    xf.Apply(sol.ThirdCorner.X, sol.ThirdCorner.Y)
                };
                canvas.FillPolygon(ring, null, col);
                drawn++;
            }
            else if (ent is Wipeout wo && wo.ClipBoundaryVertices != null && wo.ClipBoundaryVertices.Count >= 3)
            {
                var ring = new List<XY>(wo.ClipBoundaryVertices.Count);
                double ux = wo.UVector.X, uy = wo.UVector.Y;
                double vx = wo.VVector.X, vy = wo.VVector.Y;
                foreach (var cv in wo.ClipBoundaryVertices)
                {
                    // AutoCAD Wipeout clip coordinates are top-down in [-0.5 .. +0.5]: X left-to-right, Y top-to-bottom
                    double px = wo.InsertPoint.X + (cv.X + 0.5) * ux + (0.5 - cv.Y) * vx;
                    double py = wo.InsertPoint.Y + (cv.X + 0.5) * uy + (0.5 - cv.Y) * vy;
                    ring.Add(xf.Apply(px, py));
                }
                canvas.FillPolygon(ring, null, RgbColor.White);
                drawn++;
            }
            else if (ent is Hatch hatch)
            {
                DrawHatchEntity(hatch, canvas, xf, col, lwMm, viewFilter, ref drawn);
            }
            else if (ent is TextEntity te)
            {
                // An attribute definition that is not part of a block shows its tag, not the default value.
                string fieldVal = depth == 0 && te is AttributeDefinition looseDef && !string.IsNullOrEmpty(looseDef.Tag)
                    ? looseDef.Tag
                    : DwgFieldEvaluator.ResolveEntityText(te, te.Value, _activeFieldDocument ?? te.Document, _activeFieldLayoutName);
                string decoded = DwgHelpers.DecodeAutoCadControlCodes(fieldVal);
                if (string.IsNullOrWhiteSpace(decoded))
                    return;
                TextMetrics.ResolveTextEntityPlacement(
                    te, xf,
                    out XY worldAnchor, out AttachmentPointType att,
                    out double worldCapH, out double worldWf, out double worldRot,
                    out var textStyle);
                double annoMul = _activeAnnoHeightMul > 1e-6 ? _activeAnnoHeightMul : 1.0;
                worldCapH *= annoMul;
                // Clip-cull text outside active Viewport / XCLIP bounds even at depth > 0 so PDF/SVG text layers stay clean!
                if (viewFilter.IsValid)
                {
                    var teFont = TrueTypeFontData.ResolveFont(
                        textStyle.FontFamily, textStyle.FontFilename,
                        textStyle.Bold, textStyle.Italic, out _, decoded);
                    var tb = TextMetrics.ComputeTextObb(
                        decoded, worldAnchor, worldCapH, worldWf, worldRot, att,
                        0.0, teFont, TextMetrics.DefaultLineSpacing).ToAabb();
                    if (tb.IsValid && !tb.Intersects(viewFilter, Math.Max(worldCapH, 2.0)))
                        return;
                }
                canvas.DrawText(
                    decoded,
                    worldAnchor,
                    worldCapH,
                    worldRot,
                    col,
                    att,
                    worldWf,
                    false,
                    textStyle);
                DrawTextOverUnderline(canvas, fieldVal, worldAnchor, worldCapH, worldWf, worldRot, att, textStyle, col);
                drawn++;
            }
            else if (ent is MText mt)
            {
                double annoMul = _activeAnnoHeightMul > 1e-6 ? _activeAnnoHeightMul : 1.0;
                string fieldVal = DwgFieldEvaluator.ResolveEntityText(mt, mt.Value, _activeFieldDocument ?? mt.Document, _activeFieldLayoutName);
                bool fieldChanged = !string.Equals(fieldVal, mt.Value ?? "", StringComparison.Ordinal);
                MText effMt = mt;
                if (fieldChanged || Math.Abs(annoMul - 1.0) > 1e-3 || _activeAnnoMTextPos.HasValue || _activeAnnoMTextRot.HasValue)
                {
                    double effRot = _activeAnnoMTextRot ?? mt.Rotation;
                    effMt = new MText
                    {
                        Value = fieldVal,
                        Height = mt.Height * annoMul,
                        RectangleWidth = mt.RectangleWidth * annoMul,
                        AttachmentPoint = mt.AttachmentPoint,
                        InsertPoint = _activeAnnoMTextPos.HasValue
                            ? new XYZ(_activeAnnoMTextPos.Value.X, _activeAnnoMTextPos.Value.Y, mt.InsertPoint.Z)
                            : mt.InsertPoint,
                        AlignmentPoint = new XYZ(Math.Cos(effRot), Math.Sin(effRot), 0.0),
                        BackgroundFillFlags = mt.BackgroundFillFlags,
                        BackgroundColor = mt.BackgroundColor,
                        BackgroundScale = mt.BackgroundScale,
                        HorizontalWidth = mt.HorizontalWidth * annoMul,
                        VerticalHeight = mt.VerticalHeight * annoMul,
                        RectangleHeight = mt.RectangleHeight,
                        LineSpacing = mt.LineSpacing
                    };
                    if (mt.Style != null) effMt.Style = mt.Style;
                }
                if (MTextRichRenderer.NeedsRichRenderer(effMt))
                {
                    var mtLayerCol = ResolveLayerColor(effLayer, forcedColor, canvas);
                    if (colorFade > 0.01) mtLayerCol = ApplyWhiteFade(mtLayerCol, colorFade);
                    MTextRichRenderer.DrawRichMText(effMt, null, canvas, xf, col, _monochromePlotActive, viewFilter, ref drawn, null, 0.0, mtLayerCol);
                    return;
                }
                string plain = fieldChanged ? DwgHelpers.CleanMText(fieldVal) : DwgHelpers.GetMTextPlain(effMt);
                if (!string.IsNullOrWhiteSpace(plain))
                {
                    bool hasMask = effMt.BackgroundFillFlags != BackgroundFillFlags.None;
                    TextMetrics.ExtractMTextFormatting(
                        effMt, out var mtStyle, out double mtEffH, out double mtWf, out double mtWrapW);
                    var mtFont = TrueTypeFontData.ResolveFont(
                        mtStyle.FontFamily, mtStyle.FontFilename,
                        mtStyle.Bold, mtStyle.Italic, out _, plain);
                    mtWf = FitWidthFactorIfAutoCadSingleLine(plain, effMt, mtEffH, mtWrapW, mtWf, mtFont, mtStyle);
                    string wrapped = WrapTextIfNeeded(plain, mtEffH, mtWrapW, mtWf, mtFont, mtStyle);

                    double sx = Math.Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);
                    double sy = Math.Sqrt(xf.M12 * xf.M12 + xf.M22 * xf.M22);
                    if (sx < 1e-9) sx = scaleApprox;
                    if (sy < 1e-9) sy = scaleApprox;
                    double aspect = sy > 1e-9 ? (sx / sy) : 1.0;

                    var mtPos = xf.Apply(effMt.InsertPoint.X, effMt.InsertPoint.Y);
                    double mtH = mtEffH * sy;
                    double mtWorldWf = mtWf * aspect;
                    if (viewFilter.IsValid)
                    {
                        var mb = TextMetrics.ComputeTextObb(
                            wrapped, mtPos, mtH, mtWorldWf, xf.ApplyAngle(effMt.Rotation),
                            effMt.AttachmentPoint, mtWrapW * sx, mtFont, mtStyle.LineSpacingFactor).ToAabb();
                        if (mb.IsValid && !mb.Intersects(viewFilter, Math.Max(mtH, 2.0)))
                            return;
                    }
                    canvas.DrawText(
                        wrapped,
                        mtPos,
                        mtH,
                        xf.ApplyAngle(effMt.Rotation),
                        col,
                        effMt.AttachmentPoint,
                        mtWorldWf,
                        hasMask,
                        mtStyle);
                    drawn++;
                }
            }
            else if (ent is Leader ldr && ldr.Vertices != null && ldr.Vertices.Count >= 2)
            {
                var pts = ldr.Vertices.Select(v => xf.Apply(v)).ToList();
                canvas.DrawPolyline(pts, false, col, Math.Min(0.22, lwMm));
                if (ldr.ArrowHeadEnabled)
                    DrawArrowHead(canvas, pts[0], pts[1], (ldr.Style?.ArrowSize ?? 2.5) * (ldr.Style?.ScaleFactor ?? 1.0) * scaleApprox, col);
                drawn++;
            }
            else if (ent is MultiLeader ml && ml.ContextData != null)
            {
                DrawMultiLeaderEntity(
                    ml, canvas, xf, effLayer, vpFrozenLayers, viewFilter, globalLtScale,
                    col, lwMm, depth, forcedColor, colorFade, hostDocForXref, currentXrefName, currentHostDir, ref drawn, stroke);
            }
            else if (ent is Dimension dim)
            {
                DrawDimensionEntity(dim, canvas, xf, effLayer, vpFrozenLayers, viewFilter, globalLtScale, highlightHandles, badgesOut, col, lwMm, depth, ref drawn, forcedColor, stroke);
            }
            else if (ent is TableEntity tbl)
            {
                DrawTableEntity(tbl, canvas, xf, effLayer, vpFrozenLayers, viewFilter, globalLtScale, highlightHandles, badgesOut, col, depth, ref drawn, forcedColor, stroke);
            }
            else if (ent is Insert ins)
            {
                var grid = new InsertGrid(ins);
                var localBounds = Box2D.Empty;
                if ((grid.Rows > 1 || grid.Columns > 1) && viewFilter.IsValid &&
                    ins.Block != null && !XrefResolver.IsXrefBlock(ins.Block))
                    localBounds = GeometryMath2D.GetCachedBlockLocalBounds(ins.Block, depth + 1);
                var range = grid.VisibleRange(xf, viewFilter, localBounds);
                for (int r = range.firstRow; r < range.endRow; r++)
                {
                    for (int c = range.firstColumn; c < range.endColumn; c++)
                    {
                        var cellParent = grid.CellParent(xf, r, c);
                        var combinedXf = Xform2D.Multiply(cellParent, grid.First);

                        bool hasClip = XrefResolver.TryGetXClipWorldPolygon(ins, cellParent, out var clipPoly, out var clipBox);
                        if (hasClip)
                            canvas.PushClipPolygon(clipPoly);

                        try
                        {
                            if (XrefResolver.IsXrefBlock(ins.Block))
                            {
                                var ctx = XrefResolver.ActiveContext;
                                string hostDir = !string.IsNullOrEmpty(currentHostDir)
                                    ? currentHostDir
                                    : (!string.IsNullOrEmpty(ctx?.HostFilePath) ? Path.GetDirectoryName(ctx.HostFilePath) : "");
                                var rec = ctx?.Resolve(ins.Block, hostDocForXref ?? ins.Document, hostDir, depth);
                                if (rec != null && rec.Status == "resolved" && rec.Document?.ModelSpace?.Entities != null &&
                                    ctx.TryEnterFile(rec.ResolvedPath))
                                {
                                    try
                                    {
                                        double xFade = forcedColor.HasValue ? 0.0 : Math.Max(colorFade, ctx.DefaultFade);
                                        string nextDir = Path.GetDirectoryName(rec.ResolvedPath);
                                        Box2D childFilter = viewFilter;
                                        if (hasClip)
                                        {
                                            if (viewFilter.IsValid)
                                            {
                                                double ix1 = Math.Max(clipBox.MinX, viewFilter.MinX), iy1 = Math.Max(clipBox.MinY, viewFilter.MinY);
                                                double ix2 = Math.Min(clipBox.MaxX, viewFilter.MaxX), iy2 = Math.Min(clipBox.MaxY, viewFilter.MaxY);
                                                childFilter = (ix2 >= ix1 && iy2 >= iy1) ? new Box2D(ix1, iy1, ix2, iy2) : Box2D.Empty;
                                            }
                                            else childFilter = clipBox;
                                        }
                                        if (!hasClip || childFilter.IsValid)
                                        {
                                            var xrefXf = XrefResolver.ApplyUnitScale(combinedXf, rec.AppliedUnitScale);
                                            var xEnts = FilterBlockEntitiesByView(rec.Document.ModelSpace, xrefXf, childFilter, out bool xUsedIdx);
                                            DrawEntitySequence(
                                                xEnts, canvas, xrefXf, effLayer, vpFrozenLayers,
                                                childFilter,
                                                Math.Max(1e-6, rec.Document.Header.LineTypeScale),
                                                null, null, depth + 1, ref drawn, forcedColor,
                                                xFade, hostDocForXref ?? ins.Document, rec.BlockName, nextDir,
                                                skipTopLevelFrustumBounds: xUsedIdx, parentStroke: stroke);
                                        }
                                    }
                                    finally
                                    {
                                        ctx.ExitFile(rec.ResolvedPath);
                                    }
                                }
                            }
                            else if (ins.Block?.Entities != null && ins.Block.Entities.Count > 0)
                            {
                                Box2D childFilter = viewFilter;
                                if (hasClip)
                                {
                                    if (viewFilter.IsValid)
                                    {
                                        double ix1 = Math.Max(clipBox.MinX, viewFilter.MinX), iy1 = Math.Max(clipBox.MinY, viewFilter.MinY);
                                        double ix2 = Math.Min(clipBox.MaxX, viewFilter.MaxX), iy2 = Math.Min(clipBox.MaxY, viewFilter.MaxY);
                                        childFilter = (ix2 >= ix1 && iy2 >= iy1) ? new Box2D(ix1, iy1, ix2, iy2) : Box2D.Empty;
                                    }
                                    else childFilter = clipBox;
                                }
                                if (!hasClip || childFilter.IsValid)
                                {
                                    // R-Tree spatial culling inside massive blocks (e.g. A$C... paste-as-block with 15,000+ entities!)
                                    var blkEnts = FilterBlockEntitiesByView(ins.Block, combinedXf, childFilter, out bool blkUsedIdx);
                                    if (ins.Attributes != null && ins.Attributes.Count > 0)
                                    {
                                        HashSet<string> instAttTags = null;
                                        foreach (var a in ins.Attributes)
                                        {
                                            if (a != null && !string.IsNullOrEmpty(a.Tag))
                                            {
                                                if (instAttTags == null) instAttTags = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                                                instAttTags.Add(a.Tag);
                                            }
                                        }
                                        if (instAttTags != null)
                                            blkEnts = blkEnts.Where(e => !(e is AttributeDefinition ad && !string.IsNullOrEmpty(ad.Tag) && instAttTags.Contains(ad.Tag)));
                                    }
                                    DrawEntitySequence(
                                        blkEnts, canvas, combinedXf, effLayer, vpFrozenLayers,
                                        childFilter, globalLtScale, highlightHandles, null,
                                        depth + 1, ref drawn, forcedColor,
                                        colorFade, hostDocForXref, currentXrefName, currentHostDir,
                                        skipTopLevelFrustumBounds: blkUsedIdx, parentStroke: stroke);
                                }
                            }
                        }
                        finally
                        {
                            if (hasClip)
                                canvas.PopClip();
                        }

                        if (hasClip && (ins.SpatialFilter?.DisplayBoundary ?? false))
                        {
                            canvas.DrawPolyline(clipPoly, true, new RgbColor(130, 145, 165), 0.13);
                        }
                    }
                }

                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att == null || att.IsInvisible || IsAttributeHidden(att, _activeFieldDocument ?? ins.Document))
                            continue;
                        string attMTextPlain = att.MText != null ? DwgHelpers.GetMTextPlain(att.MText) : "";
                        bool useMText = !string.IsNullOrWhiteSpace(attMTextPlain);
                        if (!useMText && string.IsNullOrWhiteSpace(att.Value))
                            continue;
                        bool attHighlighted = highlightHandles != null && highlightHandles.Contains(att.Handle);
                        var attLayer = att.Layer == null || att.Layer.Name == "0" ? effLayer : att.Layer;
                        if (!IsLayerVisible(attLayer, vpFrozenLayers)) continue;
                        var attCol = attHighlighted ? new RgbColor(225, 0, 120)
                            : ResolveEntityColor(att, attLayer, forcedColor, stroke.Color, canvas);
                        if (!attHighlighted && colorFade > 0.01)
                            attCol = ApplyWhiteFade(attCol, colorFade);

                        if (useMText)
                        {
                            var amt = att.MText;
                            double? attWfHint = att.WidthFactor > 0.05 ? att.WidthFactor : (double?)null;
                            if (MTextRichRenderer.NeedsRichRenderer(amt))
                            {
                                var attLayerCol = attHighlighted ? attCol : ResolveLayerColor(attLayer, forcedColor, canvas);
                                if (!attHighlighted && colorFade > 0.01) attLayerCol = ApplyWhiteFade(attLayerCol, colorFade);
                                MTextRichRenderer.DrawRichMText(amt, att.Style, canvas, xf, attCol, _monochromePlotActive, viewFilter, ref drawn, attWfHint, 0.0, attLayerCol);
                                continue;
                            }
                            TextMetrics.ExtractMTextFormatting(
                                amt, out var amtStyle, out double amtEffH, out double amtWf, out double amtWrapW, attWfHint);
                            if (amt.Style == null && att.Style != null)
                                amtStyle = TextMetrics.ResolveCadTextStyle(att.Style, amt.Value, att.ObliqueAngle);
                            if (amt.Height <= 1e-4 && att.Height > 1e-4)
                                amtEffH = att.Height;
                            var amtFont = TrueTypeFontData.ResolveFont(
                                amtStyle.FontFamily, amtStyle.FontFilename,
                                amtStyle.Bold, amtStyle.Italic, out _, attMTextPlain);
                            amtWf = FitWidthFactorIfAutoCadSingleLine(attMTextPlain, amt, amtEffH, amtWrapW, amtWf, amtFont, amtStyle);
                            string wrappedAtt = WrapTextIfNeeded(attMTextPlain, amtEffH, amtWrapW, amtWf, amtFont, amtStyle);

                            double sx = Math.Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);
                            double sy = Math.Sqrt(xf.M12 * xf.M12 + xf.M22 * xf.M22);
                            if (sx < 1e-9) sx = scaleApprox;
                            if (sy < 1e-9) sy = scaleApprox;
                            double aspect = sy > 1e-9 ? (sx / sy) : 1.0;

                            bool hasMtPt = Math.Abs(amt.InsertPoint.X) > 1e-6 || Math.Abs(amt.InsertPoint.Y) > 1e-6;
                            var basePt = hasMtPt ? amt.InsertPoint : att.InsertPoint;
                            var amtPos = xf.Apply(basePt.X, basePt.Y);
                            double amtH = amtEffH * sy;
                            double amtWorldWf = amtWf * aspect;
                            double amtRot = Math.Abs(amt.Rotation) > 1e-6 ? amt.Rotation : att.Rotation;
                            bool hasMask = amt.BackgroundFillFlags != BackgroundFillFlags.None;

                            if (viewFilter.IsValid)
                            {
                                var mb = TextMetrics.ComputeTextObb(
                                    wrappedAtt, amtPos, amtH, amtWorldWf, xf.ApplyAngle(amtRot),
                                    amt.AttachmentPoint, amtWrapW * sx, amtFont, amtStyle.LineSpacingFactor).ToAabb();
                                if (mb.IsValid && !mb.Intersects(viewFilter, Math.Max(amtH, 2.0)))
                                    continue;
                            }

                            canvas.DrawText(
                                wrappedAtt,
                                amtPos,
                                amtH,
                                xf.ApplyAngle(amtRot),
                                attCol,
                                amt.AttachmentPoint,
                                amtWorldWf,
                                hasMask,
                                amtStyle);
                            drawn++;
                        }
                        else
                        {
                            TextMetrics.ResolveTextEntityPlacement(
                                att, Xform2D.ForEntityPlane(att, xf),
                                out XY attWorldAnchor, out AttachmentPointType attAlign,
                                out double attWorldH, out double attWorldWf, out double attWorldRot,
                                out var attStyle);

                            string attFieldVal = DwgFieldEvaluator.ResolveEntityText(att, att.Value, _activeFieldDocument ?? att.Document, _activeFieldLayoutName);
                            string attDecoded = DwgHelpers.DecodeAutoCadControlCodes(attFieldVal);
                            if (viewFilter.IsValid)
                            {
                                var attFont = TrueTypeFontData.ResolveFont(
                                    attStyle.FontFamily, attStyle.FontFilename,
                                    attStyle.Bold, attStyle.Italic, out _, attDecoded);
                                var ab = TextMetrics.ComputeTextObb(
                                    attDecoded, attWorldAnchor, attWorldH, attWorldWf, attWorldRot, attAlign,
                                    0.0, attFont, TextMetrics.DefaultLineSpacing).ToAabb();
                                if (ab.IsValid && !ab.Intersects(viewFilter, Math.Max(attWorldH, 2.0)))
                                    continue;
                            }

                            canvas.DrawText(
                                attDecoded,
                                attWorldAnchor,
                                attWorldH,
                                attWorldRot,
                                attCol,
                                attAlign,
                                attWorldWf,
                                false,
                                attStyle);
                            DrawTextOverUnderline(canvas, attFieldVal, attWorldAnchor, attWorldH, attWorldWf, attWorldRot, attAlign, attStyle, attCol);
                            drawn++;
                        }
                    }
                }
            }
            else if (ent is RasterImage ri)
            {
                if (ri.ShowImage && ri.Definition != null)
                {
                    var ctx = XrefResolver.ActiveContext;
                    string hostDir = !string.IsNullOrEmpty(currentHostDir)
                        ? currentHostDir
                        : (!string.IsNullOrEmpty(ctx?.HostFilePath) ? Path.GetDirectoryName(ctx.HostFilePath) : "");
                    string imgFile = ctx != null
                        ? ctx.LocateExternalFile(ri.Definition.Name, ri.Definition.FileName, hostDir)
                        : ri.Definition.FileName;
                    if (!string.IsNullOrEmpty(imgFile) && File.Exists(imgFile))
                    {
                        var p0 = new XY(ri.InsertPoint.X, ri.InsertPoint.Y);
                        double w = Math.Max(1.0, ri.Size.X);
                        double h = Math.Max(1.0, ri.Size.Y);
                        var pTL = new XY(p0.X + ri.VVector.X * h, p0.Y + ri.VVector.Y * h);
                        var pTR = new XY(pTL.X + ri.UVector.X * w, pTL.Y + ri.UVector.Y * w);
                        double rFade = Math.Max(colorFade, Math.Min(0.85, ri.Fade / 100.0));
                        var clip = RasterClipPolygon(ri, w, h);
                        if (clip != null) canvas.PushClipPolygon(clip.Select(p => xf.Apply(p)).ToList());
                        try { canvas.DrawRasterImage(imgFile, xf.Apply(p0), xf.Apply(pTL), xf.Apply(pTR), rFade); }
                        finally { if (clip != null) canvas.PopClip(); }
                        if (ri.ClippingState && ri.ClipMode == ClipMode.Inside)
                            DrawReport.Add(ent, "inverted_image_clip_not_applied");
                        drawn++;
                    }
                    else DrawReport.Add(ent, "image_file_not_found");
                }
            }
            else if (ent is MLine mline)
            {
                DrawMLineEntity(mline, canvas, xf, effLayer, col, lwMm, dashWorld, globalLtScale, scaleApprox, ref drawn);
            }
            else if (ent is Point ptEnt)
            {
                DrawPointEntity(ptEnt, effLayer, canvas, xf, col, lwMm, viewFilter, scaleApprox, ref drawn);
            }
            else if (ent is Tolerance tolEnt)
            {
                DrawToleranceEntity(tolEnt, canvas, xf, col, lwMm, scaleApprox, ref drawn);
            }
            else if (ent is Shape shpEnt)
            {
                DrawShapeEntity(shpEnt, canvas, xf, col, lwMm, scaleApprox, ref drawn);
            }
            else if (ent is Ray rayEnt)
            {
                DrawInfiniteLineEntity(rayEnt.StartPoint, rayEnt.Direction, true, ent, stroke, globalLtScale, scaleApprox, canvas, xf, col, lwMm, dashWorld, viewFilter, ref drawn);
            }
            else if (ent is XLine xlineEnt)
            {
                DrawInfiniteLineEntity(xlineEnt.FirstPoint, xlineEnt.Direction, false, ent, stroke, globalLtScale, scaleApprox, canvas, xf, col, lwMm, dashWorld, viewFilter, ref drawn);
            }
            else if (ent is PdfUnderlay pdfEnt)
            {
                DrawPdfUnderlayEntity(pdfEnt, canvas, xf, col, lwMm, colorFade, currentHostDir, ref drawn);
            }
            else if (ent is Ole2Frame oleEnt)
            {
                DrawOle2FrameEntity(oleEnt, canvas, xf, col, lwMm, colorFade, ref drawn);
            }
            else if (ent is Face3D face3d)
            {
                DrawFace3DEntity(face3d, canvas, xf, col, lwMm, dashWorld, ref drawn);
            }
            else if (ent is PolyfaceMesh pfm)
            {
                DrawPolyfaceMeshEntity(pfm, canvas, xf, col, lwMm, dashWorld, ref drawn);
            }
            else if (ent is PolygonMesh pgm)
            {
                DrawPolygonMeshEntity(pgm, canvas, xf, col, lwMm, dashWorld, ref drawn);
            }
            else if (ent is Mesh meshEnt)
            {
                DrawMeshEntity(meshEnt, canvas, xf, col, lwMm, dashWorld, ref drawn);
            }
            else if (ent is ModelerGeometry body)
            {
                var wf = AcisWireframe.Get(body, curveTol);
                foreach (var line in wf.Lines)
                    DrawStrokedCurve(line.Select(p => xf.Apply(p)).ToList(), false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                if (wf.HasData) drawn++;
                else if (ent.HasProxyGeometries && ent.ProxyGeometries != null)
                    DrawProxyGraphics(ent, canvas, xf, col, lwMm, viewFilter, ref drawn);
                if (drawn == drawnBefore) DrawReport.Add(ent, "no_readable_geometry");
                else if (wf.SkippedEdges > 0) DrawReport.Add(ent, "some_edges_not_readable");
                else if (wf.HasCurvedFaces && (body.Wires == null || body.Wires.Count == 0))
                    DrawReport.Add(ent, "outline_of_curved_faces_not_drawn");
            }
            else if (ent.HasProxyGeometries && ent.ProxyGeometries != null)
            {
                DrawProxyGraphics(ent, canvas, xf, col, lwMm, viewFilter, ref drawn);
                if (drawn == drawnBefore) DrawReport.Add(ent, "proxy_graphics_not_drawn");
            }
            else if (!IsNonPrintingEntity(ent))
            {
                DrawReport.Add(ent, "entity_type_not_supported");
            }
        }

        private struct WideVertex
        {
            public XY P;
            public double Bulge, StartWidth, EndWidth;
        }

        /// <summary>Vertices that form the curve, with their own widths or the common one when none is set.</summary>
        private static List<WideVertex> PolylineVertices(Entity ent, out bool closed)
        {
            List<WideVertex> res;
            double w0, w1;
            if (ent is LwPolyline lwp)
            {
                closed = lwp.IsClosed;
                w0 = w1 = lwp.ConstantWidth;
                res = lwp.Vertices.Select(v => new WideVertex { P = v.Location, Bulge = v.Bulge, StartWidth = v.StartWidth, EndWidth = v.EndWidth }).ToList();
            }
            else
            {
                var p2 = (Polyline2D)ent;
                closed = p2.IsClosed;
                w0 = p2.StartWidth;
                w1 = p2.EndWidth;
                // The control frame of a splined polyline is stored among the vertices but is not part of the curve.
                res = p2.Vertices.Where(v => (v.Flags & VertexFlags.SplineFrameControlPoint) == 0)
                    .Select(v => new WideVertex { P = new XY(v.Location.X, v.Location.Y), Bulge = v.Bulge, StartWidth = v.StartWidth, EndWidth = v.EndWidth }).ToList();
            }
            if (res.All(v => v.StartWidth <= 0 && v.EndWidth <= 0))
                for (int i = 0; i < res.Count; i++)
                {
                    var v = res[i];
                    v.StartWidth = w0;
                    v.EndWidth = w1;
                    res[i] = v;
                }
            return res;
        }

        private static void DrawWidePolyline(List<WideVertex> verts, bool closed, ICanvas2D canvas, Xform2D xf, RgbColor col, double penMm, double[] dashWorld)
        {
            // Straight pieces with half widths at both ends; Joined marks a piece that continues the previous one.
            var pieces = new List<(XY A, XY B, double Ha, double Hb, bool Joined, int Seg)>();
            double[] dash = dashWorld != null && dashWorld.Length >= 2 && dashWorld.Sum() > 1e-9
                ? dashWorld.Select(d => d / Math.Max(1e-12, xf.ScaleApprox)).ToArray() : null;
            int di = 0;
            double left = dash != null ? dash[0] : 0;
            bool joined = false;
            for (int i = 0; i < (closed ? verts.Count : verts.Count - 1); i++)
            {
                var v = verts[i];
                XY next = verts[(i + 1) % verts.Count].P;
                double tol = CurveFlattening.Local(canvas.CurveTolerance, xf);
                // The outer edge has a larger radius than the centre line.
                if (GeometryMath2D.TryGetBulgeArcParams(v.P, next, v.Bulge, out _, out double r, out _, out _))
                    tol *= r / (r + Math.Max(v.StartWidth, v.EndWidth) / 2);
                var pts = CurveFlattening.Bulge(v.P, next, v.Bulge, tol);
                for (int k = 0; k + 1 < pts.Count; k++)
                {
                    XY a = pts[k], b = pts[k + 1];
                    double len = Math.Sqrt((b.X - a.X) * (b.X - a.X) + (b.Y - a.Y) * (b.Y - a.Y));
                    if (len < 1e-12) continue;
                    double Half(double t) => (v.StartWidth + (v.EndWidth - v.StartWidth) * (k + t) / (pts.Count - 1)) / 2;
                    XY At(double t) => new XY(a.X + (b.X - a.X) * t, a.Y + (b.Y - a.Y) * t);
                    if (dash == null || len / dash.Sum() > 20000)
                    {
                        pieces.Add((a, b, Half(0), Half(1), joined, i));
                        joined = true;
                        continue;
                    }
                    for (double at = 0; at < len;)
                    {
                        double step = Math.Min(left, len - at);
                        if (di % 2 == 0 && step > 0)
                        {
                            pieces.Add((At(at / len), At((at + step) / len), Half(at / len), Half((at + step) / len), joined, i));
                            joined = true;
                        }
                        at += step;
                        left -= step;
                        while (left <= 1e-12)
                        {
                            di = (di + 1) % dash.Length;
                            left += dash[di];
                            joined = false;
                        }
                    }
                }
            }

            for (int i = 0; i < pieces.Count; i++)
            {
                var (a, b, ha, hb, isJoined, _) = pieces[i];
                if (ha <= 0 && hb <= 0)
                {
                    canvas.DrawPolyline(new[] { xf.Apply(a), xf.Apply(b) }, false, col, penMm);
                    continue;
                }
                XY n = Normal(a, b);
                // Pieces of one arc form a single outline: separate ones show hairline seams.
                var sideA = new List<XY> { xf.Apply(a.X + n.X * ha, a.Y + n.Y * ha) };
                var sideB = new List<XY> { xf.Apply(a.X - n.X * ha, a.Y - n.Y * ha) };
                int first = i;
                for (XY cur = n; ; cur = Normal(pieces[i].A, pieces[i].B))
                {
                    var p = pieces[i];
                    double tx = cur.X, ty = cur.Y;
                    bool more = i + 1 < pieces.Count && pieces[i + 1].Joined && pieces[i + 1].Seg == p.Seg;
                    if (more)
                    {
                        var q = pieces[i + 1];
                        XY nn = Normal(q.A, q.B);
                        double d = 1 + cur.X * nn.X + cur.Y * nn.Y;
                        double shortest = Math.Min(GeometryMath2D.Distance(p.A, p.B), GeometryMath2D.Distance(q.A, q.B));
                        double fold = p.Hb * Math.Sqrt(Math.Max(0, 2 - d) / Math.Max(1e-9, d));
                        more = d > 1.7 && 2 * fold < shortest;
                        if (more) { tx = (cur.X + nn.X) / d; ty = (cur.Y + nn.Y) / d; }
                    }
                    sideA.Add(xf.Apply(p.B.X + tx * p.Hb, p.B.Y + ty * p.Hb));
                    sideB.Add(xf.Apply(p.B.X - tx * p.Hb, p.B.Y - ty * p.Hb));
                    if (!more) break;
                    i++;
                }
                sideB.Reverse();
                sideA.AddRange(sideB);
                canvas.FillPolygon(sideA, null, col);

                // Fill the notch on the outer side of the corner up to the mitre point.
                bool wrap = first == 0 && closed && dash == null;
                if (!isJoined && !wrap) continue;
                var prev = pieces[wrap ? pieces.Count - 1 : first - 1];
                double h = Math.Min(ha, prev.Hb);
                if (h <= 0) continue;
                XY m = Normal(prev.A, prev.B);
                double cross = m.X * n.Y - m.Y * n.X, dot = m.X * n.X + m.Y * n.Y;
                if (Math.Abs(cross) < 1e-6) continue;
                double side = cross > 0 ? -h : h;
                var fan = new List<XY> { xf.Apply(a), xf.Apply(a.X + m.X * side, a.Y + m.Y * side) };
                if (dot > -0.87)
                    fan.Add(xf.Apply(a.X + (m.X + n.X) / (1 + dot) * side, a.Y + (m.Y + n.Y) / (1 + dot) * side));
                fan.Add(xf.Apply(a.X + n.X * side, a.Y + n.Y * side));
                canvas.FillPolygon(fan, null, col);
            }

            XY Normal(XY a, XY b)
            {
                double dx = b.X - a.X, dy = b.Y - a.Y, len = Math.Max(1e-300, Math.Sqrt(dx * dx + dy * dy));
                return new XY(-dy / len, dx / len);
            }
        }

        private sealed class CachedHatchGeom
        {
            public List<List<XY>> Rings;
            public Box2D LocalBox;
            public List<HatchPatternGenerator.Stroke> Pattern;
        }

        // Points per tolerance level (a power of two): the same block may be drawn at several scales.
        private static readonly ConditionalWeakTable<Spline, ConcurrentDictionary<int, XY[]>> _splineSampleCache =
            new ConditionalWeakTable<Spline, ConcurrentDictionary<int, XY[]>>();

        private static XY[] GetOrSampleSpline(Spline spl, double tolerance) =>
            _splineSampleCache.GetOrCreateValue(spl).GetOrAdd(CurveFlattening.Level(tolerance),
                level => CurveFlattening.Spline(spl, Math.Pow(2, level)).ToArray());

        private static readonly ConditionalWeakTable<Hatch, ConcurrentDictionary<int, CachedHatchGeom>> _hatchGeomCache =
            new ConditionalWeakTable<Hatch, ConcurrentDictionary<int, CachedHatchGeom>>();

        private static CachedHatchGeom GetOrExtractHatchGeom(Hatch hatch, double tolerance) =>
            _hatchGeomCache.GetOrCreateValue(hatch).GetOrAdd(CurveFlattening.Level(tolerance),
                level => ExtractHatchGeom(hatch, Math.Pow(2, level)));

        private static CachedHatchGeom ExtractHatchGeom(Hatch hatch, double tolerance)
        {
            var rings = new List<List<XY>>();
            var localBox = Box2D.Empty;
            if (hatch.Paths != null)
            {
                foreach (var bp in hatch.Paths)
                {
                    if (bp == null) continue;
                    foreach (var ring in ExtractHatchPathRings(bp, tolerance))
                    {
                        var pts = ring.Points;
                        rings.Add(pts);
                        foreach (var p in pts)
                            localBox.Include(p);
                    }
                }
            }

            if (hatch.IsSolid && rings.Count > 1)
            {
                // Sort once by descending absolute area: largest is outer boundary, contained smaller rings are holes
                rings.Sort((a, b) => Math.Abs(GeometryMath2D.ComputePolygonSignedArea(b))
                    .CompareTo(Math.Abs(GeometryMath2D.ComputePolygonSignedArea(a))));
            }

            return new CachedHatchGeom
            {
                Rings = rings,
                LocalBox = localBox
            };
        }

        private static void DrawHatchEntity(Hatch hatch, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, Box2D viewFilter, ref int drawn)
        {
            if (hatch?.Paths == null || hatch.Paths.Count == 0) return;

            var geom = GetOrExtractHatchGeom(hatch, CurveFlattening.Local(canvas.CurveTolerance, xf));
            var rings = geom.Rings;
            if (rings == null || rings.Count == 0 || !geom.LocalBox.IsValid) return;

            // Fast viewport/tile frustum culling even inside nested Insert blocks (depth >= 1)
            if (viewFilter.IsValid)
            {
                var lb = geom.LocalBox;
                var wb = Box2D.Empty;
                wb.Include(xf.Apply(lb.MinX, lb.MinY));
                wb.Include(xf.Apply(lb.MaxX, lb.MinY));
                wb.Include(xf.Apply(lb.MaxX, lb.MaxY));
                wb.Include(xf.Apply(lb.MinX, lb.MaxY));
                if (!wb.Intersects(viewFilter))
                    return;
            }

            bool isGradient = hatch.GradientColor != null && hatch.GradientColor.Enabled &&
                              hatch.GradientColor.Colors != null && hatch.GradientColor.Colors.Count > 0;
            if (hatch.IsSolid || isGradient)
            {
                RgbColor fillCol = col;
                if (isGradient && !_monochromePlotActive)
                {
                    var gColors = hatch.GradientColor.Colors;
                    RgbColor ResolveGradCol(ACadSharp.Color gc)
                    {
                        if (gc.IsTrueColor) return new RgbColor(gc.R, gc.G, gc.B, col.A);
                        if (gc.Index >= 1 && gc.Index <= 255)
                        {
                            var rgb = ACadSharp.Color.GetIndexRGB((byte)gc.Index);
                            return new RgbColor(rgb[0], rgb[1], rgb[2], col.A);
                        }
                        return col;
                    }
                    var c0 = ResolveGradCol(gColors[0].Color);
                    if (gColors.Count >= 2)
                    {
                        var c1 = ResolveGradCol(gColors[1].Color);
                        fillCol = new RgbColor(
                            (byte)((c0.R + c1.R) / 2),
                            (byte)((c0.G + c1.G) / 2),
                            (byte)((c0.B + c1.B) / 2),
                            col.A);
                    }
                    else if (hatch.GradientColor.IsSingleColorGradient)
                    {
                        double tint = Math.Max(0.0, Math.Min(1.0, hatch.GradientColor.ColorTint));
                        fillCol = new RgbColor(
                            (byte)Math.Round(c0.R * (1.0 - tint * 0.5) + 255.0 * (tint * 0.5)),
                            (byte)Math.Round(c0.G * (1.0 - tint * 0.5) + 255.0 * (tint * 0.5)),
                            (byte)Math.Round(c0.B * (1.0 - tint * 0.5) + 255.0 * (tint * 0.5)),
                            col.A);
                    }
                    else
                    {
                        fillCol = c0;
                    }
                }

                if (FillHatchRegions(rings, hatch.Style, canvas, xf, fillCol)) drawn++;
                return;
            }

            if (geom.Pattern == null)
            {
                var lines = hatch.Pattern?.Lines;
                if (lines == null || lines.Count == 0)
                {
                    // Only the name is stored: a similar standard pattern with the scale and angle of the hatch.
                    lines = new Hatch
                    {
                        Pattern = GostStandards.CreateGostHatchPattern(hatch.Pattern?.Name ?? "ANSI31", 3.0),
                        PatternScale = hatch.PatternScale > 1e-6 ? hatch.PatternScale : 1.0,
                        PatternAngle = hatch.PatternAngle
                    }.Pattern.Lines;
                }

                List<HatchPatternGenerator.Stroke> strokes = null;
                var box = geom.LocalBox;
                double count = HatchPatternGenerator.Estimate(lines, box);
                if (count <= MaxCachedHatchStrokes)
                    geom.Pattern = strokes = HatchPatternGenerator.Generate(lines, hatch.Style, rings, box);
                else
                {
                    // Rows closer than the pen width merge into a tone on paper as well.
                    double penLocal = Math.Max(lwMm, 0.05) * canvas.UnitsPerMm / Math.Max(1e-12, xf.ScaleApprox);
                    double tone = HatchPatternGenerator.Coverage(lines, penLocal);
                    if (tone < 1 && viewFilter.IsValid) box = VisiblePart(box, xf, viewFilter);
                    if (!box.IsValid) return;
                    if (tone < 1 && HatchPatternGenerator.Estimate(lines, box) <= MaxHatchStrokes)
                        strokes = HatchPatternGenerator.Generate(lines, hatch.Style, rings, box);
                    else
                    {
                        if (tone < 1) DrawReport.Add(hatch, "hatch_too_dense_shown_as_tone");
                        byte alpha = (byte)Math.Round(col.A * Math.Min(1.0, tone));
                        if (FillHatchRegions(rings, hatch.Style, canvas, xf, new RgbColor(col.R, col.G, col.B, alpha))) drawn++;
                        return;
                    }
                }
                DrawHatchStrokes(strokes, canvas, xf, col, lwMm, ref drawn);
                return;
            }
            DrawHatchStrokes(geom.Pattern, canvas, xf, col, lwMm, ref drawn);
        }

        private const int MaxCachedHatchStrokes = 20000;
        private const int MaxHatchStrokes = 200000;

        private static void DrawHatchStrokes(List<HatchPatternGenerator.Stroke> strokes, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, ref int drawn)
        {
            if (strokes.Count == 0) return;
            double dot = 0.01 * canvas.UnitsPerMm;
            foreach (var st in strokes)
            {
                XY a = xf.Apply(st.A), b = xf.Apply(st.B);
                // Round caps turn a very short line into a dot of the pen width.
                if (st.A.X == st.B.X && st.A.Y == st.B.Y) b = new XY(a.X + dot, a.Y);
                canvas.DrawPolyline(new[] { a, b }, false, col, lwMm);
            }
            drawn++;
        }

        /// <summary>The part of a local box that can fall into the view.</summary>
        private static Box2D VisiblePart(Box2D box, Xform2D xf, Box2D view)
        {
            double det = xf.M11 * xf.M22 - xf.M12 * xf.M21;
            if (Math.Abs(det) < 1e-12) return box;
            var o = xf.Apply(0, 0);
            var v = Box2D.Empty;
            foreach (double x in new[] { view.MinX, view.MaxX })
                foreach (double y in new[] { view.MinY, view.MaxY })
                    v.Include(new XY((xf.M22 * (x - o.X) - xf.M12 * (y - o.Y)) / det, (xf.M11 * (y - o.Y) - xf.M21 * (x - o.X)) / det));
            var res = Box2D.Empty;
            double x0 = Math.Max(box.MinX, v.MinX), x1 = Math.Min(box.MaxX, v.MaxX);
            double y0 = Math.Max(box.MinY, v.MinY), y1 = Math.Min(box.MaxY, v.MaxY);
            if (x0 > x1 || y0 > y1) return res;
            res.Include(new XY(x0, y0));
            res.Include(new XY(x1, y1));
            return res;
        }

        private static bool FillHatchRegions(List<List<XY>> rings, HatchStyleType style, ICanvas2D canvas, Xform2D xf, RgbColor fillCol)
        {
            // Build exact containment tree across all rings sorted by descending area
            // (handles arbitrary ring order, disjoint outer contours, and multi-level islands!)
            var validRings = rings.Where(r => r != null && r.Count >= 3).ToList();
            var ringInfo = validRings
                .Select(r => new
                {
                    Ring = r,
                    Area = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(r)),
                    Box = ComputeRingBox(r)
                })
                .Where(x => x.Area > 1e-8)
                .OrderByDescending(x => x.Area)
                .ToList();

            int nRings = ringInfo.Count;
            if (nRings > 0)
            {
                var parent = new int[nRings];
                var depth = new int[nRings];
                for (int i = 0; i < nRings; i++)
                {
                    parent[i] = -1;
                    depth[i] = 0;
                    var probe = FindRingProbePoint(ringInfo[i].Ring, ringInfo[i].Box);
                    for (int j = i - 1; j >= 0; j--)
                    {
                        var pb = ringInfo[j].Box;
                        if (probe.X < pb.MinX - 1e-5 || probe.X > pb.MaxX + 1e-5 ||
                            probe.Y < pb.MinY - 1e-5 || probe.Y > pb.MaxY + 1e-5)
                            continue;
                        if (GeometryMath2D.PointInPolygon(probe, ringInfo[j].Ring))
                        {
                            parent[i] = j;
                            depth[i] = depth[j] + 1;
                            break;
                        }
                    }
                }

                    for (int i = 0; i < nRings; i++)
                {
                    bool shouldFill;
                    bool includeChildHoles;
                    if (style == HatchStyleType.Ignore)
                    {
                        shouldFill = (depth[i] == 0);
                        includeChildHoles = false;
                    }
                    else if (style == HatchStyleType.Outer)
                    {
                        shouldFill = (depth[i] == 0);
                        includeChildHoles = true;
                    }
                    else
                    {
                        // Normal: even depth = filled outer/island, odd depth = hole cutout
                        shouldFill = (depth[i] % 2 == 0);
                        includeChildHoles = true;
                    }

                    if (!shouldFill) continue;

                    var worldOuter = ringInfo[i].Ring.Select(p => xf.Apply(p)).ToList();
                    List<IList<XY>> worldHoles = null;
                    if (includeChildHoles)
                    {
                        for (int c = i + 1; c < nRings; c++)
                        {
                            if (parent[c] == i)
                            {
                                if (worldHoles == null) worldHoles = new List<IList<XY>>();
                                worldHoles.Add(ringInfo[c].Ring.Select(p => xf.Apply(p)).ToList());
                            }
                        }
                    }
                    canvas.FillPolygon(worldOuter, worldHoles, fillCol);
                }
                return true;
            }
            return false;
        }

        private static Box2D ComputeRingBox(IList<XY> ring)
        {
            var b = Box2D.Empty;
            if (ring == null) return b;
            for (int i = 0; i < ring.Count; i++)
                b.Include(ring[i]);
            return b;
        }

        private static XY FindRingProbePoint(IList<XY> ring, Box2D box)
        {
            if (ring == null || ring.Count < 3) return XY.Zero;
            // First try horizontal midpoint of the longest edge nudged slightly inward along normal?
            // Even simpler and exact for all simple polygons: midpoint of a vertical-crossing scanline at box center Y
            double cy = (box.MinY + box.MaxY) * 0.5;
            var xs = new List<double>();
            int n = ring.Count;
            for (int i = 0; i < n; i++)
            {
                var p0 = ring[i];
                var p1 = ring[(i + 1) % n];
                if ((p0.Y <= cy && p1.Y > cy) || (p1.Y <= cy && p0.Y > cy))
                {
                    double alpha = (cy - p0.Y) / (p1.Y - p0.Y);
                    xs.Add(p0.X + alpha * (p1.X - p0.X));
                }
            }
            if (xs.Count >= 2)
            {
                xs.Sort();
                return new XY((xs[0] + xs[1]) * 0.5, cy);
            }
            return ring[0];
        }

        /// <summary>Outline of a hatch as chords, with the area that the arcs enclose beyond their chords.</summary>
        internal sealed class HatchRing
        {
            public List<XY> Points = new List<XY>();
            /// <summary>Signed for the direction of the points.</summary>
            public double ArcArea;
            public double Area => Math.Abs(GeometryMath2D.ComputePolygonSignedArea(Points) + ArcArea);
            public void Reverse() { Points.Reverse(); ArcArea = -ArcArea; }
        }

        /// <param name="tolerance">Distance of chords from curved edges in drawing units; zero for measuring.</param>
        internal static List<HatchRing> ExtractHatchPathRings(Hatch.BoundaryPath bp, double tolerance)
        {
            var rings = new List<HatchRing>();
            var chains = new List<HatchRing>();
            var box = Box2D.Empty;
            foreach (var edge in bp.Edges)
            {
                var part = SampleHatchEdge(edge, tolerance);
                if (edge is Hatch.BoundaryPath.Polyline) { rings.Add(part); continue; }
                if (part.Points.Count < 2) continue;
                foreach (var p in part.Points) box.Include(p);
                chains.Add(part);
            }

            // Edges of one path may come in any order and direction and may form several outlines. Exact joints first,
            // then loose ones; an outline left open is closed by a straight line.
            double diag = chains.Count == 0 ? 0 : Math.Sqrt(box.Width * box.Width + box.Height * box.Height);
            foreach (double tol in new[] { diag * 1e-6 + 1e-9, diag * 0.005 })
            {
                var open = new List<HatchRing>();
                foreach (var next in chains)
                {
                    var chain = next;
                    // The latest chains are looked at first: normally the edges follow each other.
                    for (int c = open.Count - 1; c >= 0 && !Closed(chain.Points, tol); c--)
                    {
                        if (!Join(open[c], chain, tol)) continue;
                        chain = open[c];
                        open.RemoveAt(c);
                        c = open.Count;
                    }
                    if (Closed(chain.Points, tol)) rings.Add(chain);
                    else open.Add(chain);
                }
                chains = open;
                if (chains.Count == 0 || chains.Count > 2000) break;
            }
            rings.AddRange(chains);
            foreach (var r in rings.Select(x => x.Points))
                if (r.Count >= 3 && GeometryMath2D.Distance(r[0], r[r.Count - 1]) <= diag * 1e-6)
                    r.RemoveAt(r.Count - 1);
            rings.RemoveAll(r => r.Points.Count < 3);
            return rings;

            bool Closed(List<XY> c, double tol) => c.Count >= 3 && GeometryMath2D.Distance(c[0], c[c.Count - 1]) <= tol;

            bool Join(HatchRing ra, HatchRing rb, double tol)
            {
                bool Near(XY p, XY q) => GeometryMath2D.Distance(p, q) <= tol;
                List<XY> a = ra.Points, b = rb.Points;
                XY a0 = a[0], a1 = a[a.Count - 1], b0 = b[0], b1 = b[b.Count - 1];
                if (Near(a1, b0)) { }
                else if (Near(a1, b1)) rb.Reverse();
                else if (Near(a0, b0)) ra.Reverse();
                else if (Near(a0, b1)) { ra.Reverse(); rb.Reverse(); }
                else return false;
                a.AddRange(GeometryMath2D.Distance(a[a.Count - 1], b[0]) < 1e-12 ? b.Skip(1) : b);
                ra.ArcArea += rb.ArcArea;
                return true;
            }
        }

        private static HatchRing SampleHatchEdge(Hatch.BoundaryPath.Edge edge, double tolerance)
        {
            var ring = new HatchRing();
            var res = ring.Points;
            void AppendPt(XY pt)
            {
                if (res.Count == 0 || GeometryMath2D.Distance(res[res.Count - 1], pt) > 1e-9)
                    res.Add(pt);
            }

            if (edge is Hatch.BoundaryPath.Polyline plEdge && plEdge.Vertices != null)
            {
                int n = plEdge.Vertices.Count;
                for (int i = 0; i < n; i++)
                {
                    var v1 = plEdge.Vertices[i];
                    var v2 = plEdge.Vertices[(i + 1) % n];
                    if (Math.Abs(v1.Z) > 1e-6 && (plEdge.IsClosed || i < n - 1))
                    {
                        XY a = new XY(v1.X, v1.Y), b = new XY(v2.X, v2.Y);
                        var sub = CurveFlattening.Bulge(a, b, v1.Z, tolerance);
                        if (GeometryMath2D.TryGetBulgeArcParams(a, b, v1.Z, out _, out double r, out _, out double sweep))
                            ring.ArcArea += CurveFlattening.SegmentArea(r, sweep, sub.Count - 1);
                        for (int k = 0; k < sub.Count - 1; k++) AppendPt(sub[k]);
                    }
                    else
                    {
                        AppendPt(new XY(v1.X, v1.Y));
                    }
                }
            }
            else if (edge is Hatch.BoundaryPath.Line lnEdge)
            {
                AppendPt(lnEdge.Start);
                AppendPt(lnEdge.End);
            }
            else if (edge is Hatch.BoundaryPath.Arc arcEdge)
            {
                // AutoCAD DXF/DWG CW hatch arc angles are stored clockwise from +X (complemented).
                double a0 = arcEdge.CounterClockWise ? arcEdge.StartAngle : (2.0 * Math.PI - arcEdge.StartAngle);
                double a1 = arcEdge.CounterClockWise ? arcEdge.EndAngle : (2.0 * Math.PI - arcEdge.EndAngle);
                res.AddRange(CurveFlattening.Arc(arcEdge.Center, arcEdge.Radius, a0, a1, arcEdge.CounterClockWise, tolerance));
                double sweep = GeometryMath2D.PositiveSweep(arcEdge.CounterClockWise ? a1 - a0 : a0 - a1);
                if (res.Count > 1)
                    ring.ArcArea = CurveFlattening.SegmentArea(arcEdge.Radius, arcEdge.CounterClockWise ? sweep : -sweep, res.Count - 1);
            }
            else if (edge is Hatch.BoundaryPath.Ellipse ellEdge)
            {
                double rx = Math.Sqrt(ellEdge.MajorAxisEndPoint.X * ellEdge.MajorAxisEndPoint.X +
                                      ellEdge.MajorAxisEndPoint.Y * ellEdge.MajorAxisEndPoint.Y);
                if (rx > 1e-9)
                {
                    double ry = rx * Math.Max(1e-4, ellEdge.RadiusRatio);
                    double rot = Math.Atan2(ellEdge.MajorAxisEndPoint.Y, ellEdge.MajorAxisEndPoint.X);
                    double cosR = Math.Cos(rot), sinR = Math.Sin(rot);
                    double a0 = ellEdge.CounterClockWise ? ellEdge.StartAngle : (2.0 * Math.PI - ellEdge.StartAngle);
                    double a1 = ellEdge.CounterClockWise ? ellEdge.EndAngle : (2.0 * Math.PI - ellEdge.EndAngle);
                    double sweep = ellEdge.CounterClockWise ? (a1 - a0) : (a0 - a1);
                    while (sweep <= 1e-6) sweep += 2.0 * Math.PI;
                    if (sweep > 2.0 * Math.PI + 1e-5) sweep = 2.0 * Math.PI;
                    int segs = CurveFlattening.ArcSteps(rx, sweep, tolerance);
                    var ellPts = new List<XY>(segs + 1);
                    for (int si = 0; si <= segs; si++)
                    {
                        double t = ellEdge.CounterClockWise
                            ? (a0 + sweep * si / segs)
                            : (a0 - sweep * si / segs);
                        double lx = rx * Math.Cos(t);
                        double ly = ry * Math.Sin(t);
                        ellPts.Add(new XY(
                            ellEdge.Center.X + lx * cosR - ly * sinR,
                            ellEdge.Center.Y + lx * sinR + ly * cosR));
                    }
                    res.AddRange(ellPts);
                    ring.ArcArea = CurveFlattening.SegmentArea(Math.Sqrt(rx * ry), ellEdge.CounterClockWise ? sweep : -sweep, segs);
                }
            }
            else if (edge is Hatch.BoundaryPath.Spline splEdge)
            {
                int deg = Math.Max(1, splEdge.Degree);
                var tmpSpl = new Spline { Degree = deg };
                if (splEdge.ControlPoints != null && splEdge.ControlPoints.Count >= 2)
                {
                    foreach (var cp in splEdge.ControlPoints)
                        tmpSpl.ControlPoints.Add(new XYZ(cp.X, cp.Y, 0));
                    int nCtrl = tmpSpl.ControlPoints.Count;
                    int needKnots = nCtrl + deg + 1;
                    if (splEdge.Knots != null && splEdge.Knots.Count >= needKnots)
                    {
                        foreach (var k in splEdge.Knots) tmpSpl.Knots.Add(k);
                    }
                    else
                    {
                        // Clamped uniform knot vector fallback for malformed/knotless DWG spline edges
                        int interior = Math.Max(0, nCtrl - deg - 1);
                        for (int ki = 0; ki <= deg; ki++) tmpSpl.Knots.Add(0.0);
                        for (int ki = 1; ki <= interior; ki++) tmpSpl.Knots.Add((double)ki / (interior + 1));
                        for (int ki = 0; ki <= deg; ki++) tmpSpl.Knots.Add(1.0);
                    }
                    if (splEdge.IsRational && splEdge.Weights != null)
                        foreach (var w in splEdge.Weights) tmpSpl.Weights.Add(w);
                }
                else if (splEdge.FitPoints != null && splEdge.FitPoints.Count >= 2)
                {
                    foreach (var fp in splEdge.FitPoints)
                        tmpSpl.FitPoints.Add(new XYZ(fp.X, fp.Y, 0));
                }
                var sampled = CurveFlattening.Spline(tmpSpl, tolerance);
                if (sampled.Count >= 2)
                    res.AddRange(sampled);
            }
            return ring;
        }

        private static void DrawMultiLeaderEntity(
            MultiLeader ml,
            ICanvas2D canvas,
            Xform2D xf,
            Layer effLayer,
            HashSet<string> vpFrozenLayers,
            Box2D viewFilter,
            double globalLtScale,
            RgbColor col,
            double lwMm,
            int depth,
            RgbColor? forcedColor,
            double colorFade,
            CadDocument hostDocForXref,
            string currentXrefName,
            string currentHostDir,
            ref int drawn,
            BlockStroke? stroke = null)
        {
            double scaleApprox = Math.Max(1e-6, xf.ScaleApprox);
            var ctx = ml.ContextData;
            if (ctx == null) return;

            bool darkBg = canvas is SkiaCanvas raster && raster.HasDarkBackground;
            RgbColor ResolveMlColor(ACadSharp.Color c, RgbColor fallback)
            {
                if (_monochromePlotActive || forcedColor.HasValue) return fallback;
                if (c.IsByLayer || c.IsByBlock) return fallback;
                if (c.IsTrueColor) return new RgbColor(c.R, c.G, c.B, fallback.A);
                if (c.Index >= 1 && c.Index <= 255)
                {
                    var rgb = ACadSharp.Color.GetIndexRGB((byte)c.Index);
                    if (!darkBg && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                        return fallback;
                    return new RgbColor(rgb[0], rgb[1], rgb[2], fallback.A);
                }
                return fallback;
            }

            // 1. Leader roots, dogleg landings, straight/spline leader lines & arrowheads
            double leaderLw = lwMm;
            if (ctx.LeaderRoots != null)
            {
                foreach (var root in ctx.LeaderRoots)
                {
                    if (root == null) continue;
                    var connPt = new XY(root.ConnectionPoint.X, root.ConnectionPoint.Y);
                    var shelfEnd = new XY(
                        connPt.X + root.Direction.X * root.LandingDistance,
                        connPt.Y + root.Direction.Y * root.LandingDistance);

                    if (ml.EnableLanding && root.LandingDistance > 1e-4)
                    {
                        canvas.DrawPolyline(new[] { xf.Apply(connPt), xf.Apply(shelfEnd) }, false, col, leaderLw);
                    }

                    if (root.Lines != null)
                    {
                        foreach (var ll in root.Lines)
                        {
                            if (ll?.Points == null || ll.Points.Count == 0) continue;
                            var lineCol = ResolveMlColor(ll.LineColor, col);
                            var pts = ll.Points.Select(p => xf.Apply(p.X, p.Y)).ToList();
                            pts.Add(xf.Apply(connPt));

                            bool isSpline = ll.PathType == MultiLeaderPathType.Spline || ml.PathType == MultiLeaderPathType.Spline;
                            var drawPts = (isSpline && pts.Count >= 3) ? CurveFlattening.CatmullRom(pts, canvas.CurveTolerance) : pts;
                            canvas.DrawPolyline(drawPts, false, lineCol, leaderLw);
                            if (drawPts.Count >= 2)
                            {
                                double rawArr = ll.ArrowheadSize > 1e-4
                                    ? ll.ArrowheadSize
                                    : (ctx.ArrowheadSize > 1e-4 ? ctx.ArrowheadSize : 2.5);
                                DrawArrowHead(canvas, drawPts[0], drawPts[1], rawArr * scaleApprox, lineCol);
                            }
                            drawn++;
                        }
                    }
                }
            }

            // 2. Block content (with BlockAttributes overrides)
            if (ctx.HasContentsBlock && ctx.BlockContent != null && depth < 12)
            {
                double sx = Math.Abs(ctx.BlockContentScale.X) > 1e-6 ? ctx.BlockContentScale.X : 1.0;
                double sy = Math.Abs(ctx.BlockContentScale.Y) > 1e-6 ? ctx.BlockContentScale.Y : 1.0;
                double cos = Math.Cos(ctx.BlockContentRotation), sin = Math.Sin(ctx.BlockContentRotation);
                var blkLocalXf = new Xform2D
                {
                    M11 = cos * sx,
                    M12 = -sin * sy,
                    M21 = sin * sx,
                    M22 = cos * sy,
                    Dx = ctx.BlockContentLocation.X,
                    Dy = ctx.BlockContentLocation.Y
                };
                var blkWorldXf = Xform2D.Multiply(xf, blkLocalXf);

                var attrVals = new Dictionary<ulong, string>();
                var attrByTag = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                if (ml.BlockAttributes != null)
                {
                    foreach (var ba in ml.BlockAttributes)
                    {
                        if (ba == null) continue;
                        if (ba.AttributeDefinition != null)
                        {
                            if (ba.AttributeDefinition.Handle != 0)
                                attrVals[ba.AttributeDefinition.Handle] = ba.Text ?? "";
                            if (!string.IsNullOrEmpty(ba.AttributeDefinition.Tag))
                                attrByTag[ba.AttributeDefinition.Tag] = ba.Text ?? "";
                        }
                    }
                }

                var filteredEnts = ctx.BlockContent.Entities?.Where(e =>
                    !(e is AttributeDefinition ad &&
                      ((ad.Handle != 0 && attrVals.ContainsKey(ad.Handle)) ||
                       (!string.IsNullOrEmpty(ad.Tag) && attrByTag.ContainsKey(ad.Tag)))))
                    ?? Enumerable.Empty<Entity>();

                DrawEntitySequence(
                    filteredEnts, canvas, blkWorldXf, effLayer, vpFrozenLayers,
                    viewFilter, globalLtScale, null, null, depth + 1, ref drawn, forcedColor,
                    colorFade, hostDocForXref, currentXrefName, currentHostDir, parentStroke: stroke);

                if (ctx.BlockContent.Entities != null && (attrVals.Count > 0 || attrByTag.Count > 0))
                {
                    var blkColor = ResolveMlColor(ctx.BlockContentColor, col);
                    foreach (var ad in ctx.BlockContent.Entities.OfType<AttributeDefinition>())
                    {
                        if (ad == null || IsAttributeHidden(ad, ml.Document)) continue;
                        string val = null;
                        if (ad.Handle != 0 && attrVals.TryGetValue(ad.Handle, out var vh)) val = vh;
                        else if (!string.IsNullOrEmpty(ad.Tag) && attrByTag.TryGetValue(ad.Tag, out var vt)) val = vt;
                        if (string.IsNullOrWhiteSpace(val)) continue;

                        string resolved = DwgFieldEvaluator.ResolveEntityText(ml, val, _activeFieldDocument ?? ml.Document, _activeFieldLayoutName);
                        var teTmp = new TextEntity
                        {
                            Value = resolved,
                            Height = ad.Height > 1e-4 ? ad.Height : 2.5,
                            InsertPoint = ad.InsertPoint,
                            AlignmentPoint = ad.AlignmentPoint,
                            HorizontalAlignment = ad.HorizontalAlignment,
                            VerticalAlignment = ad.VerticalAlignment,
                            Rotation = ad.Rotation,
                            WidthFactor = ad.WidthFactor,
                            Style = ad.Style
                        };
                        TextMetrics.ResolveTextEntityPlacement(
                            teTmp, blkWorldXf,
                            out XY aPos, out AttachmentPointType aAtt,
                            out double aH, out double aWf, out double aRot,
                            out var aStyle);
                        canvas.DrawText(DwgHelpers.DecodeAutoCadControlCodes(resolved), aPos, aH, aRot, blkColor, aAtt, aWf, false, aStyle);
                        drawn++;
                    }
                }
            }

            // 3. Multi-line / Rich MText content + optional TextFrame
            string rawLabel = ctx.TextLabel ?? "";
            if (!string.IsNullOrWhiteSpace(rawLabel))
            {
                string evaluated = DwgFieldEvaluator.ResolveEntityText(ml, rawLabel, _activeFieldDocument ?? ml.Document, _activeFieldLayoutName);
                double th = ctx.TextHeight > 1e-4 ? ctx.TextHeight : 2.5;
                var txtCol = ResolveMlColor(ctx.TextColor, ResolveMlColor(ml.TextColor, col));

                AttachmentPointType att = AttachmentPointType.TopLeft;
                switch (ctx.TextAttachmentPoint)
                {
                    case TextAttachmentPointType.Left: att = AttachmentPointType.TopLeft; break;
                    case TextAttachmentPointType.Center: att = AttachmentPointType.TopCenter; break;
                    case TextAttachmentPointType.Right: att = AttachmentPointType.TopRight; break;
                    default:
                        att = ctx.TextAlignment == TextAlignmentType.Center
                            ? AttachmentPointType.MiddleCenter
                            : (ctx.TextAlignment == TextAlignmentType.Right ? AttachmentPointType.MiddleRight : AttachmentPointType.BottomLeft);
                        break;
                }

                var fakeMt = new MText
                {
                    Value = evaluated,
                    Height = th,
                    RectangleWidth = ctx.BoundaryWidth > 1e-4 ? ctx.BoundaryWidth : 0.0,
                    AttachmentPoint = att,
                    InsertPoint = ctx.TextLocation,
                    AlignmentPoint = new XYZ(Math.Cos(ctx.TextRotation), Math.Sin(ctx.TextRotation), 0.0),
                    BackgroundFillFlags = ctx.BackgroundFillEnabled ? BackgroundFillFlags.UseBackgroundFillColor : BackgroundFillFlags.None,
                    BackgroundScale = ctx.BackgroundScaleFactor > 1.0 ? ctx.BackgroundScaleFactor : 1.25,
                    LineSpacing = ctx.LineSpacingFactor > 0.25 ? ctx.LineSpacingFactor : 1.0
                };
                var effStyle = ctx.TextStyle ?? ml.TextStyle;
                if (effStyle != null) fakeMt.Style = effStyle;

                if (MTextRichRenderer.NeedsRichRenderer(fakeMt) || evaluated.IndexOf("\\P", StringComparison.Ordinal) >= 0)
                {
                    var mlLayerCol = ResolveLayerColor(effLayer, forcedColor, canvas);
                    if (colorFade > 0.01) mlLayerCol = ApplyWhiteFade(mlLayerCol, colorFade);
                    MTextRichRenderer.DrawRichMText(fakeMt, null, canvas, xf, txtCol, _monochromePlotActive, viewFilter, ref drawn, null, 0.0, mlLayerCol);
                }
                else
                {
                    string plain = DwgHelpers.CleanMText(evaluated);
                    if (!string.IsNullOrWhiteSpace(plain))
                    {
                        TextMetrics.ExtractMTextFormatting(
                            fakeMt, out var mlTextStyle, out double mlEffH, out double mlWf, out double mlWrapW);
                        var mlFont = TrueTypeFontData.ResolveFont(
                            mlTextStyle.FontFamily, mlTextStyle.FontFilename,
                            mlTextStyle.Bold, mlTextStyle.Italic, out _, plain);
                        string mlWrapped = WrapTextIfNeeded(plain, mlEffH, mlWrapW, mlWf, mlFont, mlTextStyle);
                        canvas.DrawText(
                            mlWrapped,
                            xf.Apply(ctx.TextLocation.X, ctx.TextLocation.Y),
                            mlEffH * scaleApprox,
                            xf.ApplyAngle(ctx.TextRotation),
                            txtCol,
                            att,
                            mlWf,
                            ctx.BackgroundFillEnabled,
                            mlTextStyle);
                        drawn++;
                    }
                }

                // Attachment 5, 6 and 8 (ObjectARX: bottom line, top line, all lines) run the landing on under the text.
                bool Underlines(ACadSharp.Objects.MultiLeaderObjectContextData.LeaderRoot r)
                {
                    int t = (int)(r.Direction.X < 0 ? ctx.TextRightAttachment : ctx.TextLeftAttachment);
                    return Math.Abs(r.Direction.X) > Math.Abs(r.Direction.Y) && (t == 5 || t == 6 || t == 8);
                }
                var underlined = ctx.LeaderRoots?.Where(r => r != null && Underlines(r)).ToList() ?? new List<ACadSharp.Objects.MultiLeaderObjectContextData.LeaderRoot>();
                if (ml.TextFrame || underlined.Count > 0)
                {
                    string plainForBox = DwgHelpers.CleanMText(evaluated);
                    var ts = TextMetrics.ResolveCadTextStyle(effStyle, evaluated, 0.0);
                    var font = TrueTypeFontData.ResolveFont(ts.FontFamily, ts.FontFilename, ts.Bold, ts.Italic, out _, plainForBox);
                    double wf = TextMetrics.ExtractInlineWidthFactor(
                        evaluated,
                        effStyle?.Width > 0.05 ? effStyle.Width : TextMetrics.DefaultWidthFactor);
                    var obb = TextMetrics.ComputeTextObb(
                        plainForBox,
                        xf.Apply(ctx.TextLocation.X, ctx.TextLocation.Y),
                        th * scaleApprox,
                        wf,
                        xf.ApplyAngle(ctx.TextRotation),
                        att,
                        ctx.BoundaryWidth > 1e-4 ? ctx.BoundaryWidth * scaleApprox : 0.0,
                        font,
                        ts.LineSpacingFactor > 0.25 ? ts.LineSpacingFactor : TextMetrics.DefaultLineSpacing);
                    foreach (var r in underlined)
                    {
                        XY from = xf.Apply(r.ConnectionPoint.X + r.Direction.X * r.LandingDistance, r.ConnectionPoint.Y + r.Direction.Y * r.LandingDistance);
                        double ux = Math.Cos(obb.AngleRad), uy = Math.Sin(obb.AngleRad);
                        // Reach the far edge of the text along its baseline.
                        double mid = (obb.Center.X - from.X) * ux + (obb.Center.Y - from.Y) * uy;
                        double run = mid + Math.Sign(mid) * obb.HalfWidth;
                        bool all = (int)(r.Direction.X < 0 ? ctx.TextRightAttachment : ctx.TextLeftAttachment) == 8;
                        double pitch = th * scaleApprox * TextMetrics.DefaultLineSpacing * fakeMt.LineSpacing;
                        int lines = all ? Math.Max(1, (int)Math.Round((obb.HalfHeight * 2 - th * scaleApprox) / pitch) + 1) : 1;
                        for (int k = 0; k < lines; k++)
                        {
                            var p = new XY(from.X - uy * pitch * k, from.Y + ux * pitch * k);
                            canvas.DrawPolyline(new[] { p, new XY(p.X + ux * run, p.Y + uy * run) }, false, col, leaderLw);
                        }
                    }
                    if (!ml.TextFrame) return;
                    double pad = Math.Max(0.4 * scaleApprox, th * scaleApprox * 0.25);
                    double hw = obb.HalfWidth + pad, hh = obb.HalfHeight + pad;
                    double cr = Math.Cos(obb.AngleRad), sr = Math.Sin(obb.AngleRad);
                    XY Corner(double dx, double dy) => new XY(obb.Center.X + dx * cr - dy * sr, obb.Center.Y + dx * sr + dy * cr);
                    canvas.DrawPolyline(new[] { Corner(-hw, -hh), Corner(hw, -hh), Corner(hw, hh), Corner(-hw, hh) }, true, col, Math.Max(0.13, lwMm));
                }
            }
        }

        private static void DrawDimensionEntity(
            Dimension dim,
            ICanvas2D canvas,
            Xform2D xf,
            Layer effLayer,
            HashSet<string> vpFrozenLayers,
            Box2D viewFilter,
            double globalLtScale,
            HashSet<ulong> highlightHandles,
            List<RenderHandleBadge> badgesOut,
            RgbColor col,
            double lwMm,
            int depth,
            ref int drawn,
            RgbColor? forcedColor,
            BlockStroke? stroke = null)
        {
            if (dim.Block?.Entities != null && dim.Block.Entities.Count > 0)
            {
                DrawEntitySequence(
                    dim.Block.Entities, canvas, xf, effLayer, vpFrozenLayers,
                    viewFilter, globalLtScale, highlightHandles, null, depth + 1, ref drawn, forcedColor, parentStroke: stroke);
                return;
            }

            // Synthesize full GOST SPDS dimension graphics on the fly if Block was not pre-built!
            double scaleApprox = xf.ScaleApprox;
            var style = dim.Style;
            double styleScale = (style != null && style.ScaleFactor > 1e-6) ? style.ScaleFactor : 1.0;
            double textH = ((style != null && style.TextHeight > 1e-6) ? style.TextHeight : 2.5) * styleScale;
            double tickSz = ((style != null && (style.TickSize > 1e-6 || style.ArrowSize > 1e-6))
                ? Math.Max(style.TickSize, style.ArrowSize)
                : 2.0) * styleScale;
            double extExo = (style?.ExtensionLineOffset ?? 1.5) * styleScale;
            double extExe = (style?.ExtensionLineExtension ?? 2.0) * styleScale;
            var dimTextStyle = TextMetrics.ResolveCadTextStyle(style?.Style, dim.Text, 0.0);
            double dimWf = TextMetrics.ExtractInlineWidthFactor(
                dim.Text,
                (style?.Style != null && style.Style.Width > 0.05) ? style.Style.Width : TextMetrics.DefaultWidthFactor);
            var dimFont = TrueTypeFontData.ResolveFont(
                dimTextStyle.FontFamily, dimTextStyle.FontFilename,
                dimTextStyle.Bold, dimTextStyle.Italic, out _, dim.Text ?? "");

            string FormatVal(double val)
            {
                if (!string.IsNullOrWhiteSpace(dim.Text) && dim.Text != "<>")
                    return DwgHelpers.CleanMText(dim.Text).Replace("<>", Math.Round(val, 0).ToString(CultureInfo.InvariantCulture));
                return Math.Round(val, val < 10 ? 1 : 0).ToString(CultureInfo.InvariantCulture).Replace('.', ',');
            }

            if (dim is DimensionAligned da)
            {
                XY p1 = new XY(da.FirstPoint.X, da.FirstPoint.Y);
                XY p2 = new XY(da.SecondPoint.X, da.SecondPoint.Y);
                XY def = new XY(da.DefinitionPoint.X, da.DefinitionPoint.Y);

                double angle = (dim is DimensionLinear dl)
                    ? dl.Rotation
                    : Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);

                XY dir = new XY(Math.Cos(angle), Math.Sin(angle));
                XY norm = new XY(-dir.Y, dir.X);

                // Project p1 & p2 onto dimension line passing through def with direction dir
                double d1Off = (def.X - p1.X) * norm.X + (def.Y - p1.Y) * norm.Y;
                double d2Off = (def.X - p2.X) * norm.X + (def.Y - p2.Y) * norm.Y;
                XY d1 = new XY(p1.X + norm.X * d1Off, p1.Y + norm.Y * d1Off);
                XY d2 = new XY(p2.X + norm.X * d2Off, p2.Y + norm.Y * d2Off);

                // Dimension line with overhang
                XY dlStart = new XY(d1.X - dir.X * extExe, d1.Y - dir.Y * extExe);
                XY dlEnd = new XY(d2.X + dir.X * extExe, d2.Y + dir.Y * extExe);
                canvas.DrawPolyline(new[] { xf.Apply(dlStart), xf.Apply(dlEnd) }, false, col, 0.18);

                // Extension lines
                double s1 = Math.Sign(d1Off) == 0 ? 1 : Math.Sign(d1Off);
                double s2 = Math.Sign(d2Off) == 0 ? 1 : Math.Sign(d2Off);
                canvas.DrawPolyline(new[]
                {
                    xf.Apply(p1.X + norm.X * s1 * Math.Min(Math.Abs(d1Off), extExo), p1.Y + norm.Y * s1 * Math.Min(Math.Abs(d1Off), extExo)),
                    xf.Apply(d1.X + norm.X * s1 * extExe, d1.Y + norm.Y * s1 * extExe)
                }, false, col, 0.15);
                canvas.DrawPolyline(new[]
                {
                    xf.Apply(p2.X + norm.X * s2 * Math.Min(Math.Abs(d2Off), extExo), p2.Y + norm.Y * s2 * Math.Min(Math.Abs(d2Off), extExo)),
                    xf.Apply(d2.X + norm.X * s2 * extExe, d2.Y + norm.Y * s2 * extExe)
                }, false, col, 0.15);

                // SPDS 45-degree architectural ticks at d1 and d2
                DrawGostTick(canvas, xf, d1, angle, tickSz, col);
                DrawGostTick(canvas, xf, d2, angle, tickSz, col);

                double meas = GeometryMath2D.Distance(d1, d2);
                string label = FormatVal(meas > 1e-6 ? meas : dim.Measurement);

                // Keep text readable (bottom/right per GOST 2.307)
                double txtAngle = angle;
                XY txtNorm = norm;
                if (txtAngle > Math.PI * 0.5 + 1e-3 || txtAngle <= -Math.PI * 0.5 + 1e-3)
                {
                    txtAngle += Math.PI;
                    txtNorm = new XY(-norm.X, -norm.Y);
                }
                XY mid;
                if (dim.IsTextUserDefinedLocation && (Math.Abs(dim.TextMiddlePoint.X) > 1e-6 || Math.Abs(dim.TextMiddlePoint.Y) > 1e-6))
                {
                    mid = new XY(dim.TextMiddlePoint.X, dim.TextMiddlePoint.Y);
                }
                else
                {
                    double labelW = TextMetrics.MeasureLineWidth(label, textH, dimWf, dimFont);
                    if (meas > 1e-3 && meas < labelW + tickSz * 1.1)
                    {
                        // Narrow dimension (e.g. 100-300 mm plinth/wall): place text cleanly outside d2 on extended shelf
                        double shelfOut = tickSz * 0.9 + labelW * 0.55;
                        XY shelfEndPt = new XY(d2.X + dir.X * (shelfOut + labelW * 0.55), d2.Y + dir.Y * (shelfOut + labelW * 0.55));
                        canvas.DrawPolyline(new[] { xf.Apply(d2), xf.Apply(shelfEndPt) }, false, col, 0.16);
                        mid = new XY(d2.X + dir.X * shelfOut + txtNorm.X * textH * 0.35,
                                     d2.Y + dir.Y * shelfOut + txtNorm.Y * textH * 0.35);
                    }
                    else
                    {
                        mid = new XY((d1.X + d2.X) * 0.5 + txtNorm.X * textH * 0.35,
                                     (d1.Y + d2.Y) * 0.5 + txtNorm.Y * textH * 0.35);
                    }
                }

                canvas.DrawText(label, xf.Apply(mid), textH * scaleApprox, xf.ApplyAngle(txtAngle), col, AttachmentPointType.BottomCenter, dimWf, true, dimTextStyle);
                drawn++;
                return;
            }

            if (dim is DimensionRadius dr)
            {
                XY center = new XY(dr.DefinitionPoint.X, dr.DefinitionPoint.Y);
                XY rim = new XY(dr.AngleVertex.X, dr.AngleVertex.Y);
                double rVal = GeometryMath2D.Distance(center, rim);
                if (rVal > 1e-6)
                {
                    canvas.DrawPolyline(new[] { xf.Apply(center), xf.Apply(rim) }, false, col, 0.18);
                    DrawArrowHead(canvas, xf.Apply(rim), xf.Apply(center), tickSz * 1.4 * scaleApprox, col);
                    double ang = Math.Atan2(rim.Y - center.Y, rim.X - center.X);
                    double txtAng = (ang > Math.PI * 0.5 || ang <= -Math.PI * 0.5) ? ang + Math.PI : ang;
                    XY n = new XY(-Math.Sin(txtAng), Math.Cos(txtAng));
                    // Place radius label at 60% toward rim so it clears circle center & any diameter dim
                    XY mid = new XY(center.X + (rim.X - center.X) * 0.60 + n.X * textH * 0.45,
                                    center.Y + (rim.Y - center.Y) * 0.60 + n.Y * textH * 0.45);
                    string rLbl = FormatVal(rVal);
                    if (!rLbl.StartsWith("R", StringComparison.OrdinalIgnoreCase)) rLbl = "R" + rLbl;
                    canvas.DrawText(rLbl, xf.Apply(mid), textH * scaleApprox, xf.ApplyAngle(txtAng), col, AttachmentPointType.BottomCenter, dimWf, true, dimTextStyle);
                    drawn++;
                    return;
                }
            }

            if (dim is DimensionDiameter dd)
            {
                XY p1 = new XY(dd.DefinitionPoint.X, dd.DefinitionPoint.Y);
                XY p2 = new XY(dd.AngleVertex.X, dd.AngleVertex.Y);
                double dVal = GeometryMath2D.Distance(p1, p2);
                if (dVal > 1e-6)
                {
                    canvas.DrawPolyline(new[] { xf.Apply(p1), xf.Apply(p2) }, false, col, 0.18);
                    DrawArrowHead(canvas, xf.Apply(p1), xf.Apply(p2), tickSz * 1.4 * scaleApprox, col);
                    DrawArrowHead(canvas, xf.Apply(p2), xf.Apply(p1), tickSz * 1.4 * scaleApprox, col);
                    double ang = Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);
                    double txtAng = (ang > Math.PI * 0.5 || ang <= -Math.PI * 0.5) ? ang + Math.PI : ang;
                    XY n = new XY(-Math.Sin(txtAng), Math.Cos(txtAng));
                    // Place diameter label slightly off-center (36%) & above line so it clears center intersections
                    XY mid = new XY(p1.X + (p2.X - p1.X) * 0.36 + n.X * textH * 0.45,
                                    p1.Y + (p2.Y - p1.Y) * 0.36 + n.Y * textH * 0.45);
                    string dLbl = FormatVal(dVal);
                    if (!dLbl.StartsWith("Ø", StringComparison.Ordinal)) dLbl = "Ø" + dLbl;
                    canvas.DrawText(dLbl, xf.Apply(mid), textH * scaleApprox, xf.ApplyAngle(txtAng), col, AttachmentPointType.BottomCenter, dimWf, true, dimTextStyle);
                    drawn++;
                    return;
                }
            }

            if (dim is DimensionAngular3Pt dang)
            {
                XY vtx = new XY(dang.AngleVertex.X, dang.AngleVertex.Y);
                XY p1 = new XY(dang.FirstPoint.X, dang.FirstPoint.Y);
                XY p2 = new XY(dang.SecondPoint.X, dang.SecondPoint.Y);
                XY def = new XY(dang.DefinitionPoint.X, dang.DefinitionPoint.Y);
                double arcR = GeometryMath2D.Distance(vtx, def);
                if (arcR > 1e-4)
                {
                    double a1 = Math.Atan2(p1.Y - vtx.Y, p1.X - vtx.X);
                    double a2 = Math.Atan2(p2.Y - vtx.Y, p2.X - vtx.X);
                    double sweep = a2 - a1;
                    while (sweep < 0) sweep += 2.0 * Math.PI;
                    if (sweep > Math.PI) { double t = a1; a1 = a2; a2 = t; sweep = 2.0 * Math.PI - sweep; }

                    var arcPts = CurveFlattening.Sweep(vtx, arcR, a1, sweep, CurveFlattening.Local(canvas.CurveTolerance, xf)).Select(p => xf.Apply(p)).ToList();
                    if (arcPts.Count >= 2)
                    {
                        canvas.DrawPolyline(arcPts, false, col, 0.18);
                        // An arrow lies along the chord under it, whatever the number of points of the arc.
                        double back = Math.Min(sweep / 2, tickSz * 1.2 / arcR);
                        XY OnArc(double a) => xf.Apply(vtx.X + arcR * Math.Cos(a), vtx.Y + arcR * Math.Sin(a));
                        DrawArrowHead(canvas, arcPts[0], OnArc(a1 + back), tickSz * 1.2 * scaleApprox, col);
                        DrawArrowHead(canvas, arcPts[arcPts.Count - 1], OnArc(a1 + sweep - back), tickSz * 1.2 * scaleApprox, col);
                    }
                    double midA = a1 + sweep * 0.5;
                    XY lblPt = new XY(vtx.X + (arcR + textH * 0.9) * Math.Cos(midA), vtx.Y + (arcR + textH * 0.9) * Math.Sin(midA));
                    string aLbl = $"{Math.Round(sweep * 180.0 / Math.PI, 1).ToString(CultureInfo.InvariantCulture)}°";
                    canvas.DrawText(aLbl, xf.Apply(lblPt), textH * scaleApprox, 0.0, col, AttachmentPointType.MiddleCenter, dimWf, true, dimTextStyle);
                    drawn++;
                    return;
                }
            }

            if (dim is DimensionOrdinate dord)
            {
                XY feat = new XY(dord.FeatureLocation.X, dord.FeatureLocation.Y);
                XY lead = new XY(dord.LeaderEndpoint.X, dord.LeaderEndpoint.Y);
                canvas.DrawPolyline(new[] { xf.Apply(feat), xf.Apply(lead) }, false, col, 0.16);
                string oLbl = FormatVal(dord.IsOrdinateTypeX ? feat.X : feat.Y);
                canvas.DrawText(oLbl, xf.Apply(lead), textH * scaleApprox, 0.0, col, AttachmentPointType.BottomLeft, dimWf, true, dimTextStyle);
                drawn++;
                return;
            }

            // Generic fallback for radial / diameter / angular dimensions without Block
            var fbLabel = FormatVal(dim.Measurement);
            canvas.DrawText(
                fbLabel,
                xf.Apply(dim.TextMiddlePoint.X, dim.TextMiddlePoint.Y),
                textH * scaleApprox,
                xf.ApplyAngle(dim.TextRotation),
                col,
                AttachmentPointType.MiddleCenter,
                dimWf,
                true,
                dimTextStyle);
            drawn++;
        }

        private static void DrawGostTick(ICanvas2D canvas, Xform2D xf, XY pt, double dimAngleRad, double tickSize, RgbColor col)
        {
            double tickAng = dimAngleRad + Math.PI * 0.25;
            double half = tickSize * 0.5;
            double dx = Math.Cos(tickAng) * half;
            double dy = Math.Sin(tickAng) * half;
            canvas.DrawPolyline(
                new[] { xf.Apply(pt.X - dx, pt.Y - dy), xf.Apply(pt.X + dx, pt.Y + dy) },
                false, col, 0.40);
        }

        private static void DrawArrowHead(ICanvas2D canvas, XY tipWorld, XY nextWorld, double arrowLenWorld, RgbColor col)
        {
            double dx = nextWorld.X - tipWorld.X;
            double dy = nextWorld.Y - tipWorld.Y;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len < 1e-6) return;
            double al = Math.Min(arrowLenWorld, len * 0.45);
            if (al < 1e-4) return;

            double ux = dx / len, uy = dy / len;
            double nx = -uy, ny = ux;
            double wing = al * 0.24;

            var tri = new List<XY>
            {
                tipWorld,
                new XY(tipWorld.X + ux * al + nx * wing, tipWorld.Y + uy * al + ny * wing),
                new XY(tipWorld.X + ux * al - nx * wing, tipWorld.Y + uy * al - ny * wing)
            };
            canvas.FillPolygon(tri, null, col);
        }

        private static void DrawTableEntity(
            TableEntity tbl,
            ICanvas2D canvas,
            Xform2D xf,
            Layer effLayer,
            HashSet<string> vpFrozenLayers,
            Box2D viewFilter,
            double globalLtScale,
            HashSet<ulong> highlightHandles,
            List<RenderHandleBadge> badgesOut,
            RgbColor col,
            int depth,
            ref int drawn,
            RgbColor? forcedColor,
            BlockStroke? stroke = null)
        {
            if (tbl.Block?.Entities != null && tbl.Block.Entities.Count > 0)
            {
                var childXf = Xform2D.Multiply(xf, Xform2D.FromInsert(tbl));
                DrawEntitySequence(
                    tbl.Block.Entities, canvas, childXf, effLayer, vpFrozenLayers,
                    viewFilter, globalLtScale, highlightHandles, null, depth + 1, ref drawn, forcedColor, parentStroke: stroke);
                return;
            }

            if (tbl.Rows == null || tbl.Columns == null || tbl.Rows.Count == 0 || tbl.Columns.Count == 0)
                return;

            int numRows = tbl.Rows.Count;
            int numCols = tbl.Columns.Count;
            var colWidths = new double[numCols];
            for (int c = 0; c < numCols; c++)
                colWidths[c] = (tbl.Columns[c]?.Width > 1e-4) ? tbl.Columns[c].Width : 25.0;
            var rowHeights = new double[numRows];
            for (int r = 0; r < numRows; r++)
                rowHeights[r] = (tbl.Rows[r]?.Height > 1e-4) ? tbl.Rows[r].Height : 8.0;

            bool flowUp = tbl.Style != null && tbl.Style.FlowDirection == TableFlowDirectionType.Up;
            var colX = new double[numCols + 1];
            colX[0] = 0.0;
            for (int c = 0; c < numCols; c++) colX[c + 1] = colX[c] + colWidths[c];

            var rowYTop = new double[numRows];
            var rowYBot = new double[numRows];
            double curY = 0.0;
            for (int r = 0; r < numRows; r++)
            {
                if (flowUp)
                {
                    rowYBot[r] = curY;
                    rowYTop[r] = curY + rowHeights[r];
                    curY += rowHeights[r];
                }
                else
                {
                    rowYTop[r] = curY;
                    rowYBot[r] = curY - rowHeights[r];
                    curY -= rowHeights[r];
                }
            }

            // Local table transform (respects InsertPoint, HorizontalDirection / Rotation, XScale/YScale)
            double rot = tbl.Rotation;
            if (Math.Abs(tbl.HorizontalDirection.X) > 1e-6 || Math.Abs(tbl.HorizontalDirection.Y) > 1e-6)
                rot = Math.Atan2(tbl.HorizontalDirection.Y, tbl.HorizontalDirection.X);
            double sx = Math.Abs(tbl.XScale) > 1e-6 ? tbl.XScale : 1.0;
            double sy = Math.Abs(tbl.YScale) > 1e-6 ? tbl.YScale : 1.0;
            double cosR = Math.Cos(rot), sinR = Math.Sin(rot);
            var localXf = new Xform2D { M11 = cosR * sx, M12 = -sinR * sy, M21 = sinR * sx, M22 = cosR * sy, Dx = tbl.InsertPoint.X, Dy = tbl.InsertPoint.Y };
            var tblXf = Xform2D.Multiply(xf, localXf);
            double scaleApprox = tblXf.ScaleApprox;

            // Build merged-cell lookup table
            var spanMap = new Dictionary<(int r, int c), (int r0, int c0, int r1, int c1)>();
            if (tbl.MergedCellRanges != null)
            {
                foreach (var mr in tbl.MergedCellRanges)
                {
                    if (mr == null) continue;
                    int r0 = Math.Max(0, Math.Min(mr.TopRowIndex, mr.BottomRowIndex));
                    int r1 = Math.Min(numRows - 1, Math.Max(mr.TopRowIndex, mr.BottomRowIndex));
                    int c0 = Math.Max(0, Math.Min(mr.LeftColumnIndex, mr.RightColumnIndex));
                    int c1 = Math.Min(numCols - 1, Math.Max(mr.LeftColumnIndex, mr.RightColumnIndex));
                    if (r0 > r1 || c0 > c1 || (r0 == r1 && c0 == c1)) continue;
                    for (int rr = r0; rr <= r1; rr++)
                        for (int cc = c0; cc <= c1; cc++)
                            spanMap[(rr, cc)] = (r0, c0, r1, c1);
                }
            }

            TableEntity.Cell GetCell(int r, int c)
            {
                if (r < 0 || r >= numRows || c < 0 || c >= numCols) return null;
                var row = tbl.Rows[r];
                if (row?.Cells == null || c >= row.Cells.Count) return null;
                return row.Cells[c];
            }

            bool darkBg = canvas is SkiaCanvas raster && raster.HasDarkBackground;
            RgbColor ResolveTableColor(ACadSharp.Color c, RgbColor fallback)
            {
                if (_monochromePlotActive || forcedColor.HasValue) return forcedColor ?? col;
                if (c.IsByLayer || c.IsByBlock) return fallback;
                if (c.IsTrueColor) return new RgbColor(c.R, c.G, c.B, col.A);
                if (c.Index >= 1 && c.Index <= 255)
                {
                    var rgb = ACadSharp.Color.GetIndexRGB((byte)c.Index);
                    if (!darkBg && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                        return fallback;
                    return new RgbColor(rgb[0], rgb[1], rgb[2], col.A);
                }
                return fallback;
            }

            IEnumerable<TableStyle.CellStyle> StyleChain(int r, int c)
            {
                var cell = GetCell(r, c);
                if (cell?.StyleOverride != null) yield return cell.StyleOverride;
                if (cell?.Style != null) yield return cell.Style;
                var row = tbl.Rows[r];
                if (row?.CellStyleOverride != null) yield return row.CellStyleOverride;
                if (row?.CellStyle != null) yield return row.CellStyle;
                var colObj = tbl.Columns[c];
                if (colObj?.CellStyleOverride != null) yield return colObj.CellStyleOverride;
                if (colObj?.CellStyle != null) yield return colObj.CellStyle;
                if (tbl.CellStyleOverride != null) yield return tbl.CellStyleOverride;
                if (tbl.Style != null)
                {
                    if (r == 0 && !tbl.Style.SuppressTitle && tbl.Style.TitleCellStyle != null)
                        yield return tbl.Style.TitleCellStyle;
                    else if (((!tbl.Style.SuppressTitle && r == 1) || (tbl.Style.SuppressTitle && r == 0)) && !tbl.Style.SuppressHeaderRow && tbl.Style.HeaderCellStyle != null)
                        yield return tbl.Style.HeaderCellStyle;
                    else if (tbl.Style.DataCellStyle != null)
                        yield return tbl.Style.DataCellStyle;
                    if (tbl.Style.TableCellStyle != null)
                        yield return tbl.Style.TableCellStyle;
                }
            }

            // 1. Cell background fills (draw first so borders and text appear crisply on top)
            for (int r = 0; r < numRows; r++)
            {
                for (int c = 0; c < numCols; c++)
                {
                    int r0 = r, c0 = c, r1 = r, c1 = c;
                    if (spanMap.TryGetValue((r, c), out var sp))
                    {
                        if (sp.r0 != r || sp.c0 != c) continue;
                        r0 = sp.r0; c0 = sp.c0; r1 = sp.r1; c1 = sp.c1;
                    }

                    if (!_monochromePlotActive && !forcedColor.HasValue)
                    {
                        foreach (var cs in StyleChain(r0, c0))
                        {
                            if (cs.IsFillColorOn)
                            {
                                var bg = ResolveTableColor(cs.BackgroundColor, RgbColor.White);
                                if (bg.R < 254 || bg.G < 254 || bg.B < 254)
                                {
                                    double xL = colX[c0], xR = colX[c1 + 1];
                                    double yT = flowUp ? rowYTop[r1] : rowYTop[r0];
                                    double yB = flowUp ? rowYBot[r0] : rowYBot[r1];
                                    canvas.FillPolygon(new[]
                                    {
                                        tblXf.Apply(xL, yT),
                                        tblXf.Apply(xR, yT),
                                        tblXf.Apply(xR, yB),
                                        tblXf.Apply(xL, yB)
                                    }, null, bg);
                                }
                                break;
                            }
                        }
                    }
                }
            }

            // Helper to resolve border visibility, color, and lineweight for one edge
            bool ResolveEdgeStyle(
                TableStyle.CellBorder b1,
                TableStyle.CellBorder b2,
                double defaultLwMm,
                out RgbColor edgeCol,
                out double edgeLwMm)
            {
                edgeCol = col;
                edgeLwMm = defaultLwMm;
                bool inv1 = b1 != null && b1.IsInvisible;
                bool inv2 = b2 != null && b2.IsInvisible;
                if (inv1 && (b2 == null || inv2)) return false;
                if (b1 != null && !b1.IsInvisible && b1.ApplyBorder)
                {
                    edgeCol = ResolveTableColor(b1.Color, col);
                    int lwVal = (int)b1.LineWeight;
                    if (lwVal > 0 && lwVal <= 211) edgeLwMm = lwVal / 100.0;
                    return true;
                }
                if (b2 != null && !b2.IsInvisible && b2.ApplyBorder)
                {
                    edgeCol = ResolveTableColor(b2.Color, col);
                    int lwVal = (int)b2.LineWeight;
                    if (lwVal > 0 && lwVal <= 211) edgeLwMm = lwVal / 100.0;
                    return true;
                }
                if (inv1 || inv2) return false;
                return true;
            }

            TableStyle.CellBorder PickBorder(int r, int c, int side) // 0=Top, 1=Bottom, 2=Left, 3=Right
            {
                if (r < 0 || r >= numRows || c < 0 || c >= numCols) return null;
                foreach (var cs in StyleChain(r, c))
                {
                    TableStyle.CellBorder b = side == 0 ? cs.TopBorder :
                                              side == 1 ? cs.BottomBorder :
                                              side == 2 ? cs.LeftBorder : cs.RightBorder;
                    if (b != null) return b;
                }
                return null;
            }

            // 2. Horizontal edges (skip internal edges strictly inside a merged span)
            for (int r = 0; r <= numRows; r++)
            {
                double y = flowUp ? (r == 0 ? rowYBot[0] : rowYTop[r - 1]) : (r == 0 ? rowYTop[0] : rowYBot[r - 1]);
                double defLw = (r == 0 || r == numRows) ? 0.45 : (r == 1 ? 0.35 : 0.20);
                for (int c = 0; c < numCols; c++)
                {
                    if (r > 0 && r < numRows &&
                        spanMap.TryGetValue((r - 1, c), out var spA) &&
                        spanMap.TryGetValue((r, c), out var spB) &&
                        spA == spB)
                        continue;

                    var bAbove = flowUp ? PickBorder(r, c, 1) : PickBorder(r - 1, c, 1);
                    var bBelow = flowUp ? PickBorder(r - 1, c, 0) : PickBorder(r, c, 0);
                    if (ResolveEdgeStyle(bAbove, bBelow, defLw, out var eCol, out var eLw))
                    {
                        canvas.DrawPolyline(new[] { tblXf.Apply(colX[c], y), tblXf.Apply(colX[c + 1], y) }, false, eCol, eLw);
                    }
                }
            }

            // 3. Vertical edges (skip internal edges strictly inside a merged span)
            for (int c = 0; c <= numCols; c++)
            {
                double x = colX[c];
                double defLw = (c == 0 || c == numCols) ? 0.45 : 0.20;
                for (int r = 0; r < numRows; r++)
                {
                    if (c > 0 && c < numCols &&
                        spanMap.TryGetValue((r, c - 1), out var spL) &&
                        spanMap.TryGetValue((r, c), out var spR) &&
                        spL == spR)
                        continue;

                    double yT = rowYTop[r];
                    double yB = rowYBot[r];
                    var bLeft = PickBorder(r, c - 1, 3);
                    var bRight = PickBorder(r, c, 2);
                    if (ResolveEdgeStyle(bLeft, bRight, defLw, out var eCol, out var eLw))
                    {
                        canvas.DrawPolyline(new[] { tblXf.Apply(x, yT), tblXf.Apply(x, yB) }, false, eCol, eLw);
                    }
                }
            }

            // 4. Cell contents (respecting merged spans, margins, style cascade, 9 alignments, and rich MText)
            for (int r = 0; r < numRows; r++)
            {
                for (int c = 0; c < numCols; c++)
                {
                    int r0 = r, c0 = c, r1 = r, c1 = c;
                    if (spanMap.TryGetValue((r, c), out var sp))
                    {
                        if (sp.r0 != r || sp.c0 != c) continue;
                        r0 = sp.r0; c0 = sp.c0; r1 = sp.r1; c1 = sp.c1;
                    }

                    var cell = GetCell(r0, c0);
                    if (cell == null) continue;
                    string rawTxt = DwgHelpers.ExtractCellText(cell);
                    if (string.IsNullOrWhiteSpace(rawTxt)) continue;
                    if (rawTxt.TrimStart().StartsWith("=", StringComparison.Ordinal))
                        rawTxt = DwgFieldEvaluator.EvaluateTableFormula(tbl, r0, c0, rawTxt);
                    else if (rawTxt.IndexOf("%<\\", StringComparison.Ordinal) >= 0)
                        rawTxt = DwgFieldEvaluator.ResolveEntityText(tbl, rawTxt, _activeFieldDocument ?? tbl.Document, _activeFieldLayoutName);

                    double xL = colX[c0], xR = colX[c1 + 1];
                    double yT = flowUp ? rowYTop[r1] : rowYTop[r0];
                    double yB = flowUp ? rowYBot[r0] : rowYBot[r1];
                    double cw = Math.Abs(xR - xL);
                    double rh = Math.Abs(yT - yB);

                    double padX = Math.Min(cw * 0.08, rh * 0.25);
                    double padY = rh * 0.12;
                    double? styleTh = null;
                    TextStyle cellTs = null;
                    RgbColor txtCol = col;
                    TableStyle.CellAlignmentType align = (r0 == 0 || cw <= 22.0) ? TableStyle.CellAlignmentType.MiddleCenter : TableStyle.CellAlignmentType.MiddleLeft;
                    bool gotAlign = false, gotCol = false, gotPad = false;
                    foreach (var cs in StyleChain(r0, c0))
                    {
                        if (!styleTh.HasValue && cs.TextHeight > 1e-4) styleTh = cs.TextHeight;
                        if (cellTs == null && cs.TextStyle != null) cellTs = cs.TextStyle;
                        if (!gotCol && (!cs.TextColor.IsByLayer || !cs.ContentColor.IsByLayer))
                        {
                            var tc = !cs.TextColor.IsByLayer ? cs.TextColor : cs.ContentColor;
                            if (!tc.IsByBlock) { txtCol = ResolveTableColor(tc, col); gotCol = true; }
                        }
                        if (!gotAlign && cs.CellAlignment != TableStyle.CellAlignmentType.None) { align = cs.CellAlignment; gotAlign = true; }
                        if (!gotPad && (cs.HorizontalMargin > 1e-4 || cs.VerticalMargin > 1e-4))
                        {
                            if (cs.HorizontalMargin > 1e-4) padX = Math.Min(cw * 0.3, cs.HorizontalMargin);
                            if (cs.VerticalMargin > 1e-4) padY = Math.Min(rh * 0.3, cs.VerticalMargin);
                            gotPad = true;
                        }
                    }

                    var tStyle = TextMetrics.ResolveCadTextStyle(cellTs, rawTxt, 0.0);
                    double th = styleTh ?? Math.Min(rh * 0.42, 2.8);
                    double availW = cw - 2.0 * padX;
                    double availH = rh - 2.0 * padY;

                    AttachmentPointType att = AttachmentPointType.MiddleCenter;
                    double ax = xL + cw * 0.5, ay = (yT + yB) * 0.5;
                    switch (align)
                    {
                        case TableStyle.CellAlignmentType.TopLeft:      att = AttachmentPointType.TopLeft;      ax = xL + padX;      ay = yT - padY; break;
                        case TableStyle.CellAlignmentType.TopCenter:    att = AttachmentPointType.TopCenter;    ax = xL + cw * 0.5;  ay = yT - padY; break;
                        case TableStyle.CellAlignmentType.TopRight:     att = AttachmentPointType.TopRight;     ax = xR - padX;      ay = yT - padY; break;
                        case TableStyle.CellAlignmentType.MiddleLeft:   att = AttachmentPointType.MiddleLeft;   ax = xL + padX;      ay = (yT + yB) * 0.5; break;
                        case TableStyle.CellAlignmentType.MiddleCenter: att = AttachmentPointType.MiddleCenter; ax = xL + cw * 0.5;  ay = (yT + yB) * 0.5; break;
                        case TableStyle.CellAlignmentType.MiddleRight:  att = AttachmentPointType.MiddleRight;  ax = xR - padX;      ay = (yT + yB) * 0.5; break;
                        case TableStyle.CellAlignmentType.BottomLeft:   att = AttachmentPointType.BottomLeft;   ax = xL + padX;      ay = yB + padY; break;
                        case TableStyle.CellAlignmentType.BottomCenter: att = AttachmentPointType.BottomCenter; ax = xL + cw * 0.5;  ay = yB + padY; break;
                        case TableStyle.CellAlignmentType.BottomRight:  att = AttachmentPointType.BottomRight;  ax = xR - padX;      ay = yB + padY; break;
                    }

                    // If cell text contains rich MText formatting codes, render with MTextRichRenderer!
                    var fakeMt = new MText
                    {
                        Value = rawTxt,
                        Height = th,
                        RectangleWidth = availW,
                        AttachmentPoint = att,
                        InsertPoint = new XYZ(ax, ay, 0)
                    };
                    if (cellTs != null)
                        fakeMt.Style = cellTs;
                    if (MTextRichRenderer.NeedsRichRenderer(fakeMt))
                    {
                        var tblLayerCol = ResolveLayerColor(effLayer, forcedColor, canvas);
                        MTextRichRenderer.DrawRichMText(fakeMt, cellTs, canvas, tblXf, txtCol, _monochromePlotActive, viewFilter, ref drawn, null, availH, tblLayerCol);
                        continue;
                    }

                    double wf = TextMetrics.ExtractInlineWidthFactor(
                        rawTxt,
                        (cellTs?.Width > 0.05) ? cellTs.Width : TextMetrics.DefaultWidthFactor);
                    string plain = DwgHelpers.DecodeAutoCadControlCodes(DwgHelpers.GetMTextPlain(fakeMt));
                    var cellFont = TrueTypeFontData.ResolveFont(tStyle.FontFamily, tStyle.FontFilename, tStyle.Bold, tStyle.Italic, out _, plain);
                    var lines = TextMetrics.WrapTextToWidth(plain, availW, th, wf, cellFont, includeSafetyMargin: false);
                    double blockH = th + Math.Max(0, lines.Count - 1) * th * TextMetrics.DefaultLineSpacing;
                    if (blockH > availH && blockH > 1e-6)
                    {
                        th *= availH / blockH * 0.95;
                        lines = TextMetrics.WrapTextToWidth(plain, availW, th, wf, cellFont, includeSafetyMargin: false);
                    }
                    double maxW = lines.Count > 0 ? lines.Max(l => TextMetrics.MeasureLineWidth(l, th, wf, cellFont, includeSafetyMargin: false)) : 0.0;
                    if (maxW > availW && maxW > 1e-6)
                        wf = Math.Max(0.15, wf * (availW / maxW) * 0.96);

                    canvas.DrawText(
                        string.Join("\n", lines),
                        tblXf.Apply(ax, ay),
                        th * scaleApprox,
                        tblXf.ApplyAngle(0.0),
                        txtCol,
                        att,
                        wf,
                        false,
                        tStyle);
                }
            }
            drawn++;
        }

        private static void DrawMLineEntity(
            MLine ml,
            ICanvas2D canvas,
            Xform2D xf,
            Layer effLayer,
            RgbColor col,
            double lwMm,
            double[] dashWorld,
            double globalLtScale,
            double scaleApprox,
            ref int drawn)
        {
            if (ml?.Vertices == null || ml.Vertices.Count < 2) return;
            var style = ml.Style;
            var elems = style?.Elements?.ToList();
            if (elems == null || elems.Count == 0)
            {
                elems = new List<MLineStyle.Element>
                {
                    new MLineStyle.Element { Offset = 0.5 },
                    new MLineStyle.Element { Offset = -0.5 }
                };
            }

            double mlScale = Math.Abs(ml.ScaleFactor) > 1e-6 ? ml.ScaleFactor : 1.0;
            double maxOff = elems.Max(e => e.Offset);
            double minOff = elems.Min(e => e.Offset);
            double justShift = ml.Justification == MLineJustification.Top ? -maxOff
                             : ml.Justification == MLineJustification.Bottom ? -minOff
                             : 0.0;

            bool isClosed = ml.Flags.HasFlag(MLineFlags.Closed) && ml.Vertices.Count >= 3;
            int nVert = ml.Vertices.Count;

            XY OffsetVertex(int vi, double elemOff)
            {
                var v = ml.Vertices[vi];
                double effOff = (elemOff + justShift) * mlScale;
                double mx = v.Miter.X, my = v.Miter.Y;
                double mLen = Math.Sqrt(mx * mx + my * my);
                if (mLen < 1e-6)
                {
                    double dx = v.Direction.X, dy = v.Direction.Y;
                    double dLen = Math.Sqrt(dx * dx + dy * dy);
                    if (dLen > 1e-6) { mx = -dy / dLen; my = dx / dLen; }
                    else { mx = 0.0; my = 1.0; }
                }
                else
                {
                    mx /= mLen; my /= mLen;
                }
                return xf.Apply(v.Position.X + mx * effOff, v.Position.Y + my * effOff);
            }

            // Optional fill between outermost elements
            if (style != null && style.Flags.HasFlag(MLineStyleFlags.FillOn) && elems.Count >= 2 && !_monochromePlotActive)
            {
                RgbColor fillCol = col;
                if (style.FillColor.IsTrueColor)
                    fillCol = new RgbColor(style.FillColor.R, style.FillColor.G, style.FillColor.B, col.A);
                else if (style.FillColor.Index >= 1 && style.FillColor.Index <= 255)
                {
                    var rgb = ACadSharp.Color.GetIndexRGB((byte)style.FillColor.Index);
                    fillCol = new RgbColor(rgb[0], rgb[1], rgb[2], col.A);
                }

                var ring = new List<XY>(nVert * 2);
                for (int i = 0; i < nVert; i++) ring.Add(OffsetVertex(i, maxOff));
                for (int i = nVert - 1; i >= 0; i--) ring.Add(OffsetVertex(i, minOff));
                if (ring.Count >= 3)
                    canvas.FillPolygon(ring, null, fillCol);
            }

            // Draw each parallel element
            foreach (var el in elems)
            {
                RgbColor elCol = col;
                if (!_monochromePlotActive)
                {
                    if (el.Color.IsTrueColor) elCol = new RgbColor(el.Color.R, el.Color.G, el.Color.B, col.A);
                    else if (el.Color.Index >= 1 && el.Color.Index <= 255)
                    {
                        var rgb = ACadSharp.Color.GetIndexRGB((byte)el.Color.Index);
                        elCol = new RgbColor(rgb[0], rgb[1], rgb[2], col.A);
                    }
                }
                double[] elDash = el.LineType != null ? GostStandards.ResolveDashPatternUnits(ml, el.LineType, globalLtScale) : dashWorld;
                var pts = new XY[nVert];
                for (int i = 0; i < nVert; i++) pts[i] = OffsetVertex(i, el.Offset);
                canvas.DrawPolyline(pts, isClosed, elCol, lwMm, elDash);
            }

            // Optional miter joints at interior vertices
            if (style != null && style.Flags.HasFlag(MLineStyleFlags.DisplayJoints) && elems.Count >= 2)
            {
                for (int i = 1; i < nVert - 1; i++)
                    canvas.DrawPolyline(new[] { OffsetVertex(i, minOff), OffsetVertex(i, maxOff) }, false, col, lwMm);
            }

            // Start & End caps
            if (!isClosed && style != null && elems.Count >= 2)
            {
                void DrawCap(int vi, bool round, bool square)
                {
                    var pA = OffsetVertex(vi, minOff);
                    var pB = OffsetVertex(vi, maxOff);
                    if (square) canvas.DrawPolyline(new[] { pA, pB }, false, col, lwMm);
                    if (round)
                    {
                        var mid = new XY((pA.X + pB.X) * 0.5, (pA.Y + pB.Y) * 0.5);
                        double r = GeometryMath2D.Distance(pA, pB) * 0.5;
                        if (r > 1e-4)
                        {
                            double a0 = Math.Atan2(pA.Y - mid.Y, pA.X - mid.X);
                            bool outSign = vi == 0;
                            var arcPts = CurveFlattening.Sweep(mid, r, a0, outSign ? -Math.PI : Math.PI, canvas.CurveTolerance);
                            canvas.DrawPolyline(arcPts, false, col, lwMm);
                        }
                    }
                }
                if (!ml.Flags.HasFlag(MLineFlags.NoStartCaps))
                    DrawCap(0, style.Flags.HasFlag(MLineStyleFlags.StartRoundCap), style.Flags.HasFlag(MLineStyleFlags.StartSquareCap));
                if (!ml.Flags.HasFlag(MLineFlags.NoEndCaps))
                    DrawCap(nVert - 1, style.Flags.HasFlag(MLineStyleFlags.EndRoundCap), style.Flags.HasFlag(MLineStyleFlags.EndSquareCap));
            }
            drawn++;
        }

        private static void DrawPointEntity(
            Point ptEnt,
            Layer effLayer,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            Box2D viewFilter,
            double scaleApprox,
            ref int drawn)
        {
            if (effLayer != null && effLayer.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase))
                return;

            var doc = ptEnt.Document;
            int pdmode = doc?.Header != null ? doc.Header.PointDisplayMode : 0;
            double pdsize = doc?.Header != null ? doc.Header.PointDisplaySize : 0.0;
            int baseMode = pdmode & 0x1F;
            if (baseMode == 1 && (pdmode & 96) == 0) return; // invisible point

            var p = xf.Apply(ptEnt.Location);
            double viewH = viewFilter.IsValid ? viewFilter.Height : 200.0;
            double r = pdsize > 1e-6 ? (pdsize * 0.5 * scaleApprox)
                     : pdsize < -1e-6 ? (Math.Abs(pdsize) / 100.0 * viewH * 0.5)
                     : Math.Max(0.4 * canvas.UnitsPerMm, viewH * 0.015);
            double lw = lwMm;

            if (baseMode == 0)
            {
                double dot = Math.Max(0.2 * canvas.UnitsPerMm, lw * canvas.UnitsPerMm * 0.8);
                canvas.DrawPolyline(new[] { new XY(p.X - dot, p.Y), new XY(p.X + dot, p.Y) }, false, col, lw);
            }
            else if (baseMode == 2) // plus +
            {
                canvas.DrawPolyline(new[] { new XY(p.X - r, p.Y), new XY(p.X + r, p.Y) }, false, col, lw);
                canvas.DrawPolyline(new[] { new XY(p.X, p.Y - r), new XY(p.X, p.Y + r) }, false, col, lw);
            }
            else if (baseMode == 3) // cross ×
            {
                double d = r * 0.7071;
                canvas.DrawPolyline(new[] { new XY(p.X - d, p.Y - d), new XY(p.X + d, p.Y + d) }, false, col, lw);
                canvas.DrawPolyline(new[] { new XY(p.X - d, p.Y + d), new XY(p.X + d, p.Y - d) }, false, col, lw);
            }
            else if (baseMode == 4) // vertical tick '
            {
                canvas.DrawPolyline(new[] { p, new XY(p.X, p.Y + r) }, false, col, lw);
            }

            if ((pdmode & 32) != 0) // circle
            {
                var cPts = CurveFlattening.Sweep(p, r, 0.0, Math.PI * 2.0, canvas.CurveTolerance);
                canvas.DrawPolyline(cPts, true, col, lw);
            }
            if ((pdmode & 64) != 0) // square
            {
                canvas.DrawPolyline(new[]
                {
                    new XY(p.X - r, p.Y - r),
                    new XY(p.X + r, p.Y - r),
                    new XY(p.X + r, p.Y + r),
                    new XY(p.X - r, p.Y + r)
                }, true, col, lw);
            }
            drawn++;
        }

        private static string DecodeGdtToleranceText(string raw)
        {
            if (string.IsNullOrEmpty(raw)) return "";
            var s = System.Text.RegularExpressions.Regex.Replace(
                raw,
                @"\{\\F[^;]*gdt[^;]*;([^}]*)\}",
                m =>
                {
                    var sb = new System.Text.StringBuilder();
                    foreach (char ch in m.Groups[1].Value)
                    {
                        switch (char.ToLowerInvariant(ch))
                        {
                            case 'n': sb.Append('⌀'); break;
                            case 'j': sb.Append('⌖'); break;
                            case 'f': sb.Append('∥'); break;
                            case 'b': sb.Append('⊥'); break;
                            case 'a': sb.Append('∠'); break;
                            case 'e': sb.Append('○'); break;
                            case 'g': sb.Append('⌭'); break;
                            case 'k': sb.Append('⌒'); break;
                            case 'd': sb.Append('⌓'); break;
                            case 'h': sb.Append('↗'); break;
                            case 't': sb.Append('⌰'); break;
                            case 'm': sb.Append('Ⓜ'); break;
                            case 'l': sb.Append('Ⓛ'); break;
                            case 's': sb.Append('Ⓢ'); break;
                            case 'c': sb.Append('⏥'); break;
                            case 'u': sb.Append('⏤'); break;
                            case 'r': sb.Append('◎'); break;
                            case 'i': sb.Append('⌯'); break;
                            case 'p': sb.Append('Ⓟ'); break;
                            default: sb.Append(ch); break;
                        }
                    }
                    return sb.ToString();
                },
                System.Text.RegularExpressions.RegexOptions.IgnoreCase);
            return DwgHelpers.DecodeAutoCadControlCodes(DwgHelpers.GetMTextPlain(new MText { Value = s })).Trim();
        }

        private static void DrawToleranceEntity(
            Tolerance tol,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double scaleApprox,
            ref int drawn)
        {
            if (tol == null) return;
            string raw = tol.Text ?? "";
            if (string.IsNullOrWhiteSpace(raw)) return;

            double dimScale = tol.Style?.ScaleFactor > 1e-4 ? tol.Style.ScaleFactor : 1.0;
            double th = (tol.Style?.TextHeight > 1e-6 ? tol.Style.TextHeight : 2.5) * dimScale;
            double rowH = th * 2.0;
            double rot = (Math.Abs(tol.Direction.X) > 1e-6 || Math.Abs(tol.Direction.Y) > 1e-6)
                ? Math.Atan2(tol.Direction.Y, tol.Direction.X)
                : 0.0;
            double cos = Math.Cos(rot), sin = Math.Sin(rot);
            XY ToWorld(double lx, double ly) =>
                xf.Apply(tol.InsertionPoint.X + lx * cos - ly * sin, tol.InsertionPoint.Y + lx * sin + ly * cos);

            var rows = raw.Replace("\\P", "\n").Replace("\\p", "\n").Replace("\r\n", "\n").Split('\n');
            double lw = lwMm;
            for (int ri = 0; ri < rows.Length; ri++)
            {
                var cells = rows[ri].Split(new[] { "%%v", "%%V" }, StringSplitOptions.None);
                double yTop = -ri * rowH;
                double yBot = yTop - rowH;
                double x = 0.0;
                for (int ci = 0; ci < cells.Length; ci++)
                {
                    string txt = DecodeGdtToleranceText(cells[ci]);
                    double w = Math.Max(rowH, TextMetrics.MeasureLineWidth(txt, th, TextMetrics.DefaultWidthFactor) + th * 1.1);
                    canvas.DrawPolyline(new[]
                    {
                        ToWorld(x, yTop),
                        ToWorld(x + w, yTop),
                        ToWorld(x + w, yBot),
                        ToWorld(x, yBot)
                    }, true, col, lw);
                    if (!string.IsNullOrWhiteSpace(txt))
                    {
                        canvas.DrawText(
                            txt,
                            ToWorld(x + w * 0.5, (yTop + yBot) * 0.5),
                            th * scaleApprox,
                            xf.ApplyAngle(rot),
                            col,
                            AttachmentPointType.MiddleCenter,
                            TextMetrics.DefaultWidthFactor);
                    }
                    x += w;
                }
            }
            drawn++;
        }

        private static void DrawShapeEntity(
            Shape sh,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double scaleApprox,
            ref int drawn)
        {
            if (sh == null) return;
            var pos = xf.Apply(sh.InsertionPoint.X, sh.InsertionPoint.Y);
            double worldSize = (sh.Size > 1e-9 ? sh.Size : 1.0) * scaleApprox;
            string fn = sh.ShapeStyle?.Filename;
            if (string.IsNullOrWhiteSpace(fn) && !string.IsNullOrWhiteSpace(sh.ShapeStyle?.Name))
                fn = sh.ShapeStyle.Name + ".shx";

            var shx = ShxFont.TryResolve(fn);
            bool ok = shx != null && shx.TryDrawShapeByName(
                canvas,
                sh.ShapeStyle?.Name,
                pos,
                worldSize,
                xf.ApplyAngle(sh.Rotation),
                sh.RelativeXScale > 1e-4 ? sh.RelativeXScale : 1.0,
                sh.ObliqueAngle,
                col,
                lwMm);
            if (!ok)
            {
                double r = worldSize * 0.5;
                canvas.DrawPolyline(new[] { new XY(pos.X - r, pos.Y - r), new XY(pos.X + r, pos.Y + r) }, false, col, lwMm);
                canvas.DrawPolyline(new[] { new XY(pos.X - r, pos.Y + r), new XY(pos.X + r, pos.Y - r) }, false, col, lwMm);
            }
            drawn++;
        }

        private static void DrawInfiniteLineEntity(
            XYZ origin,
            XYZ dir,
            bool isRay,
            Entity ent,
            BlockStroke stroke,
            double globalLtScale,
            double scaleApprox,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double[] dashWorld,
            Box2D viewFilter,
            ref int drawn)
        {
            var p0 = xf.Apply(origin.X, origin.Y);
            var p1 = xf.Apply(origin.X + dir.X, origin.Y + dir.Y);
            double dx = p1.X - p0.X, dy = p1.Y - p0.Y;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len < 1e-9) return;
            dx /= len; dy /= len;

            Box2D box = viewFilter.IsValid
                ? viewFilter.Inflate(Math.Max(1.0, viewFilter.Width * 0.05), Math.Max(1.0, viewFilter.Height * 0.05))
                : new Box2D(p0.X - 500, p0.Y - 500, p0.X + 500, p0.Y + 500);

            double tMin = isRay ? 0.0 : -1e12;
            double tMax = 1e12;

            bool ClipTest(double p, double q)
            {
                if (Math.Abs(p) < 1e-12) return q >= 0.0;
                double t = q / p;
                if (p < 0.0) { if (t > tMax) return false; if (t > tMin) tMin = t; }
                else { if (t < tMin) return false; if (t < tMax) tMax = t; }
                return true;
            }

            if (ClipTest(-dx, p0.X - box.MinX) &&
                ClipTest(dx, box.MaxX - p0.X) &&
                ClipTest(-dy, p0.Y - box.MinY) &&
                ClipTest(dy, box.MaxY - p0.Y) &&
                tMax >= tMin)
            {
                var a = new XY(p0.X + dx * tMin, p0.Y + dy * tMin);
                var b = new XY(p0.X + dx * tMax, p0.Y + dy * tMax);
                DrawStrokedCurve(new[] { a, b }, false, ent, stroke, globalLtScale, scaleApprox, canvas, col, lwMm, dashWorld);
                drawn++;
            }
        }

        private static void DrawPdfUnderlayEntity(
            PdfUnderlay pdf,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double colorFade,
            string currentHostDir,
            ref int drawn)
        {
            PdfUnderlayRenderer.Draw(pdf, canvas, xf, col, lwMm, colorFade, currentHostDir, _monochromePlotActive, ref drawn);
        }

        private static void DrawOle2FrameEntity(
            Ole2Frame ole,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double colorFade,
            ref int drawn)
        {
            if (ole == null) return;
            double x0 = Math.Min(ole.UpperLeftCorner.X, ole.LowerRightCorner.X);
            double x1 = Math.Max(ole.UpperLeftCorner.X, ole.LowerRightCorner.X);
            double y0 = Math.Min(ole.UpperLeftCorner.Y, ole.LowerRightCorner.Y);
            double y1 = Math.Max(ole.UpperLeftCorner.Y, ole.LowerRightCorner.Y);
            if (x1 - x0 < 1e-6 || y1 - y0 < 1e-6) return;

            var pBL = xf.Apply(x0, y0);
            var pBR = xf.Apply(x1, y0);
            var pTR = xf.Apply(x1, y1);
            var pTL = xf.Apply(x0, y1);

            // Attempt to extract an embedded PNG/JPEG/BMP preview stream from OleData / BinaryData
            string tmpPng = null;
            bool drewImage = false;
            try
            {
                using (var bmp = TryDecodeEmbeddedOleImage(ole.OleData) ?? TryDecodeEmbeddedOleImage(ole.BinaryData))
                {
                    if (bmp != null)
                    {
                        tmpPng = Path.Combine(Path.GetTempPath(), "aidwg_ole_" + Guid.NewGuid().ToString("N") + ".png");
                        using (var img = SKImage.FromBitmap(bmp))
                        using (var data = img.Encode(SKEncodedImageFormat.Png, 92))
                        using (var fs = File.Open(tmpPng, FileMode.Create, FileAccess.Write))
                        {
                            data.SaveTo(fs);
                        }
                        canvas.DrawRasterImage(tmpPng, pBL, pTL, pTR, colorFade);
                        drewImage = true;
                    }
                }
            }
            catch
            {
                drewImage = false;
            }
            finally
            {
                if (!string.IsNullOrEmpty(tmpPng))
                {
                    try { if (File.Exists(tmpPng)) File.Delete(tmpPng); } catch { }
                }
            }

            if (!drewImage)
            {
                DrawReport.Add(ole, "ole_content_not_drawn");
                var bgFill = new RgbColor(246, 248, 251, col.A);
                canvas.FillPolygon(new[] { pBL, pBR, pTR, pTL }, null, bgFill);
                var frameCol = ApplyWhiteFade(col, Math.Max(0.25, colorFade));
                canvas.DrawPolyline(new[] { pBL, pBR, pTR, pTL }, true, frameCol, lwMm, new[] { 2.5 * canvas.UnitsPerMm, 1.5 * canvas.UnitsPerMm });
                string srcApp = string.IsNullOrWhiteSpace(ole.SourceApplication) ? "OLE Object" : ole.SourceApplication.Trim();
                string lbl = $"[OLE: {srcApp}]";
                var center = new XY((pBL.X + pTR.X) * 0.5, (pBL.Y + pTR.Y) * 0.5);
                double boxH = GeometryMath2D.Distance(pBL, pTL);
                double boxW = GeometryMath2D.Distance(pBL, pBR);
                double th = Math.Min(boxH * 0.16, Math.Min(boxW / Math.Max(6, lbl.Length) * 1.15, 6.0 * canvas.UnitsPerMm));
                canvas.DrawText(lbl, center, th, 0.0, frameCol, AttachmentPointType.MiddleCenter, 0.85);
            }
            drawn++;
        }

        private static SKBitmap TryDecodeEmbeddedOleImage(byte[] bytes)
        {
            if (bytes == null || bytes.Length < 32) return null;

            // 1. Scan for PNG signature (89 50 4E 47 0D 0A 1A 0A) .. IEND chunk
            for (int i = 0; i <= bytes.Length - 24; i++)
            {
                if (bytes[i] == 0x89 && bytes[i + 1] == 0x50 && bytes[i + 2] == 0x4E && bytes[i + 3] == 0x47 &&
                    bytes[i + 4] == 0x0D && bytes[i + 5] == 0x0A && bytes[i + 6] == 0x1A && bytes[i + 7] == 0x0A)
                {
                    int end = FindSubBytes(bytes, i + 8, new byte[] { 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82 });
                    if (end > i)
                    {
                        int len = (end + 8) - i;
                        var slice = new byte[len];
                        Buffer.BlockCopy(bytes, i, slice, 0, len);
                        var bmp = SKBitmap.Decode(slice);
                        if (bmp != null && bmp.Width > 0 && bmp.Height > 0) return bmp;
                        bmp?.Dispose();
                    }
                }
            }

            // 2. Scan for JPEG signature (FF D8 FF) .. (FF D9)
            for (int i = 0; i <= bytes.Length - 16; i++)
            {
                if (bytes[i] == 0xFF && bytes[i + 1] == 0xD8 && bytes[i + 2] == 0xFF)
                {
                    for (int j = bytes.Length - 2; j > i + 16; j--)
                    {
                        if (bytes[j] == 0xFF && bytes[j + 1] == 0xD9)
                        {
                            int len = (j + 2) - i;
                            var slice = new byte[len];
                            Buffer.BlockCopy(bytes, i, slice, 0, len);
                            var bmp = SKBitmap.Decode(slice);
                            if (bmp != null && bmp.Width > 0 && bmp.Height > 0) return bmp;
                            bmp?.Dispose();
                            break;
                        }
                    }
                }
            }

            // 3. Scan for BMP signature ('B', 'M') with valid file size header
            for (int i = 0; i <= bytes.Length - 54; i++)
            {
                if (bytes[i] == 0x42 && bytes[i + 1] == 0x4D)
                {
                    int fileSize = bytes[i + 2] | (bytes[i + 3] << 8) | (bytes[i + 4] << 16) | (bytes[i + 5] << 24);
                    if (fileSize >= 54 && fileSize <= bytes.Length - i)
                    {
                        var slice = new byte[fileSize];
                        Buffer.BlockCopy(bytes, i, slice, 0, fileSize);
                        var bmp = SKBitmap.Decode(slice);
                        if (bmp != null && bmp.Width > 0 && bmp.Height > 0) return bmp;
                        bmp?.Dispose();
                    }
                }
            }

            return null;
        }

        private static int FindSubBytes(byte[] haystack, int start, byte[] needle)
        {
            int limit = haystack.Length - needle.Length;
            for (int i = start; i <= limit; i++)
            {
                bool ok = true;
                for (int j = 0; j < needle.Length; j++)
                {
                    if (haystack[i + j] != needle[j]) { ok = false; break; }
                }
                if (ok) return i;
            }
            return -1;
        }

        private static void DrawFace3DEntity(Face3D f, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, double[] dashWorld, ref int drawn)
        {
            var p1 = xf.Apply(f.FirstCorner);
            var p2 = xf.Apply(f.SecondCorner);
            var p3 = xf.Apply(f.ThirdCorner);
            var p4 = xf.Apply(f.FourthCorner);
            bool isTri = GeometryMath2D.Distance(p3, p4) < 1e-6;

            if (!f.Flags.HasFlag(InvisibleEdgeFlags.First))
                canvas.DrawPolyline(new[] { p1, p2 }, false, col, lwMm, dashWorld);
            if (!f.Flags.HasFlag(InvisibleEdgeFlags.Second))
                canvas.DrawPolyline(new[] { p2, p3 }, false, col, lwMm, dashWorld);
            if (!isTri && !f.Flags.HasFlag(InvisibleEdgeFlags.Third))
                canvas.DrawPolyline(new[] { p3, p4 }, false, col, lwMm, dashWorld);
            if (!f.Flags.HasFlag(InvisibleEdgeFlags.Fourth))
                canvas.DrawPolyline(new[] { isTri ? p3 : p4, p1 }, false, col, lwMm, dashWorld);
            drawn++;
        }

        private static void DrawPolyfaceMeshEntity(PolyfaceMesh pfm, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, double[] dashWorld, ref int drawn)
        {
            if (pfm?.Vertices == null || pfm.Faces == null) return;
            var verts = pfm.Vertices.ToList();
            if (verts.Count == 0) return;
            var idxs = new List<int>(4);
            foreach (var face in pfm.Faces)
            {
                if (face == null) continue;
                idxs.Clear();
                if (face.Index1 != 0) idxs.Add(face.Index1);
                if (face.Index2 != 0) idxs.Add(face.Index2);
                if (face.Index3 != 0) idxs.Add(face.Index3);
                if (face.Index4 != 0) idxs.Add(face.Index4);
                int n = idxs.Count;
                if (n < 2) continue;
                for (int i = 0; i < n; i++)
                {
                    int rawA = idxs[i];
                    if (rawA < 0) continue; // negative index marks invisible edge in DXF spec
                    int rawB = idxs[(i + 1) % n];
                    int a = Math.Abs(rawA) - 1;
                    int b = Math.Abs(rawB) - 1;
                    if (a >= 0 && a < verts.Count && b >= 0 && b < verts.Count)
                    {
                        var pa = xf.Apply(verts[a].Location);
                        var pb = xf.Apply(verts[b].Location);
                        canvas.DrawPolyline(new[] { pa, pb }, false, col, lwMm, dashWorld);
                    }
                }
            }
            drawn++;
        }

        private static void DrawPolygonMeshEntity(PolygonMesh pgm, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, double[] dashWorld, ref int drawn)
        {
            if (pgm?.Vertices == null) return;
            var verts = pgm.Vertices.ToList();
            int m = pgm.MVertexCount;
            int n = pgm.NVertexCount;
            if (m <= 0 || n <= 0 || verts.Count < m * n) return;
            bool closeM = pgm.Flags.HasFlag(PolylineFlags.ClosedPolylineOrClosedPolygonMeshInM);
            bool closeN = pgm.Flags.HasFlag(PolylineFlags.ClosedPolygonMeshInN);

            for (int i = 0; i < m; i++)
            {
                var row = new XY[n];
                for (int j = 0; j < n; j++)
                    row[j] = xf.Apply(verts[i * n + j].Location);
                canvas.DrawPolyline(row, closeN, col, lwMm, dashWorld);
            }
            for (int j = 0; j < n; j++)
            {
                var colPts = new XY[m];
                for (int i = 0; i < m; i++)
                    colPts[i] = xf.Apply(verts[i * n + j].Location);
                canvas.DrawPolyline(colPts, closeM, col, lwMm, dashWorld);
            }
            drawn++;
        }

        private static void DrawMeshEntity(Mesh mesh, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, double[] dashWorld, ref int drawn)
        {
            if (mesh?.Vertices == null || mesh.Vertices.Count == 0) return;
            int vc = mesh.Vertices.Count;
            if (mesh.Faces != null && mesh.Faces.Count > 0)
            {
                foreach (var face in mesh.Faces)
                {
                    if (face == null || face.Length < 2) continue;
                    var pts = new List<XY>(face.Length);
                    foreach (int idx in face)
                    {
                        if (idx >= 0 && idx < vc)
                            pts.Add(xf.Apply(mesh.Vertices[idx]));
                    }
                    if (pts.Count >= 2)
                        canvas.DrawPolyline(pts, pts.Count >= 3, col, lwMm, dashWorld);
                }
            }
            else if (mesh.Edges != null && mesh.Edges.Count > 0)
            {
                foreach (var edge in mesh.Edges)
                {
                    if (edge.Start >= 0 && edge.Start < vc && edge.End >= 0 && edge.End < vc)
                    {
                        var pa = xf.Apply(mesh.Vertices[edge.Start]);
                        var pb = xf.Apply(mesh.Vertices[edge.End]);
                        canvas.DrawPolyline(new[] { pa, pb }, false, col, lwMm, dashWorld);
                    }
                }
            }
            drawn++;
        }

        private static void DrawProxyGraphics(Entity ent, ICanvas2D canvas, Xform2D xf, RgbColor col, double lwMm, Box2D viewFilter, ref int drawn)
        {
            ProxyGraphicsRenderer.Draw(ent, canvas, xf, col, lwMm, viewFilter, _monochromePlotActive, ref drawn);
        }

        /// <summary>
        /// When AutoCAD recorded a single-line VerticalHeight (<= 1.65 * capHeight) for an MText without
        /// explicit line breaks, slightly compress WidthFactor instead of wrapping into 2 vertical lines
        /// when substitute font metrics are marginally wider than the original AutoCAD font.
        /// </summary>
        private static double FitWidthFactorIfAutoCadSingleLine(
            string plain,
            MText mt,
            double capHeight,
            double rectWidth,
            double widthFactor,
            TrueTypeFontData fontOverride,
            TextRenderStyle style)
        {
            if (mt == null || string.IsNullOrEmpty(plain) || plain.IndexOf('\n') >= 0 ||
                rectWidth <= capHeight * 1.1 || capHeight <= 1e-6)
                return widthFactor;
            if (mt.VerticalHeight < capHeight * 0.55 || mt.VerticalHeight > capHeight * 1.65)
                return widthFactor;

            ShxFont shxFont = !string.IsNullOrWhiteSpace(style.FontFilename)
                ? ShxFont.TryResolve(style.FontFilename)
                : null;
            double unwrappedW = (shxFont != null && shxFont.SupportsText(plain))
                ? shxFont.MeasureLineWidth(plain, capHeight, widthFactor)
                : TextMetrics.MeasureLineWidth(plain, capHeight, widthFactor, fontOverride, includeSafetyMargin: false);
            if (unwrappedW <= rectWidth * 1.02)
                return widthFactor;

            double targetW = (mt.HorizontalWidth >= capHeight * 0.8 && mt.HorizontalWidth <= rectWidth * 1.06)
                ? Math.Min(rectWidth, mt.HorizontalWidth * 1.02)
                : rectWidth;
            double scale = targetW / unwrappedW;
            if (scale >= 0.35 && scale < 1.0)
                return Math.Max(0.10, widthFactor * scale);
            return widthFactor;
        }

        /// <summary>Lines of the %%u and %%o switches in single-line text (each code turns its line on and off).</summary>
        private static void DrawTextOverUnderline(ICanvas2D canvas, string raw, XY anchor, double capH, double widthFactor,
            double rot, AttachmentPointType att, TextRenderStyle style, RgbColor col)
        {
            if (raw == null || (raw.IndexOf("%%u", StringComparison.OrdinalIgnoreCase) < 0 &&
                                raw.IndexOf("%%o", StringComparison.OrdinalIgnoreCase) < 0)) return;

            var shx = string.IsNullOrWhiteSpace(style.FontFilename) ? null : ShxFont.TryResolve(style.FontFilename);
            double Width(string s)
            {
                string t = DwgHelpers.DecodeAutoCadControlCodes(s);
                if (t.Length == 0) return 0.0;
                if (shx != null && shx.SupportsText(t)) return shx.MeasureLineWidth(t, capH, widthFactor);
                var font = TrueTypeFontData.ResolveFont(style.FontFamily, style.FontFilename, style.Bold, style.Italic, out _, t);
                return TextMetrics.MeasureLineWidth(t, capH, widthFactor, font, includeSafetyMargin: false);
            }

            bool center = att == AttachmentPointType.TopCenter || att == AttachmentPointType.MiddleCenter || att == AttachmentPointType.BottomCenter;
            bool right = att == AttachmentPointType.TopRight || att == AttachmentPointType.MiddleRight || att == AttachmentPointType.BottomRight;
            bool top = att == AttachmentPointType.TopLeft || att == AttachmentPointType.TopCenter || att == AttachmentPointType.TopRight;
            bool middle = att == AttachmentPointType.MiddleLeft || att == AttachmentPointType.MiddleCenter || att == AttachmentPointType.MiddleRight;
            double x0 = Width(raw) * (center ? -0.5 : right ? -1.0 : 0.0);
            double y0 = top ? -capH : middle ? -capH * 0.5 : 0.0;
            double cos = Math.Cos(rot), sin = Math.Sin(rot);
            double lw = Math.Max(0.09, Math.Min(0.5, capH / Math.Max(1e-9, canvas.UnitsPerMm) * 0.08));
            void Rule(int from, int to, double y)
            {
                double a = x0 + Width(raw.Substring(0, from)), b = x0 + Width(raw.Substring(0, to));
                if (b <= a) return;
                canvas.DrawPolyline(new[]
                {
                    new XY(anchor.X + a * cos - (y0 + y) * sin, anchor.Y + a * sin + (y0 + y) * cos),
                    new XY(anchor.X + b * cos - (y0 + y) * sin, anchor.Y + b * sin + (y0 + y) * cos)
                }, false, col, lw);
            }

            foreach (var (code, y) in new[] { ('u', -0.2 * capH), ('o', 1.2 * capH) })
            {
                int start = -1;
                for (int i = 0; i + 2 < raw.Length; i++)
                {
                    if (raw[i] != '%' || raw[i + 1] != '%') continue;
                    if (char.ToLowerInvariant(raw[i + 2]) == code)
                    {
                        if (start < 0) start = i;
                        else { Rule(start, i, y); start = -1; }
                    }
                    i += 2;
                }
                if (start >= 0) Rule(start, raw.Length, y);
            }
        }

        private static string WrapTextIfNeeded(
            string plain,
            double capHeight,
            double rectWidth,
            double widthFactor = TextMetrics.DefaultWidthFactor,
            TrueTypeFontData fontOverride = null,
            TextRenderStyle? style = null)
        {
            if (string.IsNullOrEmpty(plain) || rectWidth <= capHeight * 1.1 || capHeight <= 1e-6)
                return plain;

            ShxFont shxFont = (style.HasValue && !string.IsNullOrWhiteSpace(style.Value.FontFilename))
                ? ShxFont.TryResolve(style.Value.FontFilename)
                : null;
            double MeasureExact(string ln)
            {
                if (shxFont != null && shxFont.SupportsText(ln))
                    return shxFont.MeasureLineWidth(ln, capHeight, widthFactor);
                return TextMetrics.MeasureLineWidth(ln, capHeight, widthFactor, fontOverride, includeSafetyMargin: false);
            }

            // Avoid re-wrapping if every existing line already fits within rectWidth (with 4% tolerance)
            var existingLines = plain.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            bool allFit = true;
            foreach (var l in existingLines)
            {
                if (MeasureExact(l) > rectWidth * 1.04)
                {
                    allFit = false;
                    break;
                }
            }
            if (allFit) return string.Join("\n", existingLines);

            var outLines = TextMetrics.WrapAtSpaces(plain, rectWidth * 1.04, MeasureExact);
            return string.Join("\n", outLines);
        }

        private static Box2D FindAxesIntersectionBounds(IEnumerable<Entity> entities, HashSet<string> wantedLabels)
        {
            var box = Box2D.Empty;
            if (entities == null) return box;

            void Scan(IEnumerable<Entity> seq, Xform2D xf, int depth)
            {
                if (seq == null || depth > 3) return;
                foreach (var e in seq)
                {
                    if (e == null) continue;
                    if (e is TextEntity te && wantedLabels.Contains((te.Value ?? "").Trim()))
                        box.Include(xf.Apply(te.InsertPoint.X, te.InsertPoint.Y));
                    else if (e is MText mt && wantedLabels.Contains(DwgHelpers.GetMTextPlain(mt)))
                        box.Include(xf.Apply(mt.InsertPoint.X, mt.InsertPoint.Y));
                    else if (e is Insert ins)
                    {
                        if (ins.Attributes != null)
                        {
                            foreach (var att in ins.Attributes)
                                if (att != null && wantedLabels.Contains((att.Value ?? "").Trim()))
                                    box.Include(xf.Apply(att.InsertPoint.X, att.InsertPoint.Y));
                        }
                        if (ins.Block?.Entities != null)
                            Scan(ins.Block.Entities, Xform2D.Multiply(xf, Xform2D.FromInsert(ins)), depth + 1);
                    }
                }
            }

            Scan(entities, Xform2D.Identity, 0);
            return box;
        }

        private static Box2D FindTextQueryBounds(IEnumerable<Entity> entities, string query, HashSet<ulong> matchedHandles)
        {
            var box = Box2D.Empty;
            if (entities == null || string.IsNullOrWhiteSpace(query)) return box;

            foreach (var e in entities)
            {
                if (e == null) continue;
                bool hit = false;
                if (e is TextEntity te && (te.Value ?? "").IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0)
                    hit = true;
                else if (e is MText mt && DwgHelpers.GetMTextPlain(mt).IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0)
                    hit = true;
                else if (e is MultiLeader ml && (ml.ContextData?.TextLabel ?? "").IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0)
                    hit = true;
                else if (e is Insert ins && ins.Attributes != null &&
                         ins.Attributes.Any(a => a != null && (a.Value ?? "").IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0))
                    hit = true;

                if (hit)
                {
                    matchedHandles?.Add(e.Handle);
                    box.Include(GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity));
                }
            }
            return box;
        }

        internal static void DrawCoordinateGridOverlay(SkiaCanvas canvas, Box2D bounds)
        {
            var g = canvas.RawCanvas;
            double span = Math.Max(bounds.Width, bounds.Height);
            double rawStep = span / 8.0;
            double mag = Math.Pow(10.0, Math.Floor(Math.Log10(Math.Max(1e-5, rawStep))));
            double norm = rawStep / mag;
            double step = (norm <= 1.5 ? 1.0 : (norm <= 3.5 ? 2.5 : (norm <= 7.5 ? 5.0 : 10.0))) * mag;
            int dec = step < 0.01 ? 3 : (step < 0.1 ? 2 : (step < 1.0 ? 1 : 0));

            using (var dotEffect = SKPathEffect.CreateDash(new[] { 1.5f, 3.0f }, 0f))
            using (var gridPen = new SKPaint { Color = new SKColor(100, 140, 190, 52), StrokeWidth = 1f, Style = SKPaintStyle.Stroke, PathEffect = dotEffect })
            using (var font = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: true), 10.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
            using (var labelBg = new SKPaint { Color = new SKColor(255, 255, 255, 205), Style = SKPaintStyle.Fill })
            using (var labelBrush = new SKPaint { Color = new SKColor(45, 70, 110, 215), Style = SKPaintStyle.Fill, IsAntialias = true })
            {
                float textH = SkiaCanvas.MeasureTextHeight(font);
                double startX = Math.Ceiling(bounds.MinX / step) * step;
                for (double x = startX; x <= bounds.MaxX + step * 1e-6; x += step)
                {
                    var pTop = canvas.WorldToScreen(x, bounds.MaxY);
                    var pBot = canvas.WorldToScreen(x, bounds.MinY);
                    g.DrawLine(pTop.X, pTop.Y, pBot.X, pBot.Y, gridPen);
                    string lbl = Math.Round(x, dec).ToString(CultureInfo.InvariantCulture);
                    float w = font.MeasureText(lbl);
                    float lx = Math.Max(2f, Math.Min(canvas.ImageWidth - w - 2f, pBot.X - w * 0.5f));
                    float ly = Math.Min(canvas.ImageHeight - textH - 2f, pBot.Y + 2f);
                    g.DrawRect(SKRect.Create(lx - 1f, ly, w + 2f, textH), labelBg);
                    SkiaCanvas.DrawTextTopLeft(g, lbl, font, labelBrush, lx, ly);
                }

                double startY = Math.Ceiling(bounds.MinY / step) * step;
                for (double y = startY; y <= bounds.MaxY + step * 1e-6; y += step)
                {
                    var pLeft = canvas.WorldToScreen(bounds.MinX, y);
                    var pRight = canvas.WorldToScreen(bounds.MaxX, y);
                    g.DrawLine(pLeft.X, pLeft.Y, pRight.X, pRight.Y, gridPen);
                    string lbl = Math.Round(y, dec).ToString(CultureInfo.InvariantCulture);
                    float w = font.MeasureText(lbl);
                    float ly = Math.Max(2f, Math.Min(canvas.ImageHeight - textH - 18f, pLeft.Y - textH * 0.5f));
                    g.DrawRect(SKRect.Create(2f, ly, w + 2f, textH), labelBg);
                    SkiaCanvas.DrawTextTopLeft(g, lbl, font, labelBrush, 3f, ly);
                }
            }
        }

        internal static void DrawHandleBadgesOverlay(SkiaCanvas canvas, List<RenderHandleBadge> badges, bool showAllHandles = true)
        {
            var g = canvas.RawCanvas;
            var occupiedScreenBoxes = new List<SKRect>();

            // Highlighted handles always draw first!
            var ordered = badges.OrderByDescending(b => b.Highlighted).ToList();

            using (var font = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: true), 10.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
            using (var normBg = new SKPaint { Color = new SKColor(240, 246, 255, 205), Style = SKPaintStyle.Fill })
            using (var normBorder = new SKPaint { Color = new SKColor(60, 110, 185, 180), StrokeWidth = 1f, Style = SKPaintStyle.Stroke })
            using (var normFg = new SKPaint { Color = new SKColor(20, 55, 120, 245), Style = SKPaintStyle.Fill, IsAntialias = true })
            using (var hiBg = new SKPaint { Color = new SKColor(255, 230, 242, 230), Style = SKPaintStyle.Fill })
            using (var hiBorder = new SKPaint { Color = new SKColor(215, 0, 110, 235), StrokeWidth = 1.6f, Style = SKPaintStyle.Stroke })
            using (var hiFg = new SKPaint { Color = new SKColor(170, 0, 85, 255), Style = SKPaintStyle.Fill, IsAntialias = true })
            using (var haloDash = SKPathEffect.CreateDash(new[] { 5f, 3f }, 0f))
            using (var haloPen = new SKPaint { Color = new SKColor(225, 0, 120, 190), StrokeWidth = 1.8f, Style = SKPaintStyle.Stroke, PathEffect = haloDash })
            {
                float textH = SkiaCanvas.MeasureTextHeight(font);
                int drawnBadges = 0;
                foreach (var b in ordered)
                {
                    if (!b.Highlighted && (!showAllHandles || drawnBadges >= 75))
                        continue;

                    if (b.Highlighted && b.WorldBox.IsValid)
                    {
                        var tl = canvas.WorldToScreen(b.WorldBox.MinX, b.WorldBox.MaxY);
                        var br = canvas.WorldToScreen(b.WorldBox.MaxX, b.WorldBox.MinY);
                        g.DrawRect(SKRect.Create(
                            Math.Min(tl.X, br.X) - 4f, Math.Min(tl.Y, br.Y) - 4f,
                            Math.Max(8f, Math.Abs(br.X - tl.X) + 8f), Math.Max(8f, Math.Abs(br.Y - tl.Y) + 8f)), haloPen);
                    }

                    var pt = canvas.WorldToScreen(b.WorldAnchor);
                    if (pt.X < 6 || pt.Y < 6 || pt.X > canvas.ImageWidth - 6 || pt.Y > canvas.ImageHeight - 6)
                        continue;

                    string tag = "#" + b.Handle;
                    float textW = font.MeasureText(tag);
                    var rect = SKRect.Create(pt.X + 3f, pt.Y - textH - 2f, textW + 4f, textH + 2f);

                    if (!b.Highlighted && occupiedScreenBoxes.Any(r => r.IntersectsWith(rect)))
                        continue;

                    occupiedScreenBoxes.Add(rect);
                    g.DrawRect(rect, b.Highlighted ? hiBg : normBg);
                    g.DrawRect(rect, b.Highlighted ? hiBorder : normBorder);
                    SkiaCanvas.DrawTextTopLeft(g, tag, font, b.Highlighted ? hiFg : normFg, rect.Left + 2f, rect.Top + 1f);
                    drawnBadges++;
                }
            }
        }

        private static void DrawHeaderWatermark(SKCanvas g, string text)
        {
            using (var hf = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: false), 12.0f) { Subpixel = true, Edging = SKFontEdging.Antialias })
            using (var bg = new SKPaint { Color = new SKColor(255, 255, 255, 200), Style = SKPaintStyle.Fill })
            using (var hb = new SKPaint { Color = new SKColor(65, 75, 92, 175), Style = SKPaintStyle.Fill, IsAntialias = true })
            {
                float w = hf.MeasureText(text);
                float h = SkiaCanvas.MeasureTextHeight(hf);
                g.DrawRect(SKRect.Create(6f, 4f, w + 6f, h + 2f), bg);
                SkiaCanvas.DrawTextTopLeft(g, text, hf, hb, 8f, 5f);
            }
        }

        internal static string SanitizeFileName(string raw, string fallback)
        {
            if (string.IsNullOrWhiteSpace(raw)) return fallback;
            string s = string.Join("_", raw.Split(Path.GetInvalidFileNameChars())).Trim();
            return string.IsNullOrWhiteSpace(s) ? fallback : s;
        }
    }
}
