using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// Multi-discipline BIM/CAD Project Coordinator (op: "coordinate_drawings").
    /// Overlays multiple discipline DWG/DXF files (AR, KR/KJ, OV/HVAC, VK/Plumbing, EOM, SS, GP/NVK)
    /// in a unified coordinate system, runs R-tree + exact segment clash matrix across disciplines,
    /// renders a color-coded Composite Coordination Plan PNG with numbered clash callouts & legend,
    /// optional zoomed PNGs for top clashes, and an optional merged coordination DWG.
    /// </summary>
    internal static class ProjectCoordinator
    {
        private sealed class LoadedDiscipline
        {
            public string Name;
            public string FilePath;
            public string LevelKey;
            public CadDocument Doc;
            public LayoutSlice Layout;
            public UnitsType Units;
            public double AppliedUnitScale = 1.0;
            public string UnitWarning;
            public Xform2D Transform;
            public RgbColor Color;
            public bool IsUnderlay;
            public List<SpatialItem> Items;
            public RTree2D<SpatialItem> Tree;
            public Box2D Bounds;
        }

        private sealed class CoordClash
        {
            public int Id;
            public string DiscA;
            public string DiscB;
            public string PairKey;
            public bool IsHard;
            public double DistanceMm;
            public XY Point;
            public Box2D ZoomBox;
            public SpatialItem ItemA;
            public SpatialItem ItemB;
        }

        private static readonly string[] DefaultIgnoredLayerSubstrings =
        {
            "Оси", "Axis", "Размеры", "Dim", "Текст", "Text", "Таблиц", "Table",
            "Выноск", "Leader", "Штриховк", "Hatch", "Штамп", "Рамк", "Defpoints",
            "Помещен", "Room", "Сетка", "Grid", "Отметк", "Изменен",
            "Двер", "Door", "Окн", "Window", "Перегород", "Partition", "Мебел", "Furn"
        };

        public static JObject CoordinateDrawings(JObject req)
        {
            var drawingsArr = req["drawings"] as JArray;
            if (drawingsArr == null || drawingsArr.Count < 2)
                throw new ArgumentException("Передайте массив drawings (минимум 2 чертежа разных разделов) для coordinate_drawings.");

            double clearanceMm = Math.Max(0.0, req.Value<double?>("clearance_mm") ?? req.Value<double?>("clearance") ?? 0.0);
            int maxClashes = Math.Max(10, Math.Min(500, req.Value<int?>("max_clashes") ?? 120));
            bool renderComposite = req.Value<bool?>("render_composite_png") ?? true;
            int renderTopClashes = Math.Max(0, Math.Min(5, req.Value<int?>("render_top_clashes") ?? req.Value<int?>("max_zoom_clashes") ?? 2));
            int maxPx = Math.Max(800, Math.Min(3200, req.Value<int?>("max_px") ?? 1800));
            string outputPng = (req.Value<string>("output_png") ?? "").Trim();
            string outputDir = (req.Value<string>("output_dir") ?? req.Value<string>("zoom_dir") ?? "").Trim();
            string outputDwg = (req.Value<string>("output_dwg") ?? "").Trim();
            double clusterTol = Math.Max(50.0, req.Value<double?>("dedupe_radius_mm") ?? 250.0);
            bool ignoreRefToRef = req.Value<bool?>("ignore_reference_to_reference") ?? true;
            bool autoUnitScale = req.Value<bool?>("auto_unit_scale") ?? true;

            if (string.IsNullOrEmpty(outputDir))
                outputDir = !string.IsNullOrEmpty(outputPng)
                    ? (Path.GetDirectoryName(Path.GetFullPath(outputPng)) ?? Path.GetTempPath())
                    : Path.GetTempPath();
            Directory.CreateDirectory(outputDir);

            // 1. Load each discipline drawing & build transformed spatial index
            var loaded = new List<LoadedDiscipline>();
            var warnings = new List<string>();
            var globalBounds = Box2D.Empty;
            UnitsType baseUnits = UnitsType.Millimeters;

            int dIdx = 0;
            foreach (var dt in drawingsArr.OfType<JObject>())
            {
                dIdx++;
                string fPath = (dt.Value<string>("file_path") ?? dt.Value<string>("path") ?? "").Trim();
                if (string.IsNullOrEmpty(fPath) || !File.Exists(fPath))
                    throw new FileNotFoundException($"Чертёж раздела #{dIdx} не найден.", fPath);

                string discName = (dt.Value<string>("discipline") ?? dt.Value<string>("section") ?? dt.Value<string>("name") ?? "").Trim();
                if (string.IsNullOrEmpty(discName))
                    discName = Path.GetFileNameWithoutExtension(fPath);

                string layName = (dt.Value<string>("layout") ?? "Model").Trim();
                var doc = DwgHelpers.LoadDocument(fPath, warnings);
                var lay = SpatialIndexer.ResolveLayout(doc, layName);
                UnitsType docUnits = doc.Header.InsUnits;
                if (dIdx == 1 && docUnits != UnitsType.Unitless)
                    baseUnits = docUnits;

                double scale = 1.0;
                string unitWarn = null;
                var scTok = dt["scale"];
                if (scTok != null && scTok.Type != JTokenType.Null)
                {
                    if (scTok.Type == JTokenType.String && scTok.ToString().Trim().Equals("auto", StringComparison.OrdinalIgnoreCase))
                        scale = XrefContext.GetInsUnitsConversionFactor(docUnits, baseUnits, out unitWarn);
                    else
                        scale = Math.Max(1e-6, PrimitiveBuilder.ToDouble(scTok, 1.0));
                }
                else if (autoUnitScale)
                {
                    scale = XrefContext.GetInsUnitsConversionFactor(docUnits, baseUnits, out unitWarn);
                }
                if (!string.IsNullOrEmpty(unitWarn))
                    warnings.Add($"{discName}: {unitWarn}");

                var off = dt["offset"] != null
                    ? PrimitiveBuilder.ParseXY(dt["offset"])
                    : new XY(PrimitiveBuilder.ToDouble(dt["offset_x"], 0.0), PrimitiveBuilder.ToDouble(dt["offset_y"], 0.0));
                double rotRad = GeometryMath2D.DegToRad(PrimitiveBuilder.ToDouble(dt["rotation_deg"], 0.0));
                double cos = Math.Cos(rotRad), sin = Math.Sin(rotRad);
                var xf = new Xform2D
                {
                    M11 = scale * cos, M12 = -scale * sin, Dx = off.X,
                    M21 = scale * sin, M22 = scale * cos,  Dy = off.Y
                };

                bool isUnderlay = dt.Value<bool?>("is_underlay") ?? dt.Value<bool?>("is_reference") ?? IsUnderlayDiscipline(discName);
                var includeLayers = SpatialIndexer.ParseStringSet(dt["include_layers"]);
                var excludeLayers = SpatialIndexer.ParseStringSet(dt["exclude_layers"]);

                List<SpatialItem> rawItems;
                using (XrefResolver.BeginScope(fPath, req, resolveOverride: false))
                {
                    SpatialIndexer.BuildIndex(lay, expandBlocks: true, extractSegments: true, out rawItems, expandXrefs: false, warnings: warnings);
                }

                // Apply discipline transform & filter clashable geometry
                var transformedItems = new List<SpatialItem>();
                var entries = new List<RTreeEntry<SpatialItem>>();
                var discBounds = Box2D.Empty;

                foreach (var it in rawItems)
                {
                    if (it.Entity is TextEntity || it.Entity is MText || it.Entity is Hatch || it.Entity is Dimension || it.Entity is MultiLeader)
                        continue;

                    if (includeLayers.Count > 0 && !includeLayers.Any(l => it.LayerName.IndexOf(l, StringComparison.OrdinalIgnoreCase) >= 0))
                        continue;
                    if (excludeLayers.Count > 0 && excludeLayers.Any(l => it.LayerName.IndexOf(l, StringComparison.OrdinalIgnoreCase) >= 0))
                        continue;
                    if (includeLayers.Count == 0 && IsIgnoredAnnotationLayer(it.LayerName))
                        continue;
                    if (!string.IsNullOrEmpty(it.BlockName) &&
                        (it.BlockName.IndexOf("DOOR", StringComparison.OrdinalIgnoreCase) >= 0 ||
                         it.BlockName.IndexOf("WINDOW", StringComparison.OrdinalIgnoreCase) >= 0 ||
                         it.BlockName.IndexOf("ROOM_TAG", StringComparison.OrdinalIgnoreCase) >= 0 ||
                         it.BlockName.IndexOf("AXIS", StringComparison.OrdinalIgnoreCase) >= 0))
                        continue;

                    if (it.Segments == null || it.Segments.Count == 0) continue;

                    var tSegs = new List<SpatialSegment2D>(it.Segments.Count);
                    var tb = xf.TransformBox(it.WorldBounds);
                    foreach (var s in it.Segments)
                    {
                        var a = xf.Apply(s.A);
                        var b = xf.Apply(s.B);
                        tSegs.Add(new SpatialSegment2D { A = a, B = b });
                        tb.Include(a);
                        tb.Include(b);
                    }
                    if (!tb.IsValid) continue;

                    var clonedIt = new SpatialItem
                    {
                        RootHandle = it.RootHandle,
                        EntityHandle = it.EntityHandle,
                        LayoutName = it.LayoutName,
                        LayerName = it.LayerName,
                        RawLayerName = it.RawLayerName,
                        XrefName = discName,
                        EntityType = it.EntityType,
                        BlockPath = it.BlockPath,
                        InsertPath = it.InsertPath,
                        BlockName = it.BlockName,
                        TextValue = it.TextValue,
                        WorldBounds = tb,
                        WorldTransform = Xform2D.Multiply(xf, it.WorldTransform),
                        VisiblePieces = it.VisiblePieces?.Select(p => p.TransformUniform(xf, scale)).ToArray(),
                        SourceSegments = it.SourceSegments,
                        ContactTangents = it.ContactTangents?.ToDictionary(pair => pair.Key, pair =>
                            new XY(xf.M11 * pair.Value.X + xf.M12 * pair.Value.Y, xf.M21 * pair.Value.X + xf.M22 * pair.Value.Y)),
                        SampledClip = it.SampledClip,
                        Entity = it.Entity,
                        Segments = tSegs
                    };
                    transformedItems.Add(clonedIt);
                    entries.Add(new RTreeEntry<SpatialItem>(tb, clonedIt));
                    discBounds.Include(tb);
                }

                if (!discBounds.IsValid)
                {
                    // Fallback bounds from layout entities even if all layers were filtered out for clashes
                    foreach (var e in lay.Block.Entities)
                    {
                        var eb = GeometryMath2D.ComputeEntityBounds(e, xf);
                        if (eb.IsValid) discBounds.Include(eb);
                    }
                }
                if (discBounds.IsValid) globalBounds.Include(discBounds);

                loaded.Add(new LoadedDiscipline
                {
                    Name = discName,
                    FilePath = fPath,
                    LevelKey = ExtractLevelKey(dt, discName, fPath),
                    Doc = doc,
                    Layout = lay,
                    Units = docUnits,
                    AppliedUnitScale = scale,
                    UnitWarning = unitWarn,
                    Transform = xf,
                    Color = TryParseCustomColor(dt.Value<string>("color")) ?? ResolveDisciplineColor(discName, dIdx - 1),
                    IsUnderlay = isUnderlay,
                    Items = transformedItems,
                    Tree = RTree2D<SpatialItem>.BuildFrom(entries),
                    Bounds = discBounds
                });
            }

            // 2. Build discipline pairs to coordinate
            var pairs = new List<(LoadedDiscipline a, LoadedDiscipline b)>();
            if (req["check_pairs"] is JArray cpArr && cpArr.Count > 0)
            {
                foreach (var pt in cpArr.OfType<JArray>())
                {
                    if (pt.Count < 2) continue;
                    var da = loaded.FirstOrDefault(d => d.Name.Equals(pt[0]?.ToString()?.Trim(), StringComparison.OrdinalIgnoreCase));
                    var db = loaded.FirstOrDefault(d => d.Name.Equals(pt[1]?.ToString()?.Trim(), StringComparison.OrdinalIgnoreCase));
                    if (da != null && db != null && !ReferenceEquals(da, db))
                        pairs.Add((da, db));
                }
            }
            else
            {
                for (int i = 0; i < loaded.Count; i++)
                {
                    for (int j = i + 1; j < loaded.Count; j++)
                    {
                        if (ignoreRefToRef && loaded[i].IsUnderlay && loaded[j].IsUnderlay) continue;
                        pairs.Add((loaded[i], loaded[j]));
                    }
                }
            }

            // 3. Run cross-discipline clash matrix with fair per-pair budget so one noisy pair cannot starve the rest
            var allClashes = new List<CoordClash>();
            var matrixCounts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var skippedLevelPairs = new JArray();
            int pairsChecked = 0;
            int perPairLimit = pairs.Count > 0 ? Math.Max(5, (int)Math.Ceiling((double)maxClashes / pairs.Count)) : maxClashes;

            double mmToBase = baseUnits == UnitsType.Unitless
                ? 1.0
                : XrefContext.GetInsUnitsConversionFactor(UnitsType.Millimeters, baseUnits);
            if (mmToBase <= 1e-9 || double.IsNaN(mmToBase) || double.IsInfinity(mmToBase))
                mmToBase = 1.0;
            double clearanceBase = clearanceMm * mmToBase;
            double clusterTolBase = clusterTol * mmToBase;
            double minInflateBase = 1.0 * mmToBase;
            double minZoomPadBase = 900.0 * mmToBase;

            foreach (var (da, db) in pairs)
            {
                string pairKey = $"{da.Name} vs {db.Name}";
                if (!matrixCounts.ContainsKey(pairKey)) matrixCounts[pairKey] = 0;
                // ECO04: floor plans belonging to explicitly different storeys must never be overlaid
                // in 2D as the same horizontal level. Pairing remains unchanged unless BOTH drawings
                // have a clearly detected level token.
                if (!string.IsNullOrEmpty(da.LevelKey) && !string.IsNullOrEmpty(db.LevelKey) &&
                    !string.Equals(da.LevelKey, db.LevelKey, StringComparison.OrdinalIgnoreCase))
                {
                    skippedLevelPairs.Add(new JObject
                    {
                        ["pair"] = pairKey,
                        ["level_a"] = da.LevelKey,
                        ["level_b"] = db.LevelKey,
                        ["reason"] = "different_levels"
                    });
                    continue;
                }
                pairsChecked++;
                int pairClashes = 0;

                var localPoints = new List<XY>();
                foreach (var itemA in da.Items)
                {
                    if (allClashes.Count >= maxClashes || pairClashes >= perPairLimit) break;
                    var qBox = itemA.WorldBounds.Inflate(clearanceBase + minInflateBase);
                    foreach (var hit in db.Tree.Query(qBox))
                    {
                        if (allClashes.Count >= maxClashes || pairClashes >= perPairLimit) break;
                        var itemB = hit.Value;
                        if (CurveIntersections2D.TryClash(itemA, itemB, clearanceBase, out XY pt, out double minDist, out bool isHard, warnings))
                        {
                            // Cluster near-duplicate clash points within same pair (e.g. duct entering & exiting 2 sides of same column)
                            if (localPoints.Any(p => GeometryMath2D.Distance(p, pt) < clusterTolBase))
                                continue;
                            localPoints.Add(pt);
                            pairClashes++;

                            double pad = Math.Max(minZoomPadBase, Math.Max(itemA.WorldBounds.Width, itemB.WorldBounds.Width) * 0.35);
                            allClashes.Add(new CoordClash
                            {
                                Id = allClashes.Count + 1,
                                DiscA = da.Name,
                                DiscB = db.Name,
                                PairKey = pairKey,
                                IsHard = isHard,
                                DistanceMm = minDist / mmToBase,
                                Point = pt,
                                ZoomBox = new Box2D(pt.X - pad, pt.Y - pad, pt.X + pad, pt.Y + pad),
                                ItemA = itemA,
                                ItemB = itemB
                            });
                            matrixCounts[pairKey]++;
                            if (allClashes.Count >= maxClashes) break;
                        }
                    }
                }
            }

            // 4. Render color-coded Composite Coordination Plan PNG
            string compositePngPath = "";
            var clashZoomPaths = new JArray();

            if (!globalBounds.IsValid) globalBounds = new Box2D(0, 0, 10000, 10000);
            var viewBounds = globalBounds.Inflate(Math.Max(globalBounds.Width, globalBounds.Height) * 0.06);

            if (renderComposite)
            {
                compositePngPath = string.IsNullOrEmpty(outputPng)
                    ? Path.Combine(outputDir, $"coord_plan_{DateTime.Now:yyyyMMdd_HHmmss_fff}.png")
                    : outputPng;
                RenderCompositePng(loaded, allClashes, viewBounds, compositePngPath, maxPx, isZoom: false, titleOverride: null);
            }

            for (int i = 0; i < Math.Min(renderTopClashes, allClashes.Count); i++)
            {
                var cl = allClashes[i];
                string zPath = Path.Combine(outputDir, $"coord_clash_{cl.Id}_{DateTime.Now:HHmmss_fff}.png");
                RenderCompositePng(loaded, new List<CoordClash> { cl }, cl.ZoomBox, zPath, 1200, isZoom: true,
                    titleOverride: $"КОЛЛИЗИЯ #{cl.Id}: {cl.DiscA} ({cl.ItemA.LayerName}) ↔ {cl.DiscB} ({cl.ItemB.LayerName})");
                clashZoomPaths.Add(new JObject
                {
                    ["clash_id"] = cl.Id,
                    ["pair"] = cl.PairKey,
                    ["image_path"] = zPath
                });
            }

            // 5. Optional merged Coordination DWG (all disciplines on prefixed layers + clash markers!)
            string savedDwgPath = "";
            if (!string.IsNullOrEmpty(outputDwg))
            {
                BuildMergedCoordinationDwg(loaded, allClashes, outputDwg);
                savedDwgPath = outputDwg;
            }

            // Build JSON response
            var matrixObj = new JObject();
            foreach (var kv in matrixCounts.OrderByDescending(k => k.Value))
                matrixObj[kv.Key] = kv.Value;

            var clashesJson = new JArray();
            foreach (var c in allClashes)
            {
                clashesJson.Add(new JObject
                {
                    ["id"] = c.Id,
                    ["pair"] = c.PairKey,
                    ["kind"] = c.IsHard ? "hard_intersection" : "clearance_violation",
                    ["distance_mm"] = Math.Round(c.DistanceMm, 2),
                    ["point"] = new JArray(Math.Round(c.Point.X, 1), Math.Round(c.Point.Y, 1)),
                    ["zoom_bbox"] = new JArray(
                        Math.Round(c.ZoomBox.MinX, 1), Math.Round(c.ZoomBox.MinY, 1),
                        Math.Round(c.ZoomBox.MaxX, 1), Math.Round(c.ZoomBox.MaxY, 1)),
                    ["discipline_a"] = c.DiscA,
                    ["layer_a"] = c.ItemA.LayerName,
                    ["handle_a"] = DwgHelpers.FormatHandle(c.ItemA.EntityHandle),
                    ["discipline_b"] = c.DiscB,
                    ["layer_b"] = c.ItemB.LayerName,
                    ["handle_b"] = DwgHelpers.FormatHandle(c.ItemB.EntityHandle)
                });
            }

            var discsJson = new JArray();
            foreach (var d in loaded)
            {
                var dj = new JObject
                {
                    ["discipline"] = d.Name,
                    ["file_path"] = d.FilePath,
                    ["level"] = d.LevelKey,
                    ["layout"] = d.Layout.Name,
                    ["units"] = d.Units.ToString(),
                    ["applied_unit_scale"] = Math.Round(d.AppliedUnitScale, 6),
                    ["is_underlay"] = d.IsUnderlay,
                    ["indexed_clash_items"] = d.Items.Count,
                    ["color_hex"] = $"#{d.Color.R:X2}{d.Color.G:X2}{d.Color.B:X2}"
                };
                if (d.Bounds.IsValid)
                {
                    dj["bounds"] = new JArray(
                        Math.Round(d.Bounds.MinX, 4), Math.Round(d.Bounds.MinY, 4),
                        Math.Round(d.Bounds.MaxX, 4), Math.Round(d.Bounds.MaxY, 4));
                }
                if (!string.IsNullOrEmpty(d.UnitWarning))
                    dj["unit_warning"] = d.UnitWarning;
                discsJson.Add(dj);
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Multi-Discipline BIM/CAD Coordinator",
                ["base_units"] = baseUnits.ToString(),
                ["auto_unit_scale"] = autoUnitScale,
                ["disciplines_count"] = loaded.Count,
                ["disciplines"] = discsJson,
                ["clearance_mm"] = clearanceMm,
                ["total_clashes"] = allClashes.Count,
                ["hard_clashes"] = allClashes.Count(c => c.IsHard),
                ["clearance_violations"] = allClashes.Count(c => !c.IsHard),
                ["pairs_requested"] = pairs.Count,
                ["pairs_checked"] = pairsChecked,
                ["pairs_skipped_different_levels"] = skippedLevelPairs.Count,
                ["skipped_level_pairs"] = skippedLevelPairs,
                ["clash_matrix"] = matrixObj,
                ["clashes"] = clashesJson,
                ["composite_image_path"] = compositePngPath,
                ["clash_zoom_images"] = clashZoomPaths,
                ["output_dwg"] = savedDwgPath,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private static string NormalizeLevelToken(string raw)
        {
            string s = (raw ?? "").Trim().ToLowerInvariant();
            if (s.Length == 0) return "";
            // Explicit metadata may already be a canonical id such as "L1", "1F", "B1", "1".
            string m = ExtractLevelFromText(s);
            return m.Length > 0 ? m : s;
        }

        private static string ExtractLevelFromText(string text)
        {
            if (string.IsNullOrEmpty(text)) return "";
            string t = text.ToLowerInvariant();
            // Prefix forms: "1 этаж", "1-й этаж", "2 этажа", "1 эт", "1f", "f1", "l2", "level 3", "storey 2", "floor 2".
            var numFirst = new System.Text.RegularExpressions.Regex(
                @"(?:^|[^0-9a-zа-яё])(\d{1,3})\s*(?:-?(?:й|я|ой))?\s*[\.\-_]?\s*(?:этаж(?:а|е|у|ом)?|эт\.?|floor|storey|story|level|fl|f|l)(?=$|[^0-9a-zа-яё])",
                System.Text.RegularExpressions.RegexOptions.IgnoreCase);
            var m1 = numFirst.Match(t);
            if (m1.Success) return m1.Groups[1].Value;
            // Label-first forms: "этаж 1", "эт. 2", "level 3", "f1", "l1", "storey 2".
            var labelFirst = new System.Text.RegularExpressions.Regex(
                @"(?:^|[^0-9a-zа-яё])(?:этаж(?:а|е|у|ом)?|эт\.?|floor|storey|story|level|fl|f|l)\s*[\.\-_]?\s*(\d{1,3})(?=$|[^0-9a-zа-яё])",
                System.Text.RegularExpressions.RegexOptions.IgnoreCase);
            var m2 = labelFirst.Match(t);
            if (m2.Success) return m2.Groups[1].Value;
            // Basement / ground synonyms.
            if (System.Text.RegularExpressions.Regex.IsMatch(t, "(?:^|[^0-9a-zа-яё])(подвал|цоколь|basement|ground)(?=$|[^0-9a-zа-яё])"))
                return "b1";
            return "";
        }

        private static string ExtractLevelKey(JObject dt, string discName, string fPath)
        {
            if (dt != null)
            {
                foreach (var key in new[] { "level", "level_id", "storey", "story", "floor", "floor_level", "этаж", "уровень" })
                {
                    var tok = dt[key];
                    if (tok == null || tok.Type == JTokenType.Null) continue;
                    string raw = tok.ToString().Trim();
                    if (raw.Length == 0) continue;
                    string norm = NormalizeLevelToken(raw);
                    if (norm.Length > 0) return norm;
                }
                foreach (var key in new[] { "label", "doc_label", "title", "name", "section" })
                {
                    var tok = dt[key];
                    if (tok == null || tok.Type != JTokenType.String) continue;
                    string found = ExtractLevelFromText(tok.ToString());
                    if (found.Length > 0) return found;
                }
            }
            string fromName = ExtractLevelFromText(discName ?? "");
            if (fromName.Length > 0) return fromName;
            try
            {
                return ExtractLevelFromText(System.IO.Path.GetFileNameWithoutExtension(fPath ?? ""));
            }
            catch { return ""; }
        }

        private static void RenderCompositePng(
            List<LoadedDiscipline> disciplines,
            List<CoordClash> clashes,
            Box2D bounds,
            string outPng,
            int maxPx,
            bool isZoom,
            string titleOverride)
        {
            double aspect = bounds.Width / Math.Max(1e-3, bounds.Height);
            int imgW, imgH;
            if (aspect >= 1.0)
            {
                imgW = maxPx;
                imgH = Math.Max(600, (int)Math.Round(maxPx / aspect));
            }
            else
            {
                imgH = maxPx;
                imgW = Math.Max(600, (int)Math.Round(maxPx * aspect));
            }

            double unitsPerMm = Math.Max(1.0, Math.Max(bounds.Width, bounds.Height) / 420.0);
            int drawn = 0;

            using (var canvas = new SkiaCanvas(imgW, imgH, bounds, 46, unitsPerMm))
            {
                // Draw underlays first (AR/GP), then structural (KR/KJ), then MEP networks on top!
                var ordered = disciplines.OrderByDescending(d => d.IsUnderlay).ToList();
                foreach (var d in ordered)
                {
                    double ltScale = Math.Max(1e-6, d.Doc.Header.LineTypeScale);
                    DwgRenderer.DrawEntitySequence(
                        d.Layout.Block.Entities,
                        canvas,
                        d.Transform,
                        null,
                        null,
                        bounds,
                        ltScale,
                        null,
                        null,
                        0,
                        ref drawn,
                        forcedColor: d.Color);
                }

                // Draw bold crimson clash circles & numbered callout badges
                var g = canvas.RawCanvas;
                using (var ringPen = new SKPaint { Color = new SKColor(220, 38, 38, 230), StrokeWidth = isZoom ? 3.2f : 2.4f, Style = SKPaintStyle.Stroke, IsAntialias = true })
                using (var haloFill = new SKPaint { Color = new SKColor(239, 68, 68, 42), Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var badgeFill = new SKPaint { Color = new SKColor(185, 28, 28, 235), Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var badgeFont = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: false), isZoom ? 14.0f : 12.0f) { Subpixel = true, Edging = SKFontEdging.Antialias })
                using (var whiteBrush = new SKPaint { Color = SKColors.White, Style = SKPaintStyle.Fill, IsAntialias = true })
                {
                    float rad = isZoom ? 28f : 16f;
                    float bh = SkiaCanvas.MeasureTextHeight(badgeFont) + 2f;
                    var placedBadges = new List<SKRect>();
                    foreach (var c in clashes.Take(40))
                    {
                        var sp = canvas.WorldToScreen(c.Point.X, c.Point.Y);
                        g.DrawCircle(sp.X, sp.Y, rad, haloFill);
                        g.DrawCircle(sp.X, sp.Y, rad, ringPen);
                        g.DrawLine(sp.X - rad * 0.45f, sp.Y, sp.X + rad * 0.45f, sp.Y, ringPen);
                        g.DrawLine(sp.X, sp.Y - rad * 0.45f, sp.X, sp.Y + rad * 0.45f, ringPen);

                        string lbl = $"#{c.Id}";
                        float bw = badgeFont.MeasureText(lbl) + 6f;
                        // Try 6 radial offsets so adjacent clash badges (#1/#5, #16/#17) NEVER overlap!
                        var offsets = new[]
                        {
                            (rad * 0.7f, -rad - bh * 0.6f),
                            (-rad * 0.7f - bw, -rad - bh * 0.6f),
                            (rad * 0.7f, rad * 0.3f),
                            (-rad * 0.7f - bw, rad * 0.3f),
                            (-bw * 0.5f, -rad - bh - 4f),
                            (-bw * 0.5f, rad + 4f)
                        };
                        float bx = sp.X + offsets[0].Item1, by = sp.Y + offsets[0].Item2;
                        foreach (var (ox, oy) in offsets)
                        {
                            var cand = SKRect.Create(sp.X + ox, sp.Y + oy, bw, bh);
                            if (!placedBadges.Any(pb => pb.IntersectsWith(cand)))
                            {
                                bx = cand.Left; by = cand.Top;
                                break;
                            }
                        }
                        placedBadges.Add(SKRect.Create(bx, by, bw, bh));
                        g.DrawRect(SKRect.Create(bx, by, bw, bh), badgeFill);
                        SkiaCanvas.DrawTextTopLeft(g, lbl, badgeFont, whiteBrush, bx + 3f, by + 1f);
                    }
                }

                // Top coordination legend bar
                DrawCoordLegend(g, imgW, disciplines, clashes.Count, titleOverride);
                canvas.SavePng(outPng);
            }
        }

        private static void DrawCoordLegend(SKCanvas g, int imgW, List<LoadedDiscipline> discs, int clashCount, string titleOverride)
        {
            using (var bg = new SKPaint { Color = new SKColor(248, 250, 252, 238), Style = SKPaintStyle.Fill })
            using (var border = new SKPaint { Color = new SKColor(148, 163, 184, 190), StrokeWidth = 1f, Style = SKPaintStyle.Stroke })
            using (var font = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: false), 12.0f) { Subpixel = true, Edging = SKFontEdging.Antialias })
            using (var txtBrush = new SKPaint { Color = new SKColor(30, 41, 59), Style = SKPaintStyle.Fill, IsAntialias = true })
            using (var swatchPaint = new SKPaint { Style = SKPaintStyle.Fill })
            {
                float x = 14, y = 10;
                float barW = Math.Min(imgW - 28, 960);
                var barRect = SKRect.Create(x, y, barW, 28);
                g.DrawRect(barRect, bg);
                g.DrawRect(barRect, border);

                float cx = x + 10;
                string head = !string.IsNullOrEmpty(titleOverride)
                    ? titleOverride
                    : $"СВОДНЫЙ ПЛАН КООРДИНАЦИИ  |  Коллизий: {clashCount}   ";
                SkiaCanvas.DrawTextTopLeft(g, head, font, txtBrush, cx, y + 6);
                if (!string.IsNullOrEmpty(titleOverride)) return;

                cx += font.MeasureText(head) + 4;
                foreach (var d in discs)
                {
                    if (cx > x + barW - 85) break;
                    swatchPaint.Color = new SKColor(d.Color.R, d.Color.G, d.Color.B);
                    g.DrawRect(SKRect.Create(cx, y + 8, 12, 12), swatchPaint);
                    cx += 16;
                    SkiaCanvas.DrawTextTopLeft(g, d.Name, font, txtBrush, cx, y + 6);
                    cx += font.MeasureText(d.Name) + 14;
                }
            }
        }

        private static void BuildMergedCoordinationDwg(List<LoadedDiscipline> disciplines, List<CoordClash> clashes, string outputDwg)
        {
            var merged = new CadDocument(ACadVersion.AC1032);
            merged.Header.InsUnits = UnitsType.Millimeters;
            GostStandards.EnsureStandardSpdsLayers(merged);
            var ts = GostStandards.EnsureGostTextStyle(merged);

            foreach (var d in disciplines)
            {
                var discLayer = GostStandards.EnsureLayer(merged, $"КООРД_{d.Name}");
                discLayer.Color = new ACadSharp.Color(d.Color.R, d.Color.G, d.Color.B);
                bool hasXf = Math.Abs(d.Transform.Dx) > 1e-6 || Math.Abs(d.Transform.Dy) > 1e-6 ||
                             Math.Abs(d.Transform.M11 - 1.0) > 1e-6 || Math.Abs(d.Transform.M22 - 1.0) > 1e-6 ||
                             Math.Abs(d.Transform.M12) > 1e-6 || Math.Abs(d.Transform.M21) > 1e-6;
                double xfScale = Math.Sqrt(d.Transform.M11 * d.Transform.M11 + d.Transform.M21 * d.Transform.M21);
                double xfRot = Math.Atan2(d.Transform.M21, d.Transform.M11);
                foreach (var ent in d.Layout.Block.Entities)
                {
                    if (ent == null || ent.IsInvisible || ent is Viewport) continue;
                    try
                    {
                        if (ent.Clone() is Entity cl)
                        {
                            if (hasXf)
                            {
                                if (Math.Abs(xfScale - 1.0) > 1e-6)
                                    cl.ApplyTransform(Transform.CreateScaling(new XYZ(xfScale, xfScale, 1.0), XYZ.Zero));
                                if (Math.Abs(xfRot) > 1e-6)
                                    cl.ApplyTransform(Transform.CreateRotation(XYZ.AxisZ, xfRot));
                                if (Math.Abs(d.Transform.Dx) > 1e-6 || Math.Abs(d.Transform.Dy) > 1e-6)
                                    cl.ApplyTransform(Transform.CreateTranslation(new XYZ(d.Transform.Dx, d.Transform.Dy, 0.0)));
                            }
                            cl.Layer = discLayer;
                            merged.Entities.Add(cl);
                        }
                    }
                    catch { }
                }
            }

            var clashLyr = GostStandards.EnsureLayer(merged, "КООРД_Коллизии", 1, 0.50, "Continuous", true);
            foreach (var c in clashes)
            {
                merged.Entities.Add(new Circle { Center = new XYZ(c.Point.X, c.Point.Y, 0), Radius = 350, Layer = clashLyr });
                merged.Entities.Add(new TextEntity
                {
                    Value = $"К-{c.Id}: {c.DiscA}/{c.DiscB}",
                    InsertPoint = new XYZ(c.Point.X + 420, c.Point.Y + 250, 0),
                    AlignmentPoint = new XYZ(c.Point.X + 420, c.Point.Y + 250, 0),
                    Height = 250,
                    Style = ts,
                    Layer = clashLyr
                });
            }

            DwgHelpers.SaveDocument(merged, outputDwg);
        }

        private static bool IsUnderlayDiscipline(string disc)
        {
            string u = (disc ?? "").Trim().ToUpperInvariant();
            return u == "АР" || u == "AR" || u == "ГП" || u == "GP" || u.Contains("ПОДОСНОВ") || u.Contains("ГЕО");
        }

        private static bool IsIgnoredAnnotationLayer(string layerName)
        {
            if (string.IsNullOrEmpty(layerName)) return false;
            return DefaultIgnoredLayerSubstrings.Any(s => layerName.IndexOf(s, StringComparison.OrdinalIgnoreCase) >= 0);
        }

        private static RgbColor? TryParseCustomColor(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return null;
            string s = raw.Trim();
            if (s.StartsWith("#") && s.Length == 7)
            {
                try
                {
                    return new RgbColor(
                        Convert.ToByte(s.Substring(1, 2), 16),
                        Convert.ToByte(s.Substring(3, 2), 16),
                        Convert.ToByte(s.Substring(5, 2), 16));
                }
                catch { }
            }
            switch (s.ToLowerInvariant())
            {
                case "red": return new RgbColor(220, 38, 38);
                case "blue": return new RgbColor(37, 99, 235);
                case "green": return new RgbColor(16, 150, 95);
                case "purple": case "magenta": return new RgbColor(147, 51, 234);
                case "orange": return new RgbColor(217, 119, 6);
                case "cyan": return new RgbColor(8, 145, 178);
                case "gray": case "grey": return new RgbColor(160, 168, 178);
                case "black": return new RgbColor(30, 41, 59);
                default: return null;
            }
        }

        private static RgbColor ResolveDisciplineColor(string disc, int fallbackIndex)
        {
            string u = (disc ?? "").Trim().ToUpperInvariant();
            if (u.StartsWith("АР") || u.StartsWith("AR") || u.StartsWith("ГП") || u.Contains("ПОДОСНОВ"))
                return new RgbColor(172, 178, 188);
            if (u.StartsWith("КР") || u.StartsWith("КЖ") || u.StartsWith("КМ") || u.StartsWith("KR"))
                return new RgbColor(51, 65, 85);
            if (u.StartsWith("ОВ") || u.StartsWith("HVAC") || u.StartsWith("ТС"))
                return new RgbColor(37, 99, 235);
            if (u.StartsWith("ВК") || u.StartsWith("НВК") || u.StartsWith("VK"))
                return new RgbColor(16, 150, 95);
            if (u.StartsWith("ЭО") || u.StartsWith("ЭМ") || u.StartsWith("НЭС") || u.StartsWith("EOM"))
                return new RgbColor(220, 38, 38);
            if (u.StartsWith("СС") || u.StartsWith("АК") || u.StartsWith("АТХ"))
                return new RgbColor(147, 51, 234);
            if (u.StartsWith("ТХ") || u.StartsWith("ГС"))
                return new RgbColor(217, 119, 6);

            var palette = new[]
            {
                new RgbColor(37, 99, 235),
                new RgbColor(220, 38, 38),
                new RgbColor(16, 150, 95),
                new RgbColor(147, 51, 234),
                new RgbColor(217, 119, 6)
            };
            return palette[fallbackIndex % palette.Length];
        }
    }
}
