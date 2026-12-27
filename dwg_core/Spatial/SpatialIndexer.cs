using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    // Snapshot for a model index expressed in paper coordinates of one rectangular viewport.
    internal sealed class ViewportFrame
    {
        internal readonly ulong Handle;
        internal readonly string PaperLayout;
        internal readonly Xform2D ModelToPaper, PaperToModel;
        internal readonly Box2D PaperBounds;
        private readonly HashSet<string> frozen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        internal ViewportFrame(LayoutSlice model, Viewport viewport)
        {
            if (viewport.Document == null || viewport.Document.ModelSpace != model.Block ||
                !(viewport.Owner is BlockRecord owner) || owner.Layout?.IsPaperSpace != true ||
                viewport.RepresentsPaper || viewport.IsInvisible || viewport.Status.HasFlag(ViewportStatusFlags.ViewportOff))
                throw new ArgumentException("Для привязок требуется видимый экран листа той же модели.");
            const ViewportStatusFlags unsupported = ViewportStatusFlags.NonRectangularClipping |
                ViewportStatusFlags.PerspectiveMode | ViewportStatusFlags.FrontClipping | ViewportStatusFlags.BackClipping;
            if ((viewport.Status & unsupported) != 0 || viewport.Boundary != null ||
                viewport.ViewDirection.X != 0 || viewport.ViewDirection.Y != 0 ||
                !(viewport.ViewDirection.Z > 0) || double.IsInfinity(viewport.ViewDirection.Z))
                throw new NotSupportedException("Привязки поддерживают прямоугольный ортогональный вид по оси Z.");
            if (!Xform2D.TryFromViewport(viewport, out ModelToPaper, out PaperBounds) ||
                !PaperBounds.IsValid || !ModelToPaper.TryInvert(out PaperToModel) ||
                !PaperToModel.TransformBox(PaperBounds).IsValid)
                throw new ArgumentException("Некорректное преобразование видового экрана.");
            Handle = viewport.Handle;
            PaperLayout = owner.Layout.Name;
            foreach (var layer in viewport.FrozenLayers)
                if (layer != null) frozen.Add(layer.Name);
        }

        internal bool Visible(Layer layer, string name) =>
            !frozen.Contains(name) && DwgRenderer.IsLayerVisible(layer, frozen);
    }

    internal sealed class SpatialSegment2D
    {
        public XY A;
        public XY B;
    }

    internal sealed class SpatialItem
    {
        public ulong RootHandle;
        public ulong EntityHandle;
        public string LayoutName;
        public string LayerName;
        public string RawLayerName;
        public string XrefName;
        public string EntityType;
        public string BlockPath;
        // Internal path of insert handles and zero-based cell indices, scoped to this document.
        internal string InsertPath = "";
        public string BlockName;
        public string TextValue;
        public Box2D WorldBounds;
        public Xform2D WorldTransform;
        internal ViewportFrame View;
        public Entity Entity;
        public Insert RootInsert;
        public List<SpatialSegment2D> Segments;
        internal VisibleCurve2D[] VisiblePieces;
        internal bool HasEllipticPieces => VisiblePieces != null && Array.Exists(VisiblePieces, p => p.Frame.HasValue);
        internal int[] SourceSegments;
        internal Dictionary<int, XY> ContactTangents;
        internal SpatialClip Clip;
        internal bool SampledClip;

        /// <summary>Length in world units: exact unless the item is clipped by samples or is not a plain curve.</summary>
        internal double CurveLength()
        {
            double len = double.NaN;
            if (VisiblePieces != null) len = VisiblePieces.Sum(p => p.Length);
            else if (!SampledClip) len = CurveFlattening.Length(Entity, WorldTransform);
            return !double.IsNaN(len) ? len : Segments?.Sum(s => GeometryMath2D.Distance(s.A, s.B)) ?? 0;
        }

        private VisibleCurve2D[] clashPieces;
        private Dictionary<int, CurvePiece2D[]> sampledArcs;
        internal VisibleCurve2D[] ClashPieces()
        {
            if (VisiblePieces != null) return VisiblePieces;
            if (clashPieces != null) return clashPieces;
            clashPieces = VisibleCurve2D.Extract(Entity, WorldTransform) ??
                Segments.Select(s => new VisibleCurve2D(new CurvePiece2D(s.A, s.B))).ToArray();
            return clashPieces;
        }

        // Used only for unsupported conic pairs. Never replace a line/ellipse pair by chords.
        internal CurvePiece2D[] ApproximateForClash(int index)
        {
            if (sampledArcs == null) sampledArcs = new Dictionary<int, CurvePiece2D[]>();
            if (!sampledArcs.TryGetValue(index, out var parts))
            {
                var piece = ClashPieces()[index];
                parts = piece.Frame.HasValue ? SpatialClip.ToSegments(new[] { piece })
                    .Select(s => new CurvePiece2D(s.A, s.B)).ToArray() : new[] { piece.Simple };
                sampledArcs.Add(index, parts);
            }
            return parts;
        }
    }

    /// <summary>
    /// Builds a 2D R-tree spatial index over a CAD layout with optional recursive block unfolding,
    /// and executes fast spatial queries (bbox, radius, nearest around handle, SPDS axes box).
    /// </summary>
    internal static class SpatialIndexer
    {
        private sealed class CachedIndexEntry
        {
            public string Key;
            public RTree2D<SpatialItem> Tree;
            public List<SpatialItem> Items;
            public List<string> Warnings;
        }

        private const int MaxCacheEntries = 8;
        private static readonly object CacheGate = new object();
        private static readonly Dictionary<string, CachedIndexEntry> IndexCache =
            new Dictionary<string, CachedIndexEntry>(StringComparer.Ordinal);
        private static readonly LinkedList<string> CacheLru = new LinkedList<string>();

        public static void ClearCache()
        {
            lock (CacheGate)
            {
                IndexCache.Clear();
                CacheLru.Clear();
            }
        }

        private static bool TryGetCachedIndex(
            string key,
            out RTree2D<SpatialItem> tree,
            out List<SpatialItem> items,
            out List<string> cachedWarnings)
        {
            tree = null;
            items = null;
            cachedWarnings = null;
            if (string.IsNullOrEmpty(key)) return false;
            lock (CacheGate)
            {
                CachedIndexEntry entry;
                if (!IndexCache.TryGetValue(key, out entry)) return false;
                CacheLru.Remove(key);
                CacheLru.AddFirst(key);
                tree = entry.Tree;
                items = entry.Items;
                cachedWarnings = entry.Warnings;
                return true;
            }
        }

        private static void PutCachedIndex(
            string key,
            RTree2D<SpatialItem> tree,
            List<SpatialItem> items,
            List<string> warnings)
        {
            if (string.IsNullOrEmpty(key) || tree == null || items == null) return;
            lock (CacheGate)
            {
                CacheLru.Remove(key);
                while (IndexCache.Count >= MaxCacheEntries && CacheLru.Last != null)
                {
                    string evict = CacheLru.Last.Value;
                    CacheLru.RemoveLast();
                    IndexCache.Remove(evict);
                }
                IndexCache[key] = new CachedIndexEntry
                {
                    Key = key,
                    Tree = tree,
                    Items = items,
                    Warnings = warnings != null ? new List<string>(warnings) : new List<string>()
                };
                CacheLru.AddFirst(key);
            }
        }

        private sealed class Traversal
        {
            internal Box2D Window;
            internal int Cells;
            internal bool Windowed;
            internal bool Sampled;
            internal ViewportFrame View;
            internal int PrunedBlocks;
        }

        public static RTree2D<SpatialItem> BuildIndex(
            LayoutSlice lay,
            bool expandBlocks,
            bool extractSegments,
            out List<SpatialItem> allItems,
            bool expandXrefs = true, Box2D? arrayWindow = null, List<string> warnings = null, Viewport viewport = null)
        {
            allItems = new List<SpatialItem>();
            if (lay?.Block?.Entities == null)
                return new RTree2D<SpatialItem>();

            var ctx = XrefResolver.ActiveContext;
            string hostDir = !string.IsNullOrEmpty(ctx?.HostFilePath) ? Path.GetDirectoryName(ctx.HostFilePath) : "";
            var entries = new List<RTreeEntry<SpatialItem>>();
            var view = viewport == null ? null : new ViewportFrame(lay, viewport);
            var traversal = new Traversal { Window = arrayWindow ?? view?.PaperBounds ?? Box2D.Empty, View = view };
            CollectRecursive(
                lay.Block.Entities,
                lay.Name,
                view?.ModelToPaper ?? Xform2D.Identity,
                null,
                0,
                "",
                null,
                expandBlocks,
                expandXrefs,
                extractSegments,
                0,
                lay.Block.Document,
                "",
                hostDir,
                view == null ? null : new SpatialClip(view.PaperBounds),
                traversal, "",
                allItems,
                entries);

            if (traversal.Sampled)
                warnings?.Add("XCLIP: сегментное представление части кривых использует аппроксимацию отрезками.");
            if (traversal.Windowed)
                warnings?.Add("MINSERT: индекс развёрнут в пределах области поиска. indexed_total учитывает только проиндексированные объекты.");
            return RTree2D<SpatialItem>.BuildFrom(entries);
        }

        private static void CollectRecursive(
            IEnumerable<Entity> entities,
            string layoutName,
            Xform2D xf,
            Layer parentLayer,
            ulong rootHandle,
            string blockPath,
            Insert rootInsert,
            bool expandBlocks,
            bool expandXrefs,
            bool extractSegments,
            int depth,
            CadDocument hostDocForXref,
            string currentXrefName,
            string currentHostDir,
            SpatialClip activeClip,
            Traversal traversal,
            string insertPath,
            List<SpatialItem> allItems,
            List<RTreeEntry<SpatialItem>> entries)
        {
            if (entities == null) return;
            if (depth > 7)
                throw new InvalidOperationException("Пространственный индекс: превышена глубина вложенности блоков (7).");

            foreach (var ent in entities)
            {
                if (allItems.Count >= 180000)
                    throw new InvalidOperationException("Пространственный индекс: достигнут предел 180000 объектов. Уточните область поиска.");
                if (ent == null || ent.IsInvisible) continue;
                if (ent is Viewport) continue;
                if (ent is AttributeDefinition && depth > 0) continue;

                var effLayer = (ent.Layer != null && !ent.Layer.Name.Equals("0", StringComparison.OrdinalIgnoreCase))
                    ? ent.Layer
                    : (parentLayer ?? ent.Layer);
                if (!string.IsNullOrEmpty(currentXrefName) && hostDocForXref != null && effLayer != null)
                {
                    var hostOv = XrefResolver.FindHostXrefLayerOverride(hostDocForXref, currentXrefName, effLayer.Name);
                    if (hostOv != null) effLayer = hostOv;
                }
                if (effLayer != null && (!effLayer.IsOn || effLayer.Flags.HasFlag(LayerFlags.Frozen)))
                    continue;

                ulong curRoot = depth == 0 ? ent.Handle : rootHandle;
                string rawLayerName = effLayer?.Name ?? "0";
                string layerName = string.IsNullOrEmpty(currentXrefName) || rawLayerName.Contains("|")
                    ? rawLayerName
                    : (currentXrefName + "|" + rawLayerName);
                if (traversal.View != null && !traversal.View.Visible(effLayer, layerName)) continue;

                if (ent is Insert ins && !(ent is TableEntity))
                {
                    string bName = ins.Block?.Name ?? "";
                    bool isXref = XrefResolver.IsXrefBlock(ins.Block);

                    void Expand(BlockRecord block, string name, string xrefName, string directory, double unitScale = 1.0)
                    {
                        var grid = new InsertGrid(ins);
                        string childPath = string.IsNullOrEmpty(blockPath) ? name : blockPath + "/" + name;
                        string prefix = insertPath + "/" + DwgHelpers.FormatHandle(ins.Handle);
                        var local = Box2D.Empty;
                        bool array = grid.Rows > 1 || grid.Columns > 1;
                        if (traversal.Window.IsValid)
                        {
                            local = GeometryMath2D.GetCachedBlockLocalBounds(block, depth + 1);
                            if (local.IsValid && Math.Abs(unitScale - 1.0) > 1e-9 && unitScale > 0.0)
                                local = new Box2D(local.MinX * unitScale, local.MinY * unitScale, local.MaxX * unitScale, local.MaxY * unitScale);
                        }
                        if (!array && traversal.Window.IsValid && local.IsValid)
                        {
                            var singleChild = Xform2D.Multiply(xf, grid.First);
                            if (!singleChild.TransformBox(local).Intersects(traversal.Window, 1e-9))
                            {
                                traversal.Windowed = true;
                                traversal.PrunedBlocks++;
                                return;
                            }
                        }
                        var range = grid.VisibleRange(xf, traversal.Window, local, int.MaxValue);
                        if (range.firstRow > 0 || range.firstColumn > 0 || range.endRow < grid.Rows ||
                            range.endColumn < grid.Columns) traversal.Windowed = true;
                        for (int row = range.firstRow; row < range.endRow; row++)
                        for (int column = range.firstColumn; column < range.endColumn; column++)
                        {
                            var parent = grid.CellParent(xf, row, column);
                            var baseChild = Xform2D.Multiply(parent, grid.First);
                            if (traversal.Window.IsValid && local.IsValid && !baseChild.TransformBox(local).Intersects(traversal.Window, 1e-9))
                            {
                                traversal.Windowed = true;
                                traversal.PrunedBlocks++;
                                continue;
                            }
                            var child = XrefResolver.ApplyUnitScale(baseChild, unitScale);
                            if (++traversal.Cells > 180000)
                                throw new InvalidOperationException("MINSERT: превышен лимит обхода 180000 вхождений. Уточните область поиска.");
                            var clip = ins.SpatialFilter == null ? activeClip : new SpatialClip(activeClip, ins, parent);
                            string occurrence = array ? FormattableString.Invariant($"{prefix}[{row},{column}]") : prefix;
                            CollectRecursive(block.Entities, layoutName, child, effLayer, curRoot, childPath,
                                depth == 0 ? ins : rootInsert, expandBlocks, expandXrefs, extractSegments, depth + 1,
                                hostDocForXref ?? ins.Document, xrefName, directory, clip,
                                traversal, occurrence, allItems, entries);
                        }
                    }

                    if (isXref && expandXrefs)
                    {
                        var ctx = XrefResolver.ActiveContext;
                        var rec = ctx?.Resolve(ins.Block, hostDocForXref ?? ins.Document, currentHostDir, depth);
                        if (rec != null && rec.Status == "resolved" && rec.Document?.ModelSpace?.Entities != null &&
                            ctx.TryEnterFile(rec.ResolvedPath))
                        {
                            try
                            {
                                string nextXref = string.IsNullOrEmpty(currentXrefName) ? rec.BlockName : (currentXrefName + "|" + rec.BlockName);
                                Expand(rec.Document.ModelSpace, rec.BlockName, nextXref, Path.GetDirectoryName(rec.ResolvedPath), rec.AppliedUnitScale);
                            }
                            finally
                            {
                                ctx.ExitFile(rec.ResolvedPath);
                            }
                        }
                        continue;
                    }

                    var insBounds = GeometryMath2D.ComputeEntityBounds(ins, xf, 0);
                    if (activeClip != null && insBounds.IsValid && !activeClip.Intersects(insBounds)) continue;
                    if (traversal.Window.IsValid && insBounds.IsValid && !insBounds.Intersects(traversal.Window, 1e-9))
                    {
                        traversal.Windowed = true;
                        traversal.PrunedBlocks++;
                        continue;
                    }

                    string attrSummary = (ins.Attributes != null && ins.Attributes.Count > 0)
                        ? string.Join("; ", ins.Attributes
                            .Where(a => a != null && !string.IsNullOrWhiteSpace(a.Value))
                            .Select(a => $"{a.Tag}={a.Value.Trim()}"))
                        : "";

                    if (insBounds.IsValid)
                    {
                        var insItem = new SpatialItem
                        {
                            RootHandle = curRoot,
                            EntityHandle = ins.Handle,
                            LayoutName = layoutName,
                            LayerName = layerName,
                            RawLayerName = rawLayerName,
                            XrefName = currentXrefName ?? "",
                            EntityType = "INSERT",
                            BlockPath = string.IsNullOrEmpty(blockPath) ? bName : (blockPath + "/" + bName),
                            InsertPath = insertPath,
                            BlockName = bName,
                            TextValue = attrSummary,
                            WorldBounds = insBounds,
                            View = traversal.View,
                            WorldTransform = xf,
                            Clip = activeClip,
                            Entity = ins,
                            RootInsert = depth == 0 ? ins : rootInsert
                        };
                        if (extractSegments)
                            insItem.Segments = ExtractEntitySegments(ins, xf);
                        allItems.Add(insItem);
                        entries.Add(new RTreeEntry<SpatialItem>(insBounds, insItem));
                    }

                    if (expandBlocks && ins.Block?.Entities != null && ins.Block.Entities.Count > 0)
                        Expand(ins.Block, bName, currentXrefName, currentHostDir);
                    continue;
                }

                var bounds = GeometryMath2D.ComputeEntityBounds(ent, xf, 0);
                if (!bounds.IsValid) continue;
                if (traversal.Window.IsValid && !bounds.Intersects(traversal.Window, 1e-9))
                {
                    traversal.Windowed = true;
                    continue;
                }

                var item = new SpatialItem
                {
                    RootHandle = curRoot,
                    EntityHandle = ent.Handle,
                    LayoutName = layoutName,
                    LayerName = layerName,
                    RawLayerName = rawLayerName,
                    XrefName = currentXrefName ?? "",
                    EntityType = NormalizeEntityType(ent),
                    BlockPath = blockPath,
                    InsertPath = insertPath,
                    BlockName = rootInsert?.Block?.Name ?? "",
                    TextValue = ExtractTextValue(ent),
                    WorldBounds = bounds,
                    View = traversal.View,
                    WorldTransform = xf,
                    Entity = ent,
                    RootInsert = rootInsert
                };

                if (activeClip != null)
                {
                    bool visible = activeClip.Apply(item);
                    traversal.Sampled |= item.SampledClip || (extractSegments && item.HasEllipticPieces);
                    if (!visible) continue;
                }
                if (extractSegments)
                    item.Segments = item.VisiblePieces == null ? ExtractEntitySegments(ent, xf) :
                        SpatialClip.ToSegments(item.VisiblePieces);

                allItems.Add(item);
                entries.Add(new RTreeEntry<SpatialItem>(item.WorldBounds, item));
            }
        }

        /// <param name="minChord">World length of the shortest chord: long arcs get up to 180 chords per turn. Zero: a fixed coarse step.</param>
        public static List<SpatialSegment2D> ExtractEntitySegments(Entity ent, Xform2D xf, double minChord = 0)
        {
            int PerTurn(double radius, int coarse) => minChord > 0
                ? (int)Math.Max(coarse, Math.Min(180, 2 * Math.PI * radius * xf.ScaleApprox / minChord)) : coarse;
            List<XY> Path(Entity e, bool closedPath)
            {
                var v = CurveFlattening.PathVertices(e);
                var pts = new List<XY>();
                if (v.Count > 0) pts.Add(v[0].P);
                for (int i = 0; i < (closedPath ? v.Count : v.Count - 1); i++)
                {
                    XY a = v[i].P, b = v[(i + 1) % v.Count].P;
                    GeometryMath2D.TryGetBulgeArcParams(a, b, v[i].Bulge, out _, out double r, out _, out _);
                    pts.AddRange(GeometryMath2D.SampleBulgeSegment(a, b, v[i].Bulge, PerTurn(r, 20) / 2).Skip(1));
                }
                return pts;
            }
            var segs = new List<SpatialSegment2D>();
            if (ent == null) return segs;

            void AddPolylinePts(IList<XY> pts, bool closed)
            {
                if (pts == null || pts.Count < 2) return;
                int n = pts.Count;
                for (int i = 0; i < n - 1; i++)
                {
                    var a = xf.Apply(pts[i]);
                    var b = xf.Apply(pts[i + 1]);
                    if (GeometryMath2D.Distance(a, b) > 1e-5)
                        segs.Add(new SpatialSegment2D { A = a, B = b });
                }
                if (closed && n >= 3)
                {
                    var a = xf.Apply(pts[n - 1]);
                    var b = xf.Apply(pts[0]);
                    if (GeometryMath2D.Distance(a, b) > 1e-5)
                        segs.Add(new SpatialSegment2D { A = a, B = b });
                }
            }

            if (ent is Line ln)
            {
                var a = xf.Apply(ln.StartPoint.X, ln.StartPoint.Y);
                var b = xf.Apply(ln.EndPoint.X, ln.EndPoint.Y);
                if (GeometryMath2D.Distance(a, b) > 1e-5)
                    segs.Add(new SpatialSegment2D { A = a, B = b });
            }
            else if (ent is LwPolyline lwp)
            {
                AddPolylinePts(Path(lwp, lwp.IsClosed), false);
            }
            else if (ent is Polyline2D p2 && p2.Vertices != null)
            {
                AddPolylinePts(Path(p2, p2.IsClosed), false);
            }
            else if (ent is Polyline3D p3 && p3.Vertices != null)
            {
                AddPolylinePts(p3.Vertices.Select(v => new XY(v.Location.X, v.Location.Y)).ToList(), p3.IsClosed);
            }
            else if (ent is Arc arc)
            {
                AddPolylinePts(GeometryMath2D.SampleArc(new XY(arc.Center.X, arc.Center.Y), arc.Radius, arc.StartAngle, arc.EndAngle, true, PerTurn(arc.Radius, 20)), false);
            }
            else if (ent is Circle cir)
            {
                AddPolylinePts(GeometryMath2D.SampleArc(new XY(cir.Center.X, cir.Center.Y), cir.Radius, 0, 2 * Math.PI, true, PerTurn(cir.Radius, 24)), true);
            }
            else if (ent is Ellipse el)
            {
                AddPolylinePts(GeometryMath2D.SampleEllipse(el, 24), el.IsFullEllipse);
            }
            else if (ent is Spline spl)
            {
                AddPolylinePts(GeometryMath2D.SampleSpline(spl, 24), spl.IsClosed);
            }

            return segs;
        }

        public static JObject QuerySpatial(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "").Trim();
            bool expandBlocks = req.Value<bool?>("expand_blocks") ?? true;
            int maxResults = Math.Max(10, Math.Min(1000, req.Value<int?>("max_results") ?? 200));

            var layerFilters = ParseStringSet(req["layers"] ?? req["layer"]);
            var typeFilters = ParseStringSet(req["types"] ?? req["type"]);
            string blockFilter = (req.Value<string>("block_name") ?? "").Trim();
            string textFilter = (req.Value<string>("query_text") ?? "").Trim();

            var warnings = new List<string>();
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            var doc = DwgHelpers.LoadDocument(path, warnings);
            var lay = ResolveLayout(doc, layoutName);
            IEnumerable<RTreeEntry<SpatialItem>> rawHits;
            string queryMode;
            XY? refCenter = null;
            double searchRadius = double.PositiveInfinity;
            int nearestWindow = 0;
            double Radius()
            {
                double r = PrimitiveBuilder.ToDouble(req["radius"], double.NaN);
                if (!(r >= 0) || double.IsInfinity(r))
                    throw new ArgumentException("radius должен быть конечным неотрицательным числом.");
                return r;
            }

            Box2D window = Box2D.Empty;
            if (req["bbox"] is JArray bb && bb.Count >= 4)
            {
                double x1 = PrimitiveBuilder.ToDouble(bb[0]), y1 = PrimitiveBuilder.ToDouble(bb[1]);
                double x2 = PrimitiveBuilder.ToDouble(bb[2]), y2 = PrimitiveBuilder.ToDouble(bb[3]);
                window = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
            }
            else if (req["center"] != null && req["radius"] != null)
            {
                var c = PrimitiveBuilder.ParseXY(req["center"]);
                double r = Radius();
                refCenter = c;
                searchRadius = r;
                window = new Box2D(c.X - r, c.Y - r, c.X + r, c.Y + r);
            }
            bool cacheHit = false;
            string docSha = SnapQueryService.ComputeFileSha256Hex(path);
            bool canCache = !window.IsValid && req["xref_map"] == null && req["xref_search_dirs"] == null && !string.IsNullOrEmpty(docSha);
            string cacheKey = canCache
                ? (docSha + "|" + lay.Name + "|" + (expandBlocks ? "1" : "0") + "|1|0")
                : "";
            RTree2D<SpatialItem> tree = null;
            List<SpatialItem> allItems = null;
            if (canCache)
            {
                List<string> cachedWarnings;
                if (TryGetCachedIndex(cacheKey, out tree, out allItems, out cachedWarnings))
                {
                    cacheHit = true;
                    if (cachedWarnings != null && cachedWarnings.Count > 0)
                        warnings.AddRange(cachedWarnings);
                }
            }
            if (tree == null)
            {
                tree = BuildIndex(lay, expandBlocks, extractSegments: false, out allItems,
                    arrayWindow: window, warnings: warnings);
                if (canCache)
                    PutCachedIndex(cacheKey, tree, allItems, warnings);
            }
            if (refCenter.HasValue)
            {
                rawHits = tree.QueryRadius(refCenter.Value.X, refCenter.Value.Y, searchRadius);
                queryMode = "radius";
            }
            else if (window.IsValid)
            {
                rawHits = tree.Query(window);
                queryMode = "bbox";
            }
            else if (!string.IsNullOrWhiteSpace(req.Value<string>("around_handle") ?? req.Value<string>("handle")))
            {
                string hStr = (req.Value<string>("around_handle") ?? req.Value<string>("handle")).Trim();
                if (!DwgHelpers.TryParseHandle(hStr, out ulong hVal))
                    throw new ArgumentException($"Некорректный handle: '{hStr}'.");

                var anchors = allItems.Where(it => it.EntityHandle == hVal && string.IsNullOrEmpty(it.XrefName)).Take(2).ToList();
                if (anchors.Count == 0)
                    anchors = allItems.Where(it => it.EntityHandle == hVal).Take(2).ToList();
                if (anchors.Count > 1)
                    throw new ArgumentException($"Неоднозначный handle '{hStr}': несколько вхождений. Уточните область через bbox или center и radius.");
                var anchorItem = anchors.FirstOrDefault() ?? allItems.FirstOrDefault(it => it.RootHandle == hVal);
                if (anchorItem == null)
                    throw new ArgumentException($"Объект с handle '{hStr}' не найден на листе '{lay.Name}'.");

                refCenter = anchorItem.WorldBounds.Center;
                if (req["radius"] != null)
                {
                    double r = Radius();
                    searchRadius = r;
                    rawHits = tree.QueryRadius(refCenter.Value.X, refCenter.Value.Y, r);
                    queryMode = "around_handle_radius";
                }
                else
                {
                    // A nearer bounding box may belong to a more distant curve or the wrong layer.
                    nearestWindow = maxResults + 10;
                    rawHits = tree.InDistanceOrder(refCenter.Value.X, refCenter.Value.Y);
                    queryMode = "around_handle_nearest";
                }
            }
            else if (req["axes"] is JArray axArr && axArr.Count >= 2)
            {
                var wanted = new HashSet<string>(axArr.Select(a => (a?.ToString() ?? "").Trim()), StringComparer.OrdinalIgnoreCase);
                var axBox = Box2D.Empty;
                foreach (var it in allItems)
                {
                    if (!string.IsNullOrEmpty(it.TextValue) &&
                        (wanted.Contains(it.TextValue.Trim()) ||
                         wanted.Any(w => it.TextValue.Equals($"AXIS={w}", StringComparison.OrdinalIgnoreCase))))
                    {
                        axBox.Include(it.WorldBounds);
                    }
                }
                if (!axBox.IsValid)
                    throw new ArgumentException("Не удалось найти указанные координационные оси на листе.");
                rawHits = tree.Query(axBox);
                queryMode = "axes";
            }
            else
            {
                rawHits = allItems.Select(it => new RTreeEntry<SpatialItem>(it.WorldBounds, it)).ToList();
                queryMode = "all_filtered";
            }

            // Apply attribute filters
            var filtered = new List<(SpatialItem item, double dist)>();
            var order = Comparer<(SpatialItem item, double dist)>.Create((a, b) =>
            {
                int cmp = a.dist.CompareTo(b.dist);
                if (cmp == 0) cmp = a.item.RootHandle.CompareTo(b.item.RootHandle);
                if (cmp == 0) cmp = a.item.EntityHandle.CompareTo(b.item.EntityHandle);
                return cmp == 0 ? string.CompareOrdinal(a.item.InsertPath, b.item.InsertPath) : cmp;
            });
            foreach (var h in rawHits)
            {
                if (nearestWindow > 0 && filtered.Count == nearestWindow &&
                    Math.Sqrt(h.Bounds.DistanceSquaredTo(refCenter.Value.X, refCenter.Value.Y)) > filtered[nearestWindow - 1].dist)
                    break;
                var it = h.Value;
                if (queryMode == "bbox" && it.VisiblePieces != null &&
                    !it.VisiblePieces.Any(piece => piece.IntersectsRectangle(window))) continue;
                if (layerFilters.Count > 0 && !layerFilters.Any(lf => it.LayerName.IndexOf(lf, StringComparison.OrdinalIgnoreCase) >= 0))
                    continue;
                if (typeFilters.Count > 0 && !typeFilters.Any(tf => it.EntityType.Equals(tf, StringComparison.OrdinalIgnoreCase)))
                    continue;
                if (!string.IsNullOrEmpty(blockFilter) && it.BlockPath.IndexOf(blockFilter, StringComparison.OrdinalIgnoreCase) < 0)
                    continue;
                if (!string.IsNullOrEmpty(textFilter) && it.TextValue.IndexOf(textFilter, StringComparison.OrdinalIgnoreCase) < 0)
                    continue;

                double dist = 0;
                if (refCenter.HasValue)
                {
                    var point = refCenter.Value;
                    if (!CurveProjection2D.TryDistance(it, point, out dist))
                        dist = Math.Sqrt(it.WorldBounds.DistanceSquaredTo(point.X, point.Y));
                    if (dist > searchRadius) continue;
                }
                if (nearestWindow == 0)
                    filtered.Add((it, dist));
                else
                {
                    int at = filtered.BinarySearch((it, dist), order);
                    if (at < 0) at = ~at;
                    if (at >= nearestWindow) continue;
                    filtered.Insert(at, (it, dist));
                    if (filtered.Count > nearestWindow) filtered.RemoveAt(nearestWindow);
                }
            }

            if (refCenter.HasValue && nearestWindow == 0)
                filtered.Sort(order);

            var byLayer = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var byType = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            foreach (var (it, _) in filtered)
            {
                byLayer[it.LayerName] = byLayer.TryGetValue(it.LayerName, out int lc) ? lc + 1 : 1;
                byType[it.EntityType] = byType.TryGetValue(it.EntityType, out int tc) ? tc + 1 : 1;
            }

            var outItems = new JArray();
            if (filtered.Take(maxResults).Any(hit => hit.item.Entity is Circle && !hit.item.WorldTransform.PreservesCircles))
                warnings.Add("После преобразования блока окружность или дуга стала эллиптической. Поле radius содержит среднее геометрическое полуосей для совместимости.");
            if (filtered.Any(hit => hit.item.VisiblePieces != null))
                warnings.Add("XCLIP: bbox и расстояние учитывают видимые участки. Геометрические параметры относятся к исходным объектам в мировых координатах.");
            foreach (var (it, dist) in filtered.Take(maxResults))
            {
                var jo = new JObject
                {
                    ["handle"] = DwgHelpers.FormatHandle(it.EntityHandle),
                    ["root_handle"] = DwgHelpers.FormatHandle(it.RootHandle),
                    ["type"] = it.EntityType,
                    ["layer"] = it.LayerName,
                    ["center"] = new JArray(Math.Round(it.WorldBounds.Center.X, 2), Math.Round(it.WorldBounds.Center.Y, 2)),
                    ["bbox"] = new JArray(
                        Math.Round(it.WorldBounds.MinX, 2), Math.Round(it.WorldBounds.MinY, 2),
                        Math.Round(it.WorldBounds.MaxX, 2), Math.Round(it.WorldBounds.MaxY, 2))
                };
                // Keep legacy world coordinates and the scalar radius for existing clients.
                if (it.Entity is Line lnEnt)
                {
                    var wp1 = it.WorldTransform.Apply(lnEnt.StartPoint.X, lnEnt.StartPoint.Y);
                    var wp2 = it.WorldTransform.Apply(lnEnt.EndPoint.X, lnEnt.EndPoint.Y);
                    double dx = wp2.X - wp1.X, dy = wp2.Y - wp1.Y;
                    double len = Math.Sqrt(dx * dx + dy * dy);
                    double ang = Math.Atan2(dy, dx) * (180.0 / Math.PI);
                    if (ang < 0) ang += 180.0;
                    if (ang >= 180.0) ang -= 180.0;
                    jo["p1"] = new JArray(Math.Round(wp1.X, 3), Math.Round(wp1.Y, 3));
                    jo["p2"] = new JArray(Math.Round(wp2.X, 3), Math.Round(wp2.Y, 3));
                    jo["length"] = Math.Round(len, 3);
                    jo["angle_deg"] = Math.Round(ang, 1);
                }
                else if (it.Entity is Circle cirEnt)
                {
                    var wc = it.WorldTransform.Apply(cirEnt.Center.X, cirEnt.Center.Y);
                    jo["center"] = new JArray(Math.Round(wc.X, 3), Math.Round(wc.Y, 3));
                    jo["radius"] = Math.Round(cirEnt.Radius * it.WorldTransform.ScaleApprox, 3);
                }
                else if (it.Entity is LwPolyline plEnt && plEnt.Vertices != null && plEnt.Vertices.Count >= 2 && plEnt.Vertices.Count <= 24)
                {
                    jo["closed"] = plEnt.IsClosed;
                    var vArr = new JArray();
                    foreach (var v in plEnt.Vertices)
                    {
                        var wp = it.WorldTransform.Apply(v.Location.X, v.Location.Y);
                        vArr.Add(new JArray(Math.Round(wp.X, 3), Math.Round(wp.Y, 3)));
                    }
                    jo["vertices"] = vArr;
                }
                if (!string.IsNullOrEmpty(it.XrefName)) jo["xref"] = it.XrefName;
                if (!string.IsNullOrEmpty(it.BlockPath)) jo["block_path"] = it.BlockPath;
                if (!string.IsNullOrEmpty(it.InsertPath)) jo["insert_path"] = SnapQueryService.ParseInsertPathArray(it.InsertPath);
                if (!string.IsNullOrEmpty(it.TextValue)) jo["text"] = it.TextValue;
                if (refCenter.HasValue) jo["distance"] = Math.Round(dist, 2);
                VisibleCurve2D[] ellipticPieces = it.HasEllipticPieces
                    ? it.VisiblePieces
                    : ((it.Entity is Circle && !it.WorldTransform.PreservesCircles)
                        ? VisibleCurve2D.Extract(it.Entity, it.WorldTransform)
                        : null);
                if (ellipticPieces != null && ellipticPieces.Length > 0)
                {
                    var ivArr = new JArray();
                    for (int pi = 0; pi < ellipticPieces.Length; pi++)
                    {
                        var vp = ellipticPieces[pi];
                        if (!vp.Frame.HasValue) continue;
                        var f = vp.ArcFrame;
                        double det = f.M11 * f.M22 - f.M12 * f.M21;
                        int seg = (it.SourceSegments != null && pi < it.SourceSegments.Length) ? it.SourceSegments[pi] : pi;
                        ivArr.Add(new JObject
                        {
                            ["center"] = new JArray(Math.Round(f.Dx, 9), Math.Round(f.Dy, 9)),
                            ["axis_u"] = new JArray(Math.Round(f.M11, 9), Math.Round(f.M21, 9)),
                            ["axis_v"] = new JArray(Math.Round(f.M12, 9), Math.Round(f.M22, 9)),
                            ["start_angle"] = Math.Round(vp.Start, 9),
                            ["sweep_angle"] = Math.Round(vp.Sweep, 9),
                            ["determinant_sign"] = det < 0 ? -1 : (det > 0 ? 1 : 0),
                            ["segment"] = seg,
                            ["insert_path"] = SnapQueryService.ParseInsertPathArray(it.InsertPath)
                        });
                    }
                    if (ivArr.Count > 0)
                        jo["visible_elliptic_intervals"] = ivArr;
                }
                outItems.Add(jo);
            }

            // Automatically detect implicit / rotated / dashed-line rectangles formed by collinear LINE segments
            // (e.g. Russian heat-network chambers drawn as 15-30 separate dashed LINE segments with gaps!)
            Box2D? contourQueryBox = null;
            if (req["bbox"] is JArray qbb && qbb.Count >= 4)
            {
                double qx1 = PrimitiveBuilder.ToDouble(qbb[0]), qy1 = PrimitiveBuilder.ToDouble(qbb[1]);
                double qx2 = PrimitiveBuilder.ToDouble(qbb[2]), qy2 = PrimitiveBuilder.ToDouble(qbb[3]);
                contourQueryBox = new Box2D(Math.Min(qx1, qx2), Math.Min(qy1, qy2), Math.Max(qx1, qx2), Math.Max(qy1, qy2));
            }
            var detectedContours = DetectImplicitRectanglesFromLines(filtered, contourQueryBox);
            var zoneProfile = BuildZoneProfile(filtered);

            var layerSummary = new JObject();
            foreach (var kv in byLayer.OrderByDescending(k => k.Value)) layerSummary[kv.Key] = kv.Value;
            var typeSummary = new JObject();
            foreach (var kv in byType.OrderByDescending(k => k.Value)) typeSummary[kv.Key] = kv.Value;

            var resultObj = new JObject
            {
                ["engine"] = "AiDwgCore RTree2D Spatial Engine",
                ["document_sha256"] = docSha,
                ["spatial_cache_hit"] = cacheHit,
                ["layout"] = lay.Name,
                ["query_mode"] = queryMode,
                ["indexed_total"] = allItems.Count,
                ["matched_count"] = filtered.Count,
                ["returned_count"] = outItems.Count,
                ["summary_by_layer"] = layerSummary,
                ["summary_by_type"] = typeSummary,
                ["items"] = outItems,
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            if (detectedContours.Count > 0)
            {
                resultObj["detected_contours"] = detectedContours;
            }
            if (zoneProfile != null)
            {
                resultObj["zone_profile"] = zoneProfile;
            }
            return resultObj;
            }
        }

        internal static LayoutSlice ResolveLayout(CadDocument doc, string layoutName)
        {
            var layouts = DwgHelpers.GetLayouts(doc);
            if (!string.IsNullOrWhiteSpace(layoutName))
            {
                var exact = layouts.FirstOrDefault(l => l.Name.Equals(layoutName.Trim(), StringComparison.OrdinalIgnoreCase));
                if (exact != null) return exact;
            }
            return layouts.FirstOrDefault(l => !l.IsPaperSpace) ?? layouts.First();
        }

        internal static HashSet<string> ParseStringSet(JToken tok)
        {
            var set = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (tok == null || tok.Type == JTokenType.Null) return set;
            if (tok is JArray arr)
            {
                foreach (var v in arr)
                {
                    string s = (v?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(s)) set.Add(s);
                }
            }
            else
            {
                string s = tok.ToString().Trim();
                if (!string.IsNullOrEmpty(s))
                {
                    foreach (var part in s.Split(new[] { ',', ';' }, StringSplitOptions.RemoveEmptyEntries))
                    {
                        string p = part.Trim();
                        if (!string.IsNullOrEmpty(p)) set.Add(p);
                    }
                }
            }
            return set;
        }

        internal static string NormalizeEntityType(Entity ent)
        {
            if (ent is Line) return "LINE";
            if (ent is LwPolyline) return "LWPOLYLINE";
            if (ent is Polyline2D) return "POLYLINE2D";
            if (ent is Polyline3D) return "POLYLINE3D";
            if (ent is Arc) return "ARC";
            if (ent is Circle) return "CIRCLE";
            if (ent is Ellipse) return "ELLIPSE";
            if (ent is Spline) return "SPLINE";
            if (ent is Hatch) return "HATCH";
            if (ent is TextEntity) return "TEXT";
            if (ent is MText) return "MTEXT";
            if (ent is MultiLeader) return "MLEADER";
            if (ent is Leader) return "LEADER";
            if (ent is Dimension) return "DIMENSION";
            if (ent is TableEntity) return "TABLE";
            if (ent is Insert) return "INSERT";
            if (ent is Solid) return "SOLID";
            if (ent is CadWipeoutBase) return "WIPEOUT";
            return (ent.ObjectName ?? ent.GetType().Name).ToUpperInvariant();
        }

        internal static string ExtractTextValue(Entity ent)
        {
            if (ent is TextEntity te) return (te.Value ?? "").Trim();
            if (ent is MText mt) return DwgHelpers.GetMTextPlain(mt);
            if (ent is MultiLeader ml) return DwgHelpers.CleanMText(ml.ContextData?.TextLabel ?? "");
            if (ent is Dimension dim) return string.IsNullOrWhiteSpace(dim.Text) ? Math.Round(dim.Measurement, 1).ToString() : DwgHelpers.CleanMText(dim.Text);
            return "";
        }

        private sealed class RawLineSeg2D
        {
            public XY A;
            public XY B;
            public XY Dir;      // unit direction in [0, pi)
            public XY Norm;     // (-Dir.Y, Dir.X)
            public double AngleRad;
            public double NormPos;
            public double T0;
            public double T1;
            public double Len;
            public string Handle;
            public string Layer;
        }

        private sealed class CollinearSide
        {
            public XY Dir;
            public XY Norm;
            public double AngleRad;
            public double NormPos;
            public double TMin;
            public double TMax;
            public double CoveredLen;
            public List<RawLineSeg2D> Segs = new List<RawLineSeg2D>();
            public string DominantLayer;
        }

        /// <summary>
        /// Reconstructs rotated or axis-aligned rectangles formed by 4 solid OR dashed/segmented LINE sides
        /// (e.g. CAD chambers drawn as 15-30 separate collinear dash segments with gaps between them).
        /// </summary>
        internal static JArray DetectImplicitRectanglesFromLines(
            List<(SpatialItem item, double dist)> filtered,
            Box2D? queryBox)
        {
            var outArr = new JArray();
            if (filtered == null || filtered.Count < 4) return outArr;

            var segs = new List<RawLineSeg2D>();
            var allSegBox = Box2D.Empty;

            void AddRawSeg(XY a, XY b, string handle, string layer)
            {
                double dx = b.X - a.X, dy = b.Y - a.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-4) return;
                double ux = dx / len, uy = dy / len;
                if (uy < -1e-9 || (Math.Abs(uy) <= 1e-9 && ux < 0))
                {
                    ux = -ux;
                    uy = -uy;
                }
                var dir = new XY(ux, uy);
                var norm = new XY(-uy, ux);
                double ang = Math.Atan2(uy, ux);
                if (ang < 0) ang += Math.PI;
                if (ang >= Math.PI) ang -= Math.PI;
                double tA = a.X * ux + a.Y * uy;
                double tB = b.X * ux + b.Y * uy;
                segs.Add(new RawLineSeg2D
                {
                    A = a,
                    B = b,
                    Dir = dir,
                    Norm = norm,
                    AngleRad = ang,
                    NormPos = 0.5 * ((a.X + b.X) * norm.X + (a.Y + b.Y) * norm.Y),
                    T0 = Math.Min(tA, tB),
                    T1 = Math.Max(tA, tB),
                    Len = len,
                    Handle = handle,
                    Layer = layer
                });
                allSegBox.Include(a);
                allSegBox.Include(b);
            }

            // Collect host-drawing LINEs (cap at 500 to guarantee <3ms even on dense queries)
            foreach (var (it, _) in filtered)
            {
                if (segs.Count >= 500) break;
                if (!string.IsNullOrEmpty(it.XrefName)) continue;
                if (it.Entity is Line ln)
                {
                    if (it.VisiblePieces != null)
                    {
                        foreach (var piece in it.VisiblePieces)
                        {
                            if (segs.Count >= 500) break;
                            AddRawSeg(piece.A, piece.B, DwgHelpers.FormatHandle(it.EntityHandle), it.LayerName ?? "0");
                        }
                        continue;
                    }
                    AddRawSeg(
                        it.WorldTransform.Apply(ln.StartPoint.X, ln.StartPoint.Y),
                        it.WorldTransform.Apply(ln.EndPoint.X, ln.EndPoint.Y),
                        DwgHelpers.FormatHandle(it.EntityHandle),
                        it.LayerName ?? "0");
                }
            }
            if (segs.Count < 4) return outArr;

            Box2D refBox = (queryBox.HasValue && queryBox.Value.IsValid) ? queryBox.Value : allSegBox;
            double refDiag = Math.Max(1.0, Math.Sqrt(refBox.Width * refBox.Width + refBox.Height * refBox.Height));
            double angTolRad = 3.0 * Math.PI / 180.0;
            double orthoTolRad = 4.0 * Math.PI / 180.0;
            double normTol = Math.Max(0.05, Math.Min(0.30, refDiag * 0.012));
            double maxDashGap = Math.Max(1.8, Math.Min(6.0, refDiag * 0.22));
            double minSide = Math.Max(0.20, refDiag * 0.02);

            double AngleDiffPi(double a, double b)
            {
                double d = Math.Abs(a - b);
                if (d > Math.PI * 0.5) d = Math.PI - d;
                return d;
            }

            // 1. Cluster collinear segments into infinite-line groups, then split along t by maxDashGap
            var lineGroups = new List<List<RawLineSeg2D>>();
            var groupDirs = new List<XY>();
            var groupNorms = new List<XY>();
            var groupAngles = new List<double>();
            var groupNormPos = new List<double>();

            foreach (var s in segs)
            {
                int bestG = -1;
                double bestErr = double.MaxValue;
                for (int gi = 0; gi < lineGroups.Count; gi++)
                {
                    if (AngleDiffPi(s.AngleRad, groupAngles[gi]) > angTolRad) continue;
                    var gn = groupNorms[gi];
                    double nA = s.A.X * gn.X + s.A.Y * gn.Y;
                    double nB = s.B.X * gn.X + s.B.Y * gn.Y;
                    double err = Math.Max(Math.Abs(nA - groupNormPos[gi]), Math.Abs(nB - groupNormPos[gi]));
                    if (err <= normTol && err < bestErr)
                    {
                        bestErr = err;
                        bestG = gi;
                    }
                }
                if (bestG >= 0)
                {
                    lineGroups[bestG].Add(s);
                }
                else
                {
                    lineGroups.Add(new List<RawLineSeg2D> { s });
                    groupDirs.Add(s.Dir);
                    groupNorms.Add(s.Norm);
                    groupAngles.Add(s.AngleRad);
                    groupNormPos.Add(s.NormPos);
                }
            }

            var sides = new List<CollinearSide>();
            for (int gi = 0; gi < lineGroups.Count; gi++)
            {
                var g = lineGroups[gi];
                // Compute length-weighted mean direction using doubled angle (pi-periodic!)
                double sumCos2 = 0, sumSin2 = 0;
                foreach (var s in g)
                {
                    sumCos2 += s.Len * Math.Cos(2.0 * s.AngleRad);
                    sumSin2 += s.Len * Math.Sin(2.0 * s.AngleRad);
                }
                double meanAng = 0.5 * Math.Atan2(sumSin2, sumCos2);
                if (meanAng < 0) meanAng += Math.PI;
                if (meanAng >= Math.PI) meanAng -= Math.PI;
                var dir = new XY(Math.Cos(meanAng), Math.Sin(meanAng));
                var norm = new XY(-dir.Y, dir.X);

                // Project all group segments onto (dir, norm) and sort by tStart
                var proj = new List<(RawLineSeg2D seg, double t0, double t1, double nMid)>(g.Count);
                foreach (var s in g)
                {
                    double ta = s.A.X * dir.X + s.A.Y * dir.Y;
                    double tb = s.B.X * dir.X + s.B.Y * dir.Y;
                    double nm = 0.5 * ((s.A.X + s.B.X) * norm.X + (s.A.Y + s.B.Y) * norm.Y);
                    proj.Add((s, Math.Min(ta, tb), Math.Max(ta, tb), nm));
                }
                proj.Sort((x, y) => x.t0.CompareTo(y.t0));

                // Split into connected / dashed collinear runs separated by gaps > maxDashGap
                int idx = 0;
                while (idx < proj.Count)
                {
                    var run = new List<(RawLineSeg2D seg, double t0, double t1, double nMid)> { proj[idx] };
                    double curEnd = proj[idx].t1;
                    idx++;
                    while (idx < proj.Count && proj[idx].t0 - curEnd <= maxDashGap)
                    {
                        run.Add(proj[idx]);
                        if (proj[idx].t1 > curEnd) curEnd = proj[idx].t1;
                        idx++;
                    }

                    double runTMin = run[0].t0;
                    double runTMax = curEnd;
                    if (runTMax - runTMin < minSide) continue;

                    double sumW = 0, sumN = 0, covered = 0;
                    double prevEnd = double.NegativeInfinity;
                    var layerVotes = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                    var cs = new CollinearSide
                    {
                        Dir = dir,
                        Norm = norm,
                        AngleRad = meanAng,
                        TMin = runTMin,
                        TMax = runTMax
                    };
                    foreach (var r in run)
                    {
                        cs.Segs.Add(r.seg);
                        sumW += r.seg.Len;
                        sumN += r.seg.Len * r.nMid;
                        double effStart = Math.Max(r.t0, prevEnd);
                        if (r.t1 > effStart) covered += (r.t1 - effStart);
                        if (r.t1 > prevEnd) prevEnd = r.t1;
                        layerVotes[r.seg.Layer] = layerVotes.TryGetValue(r.seg.Layer, out int lc) ? lc + 1 : 1;
                    }
                    cs.NormPos = sumW > 1e-6 ? (sumN / sumW) : run[0].nMid;
                    cs.CoveredLen = covered;
                    cs.DominantLayer = layerVotes.OrderByDescending(kv => kv.Value).First().Key;
                    sides.Add(cs);
                }
            }

            if (sides.Count < 4) return outArr;
            if (sides.Count > 70)
            {
                sides = sides.OrderByDescending(s => s.Segs.Count * 2.0 + s.CoveredLen).Take(70).ToList();
            }

            // Helper: evaluate coverage of a CollinearSide strictly along interval [u0, u1]
            (double coverRatio, double spanRatio, int matchedSegs, double overhangRatio) EvalSideInterval(
                CollinearSide side, double u0, double u1)
            {
                double lo = Math.Min(u0, u1);
                double hi = Math.Max(u0, u1);
                double sideLen = hi - lo;
                if (sideLen < 1e-4) return (0, 0, 0, 1);

                double endTol = Math.Max(0.45, Math.Min(1.5, sideLen * 0.16));
                double covered = 0.0;
                double firstT = double.PositiveInfinity, lastT = double.NegativeInfinity;
                double prevEnd = double.NegativeInfinity;
                int matched = 0;
                var ints = new List<(double a, double b)>();

                foreach (var s in side.Segs)
                {
                    double ta = s.A.X * side.Dir.X + s.A.Y * side.Dir.Y;
                    double tb = s.B.X * side.Dir.X + s.B.Y * side.Dir.Y;
                    double s0 = Math.Min(ta, tb), s1 = Math.Max(ta, tb);
                    double ca = Math.Max(s0, lo - endTol * 0.25);
                    double cb = Math.Min(s1, hi + endTol * 0.25);
                    if (cb - ca > 1e-3)
                    {
                        matched++;
                        ints.Add((Math.Max(s0, lo), Math.Min(s1, hi)));
                    }
                }
                if (matched == 0) return (0, 0, 0, 1);
                ints.Sort((x, y) => x.a.CompareTo(y.a));
                foreach (var iv in ints)
                {
                    if (iv.b <= iv.a) continue;
                    if (iv.a < firstT) firstT = iv.a;
                    if (iv.b > lastT) lastT = iv.b;
                    double st = Math.Max(iv.a, prevEnd);
                    if (iv.b > st) covered += (iv.b - st);
                    if (iv.b > prevEnd) prevEnd = iv.b;
                }
                double coverRatio = covered / sideLen;
                double spanRatio = (lastT >= firstT) ? ((lastT - firstT) / sideLen) : 0.0;
                // How much of this collinear side sticks outside [lo, hi]
                double totalSpan = Math.Max(sideLen, side.TMax - side.TMin);
                double overhang = Math.Max(0.0, (lo - side.TMin)) + Math.Max(0.0, (side.TMax - hi));
                double overhangRatio = overhang / Math.Max(1e-4, totalSpan);
                return (coverRatio, spanRatio, matched, overhangRatio);
            }

            bool IntersectInfiniteLines(CollinearSide a, CollinearSide b, out XY pt)
            {
                // a.Norm.X * x + a.Norm.Y * y = a.NormPos
                // b.Norm.X * x + b.Norm.Y * y = b.NormPos
                double det = a.Norm.X * b.Norm.Y - a.Norm.Y * b.Norm.X;
                if (Math.Abs(det) < 1e-6) { pt = XY.Zero; return false; }
                double x = (a.NormPos * b.Norm.Y - a.Norm.Y * b.NormPos) / det;
                double y = (a.Norm.X * b.NormPos - a.NormPos * b.Norm.X) / det;
                pt = new XY(x, y);
                return true;
            }

            // 2. Pair parallel sides (A1, A2) and orthogonal parallel sides (B1, B2)
            var candidates = new List<(double score, XY[] verts, double w, double h, double angDeg, double area, int segCount, string layer, List<string> handles, bool isDashed)>();

            for (int i = 0; i < sides.Count; i++)
            {
                for (int j = i + 1; j < sides.Count; j++)
                {
                    if (AngleDiffPi(sides[i].AngleRad, sides[j].AngleRad) > angTolRad) continue;
                    double sepA = Math.Abs(sides[i].NormPos - sides[j].NormPos);
                    if (sepA < minSide) continue;

                    // Collect orthogonal sides perpendicular to sides[i]
                    double targetOrtho = sides[i].AngleRad + Math.PI * 0.5;
                    if (targetOrtho >= Math.PI) targetOrtho -= Math.PI;
                    var ortho = new List<int>();
                    for (int k = 0; k < sides.Count; k++)
                    {
                        if (k == i || k == j) continue;
                        if (AngleDiffPi(sides[k].AngleRad, targetOrtho) <= orthoTolRad)
                            ortho.Add(k);
                    }
                    if (ortho.Count < 2) continue;

                    for (int oi = 0; oi < ortho.Count; oi++)
                    {
                        for (int oj = oi + 1; oj < ortho.Count; oj++)
                        {
                            var sA1 = sides[i];
                            var sA2 = sides[j];
                            var sB1 = sides[ortho[oi]];
                            var sB2 = sides[ortho[oj]];

                            double sepB = Math.Abs(sB1.NormPos - sB2.NormPos);
                            if (sepB < minSide) continue;
                            if (Math.Max(sepA, sepB) / Math.Max(1e-6, Math.Min(sepA, sepB)) > 15.0) continue;

                            if (!IntersectInfiniteLines(sA1, sB1, out XY p0)) continue;
                            if (!IntersectInfiniteLines(sA1, sB2, out XY p1)) continue;
                            if (!IntersectInfiniteLines(sA2, sB2, out XY p2)) continue;
                            if (!IntersectInfiniteLines(sA2, sB1, out XY p3)) continue;

                            var rBox = Box2D.Empty;
                            rBox.Include(p0); rBox.Include(p1); rBox.Include(p2); rBox.Include(p3);
                            if (queryBox.HasValue && queryBox.Value.IsValid && !rBox.Intersects(queryBox.Value))
                                continue;

                            // Evaluate all 4 sides strictly between their corner intersections
                            double a1u0 = p0.X * sA1.Dir.X + p0.Y * sA1.Dir.Y, a1u1 = p1.X * sA1.Dir.X + p1.Y * sA1.Dir.Y;
                            double a2u0 = p3.X * sA2.Dir.X + p3.Y * sA2.Dir.Y, a2u1 = p2.X * sA2.Dir.X + p2.Y * sA2.Dir.Y;
                            double b1u0 = p0.X * sB1.Dir.X + p0.Y * sB1.Dir.Y, b1u1 = p3.X * sB1.Dir.X + p3.Y * sB1.Dir.Y;
                            double b2u0 = p1.X * sB2.Dir.X + p1.Y * sB2.Dir.Y, b2u1 = p2.X * sB2.Dir.X + p2.Y * sB2.Dir.Y;

                            var ev1 = EvalSideInterval(sA1, a1u0, a1u1);
                            var ev2 = EvalSideInterval(sA2, a2u0, a2u1);
                            var ev3 = EvalSideInterval(sB1, b1u0, b1u1);
                            var ev4 = EvalSideInterval(sB2, b2u0, b2u1);

                            double minCov = Math.Min(Math.Min(ev1.coverRatio, ev2.coverRatio), Math.Min(ev3.coverRatio, ev4.coverRatio));
                            double minSpan = Math.Min(Math.Min(ev1.spanRatio, ev2.spanRatio), Math.Min(ev3.spanRatio, ev4.spanRatio));
                            if (minCov < 0.20 || minSpan < 0.45) continue;

                            double avgOverhang = 0.25 * (ev1.overhangRatio + ev2.overhangRatio + ev3.overhangRatio + ev4.overhangRatio);
                            if (avgOverhang > 0.65) continue; // Reject accidental crossings of huge unrelated pipes

                            double w = GeometryMath2D.Distance(p0, p1);
                            double h = GeometryMath2D.Distance(p1, p2);
                            double area = w * h;
                            if (area < 1e-3) continue;

                            // Prefer contours whose segments terminate cleanly at the corners and match queryBox scale
                            double qOverlapBonus = 0.0;
                            if (queryBox.HasValue && queryBox.Value.IsValid)
                            {
                                var qb = queryBox.Value;
                                bool centerInside = qb.Contains(rBox.Center.X, rBox.Center.Y);
                                double qArea = Math.Max(1e-6, qb.Width * qb.Height);
                                double areaFit = Math.Min(area, qArea) / Math.Max(area, qArea);
                                qOverlapBonus = (centerInside ? 30.0 : 0.0) + areaFit * 40.0;
                            }

                            int totalSegs = ev1.matchedSegs + ev2.matchedSegs + ev3.matchedSegs + ev4.matchedSegs;
                            bool isDashed = totalSegs >= 8 && minCov < 0.85;
                            double avgCov = 0.25 * (ev1.coverRatio + ev2.coverRatio + ev3.coverRatio + ev4.coverRatio);
                            double score = qOverlapBonus + avgCov * 25.0 + (1.0 - avgOverhang) * 35.0 + (isDashed ? 10.0 : 0.0);

                            // Collect handles belonging to the 4 sides within their corner spans
                            var hSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                            void AddSideHandles(CollinearSide sd, double u0, double u1)
                            {
                                double lo = Math.Min(u0, u1) - 0.5, hi = Math.Max(u0, u1) + 0.5;
                                foreach (var sg in sd.Segs)
                                {
                                    double tm = 0.5 * ((sg.A.X + sg.B.X) * sd.Dir.X + (sg.A.Y + sg.B.Y) * sd.Dir.Y);
                                    if (tm >= lo && tm <= hi) hSet.Add(sg.Handle);
                                }
                            }
                            AddSideHandles(sA1, a1u0, a1u1);
                            AddSideHandles(sA2, a2u0, a2u1);
                            AddSideHandles(sB1, b1u0, b1u1);
                            AddSideHandles(sB2, b2u0, b2u1);

                            // Orient vertices CCW consistently
                            double signedArea2 = (p1.X - p0.X) * (p2.Y - p0.Y) - (p1.Y - p0.Y) * (p2.X - p0.X);
                            var verts = signedArea2 >= 0 ? new[] { p0, p1, p2, p3 } : new[] { p0, p3, p2, p1 };
                            double angDeg = Math.Round(sA1.AngleRad * (180.0 / Math.PI), 1);

                            candidates.Add((score, verts, w, h, angDeg, area, totalSegs, sA1.DominantLayer, hSet.Take(40).ToList(), isDashed));
                        }
                    }
                }
            }

            // 3. Deduplicate and emit top 6 contours
            candidates.Sort((a, b) => b.score.CompareTo(a.score));
            var emittedCenters = new List<(XY c, double area)>();
            foreach (var c in candidates)
            {
                if (outArr.Count >= 6) break;
                var ctr = new XY(
                    0.25 * (c.verts[0].X + c.verts[1].X + c.verts[2].X + c.verts[3].X),
                    0.25 * (c.verts[0].Y + c.verts[1].Y + c.verts[2].Y + c.verts[3].Y));
                bool dup = emittedCenters.Any(ec =>
                    GeometryMath2D.Distance(ec.c, ctr) < Math.Max(0.2, Math.Sqrt(Math.Min(ec.area, c.area)) * 0.15) &&
                    Math.Abs(ec.area - c.area) / Math.Max(1e-4, Math.Max(ec.area, c.area)) < 0.18);
                if (dup) continue;
                emittedCenters.Add((ctr, c.area));

                var vArr = new JArray();
                foreach (var v in c.verts)
                    vArr.Add(new JArray(Math.Round(v.X, 3), Math.Round(v.Y, 3)));

                outArr.Add(new JObject
                {
                    ["kind"] = c.isDashed ? "dashed_rectangle" : "segmented_rectangle",
                    ["layer"] = c.layer,
                    ["vertices"] = vArr,
                    ["center"] = new JArray(Math.Round(ctr.X, 3), Math.Round(ctr.Y, 3)),
                    ["width"] = Math.Round(Math.Max(c.w, c.h), 3),
                    ["height"] = Math.Round(Math.Min(c.w, c.h), 3),
                    ["angle_deg"] = c.angDeg,
                    ["area"] = Math.Round(c.area, 3),
                    ["source_segments_count"] = c.segCount,
                    ["source_line_handles"] = new JArray(c.handles)
                });
            }

            return outArr;
        }

        private struct ZoneSegInfo
        {
            public XY A, B;
            public double Len;
            public double AngleDeg; // [0, 180)
            public string Layer;
            public string Handle;
        }

        /// <summary>
        /// Computes a compact universal geometric & visual profile of the queried zone:
        /// dominant line orientations (local coordinate basis), layer styles (color/linetype),
        /// and regular repeating patterns (parallel line series or block rows with consistent spacing).
        /// </summary>
        private static JObject BuildZoneProfile(List<(SpatialItem item, double dist)> filtered)
        {
            if (filtered == null || filtered.Count == 0) return null;

            var segs = new List<ZoneSegInfo>();
            var layerStyleStats = new Dictionary<string, (int count, bool isXref, Dictionary<string, int> colors, Dictionary<string, int> ltypes)>(StringComparer.OrdinalIgnoreCase);
            var blockGroups = new Dictionary<string, List<(XY pos, string layer, string handle)>>(StringComparer.OrdinalIgnoreCase);

            int maxInspect = Math.Min(filtered.Count, 800);
            for (int i = 0; i < maxInspect; i++)
            {
                var it = filtered[i].item;
                if (it?.Entity == null) continue;

                // 1. Layer style histogram
                string layKey = string.IsNullOrEmpty(it.LayerName) ? "0" : it.LayerName;
                if (!layerStyleStats.TryGetValue(layKey, out var lst))
                {
                    lst = (0, !string.IsNullOrEmpty(it.XrefName),
                        new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase),
                        new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase));
                }
                lst.count++;
                var rgb = DwgRenderer.ResolveEntityColor(it.Entity, it.Entity.Layer, null);
                string hex = $"#{rgb.R:X2}{rgb.G:X2}{rgb.B:X2}";
                lst.colors[hex] = lst.colors.TryGetValue(hex, out int cc) ? cc + 1 : 1;
                string lt = it.Entity.LineType?.Name;
                if (string.IsNullOrEmpty(lt) || lt.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                    lt = it.Entity.Layer?.LineType?.Name ?? "Continuous";
                lst.ltypes[lt] = lst.ltypes.TryGetValue(lt, out int ltc) ? ltc + 1 : 1;
                layerStyleStats[layKey] = lst;

                // 2. Collect line / polyline segments (capped for speed)
                if (segs.Count < 1600)
                {
                    string hStr = DwgHelpers.FormatHandle(it.EntityHandle);
                    void AddSeg(XY wa, XY wb)
                    {
                        double dx = wb.X - wa.X, dy = wb.Y - wa.Y;
                        double len = Math.Sqrt(dx * dx + dy * dy);
                        if (len < 1e-4) return;
                        double ang = Math.Atan2(dy, dx) * (180.0 / Math.PI);
                        while (ang < 0) ang += 180.0;
                        while (ang >= 180.0) ang -= 180.0;
                        segs.Add(new ZoneSegInfo { A = wa, B = wb, Len = len, AngleDeg = ang, Layer = layKey, Handle = hStr });
                    }

                    if (it.VisiblePieces != null)
                    {
                        foreach (var piece in it.VisiblePieces)
                        {
                            if (segs.Count >= 1600) break;
                            if (!it.SampledClip && !piece.IsArc) AddSeg(piece.A, piece.B);
                        }
                    }
                    else if (it.Entity is Line ln)
                    {
                        AddSeg(it.WorldTransform.Apply(ln.StartPoint.X, ln.StartPoint.Y),
                               it.WorldTransform.Apply(ln.EndPoint.X, ln.EndPoint.Y));
                    }
                    else if (it.Entity is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2 && lwp.Vertices.Count <= 40)
                    {
                        int vc = lwp.Vertices.Count;
                        int ec = lwp.IsClosed ? vc : vc - 1;
                        for (int k = 0; k < ec; k++)
                        {
                            var a = lwp.Vertices[k].Location;
                            var b = lwp.Vertices[(k + 1) % vc].Location;
                            AddSeg(it.WorldTransform.Apply(a.X, a.Y), it.WorldTransform.Apply(b.X, b.Y));
                        }
                    }
                    else if (it.Entity is Polyline2D p2 && p2.Vertices != null && p2.Vertices.Count >= 2 && p2.Vertices.Count <= 40)
                    {
                        int vc = p2.Vertices.Count;
                        int ec = p2.IsClosed ? vc : vc - 1;
                        for (int k = 0; k < ec; k++)
                        {
                            var a = p2.Vertices[k].Location;
                            var b = p2.Vertices[(k + 1) % vc].Location;
                            AddSeg(it.WorldTransform.Apply(a.X, a.Y), it.WorldTransform.Apply(b.X, b.Y));
                        }
                    }
                }

                // 3. Collect INSERT instances for block-row pattern detection
                if (it.Entity is Insert ins && !(it.Entity is TableEntity) && string.IsNullOrEmpty(it.XrefName))
                {
                    string bn = ins.Block?.Name ?? "";
                    if (!string.IsNullOrEmpty(bn) && !bn.StartsWith("*", StringComparison.Ordinal))
                    {
                        if (!blockGroups.TryGetValue(bn, out var bg))
                        {
                            bg = new List<(XY, string, string)>();
                            blockGroups[bn] = bg;
                        }
                        if (bg.Count < 120)
                        {
                            var wp = it.WorldTransform.Apply(ins.InsertPoint.X, ins.InsertPoint.Y);
                            bg.Add((wp, layKey, DwgHelpers.FormatHandle(it.EntityHandle)));
                        }
                    }
                }
            }

            // A) Dominant orientation histogram (weighted by segment length, 1-degree bins, circular smoothing)
            var domAngles = new JArray();
            if (segs.Count >= 2)
            {
                var bins = new double[180];
                double totalLen = 0.0;
                foreach (var s in segs)
                {
                    int b = (int)Math.Floor(s.AngleDeg) % 180;
                    if (b < 0) b += 180;
                    bins[b] += s.Len;
                    totalLen += s.Len;
                }

                double AngleDiff180(double a, double b)
                {
                    double d = Math.Abs(a - b) % 180.0;
                    return d > 90.0 ? 180.0 - d : d;
                }

                var pickedPeaks = new List<double>();
                for (int pass = 0; pass < 2 && totalLen > 1e-6; pass++)
                {
                    int bestBin = -1;
                    double bestWin = 0.0;
                    for (int b = 0; b < 180; b++)
                    {
                        if (pickedPeaks.Any(p => AngleDiff180(b + 0.5, p) < 15.0)) continue;
                        double win = 0.0;
                        for (int off = -2; off <= 2; off++)
                            win += bins[(b + off + 180) % 180];
                        if (win > bestWin)
                        {
                            bestWin = win;
                            bestBin = b;
                        }
                    }
                    if (bestBin < 0 || bestWin / totalLen < (pass == 0 ? 0.12 : 0.08)) break;

                    // Circular weighted average angle in ±3 deg around bestBin (double-angle trick for mod 180)
                    double sumCos = 0.0, sumSin = 0.0, matchedLen = 0.0;
                    int matchedCnt = 0;
                    foreach (var s in segs)
                    {
                        if (AngleDiff180(s.AngleDeg, bestBin + 0.5) <= 3.5)
                        {
                            double rad2 = s.AngleDeg * (Math.PI / 90.0);
                            sumCos += s.Len * Math.Cos(rad2);
                            sumSin += s.Len * Math.Sin(rad2);
                            matchedLen += s.Len;
                            matchedCnt++;
                        }
                    }
                    if (matchedCnt == 0) break;
                    double exactDeg = Math.Atan2(sumSin, sumCos) * (90.0 / Math.PI);
                    while (exactDeg < 0) exactDeg += 180.0;
                    while (exactDeg >= 180.0) exactDeg -= 180.0;
                    pickedPeaks.Add(exactDeg);

                    domAngles.Add(new JObject
                    {
                        ["angle_deg"] = Math.Round(exactDeg, 1),
                        ["length_share_pct"] = Math.Round(matchedLen * 100.0 / totalLen, 1),
                        ["segment_count"] = matchedCnt
                    });
                }
            }

            // B) Top layer styles
            var layersStyleArr = new JArray();
            foreach (var kv in layerStyleStats.OrderByDescending(k => k.Value.count).Take(8))
            {
                string topColor = kv.Value.colors.OrderByDescending(c => c.Value).Select(c => c.Key).FirstOrDefault() ?? "#000000";
                string topLt = kv.Value.ltypes.OrderByDescending(l => l.Value).Select(l => l.Key).FirstOrDefault() ?? "Continuous";
                var lo = new JObject
                {
                    ["layer"] = kv.Key,
                    ["count"] = kv.Value.count,
                    ["color"] = topColor,
                    ["linetype"] = topLt
                };
                if (kv.Value.isXref) lo["is_xref"] = true;
                layersStyleArr.Add(lo);
            }

            // C) Regular repeating patterns (parallel line series + block rows)
            var patterns = new List<(int count, JObject obj)>();

            // C1: Parallel line series with consistent perpendicular spacing
            var lineBuckets = new Dictionary<string, List<ZoneSegInfo>>(StringComparer.OrdinalIgnoreCase);
            foreach (var s in segs)
            {
                if (s.Len < 1e-3) continue;
                int angBucket = ((int)Math.Round(s.AngleDeg / 3.0)) % 60; // 3-degree bucket
                string bk = s.Layer + "|" + angBucket;
                if (!lineBuckets.TryGetValue(bk, out var list))
                {
                    list = new List<ZoneSegInfo>();
                    lineBuckets[bk] = list;
                }
                if (list.Count < 120) list.Add(s);
            }
            foreach (var kv in lineBuckets)
            {
                var grp = kv.Value;
                if (grp.Count < 3) continue;

                // Representative length cluster (pick median-ish length so boundary frames don't drown ticks/steps)
                var lenSorted = grp.Select(g => g.Len).OrderBy(x => x).ToList();
                double refLen = lenSorted[lenSorted.Count / 2];
                var sameLen = grp.Where(g => g.Len >= refLen * 0.72 && g.Len <= refLen * 1.32).ToList();
                if (sameLen.Count < 3) continue;

                double meanRad = sameLen[0].AngleDeg * (Math.PI / 180.0);
                double ux = Math.Cos(meanRad), uy = Math.Sin(meanRad);
                double nx = -uy, ny = ux;

                // Project each segment onto longitudinal axis (u) and perpendicular axis (v)
                var proj = sameLen.Select(s =>
                {
                    double u0 = s.A.X * ux + s.A.Y * uy;
                    double u1 = s.B.X * ux + s.B.Y * uy;
                    double v = 0.5 * ((s.A.X + s.B.X) * nx + (s.A.Y + s.B.Y) * ny);
                    return (seg: s, uMin: Math.Min(u0, u1), uMax: Math.Max(u0, u1), v: v);
                }).OrderBy(p => p.v).ToList();

                // Deduplicate collinear/nearly-coincident lines and check longitudinal overlap
                var series = new List<(ZoneSegInfo seg, double uMin, double uMax, double v)>();
                double refU = proj[proj.Count / 2].uMin;
                double refUMax = proj[proj.Count / 2].uMax;
                foreach (var p in proj)
                {
                    double ov = Math.Min(p.uMax, refUMax) - Math.Max(p.uMin, refU);
                    if (ov < refLen * 0.4) continue;
                    if (series.Count > 0 && Math.Abs(p.v - series[series.Count - 1].v) < Math.Max(1e-3, refLen * 0.015))
                        continue;
                    series.Add(p);
                }
                if (series.Count < 3) continue;

                var gaps = new List<double>();
                for (int k = 1; k < series.Count; k++)
                {
                    double g = series[k].v - series[k - 1].v;
                    if (g > 1e-3) gaps.Add(g);
                }
                if (gaps.Count < 2) continue;

                // Find modal spacing within ±12% tolerance
                double bestStep = 0.0;
                int bestStepHits = 0;
                for (int a = 0; a < gaps.Count; a++)
                {
                    double cand = gaps[a];
                    int hits = 0;
                    double sum = 0.0;
                    for (int b = 0; b < gaps.Count; b++)
                    {
                        if (Math.Abs(gaps[b] - cand) <= cand * 0.12)
                        {
                            hits++;
                            sum += gaps[b];
                        }
                    }
                    if (hits > bestStepHits)
                    {
                        bestStepHits = hits;
                        bestStep = sum / hits;
                    }
                }
                if (bestStepHits >= 2 && bestStep > 1e-3)
                {
                    int members = bestStepHits + 1;
                    patterns.Add((members, new JObject
                    {
                        ["kind"] = "parallel_lines",
                        ["layer"] = sameLen[0].Layer,
                        ["count"] = members,
                        ["angle_deg"] = Math.Round(sameLen[0].AngleDeg, 1),
                        ["spacing"] = Math.Round(bestStep, 3),
                        ["avg_length"] = Math.Round(sameLen.Average(x => x.Len), 3),
                        ["sample_handles"] = new JArray(series.Select(x => x.seg.Handle).Distinct().Take(6))
                    }));
                }
            }

            // C2: Regular rows of identical INSERT blocks
            foreach (var kv in blockGroups)
            {
                var pts = kv.Value;
                if (pts.Count < 3) continue;
                var nnVecs = new List<(double dist, double angDeg)>();
                for (int a = 0; a < pts.Count; a++)
                {
                    double bestD = double.MaxValue;
                    double bestAng = 0.0;
                    for (int b = 0; b < pts.Count; b++)
                    {
                        if (a == b) continue;
                        double dx = pts[b].pos.X - pts[a].pos.X;
                        double dy = pts[b].pos.Y - pts[a].pos.Y;
                        double d = Math.Sqrt(dx * dx + dy * dy);
                        if (d > 1e-3 && d < bestD)
                        {
                            bestD = d;
                            double ang = Math.Atan2(dy, dx) * (180.0 / Math.PI);
                            while (ang < 0) ang += 180.0;
                            while (ang >= 180.0) ang -= 180.0;
                            bestAng = ang;
                        }
                    }
                    if (bestD < double.MaxValue) nnVecs.Add((bestD, bestAng));
                }
                if (nnVecs.Count < 3) continue;

                double bestDMode = 0.0, bestAngMode = 0.0;
                int bestHits = 0;
                for (int a = 0; a < nnVecs.Count; a++)
                {
                    var cand = nnVecs[a];
                    int hits = 0;
                    double sumD = 0.0;
                    for (int b = 0; b < nnVecs.Count; b++)
                    {
                        double ad = Math.Abs(nnVecs[b].angDeg - cand.angDeg);
                        if (ad > 90.0) ad = 180.0 - ad;
                        if (ad <= 6.0 && Math.Abs(nnVecs[b].dist - cand.dist) <= cand.dist * 0.15)
                        {
                            hits++;
                            sumD += nnVecs[b].dist;
                        }
                    }
                    if (hits > bestHits)
                    {
                        bestHits = hits;
                        bestDMode = sumD / hits;
                        bestAngMode = cand.angDeg;
                    }
                }
                if (bestHits >= 3 && bestDMode > 1e-3)
                {
                    patterns.Add((bestHits, new JObject
                    {
                        ["kind"] = "block_row",
                        ["block_name"] = kv.Key,
                        ["layer"] = pts[0].layer,
                        ["count"] = pts.Count,
                        ["aligned_count"] = bestHits,
                        ["spacing"] = Math.Round(bestDMode, 3),
                        ["angle_deg"] = Math.Round(bestAngMode, 1),
                        ["sample_handles"] = new JArray(pts.Select(x => x.handle).Take(6))
                    }));
                }
            }

            var patArr = new JArray();
            foreach (var p in patterns.OrderByDescending(x => x.count).Take(6))
                patArr.Add(p.obj);

            var profile = new JObject
            {
                ["dominant_angles_deg"] = domAngles,
                ["layers_style"] = layersStyleArr
            };
            if (patArr.Count > 0)
                profile["regular_patterns"] = patArr;
            return profile;
        }
    }
}
