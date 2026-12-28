using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Exports a high-resolution PNG render together with exact world<->pixel transforms,
    /// PaperSpace Viewport inverse projections, layer catalog, and a budgeted pickable CAD entity index
    /// for the interactive Visual CAD Markup & AI Editing studio in VProject AI.
    /// </summary>
    internal static class InteractiveSceneExporter
    {
        private sealed class PickableCandidate
        {
            public string Handle;
            public string Type;
            public string Layer;
            public string BlockName;
            public string Text;
            public string Space; // "M" or "P"
            public string ViewportHandle;
            public string XrefName;
            public Box2D WorldBounds;
            public double PxMinX, PxMinY, PxMaxX, PxMaxY;
            public int PriorityTier;
            public double PixelSpan;
        }

        private struct SnapPointCandidate
        {
            public double PxX, PxY;
            public double WorldX, WorldY;
            public char Kind; // 'E'=Endpoint/Corner, 'M'=Midpoint, 'C'=Center, 'I'=Insert
            public string Space;
            public string ViewportHandle;
            public int Priority; // 0=Endpoint/Center, 1=Insert, 2=Midpoint
        }

        public static JObject RenderInteractiveScene(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string requestedLayout = (req.Value<string>("layout") ?? "").Trim();
            string outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            int maxPx = Math.Max(1000, Math.Min(4200, req.Value<int?>("max_px") ?? 3000));
            int maxPickables = Math.Max(500, Math.Min(15000, req.Value<int?>("max_pickables") ?? 8000));
            int maxSnapPoints = Math.Max(0, Math.Min(16000, req.Value<int?>("max_snap_points") ?? 8000));
            bool showGrid = req.Value<bool?>("show_grid") ?? false;
            bool includeXrefPickables = req.Value<bool?>("include_xref_pickables") ?? true;
            bool fullExtents = req.Value<bool?>("full_extents") ?? false;
            HashSet<string> hiddenLayers = ParseHiddenLayers(req);

            if (string.IsNullOrEmpty(outputPath))
            {
                if (string.IsNullOrEmpty(outputDir))
                    outputDir = Path.GetTempPath();
                Directory.CreateDirectory(outputDir);
            }
            else
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            }

            var warnings = new List<string>();
            using (new DwgRenderer.PlotStyleScope(req, respectPlotFlag: true))
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
                CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
                var allLayouts = DwgHelpers.GetLayouts(doc);
                if (allLayouts.Count == 0)
                    throw new InvalidOperationException("В чертеже не найдено ни одного листа для интерактивного редактирования.");

                var proxies = DwgHelpers.DetectProxies(doc);

                // Select requested layout or smart default (prefer Model if PaperSpace has no non-paper entities,
                // otherwise follow standard DwgRenderer layout priority).
                LayoutSlice targetLay = null;
                if (!string.IsNullOrEmpty(requestedLayout))
                {
                    targetLay = allLayouts.FirstOrDefault(l =>
                        l.Name.Equals(requestedLayout, StringComparison.OrdinalIgnoreCase));
                }
                if (targetLay == null)
                {
                    var picked = DwgRenderer.SelectTargetLayouts(allLayouts, "", 1);
                    targetLay = picked.FirstOrDefault() ?? allLayouts[0];
                }

                Box2D bounds = DwgRenderer.CollectLayoutBoundsDetailed(
                    doc, targetLay,
                    allowOutlierTrim: !fullExtents,
                    out Box2D fullWorldBounds,
                    out bool boundsTrimmed,
                    out int trimmedOutliersCount);
                bounds = DwgRenderer.NormalizeAndPadBounds(bounds, targetLay.IsPaperSpace ? 0.025 : 0.045);

                DwgRenderer.ComputeImageDimensions(bounds, maxPx, out int imgW, out int imgH);
                int marginPx = showGrid ? 48 : 24;
                double unitsPerMm = targetLay.IsPaperSpace ? DwgRenderer.PaperUnitsPerMm(targetLay) : DwgRenderer.EstimateUnitsPerMm(bounds);

                if (string.IsNullOrEmpty(outputPath))
                {
                    string safeName = DwgRenderer.SanitizeFileName(targetLay.Name, "layout");
                    outputPath = Path.Combine(outputDir, $"dwg_interactive_{safeName}_{Guid.NewGuid():N}.png");
                }

                int drawnCount = 0;
                double scale;
                double offsetX;
                double offsetY;

                var viewportsArr = new JArray();
                var layerCounts = new Dictionary<string, (int count, RgbColor color)>(StringComparer.OrdinalIgnoreCase);
                var candidates = new List<PickableCandidate>();
                var snapPoints = maxSnapPoints > 0 ? new List<SnapPointCandidate>() : null;
                bool snapTraversalCapped = false;

                using (var canvas = new SkiaCanvas(imgW, imgH, bounds, marginPx, unitsPerMm))
                {
                    scale = canvas.PixelsPerWorldUnit;
                    offsetX = canvas.OffsetX;
                    offsetY = canvas.OffsetY;

                    if (showGrid)
                        DwgRenderer.DrawCoordinateGridOverlay(canvas, bounds);

                    DwgRenderer.RenderLayoutToCanvas(doc, targetLay, canvas, bounds, null, null, ref drawnCount,
                        extraHiddenLayers: hiddenLayers);
                    canvas.SavePng(outputPath);

                    // Collect interactive metadata using the EXACT same SkiaCanvas transform!
                    if (targetLay.IsPaperSpace)
                    {
                        // 1. PaperSpace direct entities (stamps, frames, sheet notes, tables, dims)
                        CollectPickablesForBlock(
                            targetLay.Block.Entities,
                            doc,
                            canvas,
                            Xform2D.Identity,
                            spaceTag: "P",
                            viewportHandle: "",
                            vpFrozen: MergeHiddenLayers(null, hiddenLayers),
                            paperClipRect: Box2D.Empty,
                            includeXrefs: includeXrefPickables,
                            hostDir: Path.GetDirectoryName(path) ?? "",
                            candidates: candidates,
                            layerCounts: layerCounts,
                            sourceBlock: targetLay.Block,
                            snapPoints: snapPoints,
                            maxSnapPoints: maxSnapPoints,
                            snapCappedOut: ref snapTraversalCapped);

                        // 2. Active PaperSpace Viewports + ModelSpace entities projected through each Viewport
                        if (doc.ModelSpace?.Entities != null)
                        {
                            foreach (var ent in targetLay.Block.Entities)
                            {
                                if (!(ent is Viewport vp) || vp.RepresentsPaper || vp.IsInvisible)
                                    continue;
                                if (!Xform2D.TryFromViewport(vp, out Xform2D modelToPaper, out Box2D paperClipRect))
                                    continue;
                                if (!modelToPaper.TryInvert(out Xform2D paperToModel))
                                    continue;

                                string vpHandle = DwgHelpers.FormatHandle(vp.Handle);
                                var vpPxRect = ProjectBoxToPixels(paperClipRect, canvas);

                                // Project the 4 paper clip corners back into ModelSpace to get accurate model_bbox
                                var modelBox = Box2D.Empty;
                                modelBox.Include(paperToModel.Apply(paperClipRect.MinX, paperClipRect.MinY));
                                modelBox.Include(paperToModel.Apply(paperClipRect.MaxX, paperClipRect.MinY));
                                modelBox.Include(paperToModel.Apply(paperClipRect.MaxX, paperClipRect.MaxY));
                                modelBox.Include(paperToModel.Apply(paperClipRect.MinX, paperClipRect.MaxY));

                                double vpScale = modelToPaper.ScaleApprox;
                                viewportsArr.Add(new JObject
                                {
                                    ["handle"] = vpHandle,
                                    ["scale_label"] = FormatScaleLabel(vpScale),
                                    ["model_to_paper_scale"] = Math.Round(vpScale, 6),
                                    ["paper_bbox"] = ToBoxArray(paperClipRect, 3),
                                    ["pixel_bbox"] = new JArray(
                                        Math.Round(vpPxRect.minX, 2), Math.Round(vpPxRect.minY, 2),
                                        Math.Round(vpPxRect.maxX, 2), Math.Round(vpPxRect.maxY, 2)),
                                    ["model_bbox"] = ToBoxArray(modelBox, 3),
                                    ["model_to_paper"] = ToMatrixArray(modelToPaper),
                                    ["paper_to_model"] = ToMatrixArray(paperToModel)
                                });

                                HashSet<string> vpFrozen = null;
                                if (vp.FrozenLayers != null && vp.FrozenLayers.Count > 0)
                                {
                                    vpFrozen = new HashSet<string>(
                                        vp.FrozenLayers.Where(fl => fl != null).Select(fl => fl.Name),
                                        StringComparer.OrdinalIgnoreCase);
                                }
                                vpFrozen = MergeHiddenLayers(vpFrozen, hiddenLayers);

                                CollectPickablesForBlock(
                                    doc.ModelSpace.Entities,
                                    doc,
                                    canvas,
                                    modelToPaper,
                                    spaceTag: "M",
                                    viewportHandle: vpHandle,
                                    vpFrozen: vpFrozen,
                                    paperClipRect: paperClipRect,
                                    includeXrefs: includeXrefPickables,
                                    hostDir: Path.GetDirectoryName(path) ?? "",
                                    candidates: candidates,
                                    layerCounts: layerCounts,
                                    sourceBlock: doc.ModelSpace,
                                    snapPoints: snapPoints,
                                    maxSnapPoints: maxSnapPoints,
                                    snapCappedOut: ref snapTraversalCapped);
                            }
                        }
                    }
                    else
                    {
                        CollectPickablesForBlock(
                            targetLay.Block.Entities,
                            doc,
                            canvas,
                            Xform2D.Identity,
                            spaceTag: "M",
                            viewportHandle: "",
                            vpFrozen: MergeHiddenLayers(null, hiddenLayers),
                            paperClipRect: Box2D.Empty,
                            includeXrefs: includeXrefPickables,
                            hostDir: Path.GetDirectoryName(path) ?? "",
                            candidates: candidates,
                            layerCounts: layerCounts,
                            sourceBlock: targetLay.Block,
                            snapPoints: snapPoints,
                            maxSnapPoints: maxSnapPoints,
                            snapCappedOut: ref snapTraversalCapped);
                    }
                }

                int totalPickables = candidates.Count;
                bool truncated = false;
                IEnumerable<PickableCandidate> emitted = candidates;
                if (candidates.Count > maxPickables)
                {
                    truncated = true;
                    emitted = candidates
                        .OrderBy(c => c.PriorityTier)
                        .ThenByDescending(c => c.PixelSpan)
                        .Take(maxPickables);
                }

                var pickablesArr = new JArray();
                foreach (var c in emitted)
                {
                    var jo = new JObject
                    {
                        ["h"] = c.Handle,
                        ["t"] = c.Type,
                        ["l"] = c.Layer,
                        ["sp"] = c.Space,
                        ["wb"] = ToBoxArray(c.WorldBounds, 3),
                        ["px"] = new JArray(
                            Math.Round(c.PxMinX, 1), Math.Round(c.PxMinY, 1),
                            Math.Round(c.PxMaxX, 1), Math.Round(c.PxMaxY, 1))
                    };
                    if (!string.IsNullOrEmpty(c.BlockName)) jo["b"] = c.BlockName;
                    if (!string.IsNullOrEmpty(c.Text)) jo["txt"] = c.Text;
                    if (!string.IsNullOrEmpty(c.ViewportHandle)) jo["vp"] = c.ViewportHandle;
                    if (!string.IsNullOrEmpty(c.XrefName)) jo["xr"] = c.XrefName;
                    pickablesArr.Add(jo);
                }

                var availLayoutsArr = new JArray();
                foreach (var l in allLayouts)
                {
                    int cnt = l.Block?.Entities?.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper) && !e.IsInvisible) ?? 0;
                    availLayoutsArr.Add(new JObject
                    {
                        ["name"] = l.Name,
                        ["is_paper_space"] = l.IsPaperSpace,
                        ["entity_count"] = cnt
                    });
                }

                var layersArr = new JArray();
                foreach (var kv in layerCounts.OrderByDescending(k => k.Value.count))
                {
                    var rgb = kv.Value.color;
                    layersArr.Add(new JObject
                    {
                        ["name"] = kv.Key,
                        ["count"] = kv.Value.count,
                        ["color"] = $"#{rgb.R:X2}{rgb.G:X2}{rgb.B:X2}"
                    });
                }

                ResolveUnitsStrings(doc, targetLay.IsPaperSpace, out string unitsCode, out string unitsLabel);
                int snapTotal = snapPoints?.Count ?? 0;
                bool snapTruncated = maxSnapPoints > 0 && (snapTotal > maxSnapPoints || snapTraversalCapped);
                string snapReason = snapTruncated
                    ? (snapTotal > maxSnapPoints ? "max_snap_points_reached" : "snap_traversal_capped")
                    : "";
                string docSha = SnapQueryService.ComputeFileSha256Hex(path);

                return new JObject
                {
                    ["engine"] = "AiDwgCore Interactive Scene Exporter v1",
                    ["dwg_version"] = doc.Header.Version.ToString(),
                    ["document_sha256"] = docSha,
                    ["layout"] = targetLay.Name,
                    ["is_paper_space"] = targetLay.IsPaperSpace,
                    ["available_layouts"] = availLayoutsArr,
                    ["units"] = unitsCode,
                    ["units_label"] = unitsLabel,
                    ["ins_units"] = doc.Header.InsUnits.ToString(),
                    ["has_proxies"] = proxies.HasProxies,
                    ["proxy_count"] = proxies.ProxyEntityCount + proxies.UnknownEntityCount,
                    ["image_path"] = outputPath,
                    ["width"] = imgW,
                    ["height"] = imgH,
                    ["entities_drawn"] = drawnCount,
                    ["transform"] = new JObject
                    {
                        ["world_bbox"] = ToBoxArray(bounds, 4),
                        ["full_world_bbox"] = ToBoxArray(fullWorldBounds.IsValid ? fullWorldBounds : bounds, 4),
                        ["bounds_trimmed"] = boundsTrimmed,
                        ["trimmed_outliers_count"] = trimmedOutliersCount,
                        ["scale"] = scale,
                        ["offset_x"] = offsetX,
                        ["offset_y"] = offsetY,
                        ["margin_px"] = marginPx,
                        ["units_per_mm"] = unitsPerMm
                    },
                    ["viewports"] = viewportsArr,
                    ["layers"] = layersArr,
                    ["pickables_total"] = totalPickables,
                    ["pickables_returned"] = pickablesArr.Count,
                    ["pickables_truncated"] = truncated,
                    ["pickables"] = pickablesArr,
                    ["snap_points_total"] = snapTotal,
                    ["snap_points_truncated"] = snapTruncated,
                    ["snap_incompleteness_reason"] = snapReason,
                    ["snap_points"] = BuildSnapPointsArray(snapPoints, maxSnapPoints),
                    ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                    ["parser_warnings"] = new JArray(warnings)
                };
            }
        }

        /// <summary>
        /// Renders a crisp, zero-margin high-resolution vector tile for an arbitrary zoomed world sub-window
        /// (ModelSpace or PaperSpace A0/multi-sheet), together with exact tile edge world coordinates
        /// and high-detail local CAD pickables for seamless infinite-zoom compositing in the Studio UI
        /// and razor-sharp HD Vision crops for the AI agent.
        /// </summary>
        public static JObject RenderInteractiveTile(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string requestedLayout = (req.Value<string>("layout") ?? "").Trim();
            string outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            int maxPx = Math.Max(400, Math.Min(3600, req.Value<int?>("max_px") ?? 2200));
            bool showGrid = req.Value<bool?>("show_grid") ?? false;
            bool showHandles = req.Value<bool?>("show_handles") ?? false;
            bool includePickables = req.Value<bool?>("include_pickables") ?? true;
            bool includeSnapPoints = req.Value<bool?>("include_snap_points") ?? includePickables;
            int maxPickables = Math.Max(200, Math.Min(10000, req.Value<int?>("max_pickables") ?? 5000));
            int maxSnapPoints = includeSnapPoints ? Math.Max(500, Math.Min(10000, req.Value<int?>("max_snap_points") ?? 4500)) : 0;
            bool includeXrefPickables = req.Value<bool?>("include_xref_pickables") ?? true;
            double unitsPerMmOverride = req.Value<double?>("units_per_mm") ?? 0.0;
            string imageFormat = (req.Value<string>("image_format") ?? "png").Trim().ToLowerInvariant();
            bool useBmp = imageFormat == "bmp";
            HashSet<string> hiddenLayers = ParseHiddenLayers(req);

            var bbArr = req["world_bbox"] as JArray;
            if (bbArr == null || bbArr.Count < 4)
                throw new ArgumentException("Параметр world_bbox:[minX,minY,maxX,maxY] обязателен для render_interactive_tile.");

            double rx1 = bbArr[0].Value<double>();
            double ry1 = bbArr[1].Value<double>();
            double rx2 = bbArr[2].Value<double>();
            double ry2 = bbArr[3].Value<double>();
            var region = new Box2D(Math.Min(rx1, rx2), Math.Min(ry1, ry2), Math.Max(rx1, rx2), Math.Max(ry1, ry2));
            if (region.Width < 1e-6 || region.Height < 1e-6)
                throw new ArgumentException("Некорректный world_bbox нулевого размера для render_interactive_tile.");

            if (string.IsNullOrEmpty(outputPath))
            {
                if (string.IsNullOrEmpty(outputDir))
                    outputDir = Path.GetTempPath();
                Directory.CreateDirectory(outputDir);
            }
            else
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            }

            var warnings = new List<string>();
            using (new DwgRenderer.PlotStyleScope(req, respectPlotFlag: true))
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
                CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
                var allLayouts = DwgHelpers.GetLayouts(doc);
                if (allLayouts.Count == 0)
                    throw new InvalidOperationException("В чертеже не найдено ни одного листа для рендеринга тайла.");

                LayoutSlice targetLay = null;
                if (!string.IsNullOrEmpty(requestedLayout))
                {
                    targetLay = allLayouts.FirstOrDefault(l =>
                        l.Name.Equals(requestedLayout, StringComparison.OrdinalIgnoreCase));
                }
                if (targetLay == null)
                {
                    var picked = DwgRenderer.SelectTargetLayouts(allLayouts, "", 1);
                    targetLay = picked.FirstOrDefault() ?? allLayouts[0];
                }

                // Exact aspect-ratio dimensions so zero-margin canvas aligns sub-pixel cleanly with overview!
                double aspect = region.Width / region.Height;
                int tileW, tileH;
                if (aspect >= 1.0)
                {
                    tileW = maxPx;
                    tileH = Math.Max(120, Math.Min(maxPx, (int)Math.Round(maxPx / aspect)));
                }
                else
                {
                    tileH = maxPx;
                    tileW = Math.Max(120, Math.Min(maxPx, (int)Math.Round(maxPx * aspect)));
                }

                double unitsPerMm;
                if (unitsPerMmOverride > 1e-6)
                {
                    unitsPerMm = unitsPerMmOverride;
                }
                else if (targetLay.IsPaperSpace)
                {
                    unitsPerMm = 1.0;
                }
                else
                {
                    var fullBounds = DwgRenderer.CollectLayoutBounds(doc, targetLay);
                    unitsPerMm = fullBounds.IsValid ? DwgRenderer.EstimateUnitsPerMm(fullBounds) : DwgRenderer.EstimateUnitsPerMm(region);
                }

                if (string.IsNullOrEmpty(outputPath))
                {
                    string safeName = DwgRenderer.SanitizeFileName(targetLay.Name, "tile");
                    string ext = useBmp ? "bmp" : "png";
                    outputPath = Path.Combine(outputDir, $"dwg_tile_{safeName}_{Guid.NewGuid():N}.{ext}");
                }

                int drawnCount = 0;
                double scale, offsetX, offsetY;
                double actualMinX, actualMinY, actualMaxX, actualMaxY;
                var candidates = includePickables ? new List<PickableCandidate>() : null;
                var layerCounts = includePickables ? new Dictionary<string, (int count, RgbColor color)>(StringComparer.OrdinalIgnoreCase) : null;
                var snapPoints = includeSnapPoints ? new List<SnapPointCandidate>() : null;
                bool snapTraversalCapped = false;

                using (var canvas = new SkiaCanvas(tileW, tileH, region, marginPx: 0, unitsPerMm: unitsPerMm))
                {
                    scale = canvas.PixelsPerWorldUnit;
                    offsetX = canvas.OffsetX;
                    offsetY = canvas.OffsetY;

                    // Exact world coordinates corresponding to tile bitmap edges [0..tileW, 0..tileH]
                    actualMinX = region.MinX - offsetX / scale;
                    actualMaxX = region.MinX + (tileW - offsetX) / scale;
                    actualMaxY = region.MaxY + offsetY / scale;
                    actualMinY = region.MaxY - (tileH - offsetY) / scale;
                    var exactTileBox = new Box2D(actualMinX, actualMinY, actualMaxX, actualMaxY);

                    if (showGrid)
                        DwgRenderer.DrawCoordinateGridOverlay(canvas, exactTileBox);

                    var badges = showHandles ? new List<RenderHandleBadge>() : null;
                    DwgRenderer.RenderLayoutToCanvas(doc, targetLay, canvas, exactTileBox, null, badges, ref drawnCount,
                        extraHiddenLayers: hiddenLayers);
                    if (badges != null && badges.Count > 0)
                        DwgRenderer.DrawHandleBadgesOverlay(canvas, badges, showAllHandles: true);
                    canvas.SaveImage(outputPath);

                    if (includePickables || includeSnapPoints)
                    {
                        if (targetLay.IsPaperSpace)
                        {
                            CollectPickablesForBlock(
                                targetLay.Block.Entities, doc, canvas, Xform2D.Identity,
                                spaceTag: "P", viewportHandle: "", vpFrozen: MergeHiddenLayers(null, hiddenLayers), paperClipRect: exactTileBox,
                                includeXrefs: includeXrefPickables, hostDir: Path.GetDirectoryName(path) ?? "",
                                candidates: candidates, layerCounts: layerCounts,
                                sourceBlock: targetLay.Block,
                                snapPoints: snapPoints, maxSnapPoints: maxSnapPoints,
                                snapCappedOut: ref snapTraversalCapped);

                            if (doc.ModelSpace?.Entities != null)
                            {
                                foreach (var ent in targetLay.Block.Entities)
                                {
                                    if (!(ent is Viewport vp) || vp.RepresentsPaper || vp.IsInvisible) continue;
                                    if (!Xform2D.TryFromViewport(vp, out Xform2D modelToPaper, out Box2D paperClipRect)) continue;
                                    if (!paperClipRect.Intersects(exactTileBox)) continue;

                                    HashSet<string> vpFrozen = null;
                                    if (vp.FrozenLayers != null && vp.FrozenLayers.Count > 0)
                                    {
                                        vpFrozen = new HashSet<string>(
                                            vp.FrozenLayers.Where(fl => fl != null).Select(fl => fl.Name),
                                            StringComparer.OrdinalIgnoreCase);
                                    }
                                    vpFrozen = MergeHiddenLayers(vpFrozen, hiddenLayers);

                                    // Intersect viewport clip with zoomed tile box for fast culling
                                    var subClip = new Box2D(
                                        Math.Max(paperClipRect.MinX, exactTileBox.MinX),
                                        Math.Max(paperClipRect.MinY, exactTileBox.MinY),
                                        Math.Min(paperClipRect.MaxX, exactTileBox.MaxX),
                                        Math.Min(paperClipRect.MaxY, exactTileBox.MaxY));

                                    CollectPickablesForBlock(
                                        doc.ModelSpace.Entities, doc, canvas, modelToPaper,
                                        spaceTag: "M", viewportHandle: DwgHelpers.FormatHandle(vp.Handle),
                                        vpFrozen: vpFrozen, paperClipRect: subClip,
                                        includeXrefs: includeXrefPickables, hostDir: Path.GetDirectoryName(path) ?? "",
                                        candidates: candidates, layerCounts: layerCounts,
                                        sourceBlock: doc.ModelSpace,
                                        snapPoints: snapPoints, maxSnapPoints: maxSnapPoints,
                                        snapCappedOut: ref snapTraversalCapped);
                                }
                            }
                        }
                        else
                        {
                            CollectPickablesForBlock(
                                targetLay.Block.Entities, doc, canvas, Xform2D.Identity,
                                spaceTag: "M", viewportHandle: "", vpFrozen: MergeHiddenLayers(null, hiddenLayers), paperClipRect: exactTileBox,
                                includeXrefs: includeXrefPickables, hostDir: Path.GetDirectoryName(path) ?? "",
                                candidates: candidates, layerCounts: layerCounts,
                                sourceBlock: targetLay.Block,
                                snapPoints: snapPoints, maxSnapPoints: maxSnapPoints,
                                snapCappedOut: ref snapTraversalCapped);
                        }
                    }
                }

                var pickablesArr = new JArray();
                int totalPickables = candidates?.Count ?? 0;
                bool truncated = false;
                if (candidates != null && candidates.Count > 0)
                {
                    IEnumerable<PickableCandidate> emitted = candidates;
                    if (candidates.Count > maxPickables)
                    {
                        truncated = true;
                        emitted = candidates
                            .OrderBy(c => c.PriorityTier)
                            .ThenByDescending(c => c.PixelSpan)
                            .Take(maxPickables);
                    }
                    foreach (var c in emitted)
                    {
                        var jo = new JObject
                        {
                            ["h"] = c.Handle,
                            ["t"] = c.Type,
                            ["l"] = c.Layer,
                            ["sp"] = c.Space,
                            ["wb"] = ToBoxArray(c.WorldBounds, 3),
                            ["px"] = new JArray(
                                Math.Round(c.PxMinX, 1), Math.Round(c.PxMinY, 1),
                                Math.Round(c.PxMaxX, 1), Math.Round(c.PxMaxY, 1))
                        };
                        if (!string.IsNullOrEmpty(c.BlockName)) jo["b"] = c.BlockName;
                        if (!string.IsNullOrEmpty(c.Text)) jo["txt"] = c.Text;
                        if (!string.IsNullOrEmpty(c.ViewportHandle)) jo["vp"] = c.ViewportHandle;
                        if (!string.IsNullOrEmpty(c.XrefName)) jo["xr"] = c.XrefName;
                        pickablesArr.Add(jo);
                    }
                }

                int snapTotal = snapPoints?.Count ?? 0;
                bool snapTruncated = maxSnapPoints > 0 && (snapTotal > maxSnapPoints || snapTraversalCapped);
                string snapReason = snapTruncated
                    ? (snapTotal > maxSnapPoints ? "max_snap_points_reached" : "snap_traversal_capped")
                    : "";

                return new JObject
                {
                    ["engine"] = "AiDwgCore Interactive Tile Renderer v1",
                    ["document_sha256"] = SnapQueryService.ComputeFileSha256Hex(path),
                    ["layout"] = targetLay.Name,
                    ["is_paper_space"] = targetLay.IsPaperSpace,
                    ["image_path"] = outputPath,
                    ["width"] = tileW,
                    ["height"] = tileH,
                    ["entities_drawn"] = drawnCount,
                    ["actual_world_bbox"] = new JArray(
                        Math.Round(actualMinX, 6), Math.Round(actualMinY, 6),
                        Math.Round(actualMaxX, 6), Math.Round(actualMaxY, 6)),
                    ["scale"] = scale,
                    ["offset_x"] = offsetX,
                    ["offset_y"] = offsetY,
                    ["pickables_total"] = totalPickables,
                    ["pickables_returned"] = pickablesArr.Count,
                    ["pickables_truncated"] = truncated,
                    ["pickables"] = pickablesArr,
                    ["snap_points_total"] = snapTotal,
                    ["snap_points_truncated"] = snapTruncated,
                    ["snap_incompleteness_reason"] = snapReason,
                    ["snap_points"] = BuildSnapPointsArray(snapPoints, maxSnapPoints),
                    ["parser_warnings"] = new JArray(warnings)
                };
            }
        }

        private static void CollectPickablesForBlock(
            IEnumerable<Entity> entities,
            CadDocument hostDoc,
            SkiaCanvas canvas,
            Xform2D entityToCanvasWorld,
            string spaceTag,
            string viewportHandle,
            HashSet<string> vpFrozen,
            Box2D paperClipRect,
            bool includeXrefs,
            string hostDir,
            List<PickableCandidate> candidates,
            Dictionary<string, (int count, RgbColor color)> layerCounts,
            BlockRecord sourceBlock,
            List<SnapPointCandidate> snapPoints,
            int maxSnapPoints,
            ref bool snapCappedOut)
        {
            if (entities == null) return;
            var snaps = snapPoints == null || maxSnapPoints <= 0 ? null :
                new SnapCollector(canvas, paperClipRect, spaceTag, viewportHandle, vpFrozen, snapPoints, maxSnapPoints);
            int xrefPickablesAdded = 0;
            const int maxXrefPickables = 1500;

            var vpPxClip = paperClipRect.IsValid ? ProjectBoxToPixels(paperClipRect, canvas) : default;

            // Fast R-Tree query + precomputed LocalBox lookup when querying large ModelSpace/sheets!
            GeometryMath2D.BlockSpatialIndex spIdx = null;
            List<int> spHits = null;
            if (sourceBlock != null && sourceBlock.Entities != null && sourceBlock.Entities.Count >= 200)
            {
                spIdx = GeometryMath2D.GetOrBuildBlockSpatialIndex(sourceBlock);
                if (spIdx != null && paperClipRect.IsValid && entityToCanvasWorld.TryInvert(out Xform2D canvasToEntity))
                {
                    var localQuery = canvasToEntity.TransformBox(paperClipRect);
                    spHits = spIdx.QueryOrderedIndices(localQuery);
                }
            }

            bool useIndexedEntries = spIdx != null;
            int iterCount = useIndexedEntries ? (spHits != null ? spHits.Count : spIdx.Entries.Length) : 0;
            IEnumerator<Entity> fallbackEnum = useIndexedEntries ? null : entities.GetEnumerator();
            int iterIdx = 0;
            try
            {
            while (true)
            {
                Entity ent;
                Box2D cachedLocalBox = Box2D.Empty;
                if (useIndexedEntries)
                {
                    if (iterIdx >= iterCount) break;
                    int ei = spHits != null ? spHits[iterIdx] : iterIdx;
                    iterIdx++;
                    var entry = spIdx.Entries[ei];
                    ent = entry.Entity;
                    cachedLocalBox = entry.LocalBox;
                }
                else
                {
                    if (!fallbackEnum.MoveNext()) break;
                    ent = fallbackEnum.Current;
                }
                if (ent == null || ent.IsInvisible) continue;
                if (ent is Viewport) continue;
                if (ent is AttributeDefinition) continue;

                var effLayer = ent.Layer;
                if (!DwgRenderer.IsLayerVisible(effLayer, vpFrozen))
                    continue;

                string layerName = effLayer?.Name ?? "0";
                var col = DwgRenderer.ResolveEntityColor(ent, effLayer, canvas: canvas);

                // Handle XRef Insert specially: optionally collect top-level underlay objects marked with xr=<xrefName>
                if (ent is Insert ins && !(ent is TableEntity) && XrefResolver.IsXrefBlock(ins.Block))
                {
                    if (!includeXrefs || xrefPickablesAdded >= maxXrefPickables)
                        continue;

                    var ctx = XrefResolver.ActiveContext;
                    var rec = ctx?.Resolve(ins.Block, hostDoc, hostDir, 0);
                    if (rec == null || rec.Status != "resolved" || rec.Document?.ModelSpace?.Entities == null)
                        continue;

                    var insXf = Xform2D.FromInsert(ins);
                    var xrefToCanvas = XrefResolver.ApplyUnitScale(Xform2D.Multiply(entityToCanvasWorld, insXf), rec.AppliedUnitScale);
                    bool hasXClip = XrefResolver.TryGetXClipWorldPolygon(ins, entityToCanvasWorld, out var xClipPoly, out var xClipBox);

                    // Compute combined canvas-space clip rect for R-Tree culling inside huge XRef drawings!
                    Box2D xEffectiveClip = paperClipRect;
                    if (hasXClip)
                    {
                        if (xEffectiveClip.IsValid)
                        {
                            double ix1 = Math.Max(xEffectiveClip.MinX, xClipBox.MinX), iy1 = Math.Max(xEffectiveClip.MinY, xClipBox.MinY);
                            double ix2 = Math.Min(xEffectiveClip.MaxX, xClipBox.MaxX), iy2 = Math.Min(xEffectiveClip.MaxY, xClipBox.MaxY);
                            xEffectiveClip = (ix2 >= ix1 && iy2 >= iy1) ? new Box2D(ix1, iy1, ix2, iy2) : Box2D.Empty;
                            if (!xEffectiveClip.IsValid) continue;
                        }
                        else xEffectiveClip = xClipBox;
                    }

                    // Use R-Tree + cached LocalBox on large XRef ModelSpaces (avoids O(N) double ComputeEntityBounds!)
                    GeometryMath2D.BlockSpatialIndex xSpIdx = null;
                    List<int> xSpHits = null;
                    if (rec.Document.ModelSpace.Entities.Count >= 200)
                    {
                        xSpIdx = GeometryMath2D.GetOrBuildBlockSpatialIndex(rec.Document.ModelSpace);
                        if (xSpIdx != null && xEffectiveClip.IsValid && xrefToCanvas.TryInvert(out Xform2D canvasToXref))
                        {
                            xSpHits = xSpIdx.QueryOrderedIndices(canvasToXref.TransformBox(xEffectiveClip));
                        }
                    }

                    bool xUseIndexed = xSpIdx != null;
                    int xCount = xUseIndexed ? (xSpHits != null ? xSpHits.Count : xSpIdx.Entries.Length) : 0;
                    IEnumerator<Entity> xFallbackEnum = xUseIndexed ? null : rec.Document.ModelSpace.Entities.GetEnumerator();
                    int xIter = 0;
                    try
                    {
                    while (xrefPickablesAdded < maxXrefPickables)
                    {
                        Entity xEnt;
                        Box2D xCachedLocal = Box2D.Empty;
                        if (xUseIndexed)
                        {
                            if (xIter >= xCount) break;
                            int xei = xSpHits != null ? xSpHits[xIter] : xIter;
                            xIter++;
                            var xe = xSpIdx.Entries[xei];
                            if (xe.IsXref) continue;
                            xEnt = xe.Entity;
                            xCachedLocal = xe.LocalBox;
                        }
                        else
                        {
                            if (!xFallbackEnum.MoveNext()) break;
                            xEnt = xFallbackEnum.Current;
                        }
                        if (xEnt == null || xEnt.IsInvisible || xEnt is Viewport || xEnt is AttributeDefinition) continue;

                        var xLayer = xEnt.Layer;
                        if (xLayer != null)
                        {
                            var ov = XrefResolver.FindHostXrefLayerOverride(hostDoc, rec.BlockName, xLayer.Name);
                            if (ov != null) xLayer = ov;
                        }
                        string rawXLayerName = xLayer?.Name ?? "0";
                        string xLayerFull = rawXLayerName.Contains("|")
                            ? rawXLayerName
                            : (rec.BlockName + "|" + rawXLayerName);
                        if (!DwgRenderer.IsLayerVisible(xLayer, vpFrozen)) continue;
                        if (vpFrozen != null && vpFrozen.Contains(xLayerFull)) continue;

                        Box2D xLocal = xCachedLocal.IsValid
                            ? xCachedLocal
                            : GeometryMath2D.ComputeEntityBounds(xEnt, Xform2D.Identity, 0);
                        if (!xLocal.IsValid) continue;
                        Box2D nativeBox = insXf.TransformBox(xLocal);
                        if (!nativeBox.IsValid) continue;
                        Box2D canvasBox = xrefToCanvas.TransformBox(xLocal);
                        if (!canvasBox.IsValid) continue;

                        if (paperClipRect.IsValid && !canvasBox.Intersects(paperClipRect))
                            continue;
                        if (hasXClip && !canvasBox.Intersects(xClipBox))
                            continue;

                        var px = ProjectBoxToPixels(canvasBox, canvas);
                        if (paperClipRect.IsValid)
                            px = ClampPx(px, vpPxClip);
                        if (px.maxX < 0 || px.minX > canvas.ImageWidth || px.maxY < 0 || px.minY > canvas.ImageHeight)
                            continue;

                        double pxSpan = Math.Max(px.maxX - px.minX, px.maxY - px.minY);
                        if (pxSpan < 1.5 && !(xEnt is TextEntity || xEnt is MText || xEnt is Insert))
                            continue;

                        if (layerCounts != null)
                        {
                            var xCol = DwgRenderer.ResolveEntityColor(xEnt, xLayer, canvas: canvas);
                            if (layerCounts.TryGetValue(xLayerFull, out var xlc))
                                layerCounts[xLayerFull] = (xlc.count + 1, xlc.color);
                            else
                                layerCounts[xLayerFull] = (1, xCol);
                        }

                        if (candidates != null)
                        {
                            string xType = SpatialIndexer.NormalizeEntityType(xEnt);
                            string xBlock = (xEnt is Insert xIns) ? (xIns.Block?.Name ?? "") : "";
                            string xText = ExtractShortText(xEnt);

                            candidates.Add(new PickableCandidate
                            {
                                Handle = DwgHelpers.FormatHandle(xEnt.Handle),
                                Type = xType,
                                Layer = xLayerFull,
                                BlockName = xBlock,
                                Text = xText,
                                Space = spaceTag,
                                ViewportHandle = viewportHandle,
                                XrefName = rec.BlockName,
                                WorldBounds = nativeBox,
                                PxMinX = px.minX,
                                PxMinY = px.minY,
                                PxMaxX = px.maxX,
                                PxMaxY = px.maxY,
                                PriorityTier = 3,
                                PixelSpan = pxSpan
                            });
                        }
                        snaps?.Add(xEnt, insXf, xrefToCanvas, hasXClip ? xClipPoly : null);
                        xrefPickablesAdded++;
                    }
                    }
                    finally
                    {
                        xFallbackEnum?.Dispose();
                    }
                    continue;
                }

                // Regular host entity (reuse precomputed R-Tree LocalBox in O(1) when available!)
                Box2D worldBox = cachedLocalBox.IsValid
                    ? cachedLocalBox
                    : GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity, 0);
                if (!worldBox.IsValid) continue;

                Box2D canvasWorldBox = (spaceTag == "M" && !string.IsNullOrEmpty(viewportHandle))
                    ? entityToCanvasWorld.TransformBox(worldBox)
                    : worldBox;
                if (!canvasWorldBox.IsValid) continue;

                if (paperClipRect.IsValid && !canvasWorldBox.Intersects(paperClipRect))
                    continue;

                var pxRect = ProjectBoxToPixels(canvasWorldBox, canvas);
                if (paperClipRect.IsValid)
                    pxRect = ClampPx(pxRect, vpPxClip);

                if (pxRect.maxX < -2 || pxRect.minX > canvas.ImageWidth + 2 ||
                    pxRect.maxY < -2 || pxRect.minY > canvas.ImageHeight + 2)
                    continue;

                if (layerCounts != null)
                {
                    if (layerCounts.TryGetValue(layerName, out var lc))
                        layerCounts[layerName] = (lc.count + 1, lc.color);
                    else
                        layerCounts[layerName] = (1, col);
                }

                if (candidates != null)
                {
                    string normType = SpatialIndexer.NormalizeEntityType(ent);
                    string blockName = (ent is Insert normIns && !(ent is TableEntity)) ? (normIns.Block?.Name ?? "") : "";
                    string txt = ExtractShortText(ent);
                    double span = Math.Max(pxRect.maxX - pxRect.minX, pxRect.maxY - pxRect.minY);

                    candidates.Add(new PickableCandidate
                    {
                        Handle = DwgHelpers.FormatHandle(ent.Handle),
                        Type = normType,
                        Layer = layerName,
                        BlockName = blockName,
                        Text = txt,
                        Space = spaceTag,
                        ViewportHandle = viewportHandle,
                        XrefName = "",
                        WorldBounds = worldBox,
                        PxMinX = pxRect.minX,
                        PxMinY = pxRect.minY,
                        PxMaxX = pxRect.maxX,
                        PxMaxY = pxRect.maxY,
                        PriorityTier = ComputePriorityTier(normType),
                        PixelSpan = span
                    });
                }

                snaps?.AddHost(ent, entityToCanvasWorld);
            }
            }
            finally
            {
                fallbackEnum?.Dispose();
            }
            snaps?.Expand(entityToCanvasWorld);
            if (snaps != null && snaps.Capped)
                snapCappedOut = true;
        }

        // One collector per model, sheet or viewport. Coordinates may coincide across views.
        private sealed class SnapCollector
        {
            private readonly SkiaCanvas canvas;
            private readonly Box2D clip;
            private readonly string space, viewport;
            private readonly HashSet<string> frozen;
            private readonly List<SnapPointCandidate> points;
            private readonly HashSet<(double, double, char)> seen = new HashSet<(double, double, char)>();
            private readonly List<List<XY>> clips = new List<List<XY>>();
            private readonly List<Insert> inserts = new List<Insert>();
            private readonly int limit;
            private int remainingVisits;
            internal bool Capped { get; private set; }

            internal SnapCollector(SkiaCanvas canvas, Box2D clip, string space, string viewport,
                HashSet<string> frozen, List<SnapPointCandidate> points, int limit)
            {
                this.canvas = canvas;
                this.clip = clip;
                this.space = space;
                this.viewport = viewport;
                this.frozen = frozen;
                this.points = points;
                this.limit = limit;
                // Bound traversal even for recursive definitions and coincident/offscreen arrays.
                remainingVisits = Math.Max(4096, limit * 16);
            }

            private static bool Inside(XY p, List<XY> polygon)
            {
                if (GeometryMath2D.PointInPolygon(p, polygon)) return true;
                for (int i = 0; i < polygon.Count; i++)
                    if (GeometryMath2D.DistancePointToSegment(p, polygon[i], polygon[(i + 1) % polygon.Count], out _) <= 1e-9)
                        return true;
                return false;
            }

            internal void Add(Entity entity, Xform2D native, Xform2D projection, List<XY> xclip = null)
            {
                if (points.Count >= limit * 2) { Capped = true; return; }
                foreach (var snap in EntitySnaps.Preview(entity))
                {
                    if (points.Count >= limit * 2) { Capped = true; break; }
                    var cw = projection.Apply(snap.X, snap.Y);
                    if (clip.IsValid && !clip.Contains(cw.X, cw.Y)) continue;
                    var sp = canvas.WorldToScreen(cw);
                    if (!(sp.X >= -1 && sp.X <= canvas.ImageWidth + 1 && sp.Y >= -1 && sp.Y <= canvas.ImageHeight + 1))
                        continue;
                    if (xclip != null && !Inside(cw, xclip)) continue;
                    bool visible = true;
                    foreach (var polygon in clips)
                        if (!Inside(cw, polygon)) { visible = false; break; }
                    if (!visible) continue;

                    var nw = native.Apply(snap.X, snap.Y);
                    // Deduplicate at the precision of the wire coordinates, retaining coincident kinds.
                    if (!seen.Add((Math.Round(nw.X, 4), Math.Round(nw.Y, 4), snap.Kind))) continue;
                    points.Add(new SnapPointCandidate
                    {
                        PxX = sp.X, PxY = sp.Y, WorldX = nw.X, WorldY = nw.Y, Kind = snap.Kind,
                        Space = space, ViewportHandle = viewport, Priority = snap.Priority
                    });
                }
            }

            internal void AddHost(Entity entity, Xform2D projection)
            {
                Add(entity, Xform2D.Identity, projection);
                if (points.Count < limit && inserts.Count < limit && entity is Insert insert && !(entity is TableEntity))
                    inserts.Add(insert);
            }

            internal void Expand(Xform2D projection)
            {
                // Preserve the original top-level selection when its budget is already exhausted.
                if (points.Count >= limit) { Capped = true; return; }
                foreach (var insert in inserts)
                {
                    if (remainingVisits <= 0 || points.Count >= limit * 2) { Capped = true; break; }
                    Visit(insert, insert.Layer, Xform2D.Identity, projection, 1);
                }
            }

            private void Visit(Insert insert, Layer layer, Xform2D native, Xform2D projection, int depth)
            {
                if (depth > 7) { Capped = true; return; }
                if (insert.Block?.Entities == null || XrefResolver.IsXrefBlock(insert.Block)) return;
                var grid = new InsertGrid(insert);
                var filter = clip.IsValid ? clip : canvas.ViewBounds;
                var bounds = GeometryMath2D.GetCachedBlockLocalBounds(insert.Block, depth);
                var range = grid.VisibleRange(projection, filter, bounds);
                for (int row = range.firstRow; row < range.endRow; row++)
                for (int col = range.firstColumn; col < range.endColumn; col++)
                {
                    if (--remainingVisits < 0 || points.Count >= limit * 2) { Capped = true; return; }
                    var parent = grid.CellParent(projection, row, col);
                    var child = Xform2D.Multiply(parent, grid.First);
                    if (bounds.IsValid && !child.TransformBox(bounds).Intersects(filter)) continue;
                    var childNative = Xform2D.Multiply(grid.CellParent(native, row, col), grid.First);
                    bool clipped = XrefResolver.TryGetXClipWorldPolygon(insert, parent, out var polygon, out var box);
                    if (clipped && !box.Intersects(filter)) continue;
                    if (clipped) clips.Add(polygon);
                    try
                    {
                        if (row != 0 || col != 0)
                            Add(insert, grid.CellParent(native, row, col), parent);
                        foreach (var ent in DwgRenderer.FilterBlockEntitiesByView(insert.Block, child, filter, out _))
                        {
                            if (--remainingVisits < 0 || points.Count >= limit * 2) { Capped = true; return; }
                            if (ent == null || ent.IsInvisible || ent is Viewport || ent is AttributeDefinition) continue;
                            var effective = ent.Layer == null || ent.Layer.Name == "0" ? layer ?? ent.Layer : ent.Layer;
                            if (!DwgRenderer.IsLayerVisible(effective, frozen)) continue;
                            Add(ent, childNative, child);
                            if (ent is Insert nested && !(ent is TableEntity))
                                Visit(nested, effective, childNative, child, depth + 1);
                        }
                    }
                    finally
                    {
                        if (clipped) clips.RemoveAt(clips.Count - 1);
                    }
                }
            }
        }

        private static JArray BuildSnapPointsArray(List<SnapPointCandidate> snapPoints, int maxSnapPoints)
        {
            var arr = new JArray();
            if (snapPoints == null || snapPoints.Count == 0 || maxSnapPoints <= 0)
                return arr;

            IEnumerable<SnapPointCandidate> src = snapPoints;
            if (snapPoints.Count > maxSnapPoints)
                src = snapPoints.OrderBy(s => s.Priority).Take(maxSnapPoints);

            foreach (var s in src)
            {
                var item = new JArray(
                    Math.Round(s.PxX, 2),
                    Math.Round(s.PxY, 2),
                    Math.Round(s.WorldX, 4),
                    Math.Round(s.WorldY, 4),
                    s.Kind.ToString());
                if (!string.IsNullOrEmpty(s.ViewportHandle) || s.Space == "P")
                {
                    item.Add(s.Space ?? "M");
                    item.Add(s.ViewportHandle ?? "");
                }
                arr.Add(item);
            }
            return arr;
        }

        private static int ComputePriorityTier(string normType)
        {
            switch (normType)
            {
                case "INSERT":
                case "TABLE":
                case "DIMENSION":
                case "MLEADER":
                case "TEXT":
                case "MTEXT":
                    return 0;
                case "CIRCLE":
                case "ARC":
                case "ELLIPSE":
                case "SPLINE":
                case "HATCH":
                case "LWPOLYLINE":
                case "POLYLINE2D":
                case "POLYLINE3D":
                    return 1;
                default:
                    return 2;
            }
        }

        private static string ExtractShortText(Entity ent)
        {
            string raw = "";
            if (ent is Insert ins && !(ent is TableEntity))
            {
                if (ins.Attributes != null && ins.Attributes.Count > 0)
                {
                    raw = string.Join("; ", ins.Attributes
                        .Where(a => a != null && !string.IsNullOrWhiteSpace(a.Value))
                        .Take(6)
                        .Select(a => $"{a.Tag}={a.Value.Trim()}"));
                }
            }
            else if (ent is TableEntity tbl)
            {
                raw = $"Таблица {tbl.Rows?.Count ?? 0}×{tbl.Columns?.Count ?? 0}";
            }
            else
            {
                raw = SpatialIndexer.ExtractTextValue(ent);
            }

            if (string.IsNullOrWhiteSpace(raw)) return "";
            raw = raw.Replace("\r", " ").Replace("\n", " ").Trim();
            while (raw.Contains("  ")) raw = raw.Replace("  ", " ");
            return raw.Length > 140 ? raw.Substring(0, 137) + "..." : raw;
        }

        private static (double minX, double minY, double maxX, double maxY) ProjectBoxToPixels(Box2D worldBox, SkiaCanvas canvas)
        {
            var p1 = canvas.WorldToScreen(worldBox.MinX, worldBox.MaxY);
            var p2 = canvas.WorldToScreen(worldBox.MaxX, worldBox.MinY);
            return (Math.Min(p1.X, p2.X), Math.Min(p1.Y, p2.Y), Math.Max(p1.X, p2.X), Math.Max(p1.Y, p2.Y));
        }

        private static (double minX, double minY, double maxX, double maxY) ClampPx(
            (double minX, double minY, double maxX, double maxY) r,
            (double minX, double minY, double maxX, double maxY) clip)
        {
            double x1 = Math.Max(r.minX, clip.minX);
            double y1 = Math.Max(r.minY, clip.minY);
            double x2 = Math.Min(r.maxX, clip.maxX);
            double y2 = Math.Min(r.maxY, clip.maxY);
            if (x2 < x1) { double m = (x1 + x2) * 0.5; x1 = x2 = m; }
            if (y2 < y1) { double m = (y1 + y2) * 0.5; y1 = y2 = m; }
            return (x1, y1, x2, y2);
        }

        private static JArray ToBoxArray(Box2D b, int decimals)
        {
            return new JArray(
                Math.Round(b.MinX, decimals),
                Math.Round(b.MinY, decimals),
                Math.Round(b.MaxX, decimals),
                Math.Round(b.MaxY, decimals));
        }

        private static JArray ToMatrixArray(Xform2D xf)
        {
            return new JArray(xf.M11, xf.M12, xf.M21, xf.M22, xf.Dx, xf.Dy);
        }

        private static string FormatScaleLabel(double modelToPaperScale)
        {
            if (modelToPaperScale <= 1e-9 || double.IsNaN(modelToPaperScale))
                return "1:1";
            if (modelToPaperScale < 0.995)
            {
                double inv = 1.0 / modelToPaperScale;
                double rounded = Math.Round(inv);
                if (Math.Abs(inv - rounded) / Math.Max(1.0, rounded) < 0.02)
                    return $"1:{rounded.ToString("0", CultureInfo.InvariantCulture)}";
                return $"1:{inv.ToString("0.##", CultureInfo.InvariantCulture)}";
            }
            if (modelToPaperScale > 1.005)
            {
                double rounded = Math.Round(modelToPaperScale);
                if (Math.Abs(modelToPaperScale - rounded) / Math.Max(1.0, rounded) < 0.02)
                    return $"{rounded.ToString("0", CultureInfo.InvariantCulture)}:1";
                return $"{modelToPaperScale.ToString("0.##", CultureInfo.InvariantCulture)}:1";
            }
            return "1:1";
        }

        private static HashSet<string> ParseHiddenLayers(JObject req)
        {
            if (!(req?["hidden_layers"] is JArray arr) || arr.Count == 0)
                return null;
            var set = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var v in arr)
            {
                string s = v?.ToString()?.Trim();
                if (!string.IsNullOrEmpty(s))
                    set.Add(s);
            }
            return set.Count > 0 ? set : null;
        }

        private static HashSet<string> MergeHiddenLayers(HashSet<string> vpFrozen, HashSet<string> extraHidden)
        {
            if (extraHidden == null || extraHidden.Count == 0)
                return vpFrozen;
            if (vpFrozen == null)
                return new HashSet<string>(extraHidden, StringComparer.OrdinalIgnoreCase);
            var merged = new HashSet<string>(vpFrozen, StringComparer.OrdinalIgnoreCase);
            foreach (var h in extraHidden)
                merged.Add(h);
            return merged;
        }

        internal static void ResolveUnitsStrings(CadDocument doc, bool isPaperSpace, out string code, out string label)
        {
            if (isPaperSpace)
            {
                code = "mm";
                label = "мм";
                return;
            }
            switch (doc.Header.InsUnits)
            {
                case UnitsType.Meters:
                    code = "m"; label = "м"; return;
                case UnitsType.Centimeters:
                    code = "cm"; label = "см"; return;
                case UnitsType.Millimeters:
                    code = "mm"; label = "мм"; return;
                case UnitsType.Inches:
                    code = "in"; label = "дюйм"; return;
                case UnitsType.Feet:
                    code = "ft"; label = "фут"; return;
                default:
                    code = "units"; label = "ед."; return;
            }
        }
    }
}
