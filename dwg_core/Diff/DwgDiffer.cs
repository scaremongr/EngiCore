using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore.Diff
{
    internal enum DiffChangeKind
    {
        Unchanged,
        Added,
        Deleted,
        Moved,
        ModifiedGeometry,
        ModifiedTextOrAttr,
        ModifiedLayer
    }

    internal sealed class DiffEntityInfo
    {
        public Entity Entity;
        public ulong Handle;
        public string Type;
        public string Layer;
        public Box2D Bounds;
        public XY Center;
        public string TextValue;
        public string BlockName;
        public Dictionary<string, string> Attributes;
        public List<XY> KeyPoints;
        public List<double> Bulges;
        public bool IsClosed;
        public double AngleStart;
        public double AngleEnd;
        public XY MajorAxis;
        public double Ratio;
        public double Rotation;
        public XY Scale;
        public bool HasTransformDetails;
        public double ScalarMetric; // radius or length
    }

    internal sealed class DiffChangeRecord
    {
        public DiffChangeKind Kind;
        public DiffEntityInfo OldInfo;
        public DiffEntityInfo NewInfo;
        public Box2D Box;
        public string Summary;
    }

    internal sealed class DiffCluster
    {
        public int Index;
        public Box2D Bounds;
        public List<DiffChangeRecord> Changes = new List<DiffChangeRecord>();
    }

    internal sealed class DiffComputationResult
    {
        public CadDocument DocOld;
        public CadDocument DocNew;
        public LayoutSlice LayoutOld;
        public LayoutSlice LayoutNew;
        public List<DiffEntityInfo> UnchangedNew = new List<DiffEntityInfo>();
        public List<DiffChangeRecord> Changes = new List<DiffChangeRecord>();
        public List<DiffCluster> Clusters = new List<DiffCluster>();
        public List<string> AddedTexts = new List<string>();
        public List<string> RemovedTexts = new List<string>();
        public List<JObject> ModifiedTexts = new List<JObject>();
        public List<string> Warnings = new List<string>();
        public int RenumberedHandlesCount;
        public double MmPerUnit = 1.0; // drawing unit of the compared layout, in millimetres
        public SortedDictionary<string, int> Uncompared = new SortedDictionary<string, int>(StringComparer.Ordinal);
    }

    /// <summary>
    /// Geometric and semantic CAD Drawing Diff engine (op: "diff_drawings").
    /// Performs two-phase Handle + spatial geometric matching across two DWG/DXF revisions,
    /// clusters changes into numbered revision zones, and renders a color-coded Visual Diff PNG
    /// (Gray = unchanged, Green = added, Red = deleted, Orange = modified/moved).
    /// </summary>
    internal static class DwgDiffer
    {
        private const double ModelToleranceMm = 2.0;
        // A sheet is measured in paper millimetres, where a 1.5 mm shift is plainly visible.
        private const double SheetToleranceMm = 0.5;

        public static JObject DiffDrawings(JObject req)
        {
            string oldPath = (req.Value<string>("file_old") ?? req.Value<string>("file_path_old") ?? req.Value<string>("old_path") ?? "").Trim();
            string newPath = (req.Value<string>("file_new") ?? req.Value<string>("file_path_new") ?? req.Value<string>("new_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "").Trim();
            double? tolMm = req.Value<double?>("tolerance");
            double clusterMargin = req.Value<double?>("cluster_margin") ?? -1.0;
            bool renderPng = req.Value<bool?>("render_diff_png") ?? true;
            string outputPng = (req.Value<string>("output_png") ?? "").Trim();
            string outputDir = (req.Value<string>("output_dir") ?? "").Trim();
            int maxPx = Math.Max(800, Math.Min(3200, req.Value<int?>("max_px") ?? 1800));
            int maxChanges = Math.Max(20, Math.Min(500, req.Value<int?>("max_changes") ?? 200));

            if (string.IsNullOrEmpty(oldPath) || string.IsNullOrEmpty(newPath))
                throw new ArgumentException("Параметры file_old и file_new обязательны для diff_drawings.");

            var comp = ComputeDiff(oldPath, newPath, layoutName, tolMm, clusterMargin);

            int addedCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.Added);
            int deletedCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.Deleted);
            int movedCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.Moved);
            int modGeomCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.ModifiedGeometry);
            int modTextCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.ModifiedTextOrAttr);
            int modLayerCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.ModifiedLayer);

            string renderedPngPath = "";
            if (renderPng)
            {
                if (string.IsNullOrEmpty(outputPng))
                {
                    if (string.IsNullOrEmpty(outputDir)) outputDir = Path.GetTempPath();
                    Directory.CreateDirectory(outputDir);
                    outputPng = Path.Combine(outputDir, $"dwg_diff_{DateTime.Now:yyyyMMdd_HHmmss_fff}.png");
                }
                else
                {
                    var dir = Path.GetDirectoryName(Path.GetFullPath(outputPng));
                    if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                }

                RenderVisualDiffPng(comp, outputPng, maxPx);
                renderedPngPath = outputPng;
            }

            var clustersArr = new JArray();
            foreach (var cl in comp.Clusters)
            {
                int a = cl.Changes.Count(c => c.Kind == DiffChangeKind.Added);
                int d = cl.Changes.Count(c => c.Kind == DiffChangeKind.Deleted);
                int m = cl.Changes.Count - a - d;
                var zb = cl.Bounds.Inflate(Math.Max(200.0 / comp.MmPerUnit, Math.Max(cl.Bounds.Width, cl.Bounds.Height) * 0.25));
                clustersArr.Add(new JObject
                {
                    ["zone_id"] = cl.Index,
                    ["added"] = a,
                    ["deleted"] = d,
                    ["modified"] = m,
                    ["total_changes"] = cl.Changes.Count,
                    ["summary"] = $"+{a} добавлено, -{d} удалено, ~{m} изменено",
                    ["bbox"] = BoxToArr(cl.Bounds),
                    ["zoom_bbox"] = BoxToArr(zb),
                    ["sample_details"] = new JArray(cl.Changes.Take(6).Select(c => c.Summary))
                });
            }

            var changesArr = new JArray();
            foreach (var ch in comp.Changes.Take(maxChanges))
            {
                changesArr.Add(new JObject
                {
                    ["kind"] = KindToString(ch.Kind),
                    ["entity_type"] = ch.NewInfo?.Type ?? ch.OldInfo?.Type ?? "",
                    ["layer"] = ch.NewInfo?.Layer ?? ch.OldInfo?.Layer ?? "",
                    ["old_handle"] = ch.OldInfo != null ? DwgHelpers.FormatHandle(ch.OldInfo.Handle) : "",
                    ["new_handle"] = ch.NewInfo != null ? DwgHelpers.FormatHandle(ch.NewInfo.Handle) : "",
                    ["summary"] = ch.Summary,
                    ["bbox"] = BoxToArr(ch.Box)
                });
            }

            // When Model is compared, every sheet and every block definition is compared too:
            // "identical" is a statement about the whole file.
            var paperSpaceChanges = new List<JObject>();
            var blockDefinitionChanges = new List<JObject>();
            if (string.IsNullOrEmpty(layoutName) && comp.LayoutOld != null && !comp.LayoutOld.IsPaperSpace)
            {
                paperSpaceChanges = CompareSheets(comp, ResolveToleranceMm(tolMm, true));
                blockDefinitionChanges = CompareBlockDefinitions(comp, ResolveToleranceMm(tolMm, false));
            }

            double unitOld = DwgHelpers.GetUnitToMetersFromHeader(comp.DocOld, double.NaN);
            double unitNew = DwgHelpers.GetUnitToMetersFromHeader(comp.DocNew, double.NaN);
            bool unitsChanged = !double.IsNaN(unitOld) && !double.IsNaN(unitNew) && Math.Abs(unitOld - unitNew) > 1e-12;
            if (unitsChanged)
                comp.Warnings.Add($"Единицы чертежа изменены: {comp.DocOld.Header.InsUnits} → {comp.DocNew.Header.InsUnits}. Реальные размеры отличаются.");

            var incompleteReasons = new JArray();
            if (comp.Uncompared.Count > 0)
                incompleteReasons.Add("Содержимое объектов не сравнивается: " +
                    string.Join(", ", comp.Uncompared.Select(kv => $"{kv.Key} ({kv.Value})")));

            return new JObject
            {
                ["engine"] = "AiDwgCore Geometric Diff v2",
                ["file_old"] = oldPath,
                ["file_new"] = newPath,
                ["layout_old"] = comp.LayoutOld?.Name ?? "",
                ["layout_new"] = comp.LayoutNew?.Name ?? "",
                ["identical"] = comp.Changes.Count == 0 && paperSpaceChanges.Count == 0 &&
                                blockDefinitionChanges.Count == 0 && !unitsChanged && incompleteReasons.Count == 0,
                ["complete"] = incompleteReasons.Count == 0,
                ["incomplete_reasons"] = incompleteReasons,
                ["units_old"] = comp.DocOld.Header.InsUnits.ToString(),
                ["units_new"] = comp.DocNew.Header.InsUnits.ToString(),
                ["units_changed"] = unitsChanged,
                ["tolerance_mm"] = ResolveToleranceMm(tolMm, comp.LayoutNew?.IsPaperSpace == true),
                ["unchanged_count"] = comp.UnchangedNew.Count,
                ["renumbered_handles_count"] = comp.RenumberedHandlesCount,
                ["geometric_changes_count"] = addedCnt + deletedCnt + movedCnt + modGeomCnt,
                ["total_changes"] = comp.Changes.Count,
                ["paper_space_changes_count"] = paperSpaceChanges.Count,
                ["paper_space_changes"] = new JArray(paperSpaceChanges.Take(maxChanges)),
                ["block_definition_changes_count"] = blockDefinitionChanges.Count,
                ["block_definition_changes"] = new JArray(blockDefinitionChanges.Take(maxChanges)),
                ["added_count"] = addedCnt,
                ["deleted_count"] = deletedCnt,
                ["moved_count"] = movedCnt,
                ["modified_geometry_count"] = modGeomCnt,
                ["modified_text_or_attr_count"] = modTextCnt,
                ["modified_layer_count"] = modLayerCnt,
                ["change_zones_count"] = comp.Clusters.Count,
                ["change_zones"] = clustersArr,
                ["changes"] = changesArr,
                ["added_texts"] = new JArray(comp.AddedTexts.Take(80)),
                ["removed_texts"] = new JArray(comp.RemovedTexts.Take(80)),
                ["modified_texts"] = new JArray(comp.ModifiedTexts.Take(80)),
                ["diff_image_path"] = renderedPngPath,
                ["parser_warnings"] = new JArray(comp.Warnings)
            };
        }

        private static double ResolveToleranceMm(double? requested, bool sheet) =>
            Math.Max(0.1, requested ?? (sheet ? SheetToleranceMm : ModelToleranceMm));

        /// <summary>Compares all sheets by name: entities, viewports, title block attributes, added and removed sheets.</summary>
        private static List<JObject> CompareSheets(DiffComputationResult comp, double tolMm)
        {
            var result = new List<JObject>();
            var oldSheets = DwgHelpers.GetLayouts(comp.DocOld).Where(l => l.IsPaperSpace).ToList();
            var newSheets = DwgHelpers.GetLayouts(comp.DocNew).Where(l => l.IsPaperSpace).ToList();

            foreach (var name in oldSheets.Concat(newSheets).Select(l => l.Name).Distinct(StringComparer.OrdinalIgnoreCase))
            {
                var before = oldSheets.FirstOrDefault(l => l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                var after = newSheets.FirstOrDefault(l => l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                var part = new DiffComputationResult();
                var oldItems = ExtractDiffEntities(before, part);
                var newItems = ExtractDiffEntities(after, part);

                if (before == null || after == null)
                {
                    int count = oldItems.Count + newItems.Count;
                    // CAD applications add empty default sheets on save; they carry nothing to compare.
                    if (count == 0) continue;
                    result.Add(new JObject
                    {
                        ["layout"] = name,
                        ["kind"] = before == null ? "layout_added" : "layout_removed",
                        ["entities_count"] = count,
                        ["summary"] = before == null ? $"Добавлен лист «{name}»" : $"Удалён лист «{name}»"
                    });
                    continue;
                }

                MatchEntities(oldItems, newItems, tolMm, 1.0, part);
                foreach (var ch in part.Changes) AddSheetChange(name, ch, comp, result);
                result.AddRange(CompareViewports(before, after, tolMm));
                foreach (var kv in part.Uncompared) CountUncompared(comp, kv.Key, kv.Value);
            }
            return result;
        }

        private static void AddSheetChange(string layout, DiffChangeRecord ch, DiffComputationResult comp, List<JObject> result)
        {
            var o = ch.OldInfo;
            var n = ch.NewInfo;
            if (o != null && n != null && !AttrsEqual(o.Attributes, n.Attributes))
            {
                var oldAttrs = o.Attributes ?? new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                var newAttrs = n.Attributes ?? new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var tag in oldAttrs.Keys.Union(newAttrs.Keys, StringComparer.OrdinalIgnoreCase))
                {
                    oldAttrs.TryGetValue(tag, out string ov);
                    newAttrs.TryGetValue(tag, out string nv);
                    if (string.Equals(ov ?? "", nv ?? "", StringComparison.Ordinal)) continue;
                    result.Add(new JObject
                    {
                        ["layout"] = layout,
                        ["kind"] = "modified_attribute",
                        ["block_name"] = n.BlockName,
                        ["handle"] = DwgHelpers.FormatHandle(n.Handle),
                        ["tag"] = tag,
                        ["old_value"] = ov ?? "",
                        ["new_value"] = nv ?? ""
                    });
                    comp.ModifiedTexts.Add(new JObject { ["layout"] = layout, ["tag"] = tag, ["old"] = ov ?? "", ["new"] = nv ?? "" });
                }
                return;
            }
            if (o != null && n != null && !string.Equals(o.TextValue ?? "", n.TextValue ?? "", StringComparison.Ordinal))
            {
                result.Add(new JObject
                {
                    ["layout"] = layout,
                    ["kind"] = "modified_text",
                    ["entity_type"] = n.Type,
                    ["handle"] = DwgHelpers.FormatHandle(n.Handle),
                    ["old_value"] = o.TextValue ?? "",
                    ["new_value"] = n.TextValue ?? ""
                });
                comp.ModifiedTexts.Add(new JObject
                {
                    ["layout"] = layout, ["entity_type"] = n.Type, ["old"] = o.TextValue ?? "", ["new"] = n.TextValue ?? ""
                });
                return;
            }

            var info = n ?? o;
            result.Add(new JObject
            {
                ["layout"] = layout,
                ["kind"] = KindToString(ch.Kind),
                ["entity_type"] = info.Type,
                ["layer"] = info.Layer,
                ["handle"] = DwgHelpers.FormatHandle(info.Handle),
                ["summary"] = ch.Summary,
                ["bbox"] = BoxToArr(ch.Box)
            });
            if (ch.Kind == DiffChangeKind.Added && !string.IsNullOrWhiteSpace(n.TextValue)) comp.AddedTexts.Add(n.TextValue);
            if (ch.Kind == DiffChangeKind.Deleted && !string.IsNullOrWhiteSpace(o.TextValue)) comp.RemovedTexts.Add(o.TextValue);
        }

        /// <summary>A moved, resized or re-scaled viewport changes the sheet even when no entity on it changed.</summary>
        private static IEnumerable<JObject> CompareViewports(LayoutSlice before, LayoutSlice after, double tolMm)
        {
            List<Viewport> Views(LayoutSlice lay) => lay.Block?.Entities?.OfType<Viewport>()
                .Where(v => !v.RepresentsPaper && v.Id != 1 && v.Width > 1e-3 && v.Height > 1e-3).ToList() ?? new List<Viewport>();
            bool Same(Viewport a, Viewport b)
            {
                double view = Math.Max(1e-9, Math.Max(Math.Abs(a.ViewHeight), Math.Abs(b.ViewHeight)));
                double viewTol = view * Math.Max(1e-6, tolMm / Math.Max(a.Height, 1.0));
                return Math.Abs(a.Center.X - b.Center.X) <= tolMm && Math.Abs(a.Center.Y - b.Center.Y) <= tolMm &&
                       Math.Abs(a.Width - b.Width) <= tolMm && Math.Abs(a.Height - b.Height) <= tolMm &&
                       Math.Abs(a.ViewHeight - b.ViewHeight) <= viewTol &&
                       Math.Abs(a.ViewCenter.X - b.ViewCenter.X) <= viewTol && Math.Abs(a.ViewCenter.Y - b.ViewCenter.Y) <= viewTol &&
                       AnglesEqual(a.TwistAngle, b.TwistAngle, 1e-4);
            }
            JObject Row(string kind, Viewport v, string text) => new JObject
            {
                ["layout"] = after.Name,
                ["kind"] = kind,
                ["entity_type"] = "VIEWPORT",
                ["handle"] = DwgHelpers.FormatHandle(v.Handle),
                ["summary"] = text
            };

            var rest = Views(after);
            var unmatched = new List<Viewport>();
            foreach (var v in Views(before))
            {
                var same = rest.FirstOrDefault(n => Same(v, n));
                if (same != null) rest.Remove(same);
                else unmatched.Add(v);
            }
            foreach (var v in unmatched)
            {
                var changed = rest.FirstOrDefault(n => n.Handle != 0 && n.Handle == v.Handle);
                if (changed == null)
                {
                    yield return Row("deleted", v, "Удалён видовой экран");
                    continue;
                }
                rest.Remove(changed);
                yield return Row("modified_viewport", changed, "Изменён видовой экран: положение, размер, масштаб или показанная область");
            }
            foreach (var v in rest) yield return Row("added", v, "Добавлен видовой экран");
        }

        /// <summary>Editing a block definition changes every insert of it, while the inserts themselves stay equal.</summary>
        private static List<JObject> CompareBlockDefinitions(DiffComputationResult comp, double tolMm)
        {
            var result = new List<JObject>();
            bool Comparable(ACadSharp.Tables.BlockRecord b) =>
                !string.IsNullOrEmpty(b?.Name) && !b.Name.StartsWith("*") && !Core.XrefResolver.IsXrefBlock(b);
            var oldBlocks = comp.DocOld.BlockRecords.Where(Comparable)
                .GroupBy(b => b.Name, StringComparer.OrdinalIgnoreCase).ToDictionary(g => g.Key, g => g.First(), StringComparer.OrdinalIgnoreCase);
            foreach (var block in comp.DocNew.BlockRecords.Where(Comparable))
            {
                if (!oldBlocks.TryGetValue(block.Name, out var before)) continue; // new blocks show up as inserts
                var part = new DiffComputationResult();
                MatchEntities(
                    ExtractDiffEntities(new LayoutSlice { Name = block.Name, Block = before }, part),
                    ExtractDiffEntities(new LayoutSlice { Name = block.Name, Block = block }, part),
                    tolMm / comp.MmPerUnit, comp.MmPerUnit, part);
                if (part.Changes.Count == 0) continue;
                result.Add(new JObject
                {
                    ["kind"] = "modified_block_definition",
                    ["block_name"] = block.Name,
                    ["changes_count"] = part.Changes.Count,
                    ["sample_details"] = new JArray(part.Changes.Take(4).Select(c => c.Summary))
                });
            }
            return result;
        }

        private static void CountUncompared(DiffComputationResult res, string type, int count)
        {
            res.Uncompared.TryGetValue(type, out int n);
            res.Uncompared[type] = n + count;
        }

        /// <param name="toleranceMm">Real-size tolerance in millimetres; null picks the default for model or sheet.</param>
        internal static DiffComputationResult ComputeDiff(
            string oldPath,
            string newPath,
            string layoutName,
            double? toleranceMm,
            double clusterMargin)
        {
            var res = new DiffComputationResult();
            res.DocOld = DwgHelpers.LoadDocument(oldPath, res.Warnings);
            res.DocNew = DwgHelpers.LoadDocument(newPath, res.Warnings);
            foreach (var (doc, path) in new[] { (res.DocOld, oldPath), (res.DocNew, newPath) })
            {
                if (string.IsNullOrWhiteSpace(layoutName)) break;
                var names = DwgHelpers.GetLayouts(doc).Select(l => l.Name).ToList();
                if (!names.Contains(layoutName.Trim(), StringComparer.OrdinalIgnoreCase))
                    throw new ArgumentException($"Лист «{layoutName}» не найден в файле {System.IO.Path.GetFileName(path)}. Есть: {string.Join(", ", names)}.");
            }
            res.LayoutOld = SpatialIndexer.ResolveLayout(res.DocOld, layoutName);
            res.LayoutNew = SpatialIndexer.ResolveLayout(res.DocNew, layoutName);

            // Coordinates are in drawing units, all thresholds are in real millimetres.
            bool sheet = res.LayoutNew?.IsPaperSpace == true;
            res.MmPerUnit = sheet ? 1.0 : DwgHelpers.GetUnitToMetersFromHeader(res.DocNew) * 1000.0;
            double diag = MatchEntities(ExtractDiffEntities(res.LayoutOld, res), ExtractDiffEntities(res.LayoutNew, res),
                ResolveToleranceMm(toleranceMm, sheet) / res.MmPerUnit, res.MmPerUnit, res);

            // Cluster spatially nearby changes into numbered revision zones
            double margin = clusterMargin > 0 ? clusterMargin : Math.Max(150.0 / res.MmPerUnit, diag * 0.035);
            res.Clusters = ClusterChanges(res.Changes, margin);
            return res;
        }

        /// <summary>Pairs entities of two revisions and appends the differences to <paramref name="res"/>. Returns the overall diagonal.</summary>
        private static double MatchEntities(
            List<DiffEntityInfo> oldItems,
            List<DiffEntityInfo> newItems,
            double tol,
            double mmPerUnit,
            DiffComputationResult res)
        {
            var matchedOld = new HashSet<int>();
            var matchedNew = new HashSet<int>();

            // Build spatial R-tree over newItems for fast O(N log N) matching
            var newTree = RTree2D<int>.BuildFrom(
                newItems.Select((it, idx) => new RTreeEntry<int>(it.Bounds.Inflate(tol), idx)).ToList());

            // Phase 1: Exact geometric match (handle-independent — survives SaveAs / DXF round-trips!)
            for (int i = 0; i < oldItems.Count; i++)
            {
                var o = oldItems[i];
                int bestJ = -1;
                int bestScore = int.MinValue;

                foreach (var hit in newTree.Query(o.Bounds.Inflate(tol)))
                {
                    int j = hit.Value;
                    if (matchedNew.Contains(j)) continue;
                    var n = newItems[j];
                    if (o.Type != n.Type) continue;
                    if (!IsGeometryEqual(o, n, tol)) continue;

                    int score = 0;
                    if (o.Handle > 0 && o.Handle == n.Handle) score += 100;
                    if (o.Layer.Equals(n.Layer, StringComparison.OrdinalIgnoreCase)) score += 30;
                    if (string.Equals(o.TextValue, n.TextValue, StringComparison.Ordinal)) score += 40;
                    if (string.Equals(o.BlockName, n.BlockName, StringComparison.OrdinalIgnoreCase)) score += 20;
                    if (AttrsEqual(o.Attributes, n.Attributes)) score += 25;

                    if (score > bestScore)
                    {
                        bestScore = score;
                        bestJ = j;
                    }
                }

                if (bestJ >= 0)
                {
                    matchedOld.Add(i);
                    matchedNew.Add(bestJ);
                    var n = newItems[bestJ];

                    bool textDiff = !string.Equals(o.TextValue, n.TextValue, StringComparison.Ordinal) ||
                                    !AttrsEqual(o.Attributes, n.Attributes);
                    bool layerDiff = !o.Layer.Equals(n.Layer, StringComparison.OrdinalIgnoreCase);

                    if (!textDiff && !layerDiff)
                    {
                        res.UnchangedNew.Add(n);
                        if (o.Handle > 0 && n.Handle > 0 && o.Handle != n.Handle)
                            res.RenumberedHandlesCount++;
                    }
                    else if (textDiff)
                    {
                        string summary = FormatTextDiffSummary(o, n);
                        res.Changes.Add(new DiffChangeRecord
                        {
                            Kind = DiffChangeKind.ModifiedTextOrAttr,
                            OldInfo = o,
                            NewInfo = n,
                            Box = Box2D.Union(o.Bounds, n.Bounds),
                            Summary = summary
                        });
                        if (!string.IsNullOrEmpty(o.TextValue) || !string.IsNullOrEmpty(n.TextValue))
                        {
                            res.ModifiedTexts.Add(new JObject
                            {
                                ["old"] = o.TextValue ?? "",
                                ["new"] = n.TextValue ?? "",
                                ["layer"] = n.Layer,
                                ["handle"] = DwgHelpers.FormatHandle(n.Handle)
                            });
                        }
                    }
                    else
                    {
                        res.Changes.Add(new DiffChangeRecord
                        {
                            Kind = DiffChangeKind.ModifiedLayer,
                            OldInfo = o,
                            NewInfo = n,
                            Box = Box2D.Union(o.Bounds, n.Bounds),
                            Summary = $"{o.Type} (#{DwgHelpers.FormatHandle(n.Handle)}): изменён слой «{o.Layer}» → «{n.Layer}»"
                        });
                    }
                }
            }

            // Compute drawing diagonal once for plausible proximity thresholds (used by Phase 2 & Phase 4)
            var overallBounds = Box2D.Empty;
            foreach (var it in newItems) overallBounds.Include(it.Bounds);
            foreach (var it in oldItems) overallBounds.Include(it.Bounds);
            double diag = overallBounds.IsValid
                ? Math.Sqrt(overallBounds.Width * overallBounds.Width + overallBounds.Height * overallBounds.Height)
                : 10000.0 / mmPerUnit;
            double maxHandleMoveDist = Math.Max(2000.0 / mmPerUnit, diag * 0.40);
            double localMoveRadius = Math.Max(tol * 25.0, Math.Min(diag * 0.08, 3000.0 / mmPerUnit));

            // Phase 2a: Handle match for moved / resized / edited geometry (guarded against reassigned handles after DXF round-trip!)
            var newByHandle = new Dictionary<ulong, int>();
            for (int j = 0; j < newItems.Count; j++)
            {
                if (matchedNew.Contains(j)) continue;
                if (newItems[j].Handle > 0 && !newByHandle.ContainsKey(newItems[j].Handle))
                    newByHandle[newItems[j].Handle] = j;
            }

            void RecordPhase2Pair(int oi, int nj)
            {
                matchedOld.Add(oi);
                matchedNew.Add(nj);
                var o = oldItems[oi];
                var n = newItems[nj];

                double shift = GeometryMath2D.Distance(o.Center, n.Center);
                bool sameShapeSize = Math.Abs(o.Bounds.Width - n.Bounds.Width) <= tol * 2.0 &&
                                     Math.Abs(o.Bounds.Height - n.Bounds.Height) <= tol * 2.0 &&
                                     Math.Abs(o.ScalarMetric - n.ScalarMetric) <= tol * 2.0;

                if (sameShapeSize && shift > tol)
                {
                    double dx = Math.Round((n.Center.X - o.Center.X) * mmPerUnit, 1);
                    double dy = Math.Round((n.Center.Y - o.Center.Y) * mmPerUnit, 1);
                    res.Changes.Add(new DiffChangeRecord
                    {
                        Kind = DiffChangeKind.Moved,
                        OldInfo = o,
                        NewInfo = n,
                        Box = Box2D.Union(o.Bounds, n.Bounds),
                        Summary = $"{o.Type} «{o.Layer}» (#{DwgHelpers.FormatHandle(n.Handle)}) сдвинут на dX={dx}, dY={dy} мм"
                    });
                }
                else
                {
                    res.Changes.Add(new DiffChangeRecord
                    {
                        Kind = DiffChangeKind.ModifiedGeometry,
                        OldInfo = o,
                        NewInfo = n,
                        Box = Box2D.Union(o.Bounds, n.Bounds),
                        Summary = $"{o.Type} «{o.Layer}» (#{DwgHelpers.FormatHandle(n.Handle)}): изменена геометрия"
                    });
                }
            }

            for (int i = 0; i < oldItems.Count; i++)
            {
                if (matchedOld.Contains(i)) continue;
                var o = oldItems[i];
                if (o.Handle == 0 || !newByHandle.TryGetValue(o.Handle, out int j)) continue;
                var n = newItems[j];
                if (o.Type != n.Type) continue;
                // Guard against unrelated entities reusing the same Handle after DXF export/import:
                if (!string.IsNullOrEmpty(o.BlockName) && !string.IsNullOrEmpty(n.BlockName) &&
                    !o.BlockName.Equals(n.BlockName, StringComparison.OrdinalIgnoreCase))
                    continue;
                double shift = GeometryMath2D.Distance(o.Center, n.Center);
                bool sameLayer = o.Layer.Equals(n.Layer, StringComparison.OrdinalIgnoreCase);
                if (!sameLayer && shift > maxHandleMoveDist) continue;

                RecordPhase2Pair(i, j);
            }

            // Phase 2b: Handle-independent spatial+semantic matching for moved/resized entities
            // (survives DXF round-trips / SaveAs where AutoCAD/ACadSharp reassigns entity handles!)
            for (int i = 0; i < oldItems.Count; i++)
            {
                if (matchedOld.Contains(i)) continue;
                var o = oldItems[i];

                int bestJ = -1;
                double bestDist = double.MaxValue;
                foreach (var hit in newTree.Query(o.Bounds.Inflate(localMoveRadius)))
                {
                    int j = hit.Value;
                    if (matchedNew.Contains(j)) continue;
                    var n = newItems[j];
                    if (o.Type != n.Type) continue;
                    if (!o.Layer.Equals(n.Layer, StringComparison.OrdinalIgnoreCase)) continue;
                    if (!string.IsNullOrEmpty(o.BlockName) && !o.BlockName.Equals(n.BlockName, StringComparison.OrdinalIgnoreCase))
                        continue;

                    double dist = GeometryMath2D.Distance(o.Center, n.Center);
                    if (dist > localMoveRadius) continue;

                    bool sameText = !string.IsNullOrEmpty(o.TextValue) &&
                                    string.Equals(o.TextValue, n.TextValue, StringComparison.Ordinal);
                    bool sameShapeSize = Math.Abs(o.Bounds.Width - n.Bounds.Width) <= tol * 2.0 &&
                                         Math.Abs(o.Bounds.Height - n.Bounds.Height) <= tol * 2.0 &&
                                         Math.Abs(o.ScalarMetric - n.ScalarMetric) <= tol * 2.0;
                    bool sameBlock = !string.IsNullOrEmpty(o.BlockName) &&
                                     o.BlockName.Equals(n.BlockName, StringComparison.OrdinalIgnoreCase);

                    // Require strong semantic/shape identity so we don't falsely pair unrelated deletions & additions
                    if (!sameText && !sameShapeSize && !(sameBlock && dist <= localMoveRadius * 0.5))
                        continue;

                    if (dist < bestDist)
                    {
                        bestDist = dist;
                        bestJ = j;
                    }
                }
                if (bestJ >= 0)
                {
                    RecordPhase2Pair(i, bestJ);
                }
            }

            // Phase 3: Remaining unmatched -> Deleted (old) and Added (new)
            for (int i = 0; i < oldItems.Count; i++)
            {
                if (matchedOld.Contains(i)) continue;
                var o = oldItems[i];
                string extra = !string.IsNullOrEmpty(o.TextValue) ? $" «{Trunc(o.TextValue, 32)}»" :
                               !string.IsNullOrEmpty(o.BlockName) ? $" [{o.BlockName}]" : "";
                res.Changes.Add(new DiffChangeRecord
                {
                    Kind = DiffChangeKind.Deleted,
                    OldInfo = o,
                    Box = o.Bounds,
                    Summary = $"Удалён {o.Type}{extra} на слое «{o.Layer}»"
                });
                if (!string.IsNullOrWhiteSpace(o.TextValue))
                    res.RemovedTexts.Add(o.TextValue);
            }

            for (int j = 0; j < newItems.Count; j++)
            {
                if (matchedNew.Contains(j)) continue;
                var n = newItems[j];
                string extra = !string.IsNullOrEmpty(n.TextValue) ? $" «{Trunc(n.TextValue, 32)}»" :
                               !string.IsNullOrEmpty(n.BlockName) ? $" [{n.BlockName}]" : "";
                res.Changes.Add(new DiffChangeRecord
                {
                    Kind = DiffChangeKind.Added,
                    NewInfo = n,
                    Box = n.Bounds,
                    Summary = $"Добавлен {n.Type}{extra} на слое «{n.Layer}»"
                });
                if (!string.IsNullOrWhiteSpace(n.TextValue))
                    res.AddedTexts.Add(n.TextValue);
            }

            return diag;
        }

        private static List<DiffEntityInfo> ExtractDiffEntities(LayoutSlice lay, DiffComputationResult res)
        {
            var list = new List<DiffEntityInfo>();
            if (lay?.Block?.Entities == null) return list;

            foreach (var ent in lay.Block.Entities)
            {
                if (ent == null || ent.IsInvisible || ent is Viewport) continue;
                var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                if (!b.IsValid)
                {
                    if (ent is Insert empty)
                        b = new Box2D(empty.InsertPoint.X, empty.InsertPoint.Y, empty.InsertPoint.X, empty.InsertPoint.Y);
                    else
                    {
                        // Blank texts are invisible; anything else without 2D geometry cannot be judged equal.
                        bool blank = ent is TextEntity || ent is MText;
                        if (!blank) CountUncompared(res, ent.ObjectType.ToString().ToUpperInvariant(), 1);
                        continue;
                    }
                }

                var info = new DiffEntityInfo
                {
                    Entity = ent,
                    Handle = ent.Handle,
                    Type = ent.ObjectType.ToString().ToUpperInvariant(),
                    Layer = ent.Layer?.Name ?? "0",
                    Bounds = b,
                    Center = b.Center,
                    TextValue = "",
                    BlockName = "",
                    KeyPoints = new List<XY>()
                };

                switch (ent)
                {
                    case Line ln:
                        info.KeyPoints.Add(new XY(ln.StartPoint.X, ln.StartPoint.Y));
                        info.KeyPoints.Add(new XY(ln.EndPoint.X, ln.EndPoint.Y));
                        info.ScalarMetric = GeometryMath2D.Distance(info.KeyPoints[0], info.KeyPoints[1]);
                        break;
                    case LwPolyline lwp:
                        info.IsClosed = lwp.IsClosed;
                        if (lwp.Vertices != null)
                        {
                            info.Bulges = new List<double>(lwp.Vertices.Count);
                            foreach (var v in lwp.Vertices)
                            {
                                info.KeyPoints.Add(v.Location);
                                info.Bulges.Add(v.Bulge);
                            }
                            info.ScalarMetric = GeometryMath2D.ComputeExactLwPolylineLength(lwp);
                        }
                        break;
                    case Polyline2D p2d:
                        info.IsClosed = p2d.IsClosed;
                        if (p2d.Vertices != null)
                        {
                            var pPts = new List<XY>();
                            info.Bulges = new List<double>();
                            foreach (var v in p2d.Vertices)
                            {
                                var xy = new XY(v.Location.X, v.Location.Y);
                                info.KeyPoints.Add(xy);
                                pPts.Add(xy);
                                info.Bulges.Add(v.Bulge);
                            }
                            double plen = 0;
                            int segCount = p2d.IsClosed ? pPts.Count : Math.Max(0, pPts.Count - 1);
                            for (int si = 0; si < segCount; si++)
                            {
                                int sj = (si + 1) % pPts.Count;
                                plen += GeometryMath2D.ComputeBulgeSegmentLength(pPts[si], pPts[sj], info.Bulges[si]);
                            }
                            info.ScalarMetric = plen;
                        }
                        break;
                    case Arc arc:
                        info.KeyPoints.Add(new XY(arc.Center.X, arc.Center.Y));
                        info.ScalarMetric = arc.Radius;
                        info.AngleStart = NormalizeAngle2Pi(arc.StartAngle);
                        info.AngleEnd = NormalizeAngle2Pi(arc.EndAngle);
                        break;
                    case Ellipse ell:
                        info.KeyPoints.Add(new XY(ell.Center.X, ell.Center.Y));
                        info.MajorAxis = new XY(ell.MajorAxisEndPoint.X, ell.MajorAxisEndPoint.Y);
                        info.Ratio = ell.RadiusRatio;
                        info.ScalarMetric = Math.Sqrt(info.MajorAxis.X * info.MajorAxis.X + info.MajorAxis.Y * info.MajorAxis.Y);
                        info.IsClosed = ell.IsFullEllipse;
                        info.AngleStart = ell.IsFullEllipse ? 0.0 : NormalizeAngle2Pi(ell.StartParameter);
                        info.AngleEnd = ell.IsFullEllipse ? 2.0 * Math.PI : NormalizeAngle2Pi(ell.EndParameter);
                        break;
                    case Spline spl:
                        info.IsClosed = spl.IsClosed;
                        if (spl.ControlPoints != null)
                        {
                            foreach (var cp in spl.ControlPoints)
                                info.KeyPoints.Add(new XY(cp.X, cp.Y));
                        }
                        break;
                    case Circle c:
                        info.KeyPoints.Add(new XY(c.Center.X, c.Center.Y));
                        info.ScalarMetric = c.Radius;
                        break;
                    case TextEntity te:
                        info.TextValue = (te.Value ?? "").Trim();
                        info.KeyPoints.Add(new XY(te.InsertPoint.X, te.InsertPoint.Y));
                        info.ScalarMetric = te.Height;
                        break;
                    case MText mt:
                        info.TextValue = DwgHelpers.GetMTextPlain(mt);
                        info.KeyPoints.Add(new XY(mt.InsertPoint.X, mt.InsertPoint.Y));
                        info.ScalarMetric = mt.Height;
                        break;
                    case MultiLeader ml:
                        info.TextValue = DwgHelpers.CleanMText(ml.ContextData?.TextLabel ?? "");
                        if (ml.ContextData != null)
                            info.KeyPoints.Add(new XY(ml.ContextData.TextLocation.X, ml.ContextData.TextLocation.Y));
                        break;
                    case Dimension dim:
                        info.TextValue = string.IsNullOrWhiteSpace(dim.Text)
                            ? Math.Round(dim.Measurement, 2).ToString(System.Globalization.CultureInfo.InvariantCulture)
                            : DwgHelpers.CleanMText(dim.Text);
                        info.ScalarMetric = dim.Measurement;
                        break;
                    case Insert ins:
                        info.BlockName = ins.Block?.Name ?? "";
                        info.KeyPoints.Add(new XY(ins.InsertPoint.X, ins.InsertPoint.Y));
                        info.Rotation = NormalizeAngle2Pi(ins.Rotation);
                        info.Scale = new XY(ins.XScale, ins.YScale);
                        info.HasTransformDetails = true;
                        if (ins.Attributes != null && ins.Attributes.Count > 0)
                        {
                            info.Attributes = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                            foreach (var a in ins.Attributes)
                            {
                                if (a != null && !string.IsNullOrWhiteSpace(a.Tag))
                                    info.Attributes[a.Tag.Trim()] = (a.Value ?? "").Trim();
                            }
                            info.TextValue = string.Join("; ", info.Attributes.OrderBy(kv => kv.Key).Select(kv => $"{kv.Key}={kv.Value}"));
                        }
                        break;
                }

                list.Add(info);
            }
            return list;
        }

        private static double NormalizeAngle2Pi(double rad)
        {
            double twoPi = 2.0 * Math.PI;
            double v = rad % twoPi;
            return v < 0 ? v + twoPi : v;
        }

        private static bool AnglesEqual(double a, double b, double angTol)
        {
            double d = Math.Abs(NormalizeAngle2Pi(a) - NormalizeAngle2Pi(b));
            if (d > Math.PI) d = 2.0 * Math.PI - d;
            return d <= angTol;
        }

        private static bool IsGeometryEqual(DiffEntityInfo a, DiffEntityInfo b, double tol)
        {
            if (Math.Abs(a.Bounds.MinX - b.Bounds.MinX) > tol ||
                Math.Abs(a.Bounds.MinY - b.Bounds.MinY) > tol ||
                Math.Abs(a.Bounds.MaxX - b.Bounds.MaxX) > tol ||
                Math.Abs(a.Bounds.MaxY - b.Bounds.MaxY) > tol)
                return false;

            if (Math.Abs(a.ScalarMetric - b.ScalarMetric) > tol)
                return false;

            if (a.IsClosed != b.IsClosed)
                return false;

            if (!string.Equals(a.BlockName, b.BlockName, StringComparison.OrdinalIgnoreCase))
                return false;

            if (a.KeyPoints.Count != b.KeyPoints.Count)
                return false;

            if (a.Type == "LINE" && a.KeyPoints.Count == 2)
            {
                bool fwd = GeometryMath2D.Distance(a.KeyPoints[0], b.KeyPoints[0]) <= tol &&
                           GeometryMath2D.Distance(a.KeyPoints[1], b.KeyPoints[1]) <= tol;
                bool rev = GeometryMath2D.Distance(a.KeyPoints[0], b.KeyPoints[1]) <= tol &&
                           GeometryMath2D.Distance(a.KeyPoints[1], b.KeyPoints[0]) <= tol;
                return fwd || rev;
            }

            if (a.Type == "ARC")
            {
                if (GeometryMath2D.Distance(a.KeyPoints[0], b.KeyPoints[0]) > tol)
                    return false;
                double angTol = Math.Max(1e-4, tol / Math.Max(1.0, a.ScalarMetric));
                return AnglesEqual(a.AngleStart, b.AngleStart, angTol) &&
                       AnglesEqual(a.AngleEnd, b.AngleEnd, angTol);
            }

            if (a.Type == "ELLIPSE")
            {
                if (GeometryMath2D.Distance(a.KeyPoints[0], b.KeyPoints[0]) > tol)
                    return false;
                if (GeometryMath2D.Distance(a.MajorAxis, b.MajorAxis) > tol ||
                    Math.Abs(a.Ratio - b.Ratio) > Math.Max(1e-5, tol / Math.Max(1.0, a.ScalarMetric)))
                    return false;
                if (a.IsClosed)
                    return true;
                double angTol = Math.Max(1e-4, tol / Math.Max(1.0, a.ScalarMetric));
                return AnglesEqual(a.AngleStart, b.AngleStart, angTol) &&
                       AnglesEqual(a.AngleEnd, b.AngleEnd, angTol);
            }

            if (a.HasTransformDetails || b.HasTransformDetails)
            {
                double maxExtent = Math.Max(1.0, Math.Max(a.Bounds.Width, a.Bounds.Height));
                double rotTol = Math.Max(1e-4, tol / maxExtent);
                double scaleTol = Math.Max(1e-4, tol / maxExtent);
                if (!AnglesEqual(a.Rotation, b.Rotation, rotTol) ||
                    Math.Abs(a.Scale.X - b.Scale.X) > scaleTol ||
                    Math.Abs(a.Scale.Y - b.Scale.Y) > scaleTol)
                    return false;
            }

            if (a.Bulges != null && b.Bulges != null && a.Bulges.Count == b.Bulges.Count)
            {
                int n = a.KeyPoints.Count;
                double bulgeTol = Math.Max(1e-4, tol * 0.05);
                bool fwd = true;
                int checkBulgeCount = a.IsClosed ? n : Math.Max(0, n - 1);
                for (int i = 0; i < n; i++)
                {
                    if (GeometryMath2D.Distance(a.KeyPoints[i], b.KeyPoints[i]) > tol ||
                        (i < checkBulgeCount && Math.Abs(a.Bulges[i] - b.Bulges[i]) > bulgeTol))
                    {
                        fwd = false;
                        break;
                    }
                }
                if (fwd) return true;

                // Open polylines can have reversed vertex order (which negates segment bulges)
                if (!a.IsClosed && n >= 2)
                {
                    bool rev = true;
                    for (int i = 0; i < n; i++)
                    {
                        int j = n - 1 - i;
                        if (GeometryMath2D.Distance(a.KeyPoints[i], b.KeyPoints[j]) > tol)
                        {
                            rev = false;
                            break;
                        }
                        if (i < n - 1 && Math.Abs(a.Bulges[i] + b.Bulges[j - 1]) > bulgeTol)
                        {
                            rev = false;
                            break;
                        }
                    }
                    if (rev) return true;
                }
                return false;
            }

            for (int i = 0; i < a.KeyPoints.Count; i++)
            {
                if (GeometryMath2D.Distance(a.KeyPoints[i], b.KeyPoints[i]) > tol)
                    return false;
            }
            return true;
        }

        private static bool AttrsEqual(Dictionary<string, string> a, Dictionary<string, string> b)
        {
            int ca = a?.Count ?? 0, cb = b?.Count ?? 0;
            if (ca != cb) return false;
            if (ca == 0) return true;
            foreach (var kv in a)
            {
                if (!b.TryGetValue(kv.Key, out var v) || !string.Equals(kv.Value, v, StringComparison.Ordinal))
                    return false;
            }
            return true;
        }

        private static List<DiffCluster> ClusterChanges(List<DiffChangeRecord> changes, double margin)
        {
            var clusters = new List<DiffCluster>();
            if (changes.Count == 0) return clusters;

            int n = changes.Count;
            int[] parent = Enumerable.Range(0, n).ToArray();
            int Find(int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; }
            void Union(int a, int b) { int ra = Find(a), rb = Find(b); if (ra != rb) parent[ra] = rb; }

            var tree = RTree2D<int>.BuildFrom(
                changes.Select((c, idx) => new RTreeEntry<int>(c.Box.Inflate(margin), idx)).ToList());

            for (int i = 0; i < n; i++)
            {
                var q = changes[i].Box.Inflate(margin);
                foreach (var hit in tree.Query(q))
                {
                    if (hit.Value > i)
                        Union(i, hit.Value);
                }
            }

            var groups = new Dictionary<int, DiffCluster>();
            for (int i = 0; i < n; i++)
            {
                int r = Find(i);
                if (!groups.TryGetValue(r, out var cl))
                {
                    cl = new DiffCluster { Bounds = Box2D.Empty };
                    groups[r] = cl;
                }
                cl.Changes.Add(changes[i]);
                cl.Bounds.Include(changes[i].Box);
            }

            int idxNum = 1;
            foreach (var cl in groups.Values.OrderByDescending(c => c.Changes.Count).ThenBy(c => c.Bounds.MinX))
            {
                cl.Index = idxNum++;
                clusters.Add(cl);
            }
            return clusters;
        }

        private static void RenderVisualDiffPng(DiffComputationResult comp, string outputPng, int maxPx)
        {
            var bounds = Box2D.Empty;
            foreach (var u in comp.UnchangedNew) bounds.Include(u.Bounds);
            foreach (var ch in comp.Changes) bounds.Include(ch.Box);
            if (!bounds.IsValid) bounds = new Box2D(0, 0, 1000, 1000);
            bounds = bounds.Inflate(Math.Max(bounds.Width, bounds.Height) * 0.06);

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

            double unitsPerMm = comp.LayoutNew.IsPaperSpace ? 1.0 : Math.Max(1.0, Math.Max(bounds.Width, bounds.Height) / 420.0);
            int drawn = 0;

            var grayColor = new RgbColor(192, 198, 206);
            var redColor = new RgbColor(220, 38, 38);
            var ghostOldColor = new RgbColor(244, 162, 140);
            var orangeColor = new RgbColor(234, 88, 12);
            var greenColor = new RgbColor(22, 163, 74);

            using (var canvas = new SkiaCanvas(imgW, imgH, bounds, 42, unitsPerMm))
            {
                double ltNew = Math.Max(1e-6, comp.DocNew.Header.LineTypeScale);
                double ltOld = Math.Max(1e-6, comp.DocOld.Header.LineTypeScale);

                // 1. Muted gray underlay of unchanged geometry
                DwgRenderer.DrawEntitySequence(
                    comp.UnchangedNew.Select(u => u.Entity),
                    canvas, Xform2D.Identity, null, null, bounds, ltNew, null, null, 0, ref drawn, grayColor);

                // 2. Ghost old positions of moved/modified entities
                var modOldEnts = comp.Changes
                    .Where(c => c.OldInfo != null && c.NewInfo != null)
                    .Select(c => c.OldInfo.Entity);
                DwgRenderer.DrawEntitySequence(
                    modOldEnts, canvas, Xform2D.Identity, null, null, bounds, ltOld, null, null, 0, ref drawn, ghostOldColor);

                // 3. Deleted entities in bold red
                var delEnts = comp.Changes.Where(c => c.Kind == DiffChangeKind.Deleted).Select(c => c.OldInfo.Entity);
                DwgRenderer.DrawEntitySequence(
                    delEnts, canvas, Xform2D.Identity, null, null, bounds, ltOld, null, null, 0, ref drawn, redColor);

                // 4. Modified/moved entities in vibrant orange
                var modNewEnts = comp.Changes
                    .Where(c => c.NewInfo != null && c.Kind != DiffChangeKind.Added)
                    .Select(c => c.NewInfo.Entity);
                DwgRenderer.DrawEntitySequence(
                    modNewEnts, canvas, Xform2D.Identity, null, null, bounds, ltNew, null, null, 0, ref drawn, orangeColor);

                // 5. Added entities in vibrant green
                var addEnts = comp.Changes.Where(c => c.Kind == DiffChangeKind.Added).Select(c => c.NewInfo.Entity);
                DwgRenderer.DrawEntitySequence(
                    addEnts, canvas, Xform2D.Identity, null, null, bounds, ltNew, null, null, 0, ref drawn, greenColor);

                // 6. Numbered change cluster highlight boxes + badges
                var g = canvas.RawCanvas;
                using (var dash = SKPathEffect.CreateDash(new[] { 6f, 4f }, 0f))
                using (var zonePen = new SKPaint { Color = new SKColor(185, 28, 28, 200), StrokeWidth = 2.0f, Style = SKPaintStyle.Stroke, PathEffect = dash, IsAntialias = true })
                using (var badgeFill = new SKPaint { Color = new SKColor(185, 28, 28, 230), Style = SKPaintStyle.Fill, IsAntialias = true })
                using (var badgeFont = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: false), 12.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
                using (var whiteBrush = new SKPaint { Color = SKColors.White, Style = SKPaintStyle.Fill, IsAntialias = true })
                {
                    float bh = SkiaCanvas.MeasureTextHeight(badgeFont) + 2f;
                    foreach (var cl in comp.Clusters.Take(30))
                    {
                        var pad = Math.Max(bounds.Width, bounds.Height) * 0.012;
                        var b = cl.Bounds.Inflate(pad);
                        var pTL = canvas.WorldToScreen(b.MinX, b.MaxY);
                        var pBR = canvas.WorldToScreen(b.MaxX, b.MinY);
                        float rx = Math.Min(pTL.X, pBR.X);
                        float ry = Math.Min(pTL.Y, pBR.Y);
                        float rw = Math.Max(14f, Math.Abs(pBR.X - pTL.X));
                        float rh = Math.Max(14f, Math.Abs(pBR.Y - pTL.Y));

                        g.DrawRect(SKRect.Create(rx, ry, rw, rh), zonePen);

                        string lbl = $"#{cl.Index}";
                        float bw = badgeFont.MeasureText(lbl) + 8f;
                        float bx = Math.Max(4f, rx);
                        float by = Math.Max(4f, ry - bh - 2f);
                        g.DrawRect(SKRect.Create(bx, by, bw, bh), badgeFill);
                        SkiaCanvas.DrawTextTopLeft(g, lbl, badgeFont, whiteBrush, bx + 4f, by + 1f);
                    }
                }

                // 7. Legend bar at top-left
                int aCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.Added);
                int dCnt = comp.Changes.Count(c => c.Kind == DiffChangeKind.Deleted);
                int mCnt = comp.Changes.Count - aCnt - dCnt;
                DrawDiffLegend(g, imgW, aCnt, dCnt, mCnt, comp.Clusters.Count);

                canvas.SavePng(outputPng);
            }
        }

        private static void DrawDiffLegend(SKCanvas g, int imgW, int added, int deleted, int modified, int zones)
        {
            using (var bg = new SKPaint { Color = new SKColor(250, 251, 253, 235), Style = SKPaintStyle.Fill })
            using (var border = new SKPaint { Color = new SKColor(148, 163, 184, 200), StrokeWidth = 1f, Style = SKPaintStyle.Stroke })
            using (var font = new SKFont(SkiaCanvas.ResolveUiTypeface(bold: true, mono: false), 12.5f) { Subpixel = true, Edging = SKFontEdging.Antialias })
            using (var txtBrush = new SKPaint { Color = new SKColor(30, 41, 59), Style = SKPaintStyle.Fill, IsAntialias = true })
            using (var swatchPaint = new SKPaint { Style = SKPaintStyle.Fill })
            {
                string title = $"VISUAL DIFF  |  Зон изм.: {zones}   ";
                float x = 14, y = 10;
                float barW = Math.Min(imgW - 28, 760);
                var barRect = SKRect.Create(x, y, barW, 28);
                g.DrawRect(barRect, bg);
                g.DrawRect(barRect, border);

                float cx = x + 10;
                SkiaCanvas.DrawTextTopLeft(g, title, font, txtBrush, cx, y + 6);
                cx += font.MeasureText(title) + 4;

                void Swatch(SKColor col, string text)
                {
                    swatchPaint.Color = col;
                    g.DrawRect(SKRect.Create(cx, y + 8, 12, 12), swatchPaint);
                    cx += 16;
                    SkiaCanvas.DrawTextTopLeft(g, text, font, txtBrush, cx, y + 6);
                    cx += font.MeasureText(text) + 14;
                }

                Swatch(new SKColor(22, 163, 74), $"+{added} добавлено");
                Swatch(new SKColor(220, 38, 38), $"-{deleted} удалено");
                Swatch(new SKColor(234, 88, 12), $"~{modified} изменено");
                Swatch(new SKColor(180, 188, 198), "без изм.");
            }
        }

        private static string FormatTextDiffSummary(DiffEntityInfo o, DiffEntityInfo n)
        {
            return $"{n.Type} (#{DwgHelpers.FormatHandle(n.Handle)}): текст изменён «{Trunc(o.TextValue, 28)}» → «{Trunc(n.TextValue, 28)}»";
        }

        private static string KindToString(DiffChangeKind k)
        {
            switch (k)
            {
                case DiffChangeKind.Added: return "added";
                case DiffChangeKind.Deleted: return "deleted";
                case DiffChangeKind.Moved: return "moved";
                case DiffChangeKind.ModifiedGeometry: return "modified_geometry";
                case DiffChangeKind.ModifiedTextOrAttr: return "modified_text_or_attr";
                case DiffChangeKind.ModifiedLayer: return "modified_layer";
                default: return "unchanged";
            }
        }

        private static JArray BoxToArr(Box2D b) => new JArray(
            Math.Round(b.MinX, 2), Math.Round(b.MinY, 2), Math.Round(b.MaxX, 2), Math.Round(b.MaxY, 2));

        private static string Trunc(string s, int max)
        {
            if (string.IsNullOrEmpty(s)) return "";
            s = s.Replace("\r", " ").Replace("\n", " ").Trim();
            return s.Length <= max ? s : s.Substring(0, max - 1) + "…";
        }
    }
}
