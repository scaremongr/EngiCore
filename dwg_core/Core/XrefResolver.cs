using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    internal sealed class ResolvedXrefRecord
    {
        public string BlockName;
        public string RawPath;
        public string ResolvedPath;
        public bool IsOverlay;
        public bool IsUnloaded;
        public string Status; // "resolved", "missing", "unloaded", "circular", "error"
        public string Error;
        public CadDocument Document;
        public int ModelEntitiesCount;
        public double UnitFactorToHost = 1.0;
        public double AppliedUnitScale = 1.0;
        public UnitsType XrefUnits = UnitsType.Unitless;
        public UnitsType HostUnits = UnitsType.Unitless;
        public string UnitWarning;
    }

    /// <summary>
    /// Thread-scoped XRef & external raster/underlay resolution context.
    /// Resolves external DWG/DXF underlays (geodetic topobases, architectural plans, structural XRefs)
    /// from explicit xref_map (e.g., VProject v_xref2dwg), relative/absolute disk paths, or sibling
    /// xrefs/ directories, with cycle detection, Attach vs Overlay semantics, host layer override
    /// lookup (XrefName|LayerName), unit scaling, and XCLIP (SpatialFilter) polygon extraction.
    /// </summary>
    internal sealed class XrefContext : IDisposable
    {
        private readonly XrefContext _previous;
        private readonly Dictionary<string, string> _explicitMap;
        private readonly List<string> _searchDirs;
        private readonly Dictionary<string, ResolvedXrefRecord> _cacheByKey = new Dictionary<string, ResolvedXrefRecord>(StringComparer.OrdinalIgnoreCase);
        private readonly HashSet<string> _activeFileStack = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        public string HostFilePath { get; }
        public double DefaultFade { get; }
        public bool ResolveXrefs { get; }
        public bool AutoUnitScale { get; }
        public FileBoundaryGuard BoundaryGuard { get; }
        public List<ResolvedXrefRecord> AllRecords { get; } = new List<ResolvedXrefRecord>();

        public XrefContext(
            string hostFilePath,
            JObject req = null,
            bool? resolveOverride = null)
        {
            HostFilePath = string.IsNullOrWhiteSpace(hostFilePath) ? "" : Path.GetFullPath(hostFilePath);
            ResolveXrefs = resolveOverride ?? (req?.Value<bool?>("resolve_xrefs") ?? true);
            AutoUnitScale = req?.Value<bool?>("auto_unit_scale") ?? true;
            DefaultFade = Math.Max(0.0, Math.Min(0.88, req?.Value<double?>("xref_fade") ?? 0.55));
            BoundaryGuard = FileBoundaryGuard.FromRequest(req);

            _explicitMap = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (req?["xref_map"] is JObject xm)
            {
                foreach (var prop in xm.Properties())
                {
                    string v = prop.Value?.ToString()?.Trim();
                    if (!string.IsNullOrWhiteSpace(prop.Name) && !string.IsNullOrWhiteSpace(v))
                        _explicitMap[prop.Name.Trim()] = v;
                }
            }

            _searchDirs = new List<string>();
            if (!string.IsNullOrEmpty(HostFilePath))
            {
                string hostDir = Path.GetDirectoryName(HostFilePath);
                if (!string.IsNullOrEmpty(hostDir) && Directory.Exists(hostDir))
                {
                    _searchDirs.Add(hostDir);
                    foreach (var sub in new[] { "xrefs", "Xref", "XRefs", "Подосновы", "Подложки", "Links" })
                    {
                        string subDir = Path.Combine(hostDir, sub);
                        if (Directory.Exists(subDir)) _searchDirs.Add(subDir);
                    }
                }
            }
            if (req?["xref_search_dirs"] is JArray sdArr)
            {
                foreach (var t in sdArr)
                {
                    string d = t?.ToString()?.Trim();
                    if (!string.IsNullOrWhiteSpace(d) && Directory.Exists(d))
                        _searchDirs.Add(d);
                }
            }

            if (!string.IsNullOrEmpty(HostFilePath))
                _activeFileStack.Add(HostFilePath);

            _previous = XrefResolver.ActiveContext;
            XrefResolver.ActiveContext = this;
        }

        public void Dispose()
        {
            XrefResolver.ActiveContext = _previous;
        }

        public bool TryEnterFile(string fullPath)
        {
            if (string.IsNullOrWhiteSpace(fullPath)) return false;
            return _activeFileStack.Add(Path.GetFullPath(fullPath));
        }

        public void ExitFile(string fullPath)
        {
            if (!string.IsNullOrWhiteSpace(fullPath))
                _activeFileStack.Remove(Path.GetFullPath(fullPath));
        }

        public ResolvedXrefRecord Resolve(BlockRecord br, CadDocument hostDoc, string currentHostDir, int xrefDepth)
        {
            if (br == null || !XrefResolver.IsXrefBlock(br))
                return null;

            string bName = br.Name ?? "";
            string rawPath = (br.BlockEntity?.XRefPath ?? "").Trim();
            bool isOverlay = br.Flags.HasFlag(BlockTypeFlags.XRefOverlay);
            bool isUnloaded = br.IsUnloaded || (br.BlockEntity?.IsUnloaded ?? false);

            // Standard AutoCAD semantics: nested Overlay XRefs are NOT loaded beyond depth 0
            if (xrefDepth > 0 && isOverlay)
                return null;

            string cacheKey = $"{currentHostDir}|{bName}|{rawPath}";
            if (_cacheByKey.TryGetValue(cacheKey, out var cached))
                return cached;

            var rec = new ResolvedXrefRecord
            {
                BlockName = bName,
                RawPath = rawPath,
                IsOverlay = isOverlay,
                IsUnloaded = isUnloaded
            };
            _cacheByKey[cacheKey] = rec;
            AllRecords.Add(rec);

            if (!ResolveXrefs)
            {
                rec.Status = "disabled";
                return rec;
            }
            if (isUnloaded)
            {
                rec.Status = "unloaded";
                return rec;
            }

            string resolvedPath = LocateExternalFile(bName, rawPath, currentHostDir, out bool blockedByBoundary, out string blockedReason);
            if (blockedByBoundary)
            {
                rec.Status = "blocked_by_boundary";
                rec.Error = blockedReason;
                return rec;
            }
            if (string.IsNullOrEmpty(resolvedPath) || !File.Exists(resolvedPath))
            {
                rec.Status = "missing";
                return rec;
            }

            string fullPath = Path.GetFullPath(resolvedPath);
            rec.ResolvedPath = fullPath;

            if (_activeFileStack.Contains(fullPath))
            {
                rec.Status = "circular";
                return rec;
            }

            try
            {
                var warnings = new List<string>();
                var xdoc = DwgHelpers.LoadDocument(fullPath, warnings);
                rec.Document = xdoc;
                rec.ModelEntitiesCount = xdoc?.ModelSpace?.Entities?.Count ?? 0;
                rec.XrefUnits = xdoc?.Header?.InsUnits ?? UnitsType.Unitless;
                rec.HostUnits = hostDoc?.Header?.InsUnits ?? UnitsType.Unitless;
                double computedFactor = GetInsUnitsConversionFactor(rec.XrefUnits, rec.HostUnits, out string unitWarn);
                rec.UnitWarning = unitWarn;
                rec.UnitFactorToHost = AutoUnitScale ? computedFactor : 1.0;
                rec.AppliedUnitScale = rec.UnitFactorToHost;
                rec.Status = "resolved";
            }
            catch (Exception ex)
            {
                rec.Status = "error";
                rec.Error = ex.Message;
            }
            return rec;
        }

        public string LocateExternalFile(string keyOrName, string rawPath, string currentHostDir)
        {
            return LocateExternalFile(keyOrName, rawPath, currentHostDir, out _, out _);
        }

        public string LocateExternalFile(string keyOrName,
                                         string rawPath,
                                         string currentHostDir,
                                         out bool blockedByBoundary,
                                         out string blockedReason)
        {
            blockedByBoundary = false;
            blockedReason = null;

            string ValidateCandidate(string candPath, string baseDir, ref bool blk, ref string br)
            {
                if (string.IsNullOrWhiteSpace(candPath)) return null;
                if (BoundaryGuard != null && !BoundaryGuard.IsReadAllowed(candPath, baseDir, out string reason))
                {
                    blk = true;
                    if (string.IsNullOrEmpty(br)) br = reason;
                    return null;
                }
                return File.Exists(candPath) ? candPath : null;
            }

            // 1. Explicit map by block name, raw path, filename, or stem
            if (!string.IsNullOrWhiteSpace(keyOrName) && _explicitMap.TryGetValue(keyOrName, out var p1))
            {
                string hit = ValidateCandidate(p1, currentHostDir, ref blockedByBoundary, ref blockedReason);
                if (!string.IsNullOrEmpty(hit)) return hit;
                if (blockedByBoundary) return null;
            }
            if (!string.IsNullOrWhiteSpace(rawPath))
            {
                if (_explicitMap.TryGetValue(rawPath, out var p2))
                {
                    string hit = ValidateCandidate(p2, currentHostDir, ref blockedByBoundary, ref blockedReason);
                    if (!string.IsNullOrEmpty(hit)) return hit;
                    if (blockedByBoundary) return null;
                }
                string fn = Path.GetFileName(rawPath.Replace('\\', Path.DirectorySeparatorChar).Replace('/', Path.DirectorySeparatorChar));
                if (!string.IsNullOrWhiteSpace(fn))
                {
                    if (_explicitMap.TryGetValue(fn, out var p3))
                    {
                        string hit = ValidateCandidate(p3, currentHostDir, ref blockedByBoundary, ref blockedReason);
                        if (!string.IsNullOrEmpty(hit)) return hit;
                        if (blockedByBoundary) return null;
                    }
                    string stem = Path.GetFileNameWithoutExtension(fn);
                    if (!string.IsNullOrWhiteSpace(stem) && _explicitMap.TryGetValue(stem, out var p4))
                    {
                        string hit = ValidateCandidate(p4, currentHostDir, ref blockedByBoundary, ref blockedReason);
                        if (!string.IsNullOrEmpty(hit)) return hit;
                        if (blockedByBoundary) return null;
                    }
                }
            }

            if (string.IsNullOrWhiteSpace(rawPath))
                return null;

            if (BoundaryGuard != null && BoundaryGuard.BlockNetworkPaths && FileBoundaryGuard.IsNetworkOrUncPath(rawPath))
            {
                blockedByBoundary = true;
                blockedReason = $"Сетевой или UNC-путь XRef запрещён: {rawPath}";
                return null;
            }

            string norm = rawPath.Replace('/', Path.DirectorySeparatorChar).Replace('\\', Path.DirectorySeparatorChar);

            // 2. Direct absolute local path (skip unmapped UNC network shares so dead servers never stall File.Exists for 20s+)
            if (Path.IsPathRooted(norm) && !norm.StartsWith(@"\\"))
            {
                if (BoundaryGuard != null && !BoundaryGuard.IsReadAllowed(norm, currentHostDir, out string absErr))
                {
                    blockedByBoundary = true;
                    blockedReason = absErr;
                    return null;
                }
                if (File.Exists(norm))
                    return norm;
            }

            // 3. Relative to current host file's directory (NEVER call Path.Combine with rooted UNC paths!)
            if (!Path.IsPathRooted(norm) && !string.IsNullOrWhiteSpace(currentHostDir))
            {
                try
                {
                    string rel = Path.GetFullPath(Path.Combine(currentHostDir, norm));
                    if (BoundaryGuard != null && !BoundaryGuard.IsReadAllowed(rel, currentHostDir, out string relErr))
                    {
                        blockedByBoundary = true;
                        blockedReason = relErr;
                        return null;
                    }
                    if (File.Exists(rel)) return rel;
                }
                catch { }
            }

            // 4. Relative / basename lookup across search directories
            string fileName = Path.GetFileName(norm);
            foreach (var dir in _searchDirs)
            {
                try
                {
                    if (!Path.IsPathRooted(norm))
                    {
                        string comb = Path.GetFullPath(Path.Combine(dir, norm));
                        if (BoundaryGuard == null || BoundaryGuard.IsReadAllowed(comb, dir, out _))
                        {
                            if (File.Exists(comb)) return comb;
                        }
                    }
                    if (!string.IsNullOrWhiteSpace(fileName))
                    {
                        string byName = Path.Combine(dir, fileName);
                        if (BoundaryGuard == null || BoundaryGuard.IsReadAllowed(byName, dir, out _))
                        {
                            if (File.Exists(byName)) return byName;
                        }
                    }
                }
                catch { }
            }
            return null;
        }

        public JArray ToSummaryJson()
        {
            var arr = new JArray();
            foreach (var r in AllRecords)
            {
                var item = new JObject
                {
                    ["block_name"] = r.BlockName,
                    ["raw_path"] = r.RawPath,
                    ["resolved_path"] = r.ResolvedPath ?? "",
                    ["status"] = r.Status ?? "",
                    ["is_overlay"] = r.IsOverlay,
                    ["is_unloaded"] = r.IsUnloaded,
                    ["entities_count"] = r.ModelEntitiesCount,
                    ["xref_units"] = r.XrefUnits.ToString(),
                    ["host_units"] = r.HostUnits.ToString(),
                    ["unit_factor"] = Math.Round(r.UnitFactorToHost, 6),
                    ["applied_unit_scale"] = Math.Round(r.AppliedUnitScale, 6),
                    ["error"] = r.Error ?? ""
                };
                if (!string.IsNullOrEmpty(r.UnitWarning))
                    item["unit_warning"] = r.UnitWarning;
                arr.Add(item);
            }
            return arr;
        }

        internal static double GetInsUnitsConversionFactor(UnitsType childUnits, UnitsType hostUnits)
        {
            return GetInsUnitsConversionFactor(childUnits, hostUnits, out _);
        }

        internal static double GetInsUnitsConversionFactor(UnitsType childUnits, UnitsType hostUnits, out string warning)
        {
            warning = null;
            if (childUnits == hostUnits)
                return 1.0;
            if (childUnits == UnitsType.Unitless || hostUnits == UnitsType.Unitless)
            {
                warning = $"INSUNITS mismatch with Unitless (child={childUnits}, host={hostUnits}): kept applied_unit_scale=1.0 without distortion — verify drawing units or specify explicit scale.";
                return 1.0;
            }

            double ToMeters(UnitsType u)
            {
                switch (u)
                {
                    case UnitsType.Millimeters: return 0.001;
                    case UnitsType.Centimeters: return 0.01;
                    case UnitsType.Decimeters: return 0.1;
                    case UnitsType.Meters: return 1.0;
                    case UnitsType.Kilometers: return 1000.0;
                    case UnitsType.Inches: return 0.0254;
                    case UnitsType.Feet: return 0.3048;
                    case UnitsType.Yards: return 0.9144;
                    case UnitsType.Miles: return 1609.344;
                    default: return 0.0;
                }
            }

            double xm = ToMeters(childUnits);
            double hm = ToMeters(hostUnits);
            if (xm <= 0 || hm <= 0)
            {
                warning = $"Unsupported INSUNITS pair (child={childUnits}, host={hostUnits}): kept applied_unit_scale=1.0.";
                return 1.0;
            }
            return xm / hm;
        }

        internal static double ComputeUnitConversionFactor(UnitsType xrefUnits, UnitsType hostUnits)
        {
            return GetInsUnitsConversionFactor(xrefUnits, hostUnits, out _);
        }
    }

    internal static class XrefResolver
    {
        [ThreadStatic]
        internal static XrefContext ActiveContext;

        public static XrefContext BeginScope(string hostFilePath, JObject req = null, bool? resolveOverride = null)
        {
            return new XrefContext(hostFilePath, req, resolveOverride);
        }

        public static bool IsXrefBlock(BlockRecord br)
        {
            if (br == null) return false;
            return br.Flags.HasFlag(BlockTypeFlags.XRef) ||
                   br.Flags.HasFlag(BlockTypeFlags.XRefOverlay) ||
                   !string.IsNullOrWhiteSpace(br.BlockEntity?.XRefPath);
        }

        public static Xform2D ApplyUnitScale(Xform2D baseXf, double unitScale)
        {
            if (double.IsNaN(unitScale) || double.IsInfinity(unitScale) || unitScale <= 0.0 ||
                Math.Abs(unitScale - 1.0) <= 1e-9)
                return baseXf;
            return Xform2D.Multiply(baseXf, new Xform2D { M11 = unitScale, M22 = unitScale });
        }

        private sealed class HostXrefLayerOverrideCache
        {
            public int LayerCount;
            public Dictionary<string, Dictionary<string, Layer>> ByXref =
                new Dictionary<string, Dictionary<string, Layer>>(StringComparer.OrdinalIgnoreCase);
        }

        private static readonly ConditionalWeakTable<CadDocument, HostXrefLayerOverrideCache> _xrefLayerOverrideCache =
            new ConditionalWeakTable<CadDocument, HostXrefLayerOverrideCache>();

        /// <summary>
        /// Checks host document layer overrides for XRef-dependent layers ("XrefName|LayerName") in O(1) with zero string allocations.
        /// Returns null if no override exists in hostDoc.
        /// </summary>
        public static Layer FindHostXrefLayerOverride(CadDocument hostDoc, string xrefName, string xrefLayerName)
        {
            if (hostDoc?.Layers == null || string.IsNullOrWhiteSpace(xrefName) || string.IsNullOrWhiteSpace(xrefLayerName))
                return null;

            int curCount = hostDoc.Layers.Count;
            if (!_xrefLayerOverrideCache.TryGetValue(hostDoc, out var cache) || cache.LayerCount != curCount)
            {
                cache = new HostXrefLayerOverrideCache { LayerCount = curCount };
                foreach (var l in hostDoc.Layers)
                {
                    if (l == null || string.IsNullOrEmpty(l.Name)) continue;
                    int bar = l.Name.IndexOf('|');
                    if (bar <= 0 || bar >= l.Name.Length - 1) continue;
                    string xKey = l.Name.Substring(0, bar);
                    string lKey = l.Name.Substring(bar + 1);
                    if (!cache.ByXref.TryGetValue(xKey, out var sub))
                    {
                        sub = new Dictionary<string, Layer>(StringComparer.OrdinalIgnoreCase);
                        cache.ByXref[xKey] = sub;
                    }
                    if (!sub.ContainsKey(lKey))
                        sub[lKey] = l;
                }
                try
                {
                    _xrefLayerOverrideCache.Remove(hostDoc);
                    _xrefLayerOverrideCache.Add(hostDoc, cache);
                }
                catch { }
            }

            if (cache.ByXref.Count == 0)
                return null;
            if (cache.ByXref.TryGetValue(xrefName, out var layerMap) &&
                layerMap.TryGetValue(xrefLayerName, out var matched))
                return matched;
            return null;
        }

        private sealed class SpatialFilterClipState
        {
            public bool HasExplicitEnabledFlag;
            public bool ClipEnabled;
        }

        private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<SpatialFilter, SpatialFilterClipState> _filterStates =
            new System.Runtime.CompilerServices.ConditionalWeakTable<SpatialFilter, SpatialFilterClipState>();

        internal static void RecordSpatialFilterClipFlag(SpatialFilter sf, bool clipEnabled)
        {
            if (sf == null) return;
            var st = _filterStates.GetOrCreateValue(sf);
            st.HasExplicitEnabledFlag = true;
            st.ClipEnabled = clipEnabled;
        }

        /// <summary>
        /// Extracts 2D XCLIP (SpatialFilter) clipping polygon in parent world coordinates (after xf).
        /// Supports 2-point rectangular and N-point polygonal XCLIP, honors explicit clip-enabled
        /// flag (DXF group 71 / DWG DisplayBoundary when InverseInsertTransform is populated), and
        /// accurately composes InsertTransform / InverseInsertTransform for copied/rotated inserts.
        /// </summary>
        public static bool TryGetXClipWorldPolygon(Insert ins, Xform2D parentXf, out List<XY> worldPoly, out Box2D worldClipBox)
        {
            worldPoly = null;
            worldClipBox = Box2D.Empty;
            var sf = ins?.SpatialFilter;
            if (sf == null || sf.BoundaryPoints == null || sf.BoundaryPoints.Count < 2)
                return false;

            bool hasInvOrig = TryMatrix4ToXform2D(sf.InverseInsertTransform, out var invOrigXf, allowIdentity: false);
            bool hasClipXf = TryMatrix4ToXform2D(sf.InsertTransform, out var clipXf, allowIdentity: false);

            // Honor explicit clip-enabled=false flag from real DXF files (group 71 == 0)
            if (_filterStates.TryGetValue(sf, out var st) && st.HasExplicitEnabledFlag)
            {
                if (!st.ClipEnabled)
                    return false;
            }

            var localPts = new List<XY>();
            if (sf.BoundaryPoints.Count == 2)
            {
                var p0 = sf.BoundaryPoints[0];
                var p1 = sf.BoundaryPoints[1];
                double minX = Math.Min(p0.X, p1.X), maxX = Math.Max(p0.X, p1.X);
                double minY = Math.Min(p0.Y, p1.Y), maxY = Math.Max(p0.Y, p1.Y);
                if (maxX - minX < 1e-6 || maxY - minY < 1e-6) return false;
                localPts.Add(new XY(minX, minY));
                localPts.Add(new XY(maxX, minY));
                localPts.Add(new XY(maxX, maxY));
                localPts.Add(new XY(minX, maxY));
            }
            else
            {
                foreach (var p in sf.BoundaryPoints)
                    localPts.Add(p);
            }

            Xform2D filterToHost;
            if (hasInvOrig)
            {
                // AutoCAD spec: BoundaryPoints live in clip-boundary space.
                // Inverse(InsertTransform) maps clip-boundary -> original WCS,
                // InverseInsertTransform maps original WCS -> block-local,
                // FromInsert(ins) maps block-local -> current host insert WCS!
                Xform2D clipXfInv = Xform2D.Identity;
                if (hasClipXf)
                {
                    if (!clipXf.TryInvert(out clipXfInv))
                        clipXfInv = Xform2D.Identity;
                }
                var toBlockLocal = Xform2D.Multiply(invOrigXf, clipXfInv);
                filterToHost = Xform2D.Multiply(Xform2D.FromInsert(ins), toBlockLocal);
            }
            else
            {
                // Backward-compatible path for programmatic/synthetic SpatialFilter without InverseInsertTransform
                filterToHost = hasClipXf ? clipXf : Xform2D.FromInsert(ins);
            }

            var combinedXf = Xform2D.Multiply(parentXf, filterToHost);
            worldPoly = new List<XY>(localPts.Count);
            foreach (var lp in localPts)
            {
                var wp = combinedXf.Apply(lp);
                worldPoly.Add(wp);
                worldClipBox.Include(wp);
            }
            return worldPoly.Count >= 3 && worldClipBox.IsValid;
        }

        private static bool TryMatrix4ToXform2D(Matrix4 m, out Xform2D xf, bool allowIdentity = false)
        {
            xf = Xform2D.Identity;
            // Check if matrix is zero/uninitialized (all zeros)
            double norm = Math.Abs(m.M00) + Math.Abs(m.M01) + Math.Abs(m.M10) + Math.Abs(m.M11) +
                          Math.Abs(m.M03) + Math.Abs(m.M13);
            if (norm < 1e-9)
                return false;

            if (!allowIdentity)
            {
                bool isIdentity = Math.Abs(m.M00 - 1.0) < 1e-9 && Math.Abs(m.M11 - 1.0) < 1e-9 &&
                                  Math.Abs(m.M01) < 1e-9 && Math.Abs(m.M10) < 1e-9 &&
                                  Math.Abs(m.M03) < 1e-9 && Math.Abs(m.M13) < 1e-9;
                if (isIdentity)
                    return false;
            }

            xf = new Xform2D { M11 = m.M00, M12 = m.M01, Dx = m.M03, M21 = m.M10, M22 = m.M11, Dy = m.M13 };
            return true;
        }
    }
}
