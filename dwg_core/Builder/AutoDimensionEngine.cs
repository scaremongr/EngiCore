using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Milestone 13: Smart Parametric SPDS Auto-Dimensioning & Auto-Sheet Framing Engine.
    /// - Analyzes ModelSpace geometry (walls, columns, partitions, grids, equipment) and places
    ///   clean multi-tier GOST 2.307 / SPDS dimension chains (inner wall/pier chain + overall габариты)
    ///   without overlapping existing geometry or annotations.
    /// - Automatically selects the optimal GOST 2.301 paper format (A4..A0) & GOST 2.302 scale
    ///   (1:50, 1:100, 1:200, 1:500...) and generates a Paper Space sheet with centered Viewport.
    /// </summary>
    internal static class AutoDimensionEngine
    {
        private static readonly double[] GostScales = GostStandards.PreferredScales;

        public static JObject AutoDimensionDrawing(JObject req)
        {
            string filePath = (req.Value<string>("file_path") ?? "").Trim();
            string outPath = (req.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(filePath) || !File.Exists(filePath))
                throw new FileNotFoundException("Исходный чертёж DWG не найден.", filePath);
            if (string.IsNullOrEmpty(outPath))
                outPath = Path.Combine(Path.GetTempPath(), Path.GetFileNameWithoutExtension(filePath) + "_autodims.dwg");

            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            var warnings = new List<string>();
            using (var xrefCtx = XrefResolver.BeginScope(filePath, req))
            {
                // CRITICAL: forMutation: true prevents poisoning DocumentSessionCache in --server mode!
                var doc = DwgHelpers.LoadDocument(filePath, warnings, forMutation: true);
                var proxies = DwgHelpers.DetectProxies(doc);
                if (proxies.HasProxies && !allowProxySave)
                {
                    return new JObject
                    {
                        ["needs_autocad_backend"] = true,
                        ["has_proxies"] = true,
                        ["proxy_entity_count"] = proxies.ProxyEntityCount,
                        ["unknown_entity_count"] = proxies.UnknownEntityCount,
                        ["complex_table_count"] = proxies.ComplexTableCount,
                        ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                        ["reason"] = "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/таблицы) — для автообразмеривания без потери прокси укажите allow_proxy_save=true."
                    };
                }

                var result = ApplyToDocument(doc, req);

                var dir = Path.GetDirectoryName(Path.GetFullPath(outPath));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                DwgHelpers.SaveDocument(doc, outPath, warnings);

                result["output_path"] = outPath;
                result["has_proxies"] = proxies.HasProxies;
                result["resolved_xrefs"] = xrefCtx.ToSummaryJson();
                result["parser_warnings"] = new JArray(warnings);
                return result;
            }
        }

        public static JObject ApplyToDocument(CadDocument doc, JObject req)
        {
            var lay = SpatialIndexer.ResolveLayout(doc, (req.Value<string>("layout") ?? "Model").Trim());
            var blk = lay.Block;

            double mmPerUnit = lay.IsPaperSpace ? 1.0 : DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double unitsPerMm = 1.0 / mmPerUnit;
            bool doDims = req.Value<bool?>("add_dimensions") ?? true;
            bool doAutoSheet = req.Value<bool?>("auto_sheet") ?? req.Value<bool?>("create_gost_sheet") ?? false;
            bool bothSides = req.Value<bool?>("both_sides") ?? false;
            double scaleDenom = GostStandards.ParseScaleDenominator(req.Value<string>("scale"), 0.0);

            // 1. Collect overall geometry bounds first so tolerances adapt cleanly across 50 mm parts, plans, and site maps
            SpatialIndexer.BuildIndex(lay, expandBlocks: true, extractSegments: true, out var items, expandXrefs: true);
            var geomBounds = Box2D.Empty;
            foreach (var it in items)
            {
                if (it.Entity is TextEntity || it.Entity is MText || it.Entity is Dimension || it.Entity is MultiLeader || it.Entity is Hatch)
                    continue;
                if (IsAnnotationLayer(it.LayerName)) continue;
                if (it.WorldBounds.IsValid) geomBounds.Include(it.WorldBounds);
            }

            if (!geomBounds.IsValid)
                geomBounds = new Box2D(0, 0, 10000 * unitsPerMm, 6000 * unitsPerMm);

            double extentMm = Math.Max(geomBounds.Width, geomBounds.Height) * mmPerUnit;
            bool isSmallPart = extentMm > 0.0 && extentMm < 2000.0;

            double defaultClusterMm = isSmallPart
                ? Math.Max(0.5, Math.Min(420.0, extentMm * 0.04))
                : 420.0;
            double clusterFloorMm = isSmallPart ? Math.Max(0.2, extentMm * 0.005) : 30.0;
            double defaultMinSegMm = isSmallPart
                ? Math.Max(1.0, Math.Min(450.0, extentMm * 0.06))
                : 450.0;
            double minSegFloorMm = isSmallPart ? Math.Max(0.5, extentMm * 0.01) : 100.0;

            double clusterTol = Math.Max(clusterFloorMm * unitsPerMm, (req.Value<double?>("cluster_tolerance_mm") ?? defaultClusterMm) * unitsPerMm);
            double minSegmentLen = Math.Max(minSegFloorMm * unitsPerMm, (req.Value<double?>("min_segment_mm") ?? defaultMinSegMm) * unitsPerMm);
            double axisOrthoTol = (isSmallPart ? Math.Max(0.05, extentMm * 0.005) : 15.0) * unitsPerMm;

            var verticalXs = new List<double>();
            var horizontalYs = new List<double>();

            foreach (var it in items)
            {
                if (it.Entity is TextEntity || it.Entity is MText || it.Entity is Dimension || it.Entity is MultiLeader || it.Entity is Hatch)
                    continue;
                if (IsAnnotationLayer(it.LayerName)) continue;

                // Skip stairs/doors/windows/furniture when extracting outer structural wall stations
                // so stair treads NEVER produce noisy 600/660/60 mm exterior dimension chains!
                if (IsNonStructuralStationLayer(it.LayerName)) continue;

                if (it.Segments == null) continue;
                foreach (var seg in it.Segments)
                {
                    double dx = Math.Abs(seg.B.X - seg.A.X);
                    double dy = Math.Abs(seg.B.Y - seg.A.Y);
                    double len = GeometryMath2D.Distance(seg.A, seg.B);
                    if (len < minSegmentLen) continue;

                    if (dx <= Math.Max(axisOrthoTol, dy * 0.02) && dy >= minSegmentLen)
                        verticalXs.Add((seg.A.X + seg.B.X) * 0.5);
                    else if (dy <= Math.Max(axisOrthoTol, dx * 0.02) && dx >= minSegmentLen)
                        horizontalYs.Add((seg.A.Y + seg.B.Y) * 0.5);
                }
            }

            // Auto-pick scale denominator if not specified
            if (scaleDenom <= 0.0)
                scaleDenom = PickOptimalGostScale(geomBounds, "A3", landscape: true, mmPerUnit);

            int dimsAdded = 0;
            int chainXStations = 0;
            int chainYStations = 0;

            if (doDims)
            {
                var dimStyle = GostStandards.ResolveActiveDimStyle(doc, scaleDenom);
                string dimLayerName = (dimStyle != null && !dimStyle.Name.StartsWith("GOST_", StringComparison.OrdinalIgnoreCase))
                    ? "DIMENSIONS"
                    : "СПДС_Размеры";
                var dimLayer = GostStandards.EnsureLayer(doc, dimLayerName, 2, 0.18, "Continuous", true);

                // Inspect already-present dimensions (e.g. from SpdsGridGenerator!) so auto_dimension
                // NEVER overlaps existing grid/overall dimension chains or emits redundant duplicates!
                var existingHorizDimYs = new List<double>();
                var existingVertDimXs = new List<double>();
                var existingHorizStations = new List<double>();
                var existingVertStations = new List<double>();
                bool hasOverallHorizDim = false;
                bool hasOverallVertDim = false;

                double minExistingSpan = (isSmallPart ? Math.Max(0.5, extentMm * 0.02) : 10.0) * unitsPerMm;
                double overallMatchTolMm = isSmallPart ? Math.Max(0.5, extentMm * 0.04) : 450.0;
                double coveredTolMm = isSmallPart ? Math.Max(0.5, extentMm * 0.03) : 280.0;

                foreach (var exDim in blk.Entities.OfType<DimensionLinear>())
                {
                    if (exDim == null || exDim.IsInvisible) continue;
                    double dx = Math.Abs(exDim.SecondPoint.X - exDim.FirstPoint.X);
                    double dy = Math.Abs(exDim.SecondPoint.Y - exDim.FirstPoint.Y);
                    bool isH = Math.Abs(Math.Sin(exDim.Rotation)) < 0.5;
                    if (isH && dx > minExistingSpan)
                    {
                        existingHorizDimYs.Add(exDim.DefinitionPoint.Y);
                        existingHorizStations.Add(exDim.FirstPoint.X);
                        existingHorizStations.Add(exDim.SecondPoint.X);
                        if (Math.Abs(dx - geomBounds.Width) <= Math.Max(overallMatchTolMm * unitsPerMm, geomBounds.Width * 0.04))
                            hasOverallHorizDim = true;
                    }
                    else if (!isH && dy > minExistingSpan)
                    {
                        existingVertDimXs.Add(exDim.DefinitionPoint.X);
                        existingVertStations.Add(exDim.FirstPoint.Y);
                        existingVertStations.Add(exDim.SecondPoint.Y);
                        if (Math.Abs(dy - geomBounds.Height) <= Math.Max(overallMatchTolMm * unitsPerMm, geomBounds.Height * 0.04))
                            hasOverallVertDim = true;
                    }
                }

                // Merge nearby double-line wall faces into clean architectural centerlines/stations
                int roundDigits = unitsPerMm >= 0.5 ? (isSmallPart ? 2 : 1) : (unitsPerMm >= 0.01 ? 3 : 4);
                var xStations = ClusterValues(verticalXs, clusterTol, geomBounds.MinX, geomBounds.MaxX, roundDigits);
                var yStations = ClusterValues(horizontalYs, clusterTol, geomBounds.MinY, geomBounds.MaxY, roundDigits);

                // Cap excessive dense stations (keep overall extremes + largest structural intervals)
                double minPruneStepMm = isSmallPart
                    ? Math.Max(extentMm * 0.05, scaleDenom * 5.0)
                    : Math.Max(500.0, scaleDenom * 5.0);
                xStations = PruneStations(xStations, 14, minStep: minPruneStepMm * unitsPerMm);
                yStations = PruneStations(yStations, 14, minStep: minPruneStepMm * unitsPerMm);
                chainXStations = xStations.Count;
                chainYStations = yStations.Count;

                double tierStep = 9.0 * scaleDenom * unitsPerMm; // 9 mm on paper between GOST dimension chains (SPDS >= 7 mm)
                double firstOffset = 12.0 * scaleDenom * unitsPerMm; // 12 mm from outer wall contour (SPDS >= 10 mm)

                bool AllStationsCovered(List<double> stations, List<double> covered)
                {
                    if (covered.Count < 2) return false;
                    return stations.All(s => covered.Any(c => Math.Abs(c - s) <= Math.Max(coveredTolMm * unitsPerMm, clusterTol * 0.75)));
                }

                double ResolveClearTierCoord(double preferred, List<double> occupied, double step, bool goNegative)
                {
                    double cand = preferred;
                    for (int guard = 0; guard < 8; guard++)
                    {
                        bool collides = occupied.Any(o => Math.Abs(o - cand) < 6.0 * scaleDenom * unitsPerMm);
                        if (!collides) break;
                        cand += goNegative ? -step : step;
                    }
                    return cand;
                }

                // Horizontal dimensions (Bottom) — place cleanly clear of any SPDS grid dimension chains!
                bool skipHorizChain = AllStationsCovered(xStations, existingHorizStations);
                if (!skipHorizChain && xStations.Count >= 3)
                {
                    // If SPDS grid dims exist around -10..-20*scale, try inner pier chain at -7*scale first, else step clear outside!
                    double prefY = existingHorizDimYs.Count > 0 ? (geomBounds.MinY - 7.5 * scaleDenom * unitsPerMm) : (geomBounds.MinY - firstOffset);
                    if (existingHorizDimYs.Any(o => Math.Abs(o - prefY) < 5.5 * scaleDenom * unitsPerMm))
                        prefY = ResolveClearTierCoord(geomBounds.MinY - firstOffset, existingHorizDimYs, tierStep, goNegative: true);

                    for (int i = 0; i < xStations.Count - 1; i++)
                    {
                        AddAlignedDim(doc, blk, new XYZ(xStations[i], geomBounds.MinY, 0), new XYZ(xStations[i + 1], geomBounds.MinY, 0),
                            prefY, isHorizontal: true, dimLayer, dimStyle, scaleDenom);
                        dimsAdded++;
                    }
                    existingHorizDimYs.Add(prefY);
                    if (!hasOverallHorizDim)
                    {
                        double yTier2 = ResolveClearTierCoord(prefY - tierStep, existingHorizDimYs, tierStep, goNegative: true);
                        AddAlignedDim(doc, blk, new XYZ(xStations.First(), geomBounds.MinY, 0), new XYZ(xStations.Last(), geomBounds.MinY, 0),
                            yTier2, isHorizontal: true, dimLayer, dimStyle, scaleDenom);
                        dimsAdded++;
                        existingHorizDimYs.Add(yTier2);
                    }
                }
                else if (!hasOverallHorizDim)
                {
                    double yTot = ResolveClearTierCoord(geomBounds.MinY - firstOffset, existingHorizDimYs, tierStep, goNegative: true);
                    AddAlignedDim(doc, blk, new XYZ(geomBounds.MinX, geomBounds.MinY, 0), new XYZ(geomBounds.MaxX, geomBounds.MinY, 0),
                        yTot, isHorizontal: true, dimLayer, dimStyle, scaleDenom);
                    dimsAdded++;
                }

                // Vertical dimensions (Left) — place cleanly clear of any SPDS grid dimension chains!
                bool skipVertChain = AllStationsCovered(yStations, existingVertStations);
                if (!skipVertChain && yStations.Count >= 3)
                {
                    double prefX = existingVertDimXs.Count > 0 ? (geomBounds.MinX - 7.5 * scaleDenom * unitsPerMm) : (geomBounds.MinX - firstOffset);
                    if (existingVertDimXs.Any(o => Math.Abs(o - prefX) < 5.5 * scaleDenom * unitsPerMm))
                        prefX = ResolveClearTierCoord(geomBounds.MinX - firstOffset, existingVertDimXs, tierStep, goNegative: true);

                    for (int i = 0; i < yStations.Count - 1; i++)
                    {
                        AddAlignedDim(doc, blk, new XYZ(geomBounds.MinX, yStations[i], 0), new XYZ(geomBounds.MinX, yStations[i + 1], 0),
                            prefX, isHorizontal: false, dimLayer, dimStyle, scaleDenom);
                        dimsAdded++;
                    }
                    existingVertDimXs.Add(prefX);
                    if (!hasOverallVertDim)
                    {
                        double xTier2 = ResolveClearTierCoord(prefX - tierStep, existingVertDimXs, tierStep, goNegative: true);
                        AddAlignedDim(doc, blk, new XYZ(geomBounds.MinX, yStations.First(), 0), new XYZ(geomBounds.MinX, yStations.Last(), 0),
                            xTier2, isHorizontal: false, dimLayer, dimStyle, scaleDenom);
                        dimsAdded++;
                        existingVertDimXs.Add(xTier2);
                    }
                }
                else if (!hasOverallVertDim)
                {
                    double xTot = ResolveClearTierCoord(geomBounds.MinX - firstOffset, existingVertDimXs, tierStep, goNegative: true);
                    AddAlignedDim(doc, blk, new XYZ(geomBounds.MinX, geomBounds.MinY, 0), new XYZ(geomBounds.MinX, geomBounds.MaxY, 0),
                        xTot, isHorizontal: false, dimLayer, dimStyle, scaleDenom);
                    dimsAdded++;
                }

                if (bothSides)
                {
                    // Overall top & right габариты
                    AddAlignedDim(doc, blk, new XYZ(geomBounds.MinX, geomBounds.MaxY, 0), new XYZ(geomBounds.MaxX, geomBounds.MaxY, 0),
                        geomBounds.MaxY + firstOffset, isHorizontal: true, dimLayer, dimStyle, scaleDenom);
                    AddAlignedDim(doc, blk, new XYZ(geomBounds.MaxX, geomBounds.MinY, 0), new XYZ(geomBounds.MaxX, geomBounds.MaxY, 0),
                        geomBounds.MaxX + firstOffset, isHorizontal: false, dimLayer, dimStyle, scaleDenom);
                    dimsAdded += 2;
                }
            }

            // 2. Optional Smart Auto-Sheet Framing (picks optimal GOST paper format + scale and creates Paper Space sheet)
            string createdSheetName = "";
            string chosenPaper = "";
            double chosenScale = scaleDenom;

            if (doAutoSheet)
            {
                // Recompute full ModelSpace bounds including newly added dimension chains
                var fullBounds = Box2D.Empty;
                foreach (var ent in doc.ModelSpace.Entities)
                {
                    var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                    if (b.IsValid) fullBounds.Include(b);
                }
                if (geomBounds.IsValid) fullBounds.Include(geomBounds);

                var activeProf = DrawingStandardProfile.ResolveFromToken(req["standard_profile"], strictString: false);
                string reqFmt = (req.Value<string>("paper_format") ?? req.Value<string>("format") ?? "").Trim();
                // "format" of a drawing request may be the type of the file.
                if (new[] { "dwg", "dxf", "pdf", "png", "svg" }.Contains(reqFmt.ToLowerInvariant())) reqFmt = "";
                bool landscape = req.Value<bool?>("landscape") ?? (fullBounds.Width >= fullBounds.Height * 0.85);
                if (string.IsNullOrEmpty(reqFmt) && !string.IsNullOrWhiteSpace(activeProf.DefaultPaperFormat) &&
                    activeProf.StandardFamily.Equals("ASME_Y14", StringComparison.OrdinalIgnoreCase))
                    reqFmt = activeProf.DefaultPaperFormat;
                PickOptimalPaperAndScale(fullBounds, reqFmt, req.Value<string>("scale"), ref landscape, out chosenPaper, out chosenScale, mmPerUnit);

                var sheetSpec = (req["gost_sheet"] as JObject ?? req["sheet"] as JObject)?.DeepClone() as JObject ?? new JObject();
                sheetSpec["name"] = sheetSpec.Value<string>("name") ?? (req.Value<string>("sheet_name") ?? $"{activeProf.DefaultSheetNamePrefix ?? "Лист"} 1");
                sheetSpec["format"] = chosenPaper;
                sheetSpec["landscape"] = landscape;
                sheetSpec["scale"] = GostStandards.FormatScaleLabel(chosenScale);
                if (sheetSpec["standard_profile"] == null && req["standard_profile"] != null)
                    sheetSpec["standard_profile"] = req["standard_profile"].DeepClone();
                if (string.IsNullOrEmpty(sheetSpec.Value<string>("code")) && !string.IsNullOrEmpty(req.Value<string>("code")))
                    sheetSpec["code"] = req.Value<string>("code");
                if (string.IsNullOrEmpty(sheetSpec.Value<string>("drawing_title")) && !string.IsNullOrEmpty(req.Value<string>("name")))
                    sheetSpec["drawing_title"] = req.Value<string>("name");
                if (string.IsNullOrEmpty(sheetSpec.Value<string>("stage")) && !string.IsNullOrEmpty(req.Value<string>("stage")))
                    sheetSpec["stage"] = req.Value<string>("stage");

                var sheetLay = GostSheetGenerator.GenerateSheet(doc, sheetSpec, 1, chosenScale);
                if (sheetLay != null) createdSheetName = sheetLay.Name;
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore SPDS Auto-Dimension & Sheet Framing Engine",
                ["dimensions_added"] = dimsAdded,
                ["x_stations_count"] = chainXStations,
                ["y_stations_count"] = chainYStations,
                ["scale"] = GostStandards.FormatScaleLabel(chosenScale),
                ["scale_denominator"] = chosenScale,
                ["auto_sheet_created"] = !string.IsNullOrEmpty(createdSheetName),
                ["sheet_name"] = createdSheetName,
                ["paper_format"] = chosenPaper,
                ["model_bbox"] = new JArray(
                    Math.Round(geomBounds.MinX, 1), Math.Round(geomBounds.MinY, 1),
                    Math.Round(geomBounds.MaxX, 1), Math.Round(geomBounds.MaxY, 1))
            };
        }

        private static void AddAlignedDim(
            CadDocument doc, BlockRecord blk, XYZ p1, XYZ p2, double dimLineCoord, bool isHorizontal, Layer layer, DimensionStyle style, double scaleDenom)
        {
            var dim = new DimensionLinear
            {
                FirstPoint = p1,
                SecondPoint = p2,
                DefinitionPoint = isHorizontal ? new XYZ(p2.X, dimLineCoord, 0) : new XYZ(dimLineCoord, p2.Y, 0),
                Rotation = isHorizontal ? 0.0 : Math.PI * 0.5,
                Layer = layer,
                Style = style
            };
            PrimitiveBuilder.FinalizeDimension(doc, dim, scaleDenom, layer);
            blk.Entities.Add(dim);
        }

        private static List<double> ClusterValues(List<double> values, double tol, double minBound, double maxBound, int roundDigits = 1)
        {
            var sorted = new List<double>(values) { minBound, maxBound };
            sorted.Sort();

            var clusters = new List<double>();
            int i = 0;
            while (i < sorted.Count)
            {
                double sum = sorted[i];
                int cnt = 1;
                double anchor = sorted[i];
                int j = i + 1;
                while (j < sorted.Count && sorted[j] - anchor <= tol)
                {
                    sum += sorted[j];
                    cnt++;
                    j++;
                }
                clusters.Add(Math.Round(sum / cnt, roundDigits));
                i = j;
            }
            return clusters;
        }

        private static List<double> PruneStations(List<double> stations, int maxCount, double minStep)
        {
            if (stations.Count <= 2) return stations;
            var filtered = new List<double> { stations[0] };
            for (int i = 1; i < stations.Count - 1; i++)
            {
                if (stations[i] - filtered[filtered.Count - 1] >= minStep &&
                    stations[stations.Count - 1] - stations[i] >= minStep)
                {
                    filtered.Add(stations[i]);
                }
            }
            filtered.Add(stations[stations.Count - 1]);
            if (filtered.Count <= maxCount) return filtered;

            // Evenly subsample interior stations while keeping extremes
            var res = new List<double> { filtered[0] };
            double step = (filtered.Count - 1.0) / (maxCount - 1.0);
            for (int k = 1; k < maxCount - 1; k++)
                res.Add(filtered[(int)Math.Round(k * step)]);
            res.Add(filtered[filtered.Count - 1]);
            return res;
        }

        private static double PickOptimalGostScale(Box2D bounds, string paperFmt, bool landscape, double mmPerUnit = 1.0)
        {
            var paper = GostStandards.ResolvePaperSize(paperFmt, landscape);
            double availW = Math.Max(50.0, paper.WidthMm - 20.0 - 5.0 - 16.0);
            double availH = Math.Max(50.0, paper.HeightMm - 5.0 - 5.0 - 55.0 - 16.0);
            double needScale = Math.Max((bounds.Width * mmPerUnit) / availW, (bounds.Height * mmPerUnit) / availH) * 1.15;
            foreach (double sc in GostScales)
                if (sc >= needScale) return sc;
            return GostScales[GostScales.Length - 1];
        }

        private static void PickOptimalPaperAndScale(
            Box2D bounds, string requestedFmt, string requestedScale, ref bool landscape,
            out string chosenFmt, out double chosenScale, double mmPerUnit = 1.0)
        {
            double fixedScale = GostStandards.ParseScaleDenominator(requestedScale, 0.0);
            string[] candidates = !string.IsNullOrEmpty(requestedFmt)
                ? new[] { requestedFmt }
                : new[] { "A4", "A3", "A2", "A1", "A0" };

            if (fixedScale > 0.0)
            {
                foreach (var fmt in candidates)
                {
                    var p = GostStandards.ResolvePaperSize(fmt, landscape);
                    double availW = p.WidthMm - 35.0;
                    double availH = p.HeightMm - 70.0;
                    if ((bounds.Width * mmPerUnit) / fixedScale <= availW && (bounds.Height * mmPerUnit) / fixedScale <= availH)
                    {
                        chosenFmt = fmt;
                        chosenScale = fixedScale;
                        return;
                    }
                }
                chosenFmt = candidates[candidates.Length - 1];
                chosenScale = fixedScale;
                return;
            }

            // Prefer A3 landscape at crisp architectural scale (1:50 or 1:100) if possible; otherwise escalate format
            foreach (var fmt in new[] { "A3", "A2", "A1", "A0" })
            {
                if (!string.IsNullOrEmpty(requestedFmt) && !fmt.Equals(requestedFmt, StringComparison.OrdinalIgnoreCase))
                    continue;
                double sc = PickOptimalGostScale(bounds, fmt, landscape, mmPerUnit);
                if (sc <= 100.0 || !string.IsNullOrEmpty(requestedFmt))
                {
                    chosenFmt = fmt;
                    chosenScale = sc;
                    return;
                }
            }
            chosenFmt = !string.IsNullOrEmpty(requestedFmt) ? requestedFmt : "A3";
            chosenScale = PickOptimalGostScale(bounds, chosenFmt, landscape, mmPerUnit);
        }

        private static bool IsAnnotationLayer(string layer)
        {
            if (string.IsNullOrEmpty(layer)) return false;
            string u = layer.ToUpperInvariant();
            return u.Contains("РАЗМЕР") || u.Contains("DIM") || u.Contains("ТЕКСТ") || u.Contains("TEXT") ||
                   u.Contains("ВЫНОСК") || u.Contains("ТАБЛИЦ") || u.Contains("ШТАМП") || u.Contains("РАМК") ||
                   u.Contains("ПОМЕЩЕН") || u.Contains("ИЗМЕНЕН") || u.Contains("DEFPOINTS") ||
                   u.Contains("ОСИ") || u.Contains("AXIS") || u.Contains("ОТМЕТК");
        }

        private static bool IsNonStructuralStationLayer(string layer)
        {
            if (string.IsNullOrEmpty(layer)) return false;
            string u = layer.ToUpperInvariant();
            return u.Contains("ЛЕСТНИЦ") || u.Contains("STAIR") || u.Contains("ДВЕР") || u.Contains("DOOR") ||
                   u.Contains("ОКН") || u.Contains("WINDOW") || u.Contains("ШТРИХОВ") || u.Contains("HATCH") ||
                   u.Contains("МЕБЕЛ") || u.Contains("FURNIT") || u.Contains("ОБОРУДОВ");
        }
    }
}
