using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.IO;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore
{
    internal sealed class LayoutSlice
    {
        public string Name;
        public bool IsPaperSpace;
        public BlockRecord Block;
        public Layout LayoutObj;
    }

    internal sealed class ProxyClassStat
    {
        public string ClassName;
        public int TotalCount;
        public int WithGraphicsCount;
        public int EmptyCount;
    }

    internal sealed class ProxyReport
    {
        public bool HasProxies => ProxyEntityCount > 0 || UnknownEntityCount > 0 || ComplexTableCount > 0 || CustomProxyClassCount > 0 || NodProxyObjectCount > 0;
        public int ProxyEntityCount;
        public int UnknownEntityCount;
        public int ComplexTableCount;
        public int CustomProxyClassCount;
        public int NodProxyObjectCount;
        public int ProxiesWithGraphicsCount;
        public int EmptyProxiesCount;
        public List<string> ProxyClasses = new List<string>();
        public List<ProxyClassStat> ClassDetails = new List<ProxyClassStat>();

        public int TotalGraphicsCheckedProxies => ProxiesWithGraphicsCount + EmptyProxiesCount;

        public double ProxyGraphicsRatio => TotalGraphicsCheckedProxies > 0
            ? (double)ProxiesWithGraphicsCount / TotalGraphicsCheckedProxies
            : (HasProxies ? 0.0 : 1.0);

        public string RecommendedWorkflow
        {
            get
            {
                if (!HasProxies) return "native_full_support";
                if (TotalGraphicsCheckedProxies > 0 && EmptyProxiesCount == 0)
                    return "native_read_and_print_safe_edit_via_autocad_or_allow_proxy_save";
                if (ProxiesWithGraphicsCount > 0)
                    return "partial_proxy_graphics_use_run_autocad_script_for_safe_edit";
                return "empty_proxies_use_run_autocad_script";
            }
        }

        public Newtonsoft.Json.Linq.JObject ToSummaryJson()
        {
            var detailsArr = new Newtonsoft.Json.Linq.JArray();
            foreach (var d in ClassDetails)
            {
                detailsArr.Add(new Newtonsoft.Json.Linq.JObject
                {
                    ["class_name"] = d.ClassName,
                    ["total"] = d.TotalCount,
                    ["with_graphics"] = d.WithGraphicsCount,
                    ["empty"] = d.EmptyCount,
                    ["native_render_safe"] = d.TotalCount > 0 && d.EmptyCount == 0
                });
            }
            return new Newtonsoft.Json.Linq.JObject
            {
                ["has_proxies"] = HasProxies,
                ["proxy_entity_count"] = ProxyEntityCount,
                ["unknown_entity_count"] = UnknownEntityCount,
                ["complex_table_count"] = ComplexTableCount,
                ["custom_proxy_class_count"] = CustomProxyClassCount,
                ["nod_proxy_object_count"] = NodProxyObjectCount,
                ["proxies_with_graphics_count"] = ProxiesWithGraphicsCount,
                ["empty_proxies_count"] = EmptyProxiesCount,
                ["proxy_graphics_ratio"] = Math.Round(ProxyGraphicsRatio, 3),
                ["proxy_classes"] = new Newtonsoft.Json.Linq.JArray(ProxyClasses),
                ["proxy_class_details"] = detailsArr,
                ["recommended_workflow"] = RecommendedWorkflow
            };
        }
    }

    internal static class DwgHelpers
    {
        private static readonly Regex MTextFormatRegex = new Regex(
            @"\\[A-Za-z][^;]*;|\\P|\\~|\{|\}",
            RegexOptions.Compiled);

        private static readonly Regex NumberRegex = new Regex(
            @"-?\d+(?:[.,]\d+)?",
            RegexOptions.Compiled);

        public static string FormatHandle(ulong handle) => handle.ToString("X", CultureInfo.InvariantCulture);

        public static bool TryParseHandle(string hex, out ulong handle)
        {
            handle = 0;
            if (string.IsNullOrWhiteSpace(hex)) return false;
            var s = hex.Trim();
            if (s.StartsWith("0x", StringComparison.OrdinalIgnoreCase)) s = s.Substring(2);
            return ulong.TryParse(s, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out handle);
        }

        [ThreadStatic]
        internal static DocumentSessionCache ActiveCache;

        public static CadDocument LoadDocument(string path, List<string> warnings, bool forMutation = false)
        {
            if (ActiveCache != null)
                return ActiveCache.GetOrLoad(path, warnings, forMutation);
            return LoadDocumentFromDisk(path, warnings);
        }

        public static CadDocument LoadDocumentFromDisk(string path, List<string> warnings)
        {
            if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
                throw new FileNotFoundException("Файл чертежа не найден.", path);
            string name = Path.GetFileName(path);
            CadDocument doc;
            try
            {
                doc = ReadDocument(path, warnings);
            }
            catch (Exception ex) when (ex is UnauthorizedAccessException || (ex is IOException && !(ex is EndOfStreamException)))
            {
                throw new IOException($"Чертёж «{name}» не открывается: нет прав или файл занят другой программой ({ex.Message}).", ex);
            }
            catch (Exception ex)
            {
                var version = Regex.Match(ex.Message, @"version not supported: (AC\d+)");
                throw new InvalidDataException(version.Success
                    ? $"Чертёж «{name}» не прочитан: версия {version.Groups[1].Value} не поддерживается. Пересохраните его в формате DWG 2000 или новее."
                    : $"Чертёж «{name}» не прочитан: файл повреждён, обрезан, это не DWG/DXF или его версия не поддерживается.", ex);
            }
            EngineGuard.RemoveImpossibleNumbers(doc, warnings);
            AttachLooseAttributes(doc);
            return doc;
        }

        /// <summary>
        /// ATTRIB records follow their INSERT. Some programs name the drawing space as their owner, and ACadSharp then
        /// reads them as separate objects, so saving would tear the texts off the block.
        /// </summary>
        private static void AttachLooseAttributes(CadDocument doc)
        {
            foreach (var blk in doc.BlockRecords)
            {
                if (!blk.Entities.Any(e => e is AttributeEntity)) continue;
                Insert host = null;
                foreach (var ent in blk.Entities.ToList())
                {
                    if (ent is Insert ins) host = ins;
                    else if (ent is AttributeEntity att && host != null)
                    {
                        if (host.Attributes.Any(a => a.Tag == att.Tag && a.Value == att.Value && a.InsertPoint.Equals(att.InsertPoint)))
                            continue;
                        blk.Entities.Remove(att);
                        host.Attributes.Add(att);
                    }
                    else host = null;
                }
            }
        }

        private static CadDocument ReadDocument(string path, List<string> warnings)
        {
            if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
                throw new FileNotFoundException("Файл чертежа не найден.", path);

            var ext = Path.GetExtension(path)?.ToLowerInvariant() ?? "";
            NotificationEventHandler onNotify = (sender, e) =>
            {
                if (warnings != null && warnings.Count < 40 && e != null && !string.IsNullOrWhiteSpace(e.Message))
                {
                    if (e.NotificationType == NotificationType.Error || e.NotificationType == NotificationType.Warning)
                        warnings.Add($"{e.NotificationType}: {e.Message}");
                }
            };

            if (ext == ".dxf")
            {
                return ReadDxfWithMinimalFallback(path, onNotify, warnings);
            }

            // Detect ASCII DXF even with unexpected extension
            using (var fs = File.OpenRead(path))
            {
                var head = new byte[Math.Min(64, fs.Length)];
                fs.Read(head, 0, head.Length);
                var headStr = System.Text.Encoding.ASCII.GetString(head);
                if (headStr.Contains("SECTION") && !headStr.StartsWith("AC10"))
                {
                    return ReadDxfWithMinimalFallback(path, onNotify, warnings);
                }
            }

            return DwgReader.Read(path, onNotify);
        }

        /// <summary>
        /// Since R13 every DXF record names its class in group 100. Scripts, GIS and CAM programs often claim a new
        /// version (or none) and leave the names out: ACadSharp then reads all coordinates as zero without a warning.
        /// </summary>
        private static bool LacksClassMarkers(string path)
        {
            using (var reader = new StreamReader(path, Encoding.GetEncoding(28591)))
            {
                bool versionFollows = false;
                string code = reader.ReadLine(), value;
                if (code == null || code.StartsWith("AutoCAD Binary DXF", StringComparison.Ordinal)) return false;
                for (; code != null && (value = reader.ReadLine()) != null; code = reader.ReadLine())
                {
                    code = code.Trim();
                    if (code == "100") return false;
                    if (versionFollows && code == "1" && string.CompareOrdinal(value.Trim(), "AC1012") < 0) return false;
                    versionFollows = code == "9" && value.Trim() == "$ACADVER";
                }
                return true;
            }
        }

        /// <summary>The same file declared as R12, the last version without class names. Text bytes are not touched.</summary>
        private static byte[] DeclareAsR12(string path)
        {
            var latin1 = Encoding.GetEncoding(28591);
            string raw = latin1.GetString(File.ReadAllBytes(path));
            if (raw.StartsWith("\u00EF\u00BB\u00BF", StringComparison.Ordinal)) raw = raw.Substring(3);
            const string version = "9\n$ACADVER\n1\nAC1009\n";
            string patched = Regex.Replace(raw, @"(\$ACADVER\s+1\s+)AC\d+", "${1}AC1009");
            if (patched.IndexOf("$ACADVER", StringComparison.Ordinal) < 0)
            {
                var header = Regex.Match(raw, @"^\s*2[ \t]*\r?\n[ \t]*HEADER[ \t]*\r?\n", RegexOptions.Multiline);
                patched = header.Success
                    ? raw.Insert(header.Index + header.Length, version)
                    : "0\nSECTION\n2\nHEADER\n" + version + "0\nENDSEC\n" + raw;
            }
            return latin1.GetBytes(patched);
        }

        /// <summary>
        /// Reads ASCII/binary DXF with automatic recovery for headerless/tableless minimal DXF files
        /// (common output of CNC/GIS/scripted exporters lacking SECTION TABLES or Layer "0").
        /// </summary>
        private static CadDocument ReadDxfWithMinimalFallback(string path, NotificationEventHandler onNotify, List<string> warnings)
        {
            EngineGuard.WarnIfDxfIsCut(path, warnings);
            byte[] asR12 = LacksClassMarkers(path) ? DeclareAsR12(path) : null;
            try
            {
                CadDocument doc;
                if (asR12 == null)
                {
                    doc = DxfReader.Read(path, onNotify);
                }
                else
                {
                    using (var reader = new DxfReader(new MemoryStream(asR12)))
                    {
                        reader.OnNotification += onNotify;
                        doc = reader.Read();
                    }
                    warnings?.Add("DXF has no class markers (group 100): read by the R12 rules.");
                }
                PatchDxfSpatialFilters(path, doc);
                RestoreModelSpace(doc, warnings);
                return doc;
            }
            catch (Exception ex) when (ex is KeyNotFoundException || ex is NullReferenceException || ex is InvalidOperationException)
            {
                // Retry only if ASCII DXF lacks a TABLES section
                string raw = File.ReadAllText(path, System.Text.Encoding.UTF8);
                if (raw.IndexOf("ENTITIES", StringComparison.OrdinalIgnoreCase) >= 0 &&
                    raw.IndexOf("TABLES", StringComparison.OrdinalIgnoreCase) < 0)
                {
                    int entSecIdx = raw.IndexOf("SECTION", StringComparison.OrdinalIgnoreCase);
                    string body = entSecIdx > 0 ? raw.Substring(Math.Max(0, raw.LastIndexOf('\n', entSecIdx) - 2)).TrimStart() : raw;
                    if (!body.StartsWith("0")) body = "0\r\n" + body;
                    string minimalPreamble =
                        "0\r\nSECTION\r\n2\r\nHEADER\r\n9\r\n$ACADVER\r\n1\r\n" + (asR12 == null ? "AC1015" : "AC1009") + "\r\n9\r\n$INSUNITS\r\n70\r\n4\r\n0\r\nENDSEC\r\n" +
                        "0\r\nSECTION\r\n2\r\nTABLES\r\n" +
                        "0\r\nTABLE\r\n2\r\nLTYPE\r\n70\r\n1\r\n0\r\nLTYPE\r\n2\r\nContinuous\r\n70\r\n0\r\n3\r\nSolid line\r\n72\r\n65\r\n73\r\n0\r\n40\r\n0.0\r\n0\r\nENDTAB\r\n" +
                        "0\r\nTABLE\r\n2\r\nLAYER\r\n70\r\n1\r\n0\r\nLAYER\r\n2\r\n0\r\n70\r\n0\r\n62\r\n7\r\n6\r\nContinuous\r\n0\r\nENDTAB\r\n" +
                        "0\r\nTABLE\r\n2\r\nSTYLE\r\n70\r\n1\r\n0\r\nSTYLE\r\n2\r\nStandard\r\n70\r\n0\r\n40\r\n0.0\r\n41\r\n1.0\r\n50\r\n0.0\r\n71\r\n0\r\n42\r\n2.5\r\n3\r\ntxt\r\n4\r\n\r\n0\r\nENDTAB\r\n" +
                        "0\r\nENDSEC\r\n";
                    byte[] patched = System.Text.Encoding.UTF8.GetBytes(minimalPreamble + body);
                    using (var ms = new MemoryStream(patched))
                    using (var reader = new DxfReader(ms))
                    {
                        reader.OnNotification += onNotify;
                        warnings?.Add("Minimal DXF without TABLES detected — synthesized standard Layer '0' / HEADER automatically.");
                        var doc = reader.Read();
                        PatchDxfSpatialFilters(path, doc);
                        return doc;
                    }
                }
                throw;
            }
        }

        /// <summary>
        /// Some converters write the model space block as anonymous "*U" and keep "*MODEL_SPACE" only as its true name
        /// in the extended data. The library then adds an empty model space and the whole drawing looks blank.
        /// </summary>
        private static void RestoreModelSpace(CadDocument doc, List<string> warnings)
        {
            var model = doc.ModelSpace;
            var real = doc.BlockRecords.FirstOrDefault(b => b != model && b.Layout == null && b.Name.StartsWith("*U", StringComparison.OrdinalIgnoreCase) &&
                b.ExtendedData.Any(x => x.Value.Records.OfType<ACadSharp.XData.ExtendedDataString>()
                    .Any(r => string.Equals(r.Value, "*Model_Space", StringComparison.OrdinalIgnoreCase))));
            if (real == null) return;
            var moved = real.Entities.ToList();
            foreach (var e in moved)
            {
                real.Entities.Remove(e);
                model.Entities.Add(e);
            }
            warnings?.Add($"DXF: model space is stored under the name {real.Name}; {moved.Count} objects restored.");
        }

        /// <summary>
        /// ACadSharp 3.8.67 drops SPATIAL_FILTER group 40 (3x4 InverseInsertTransform &amp; InsertTransform)
        /// and confuses group 71 (clip enabled) when reading ASCII DXF files. Restore them directly from OBJECTS.
        /// </summary>
        private static void PatchDxfSpatialFilters(string path, CadDocument doc)
        {
            if (doc == null || string.IsNullOrEmpty(path) || !File.Exists(path)) return;
            try
            {
                var filtersByHandle = new Dictionary<ulong, ACadSharp.Objects.SpatialFilter>();
                void CollectFromBlock(ACadSharp.Tables.BlockRecord br)
                {
                    if (br?.Entities == null) return;
                    foreach (var ent in br.Entities)
                    {
                        if (ent is Insert ins && ins.SpatialFilter != null && ins.SpatialFilter.Handle != 0)
                            filtersByHandle[ins.SpatialFilter.Handle] = ins.SpatialFilter;
                    }
                }
                foreach (var br in doc.BlockRecords) CollectFromBlock(br);
                if (filtersByHandle.Count == 0) return;

                // Quick binary DXF guard: skip if file begins with "AutoCAD Binary DXF"
                using (var fs = File.OpenRead(path))
                {
                    var head = new byte[Math.Min(24, fs.Length)];
                    fs.Read(head, 0, head.Length);
                    if (Encoding.ASCII.GetString(head).StartsWith("AutoCAD Binary DXF", StringComparison.Ordinal))
                        return;
                }

                string[] lines = File.ReadAllLines(path);
                bool inObjects = false;
                for (int i = 0; i + 1 < lines.Length; i += 2)
                {
                    string code = lines[i].Trim();
                    string val = lines[i + 1].Trim();
                    if (code == "2" && string.Equals(val, "OBJECTS", StringComparison.OrdinalIgnoreCase))
                    {
                        inObjects = true;
                        continue;
                    }
                    if (!inObjects) continue;
                    if (code == "0" && string.Equals(val, "ENDSEC", StringComparison.OrdinalIgnoreCase))
                        break;

                    if (code == "0" && string.Equals(val, "SPATIAL_FILTER", StringComparison.OrdinalIgnoreCase))
                    {
                        ulong handle = 0;
                        int flag71 = 1;
                        bool hasFlag71 = false;
                        var mat40 = new List<double>(24);
                        int j = i + 2;
                        for (; j + 1 < lines.Length; j += 2)
                        {
                            string c = lines[j].Trim();
                            string v = lines[j + 1].Trim();
                            if (c == "0") break;
                            if (c == "5" && handle == 0)
                                ulong.TryParse(v, System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture, out handle);
                            else if (c == "71" && int.TryParse(v, System.Globalization.NumberStyles.Integer, System.Globalization.CultureInfo.InvariantCulture, out int f71))
                            {
                                flag71 = f71;
                                hasFlag71 = true;
                            }
                            else if (c == "40" && double.TryParse(v, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double dv))
                            {
                                mat40.Add(dv);
                            }
                        }
                        i = j - 2; // loop advances +2

                        if (handle != 0 && filtersByHandle.TryGetValue(handle, out var sf))
                        {
                            if (hasFlag71)
                                XrefResolver.RecordSpatialFilterClipFlag(sf, flag71 != 0);

                            if (mat40.Count >= 12)
                            {
                                // First 12 floats: 3x4 row-major InverseInsertTransform.
                                // CSMath.Matrix4(m00..m33) stores transposed layout (row 3 -> M30/M31),
                                // so pass rows as columns to populate M00/M01/M03 and M10/M11/M13 accurately!
                                sf.InverseInsertTransform = new CSMath.Matrix4(
                                    mat40[0], mat40[4], mat40[8], 0.0,
                                    mat40[1], mat40[5], mat40[9], 0.0,
                                    mat40[2], mat40[6], mat40[10], 0.0,
                                    mat40[3], mat40[7], mat40[11], 1.0);
                            }
                            if (mat40.Count >= 24)
                            {
                                // Next 12 floats: 3x4 row-major InsertTransform (clip boundary transform)
                                sf.InsertTransform = new CSMath.Matrix4(
                                    mat40[12], mat40[16], mat40[20], 0.0,
                                    mat40[13], mat40[17], mat40[21], 0.0,
                                    mat40[14], mat40[18], mat40[22], 0.0,
                                    mat40[15], mat40[19], mat40[23], 1.0);
                            }
                        }
                    }
                }
            }
            catch { }
        }

        internal static bool IsCriticalWriterNotification(NotificationType type, string message)
        {
            if (type == NotificationType.Error)
                return true;
            if (type == NotificationType.Warning && !string.IsNullOrWhiteSpace(message))
            {
                string m = message.ToLowerInvariant();
                if (m.Contains("invalid entity") ||
                    m.Contains("invalid object") ||
                    m.Contains("cannot write") ||
                    m.Contains("failed to write") ||
                    m.Contains("not written") ||
                    m.Contains("dropped"))
                {
                    return true;
                }
            }
            return false;
        }

        private static bool IsFinite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);

        private static bool IsFiniteXYZ(XYZ p) => IsFinite(p.X) && IsFinite(p.Y) && IsFinite(p.Z);

        private static bool IsValidNormal(XYZ n)
        {
            if (!IsFiniteXYZ(n)) return false;
            double lenSq = n.X * n.X + n.Y * n.Y + n.Z * n.Z;
            return lenSq > 1e-18 && IsFinite(lenSq);
        }

        internal static bool TryValidateEntityGeometry(Entity ent, out string reason)
        {
            reason = null;
            if (ent == null)
            {
                reason = "null entity";
                return false;
            }

            switch (ent)
            {
                case Line ln:
                    if (!IsFiniteXYZ(ln.StartPoint) || !IsFiniteXYZ(ln.EndPoint))
                    {
                        reason = "non-finite Line endpoint";
                        return false;
                    }
                    break;
                case Arc arc:
                    if (!IsFiniteXYZ(arc.Center) || !IsFinite(arc.Radius) || arc.Radius <= 0 ||
                        !IsValidNormal(arc.Normal) || !IsFinite(arc.StartAngle) || !IsFinite(arc.EndAngle))
                    {
                        reason = $"invalid Arc (C={arc.Center}, R={arc.Radius}, N={arc.Normal}, S={arc.StartAngle}, E={arc.EndAngle})";
                        return false;
                    }
                    break;
                case Circle cir:
                    if (!IsFiniteXYZ(cir.Center) || !IsFinite(cir.Radius) || cir.Radius <= 0 ||
                        !IsValidNormal(cir.Normal))
                    {
                        reason = $"invalid Circle (C={cir.Center}, R={cir.Radius}, N={cir.Normal})";
                        return false;
                    }
                    break;
                case Ellipse el:
                {
                    if (!IsFiniteXYZ(el.Center) || !IsFiniteXYZ(el.MajorAxisEndPoint) ||
                        !IsValidNormal(el.Normal) || !IsFinite(el.RadiusRatio) ||
                        el.RadiusRatio <= 0 || el.RadiusRatio > 1.0 + 1e-9 ||
                        !IsFinite(el.StartParameter) || !IsFinite(el.EndParameter))
                    {
                        reason = $"invalid Ellipse (C={el.Center}, Major={el.MajorAxisEndPoint}, N={el.Normal}, Ratio={el.RadiusRatio})";
                        return false;
                    }
                    double majLen = Math.Sqrt(
                        el.MajorAxisEndPoint.X * el.MajorAxisEndPoint.X +
                        el.MajorAxisEndPoint.Y * el.MajorAxisEndPoint.Y +
                        el.MajorAxisEndPoint.Z * el.MajorAxisEndPoint.Z);
                    if (majLen < 1e-12 || !IsFinite(majLen))
                    {
                        reason = $"degenerate Ellipse MajorAxisEndPoint={el.MajorAxisEndPoint}";
                        return false;
                    }
                    double nLen = Math.Sqrt(
                        el.Normal.X * el.Normal.X +
                        el.Normal.Y * el.Normal.Y +
                        el.Normal.Z * el.Normal.Z);
                    double dot = Math.Abs(
                        el.MajorAxisEndPoint.X * el.Normal.X +
                        el.MajorAxisEndPoint.Y * el.Normal.Y +
                        el.MajorAxisEndPoint.Z * el.Normal.Z);
                    if (dot > 1e-3 * majLen * nLen)
                    {
                        reason = $"Ellipse MajorAxisEndPoint not orthogonal to Normal (dot={dot:G4})";
                        return false;
                    }
                    break;
                }
                case LwPolyline lwp:
                    if (!IsFinite(lwp.Elevation) || !IsValidNormal(lwp.Normal))
                    {
                        reason = $"invalid LwPolyline (Elev={lwp.Elevation}, N={lwp.Normal})";
                        return false;
                    }
                    if (lwp.Vertices != null)
                    {
                        foreach (var v in lwp.Vertices)
                        {
                            if (v == null || !IsFinite(v.Location.X) || !IsFinite(v.Location.Y) || !IsFinite(v.Bulge))
                            {
                                reason = "non-finite LwPolyline vertex";
                                return false;
                            }
                        }
                    }
                    break;
                case Polyline2D p2:
                    if (p2.Vertices != null)
                    {
                        foreach (var v in p2.Vertices)
                        {
                            if (v == null || !IsFiniteXYZ(v.Location) || !IsFinite(v.Bulge))
                            {
                                reason = "non-finite Polyline2D vertex";
                                return false;
                            }
                        }
                    }
                    break;
                case Polyline3D p3:
                    if (p3.Vertices != null)
                    {
                        foreach (var v in p3.Vertices)
                        {
                            if (v == null || !IsFiniteXYZ(v.Location))
                            {
                                reason = "non-finite Polyline3D vertex";
                                return false;
                            }
                        }
                    }
                    break;
                case TextEntity te:
                    if (!IsFiniteXYZ(te.InsertPoint) || !IsFiniteXYZ(te.AlignmentPoint) ||
                        !IsFinite(te.Height) || !IsFinite(te.Rotation))
                    {
                        reason = "non-finite TextEntity properties";
                        return false;
                    }
                    break;
                case MText mt:
                    if (!IsFiniteXYZ(mt.InsertPoint) || !IsFiniteXYZ(mt.AlignmentPoint) ||
                        !IsFinite(mt.Height) || !IsFinite(mt.Rotation))
                    {
                        reason = "non-finite MText properties";
                        return false;
                    }
                    break;
                case Insert ins:
                    if (!IsFiniteXYZ(ins.InsertPoint) ||
                        !IsFinite(ins.XScale) || !IsFinite(ins.YScale) || !IsFinite(ins.ZScale) ||
                        !IsFinite(ins.Rotation))
                    {
                        reason = "non-finite Insert properties";
                        return false;
                    }
                    break;
            }
            return true;
        }

        private sealed class LayoutWriteSnapshot
        {
            public string Name;
            public int EntityCount;
            public Dictionary<string, int> TypeCounts = new Dictionary<string, int>(StringComparer.Ordinal);
            public Dictionary<ulong, string> HandleTypes = new Dictionary<ulong, string>();
        }

        private static List<LayoutWriteSnapshot> SnapshotDocumentLayouts(CadDocument doc, bool validateGeometry, string stage)
        {
            var snaps = new List<LayoutWriteSnapshot>();
            foreach (var lay in GetLayouts(doc))
            {
                var snap = new LayoutWriteSnapshot { Name = lay.Name ?? "" };
                if (lay.Block?.Entities != null)
                {
                    foreach (var ent in lay.Block.Entities)
                    {
                        if (ent == null) continue;
                        if (validateGeometry && !TryValidateEntityGeometry(ent, out string reason))
                        {
                            throw new InvalidOperationException(
                                $"Проверка целостности ({stage}): некорректная геометрия {ent.GetType().Name} (#{FormatHandle(ent.Handle)}) на листе '{snap.Name}': {reason}");
                        }
                        snap.EntityCount++;
                        string tName = ent.GetType().Name;
                        snap.TypeCounts[tName] = snap.TypeCounts.TryGetValue(tName, out int c) ? c + 1 : 1;
                        if (ent.Handle != 0)
                            snap.HandleTypes[ent.Handle] = tName;
                    }
                }
                snaps.Add(snap);
            }
            return snaps;
        }

        private static void VerifySavedTempFile(
            string tmpPath,
            List<LayoutWriteSnapshot> expectedLayouts,
            List<string> criticalWriterWarnings,
            bool validateGeometry)
        {
            if (criticalWriterWarnings.Count > 0)
            {
                throw new InvalidOperationException(
                    "Запись DWG заблокирована из-за критических предупреждений/ошибок: " +
                    string.Join("; ", criticalWriterWarnings));
            }

            var readbackWarnings = new List<string>();
            CadDocument reopened;
            try
            {
                reopened = LoadDocumentFromDisk(tmpPath, readbackWarnings);
            }
            catch (Exception ex)
            {
                throw new InvalidOperationException(
                    $"Запись DWG заблокирована: не удалось повторно прочитать временный файл: {ex.Message}", ex);
            }

            var actualLayouts = SnapshotDocumentLayouts(reopened, validateGeometry, "readback");
            var actualByName = actualLayouts.ToDictionary(l => l.Name, StringComparer.OrdinalIgnoreCase);

            foreach (var exp in expectedLayouts)
            {
                if (!actualByName.TryGetValue(exp.Name, out var act))
                {
                    throw new InvalidOperationException(
                        $"Запись DWG заблокирована: после повторного чтения отсутствует лист '{exp.Name}'.");
                }
                if (act.EntityCount != exp.EntityCount)
                {
                    var diffs = new List<string>();
                    var allTypes = exp.TypeCounts.Keys.Union(act.TypeCounts.Keys, StringComparer.Ordinal).OrderBy(k => k);
                    foreach (var tn in allTypes)
                    {
                        exp.TypeCounts.TryGetValue(tn, out int ec);
                        act.TypeCounts.TryGetValue(tn, out int ac);
                        if (ec != ac) diffs.Add($"{tn}: {ec}->{ac}");
                    }
                    throw new InvalidOperationException(
                        $"Запись DWG заблокирована: потеря или расхождение объектов на листе '{exp.Name}' " +
                        $"(ожидалось {exp.EntityCount}, прочитано {act.EntityCount}; {string.Join(", ", diffs)}).");
                }
                foreach (var kv in exp.TypeCounts)
                {
                    act.TypeCounts.TryGetValue(kv.Key, out int ac);
                    if (ac != kv.Value)
                    {
                        throw new InvalidOperationException(
                            $"Запись DWG заблокирована: изменился тип объектов на листе '{exp.Name}' " +
                            $"({kv.Key}: ожидалось {kv.Value}, прочитано {ac}).");
                    }
                }
            }
        }

        private static void ReplaceFileAtomically(string tmpPath, string fullOut, bool overwriteExisting)
        {
            if (!overwriteExisting)
            {
                if (File.Exists(fullOut))
                    throw new IOException($"Целевой файл уже существует и перезапись запрещена: {fullOut}");
                File.Move(tmpPath, fullOut);
                return;
            }

            if (File.Exists(fullOut))
            {
                try
                {
                    // Atomic NTFS replacement — never deletes the pre-existing file before replacement succeeds.
                    File.Replace(tmpPath, fullOut, null, ignoreMetadataErrors: true);
                    return;
                }
                catch (PlatformNotSupportedException)
                {
                    string bakPath = Path.Combine(
                        Path.GetDirectoryName(fullOut) ?? Path.GetTempPath(),
                        $".aidwg_bak_{Guid.NewGuid():N}{Path.GetExtension(fullOut)}");
                    File.Move(fullOut, bakPath);
                    try
                    {
                        File.Move(tmpPath, fullOut);
                    }
                    catch
                    {
                        try { if (File.Exists(bakPath) && !File.Exists(fullOut)) File.Move(bakPath, fullOut); } catch { }
                        throw;
                    }
                    try { File.Delete(bakPath); } catch { }
                    return;
                }
            }

            File.Move(tmpPath, fullOut);
        }

        public static void SaveDocument(CadDocument doc, string outputPath, List<string> warningsOut = null, bool overwriteExisting = true)
        {
            SaveDocumentVerified(doc, outputPath, warningsOut, overwriteExisting, validateGeometry: false);
        }

        internal static void SaveDocumentVerified(
            CadDocument doc,
            string outputPath,
            List<string> warningsOut = null,
            bool overwriteExisting = true,
            bool validateGeometry = true)
        {
            string fullOut = Path.GetFullPath(outputPath);
            if (!overwriteExisting && File.Exists(fullOut))
                throw new IOException($"Целевой файл уже существует и перезапись запрещена: {fullOut}");
            var dir = Path.GetDirectoryName(fullOut);
            if (!string.IsNullOrEmpty(dir))
                Directory.CreateDirectory(dir);

            var expectedLayouts = SnapshotDocumentLayouts(doc, validateGeometry, "pre-write");

            var ext = Path.GetExtension(fullOut)?.ToLowerInvariant() ?? ".dwg";
            // Atomic save via sibling temp file so a writer crash or validation failure can NEVER touch fullOut
            string tmpPath = Path.Combine(dir ?? Path.GetTempPath(),
                $".aidwg_tmp_{Guid.NewGuid():N}{ext}");

            var criticalWriterWarnings = new List<string>();
            NotificationEventHandler onNotify = (sender, e) =>
            {
                if (e == null || string.IsNullOrWhiteSpace(e.Message)) return;
                if (e.NotificationType == NotificationType.Error || e.NotificationType == NotificationType.Warning)
                {
                    string formatted = $"Writer {e.NotificationType}: {e.Message}";
                    if (warningsOut != null && warningsOut.Count < 40)
                        warningsOut.Add(formatted);
                    if (IsCriticalWriterNotification(e.NotificationType, e.Message) && criticalWriterWarnings.Count < 16)
                        criticalWriterWarnings.Add(formatted);
                }
            };

            try
            {
                if (ext == ".dxf")
                {
                    using (var writer = new DxfWriter(tmpPath, doc, false))
                    {
                        writer.OnNotification += onNotify;
                        writer.Write();
                    }
                }
                else
                {
                    // Ensure supported DWG version for writing (AC1015..AC1032)
                    if (doc.Header.Version < ACadVersion.AC1015)
                        doc.Header.Version = ACadVersion.AC1032;
                    using (var writer = new DwgWriter(tmpPath, doc))
                    {
                        writer.OnNotification += onNotify;
                        writer.Write();
                    }
                }

                VerifySavedTempFile(tmpPath, expectedLayouts, criticalWriterWarnings, validateGeometry);
                ReplaceFileAtomically(tmpPath, fullOut, overwriteExisting);
            }
            finally
            {
                try { if (File.Exists(tmpPath)) File.Delete(tmpPath); } catch { }
            }

            ActiveCache?.Invalidate(fullOut);
        }

        /// <summary>
        /// Returns conversion factor from drawing units ($INSUNITS) to meters (default 0.001 for mm / unitless).
        /// </summary>
        public static double GetUnitToMetersFromHeader(CadDocument doc, double fallback = 0.001)
        {
            if (doc?.Header == null) return fallback;
            switch (doc.Header.InsUnits)
            {
                case ACadSharp.Types.Units.UnitsType.Millimeters: return 0.001;
                case ACadSharp.Types.Units.UnitsType.Centimeters: return 0.01;
                case ACadSharp.Types.Units.UnitsType.Decimeters:  return 0.1;
                case ACadSharp.Types.Units.UnitsType.Meters:      return 1.0;
                case ACadSharp.Types.Units.UnitsType.Kilometers:  return 1000.0;
                case ACadSharp.Types.Units.UnitsType.Inches:      return 0.0254;
                case ACadSharp.Types.Units.UnitsType.Feet:        return 0.3048;
                default: return fallback;
            }
        }

        private static readonly Regex AutoCadUnicodeEscapeRegex = new Regex(
            @"\\[uU]\+([0-9A-Fa-f]{4})",
            RegexOptions.Compiled);

        private static readonly Regex AutoCadNumericCodeRegex = new Regex(
            @"%%(\d{3})",
            RegexOptions.Compiled);

        /// <summary>
        /// Decodes AutoCAD Unicode escape sequences (\U+XXXX / \u+XXXX) into UTF-16 characters.
        /// </summary>
        public static string DecodeAutoCadUnicodeEscapes(string raw)
        {
            if (string.IsNullOrEmpty(raw) || raw.IndexOf("\\U+", StringComparison.OrdinalIgnoreCase) < 0)
                return raw ?? string.Empty;
            return AutoCadUnicodeEscapeRegex.Replace(raw, m =>
            {
                if (int.TryParse(m.Groups[1].Value, System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture, out int cp))
                    return ((char)cp).ToString();
                return m.Value;
            });
        }

        /// <summary>
        /// Decodes classic AutoCAD single-line text control codes (\U+XXXX, %%c/%%d/%%p, %%nnn,
        /// ^J/^M/^I, and strips %%u/%%o/%%k toggles).
        /// </summary>
        public static string DecodeAutoCadControlCodes(string raw)
        {
            if (string.IsNullOrEmpty(raw))
                return string.Empty;
            string s = DecodeAutoCadUnicodeEscapes(raw);
            if (s.IndexOf("%%", StringComparison.Ordinal) >= 0)
            {
                s = Regex.Replace(s, "%%[cC]", "Ø");
                s = Regex.Replace(s, "%%[dD]", "°");
                s = Regex.Replace(s, "%%[pP]", "±");
                s = Regex.Replace(s, "%%[uUoOkK]", string.Empty);
                s = AutoCadNumericCodeRegex.Replace(s, m =>
                {
                    if (!int.TryParse(m.Groups[1].Value, System.Globalization.NumberStyles.Integer, System.Globalization.CultureInfo.InvariantCulture, out int code))
                        return m.Value;
                    if (code == 127 || code == 176) return "°";
                    if (code == 128 || code == 177) return "±";
                    if (code == 129 || code == 216) return "Ø";
                    if (code >= 32 && code <= 126) return ((char)code).ToString();
                    if (code >= 160 && code <= 255)
                    {
                        try
                        {
                            return Encoding.GetEncoding(1251).GetString(new[] { (byte)code });
                        }
                        catch
                        {
                            return ((char)code).ToString();
                        }
                    }
                    return m.Value;
                });
                s = s.Replace("%%%", "%");
            }
            if (s.IndexOf('^') >= 0)
            {
                s = s.Replace("^J", "\n").Replace("^j", "\n")
                     .Replace("^M", "\n").Replace("^m", "\n")
                     .Replace("^I", "    ").Replace("^i", "    ");
            }
            return s;
        }

        /// <summary>
        /// The default sheet block, or null. CadDocument.PaperSpace throws on DXF files without a BLOCKS section
        /// (short exports from GIS, survey and laser cutting software).
        /// </summary>
        public static ACadSharp.Tables.BlockRecord FindPaperSpace(CadDocument doc) =>
            doc.BlockRecords.TryGetValue(ACadSharp.Tables.BlockRecord.PaperSpaceName, out var sheet) ? sheet : null;

        public static List<LayoutSlice> GetLayouts(CadDocument doc)
        {
            var result = new List<LayoutSlice>();
            var seenBlocks = new HashSet<ulong>();

            if (doc.Layouts != null)
            {
                foreach (var lay in doc.Layouts.OrderBy(l => l.TabOrder))
                {
                    if (lay?.AssociatedBlock == null) continue;
                    seenBlocks.Add(lay.AssociatedBlock.Handle);
                    result.Add(new LayoutSlice
                    {
                        Name = string.IsNullOrWhiteSpace(lay.Name) ? lay.AssociatedBlock.Name : lay.Name,
                        IsPaperSpace = lay.IsPaperSpace,
                        Block = lay.AssociatedBlock,
                        LayoutObj = lay
                    });
                }
            }

            if (doc.ModelSpace != null && !seenBlocks.Contains(doc.ModelSpace.Handle))
            {
                result.Insert(0, new LayoutSlice
                {
                    Name = "Model",
                    IsPaperSpace = false,
                    Block = doc.ModelSpace,
                    LayoutObj = null
                });
            }

            var defaultSheet = FindPaperSpace(doc);
            if (defaultSheet != null && !seenBlocks.Contains(defaultSheet.Handle))
            {
                result.Add(new LayoutSlice
                {
                    Name = "Layout1",
                    IsPaperSpace = true,
                    Block = defaultSheet,
                    LayoutObj = null
                });
            }

            return result;
        }

        public static string CleanMText(string raw)
        {
            if (string.IsNullOrEmpty(raw)) return string.Empty;
            // Decode \U+XXXX BEFORE stripping backslash control codes.
            // IMPORTANT: Only uppercase \P and \N are paragraph/column breaks; lowercase \p...; is paragraph formatting!
            var s = DecodeAutoCadUnicodeEscapes(raw);
            // Temporarily protect escaped literals so formatting stripping never eats literal \\, \{, \}
            s = s.Replace("\\\\", "\uE000")
                 .Replace("\\{", "\uE001")
                 .Replace("\\}", "\uE002");
            s = s.Replace("\\P", "\n").Replace("\\N", "\n").Replace("\\~", " ");
            // Preserve stacked fraction/tolerance content \Snum^den;, \Snum/den;, \Snum#den; as readable text
            s = Regex.Replace(s, @"\\S([^;]+);", m =>
            {
                string body = m.Groups[1].Value;
                if (body.Contains("/")) return body;
                if (body.Contains("#")) return body.Replace("#", "/");
                if (body.Contains("^")) return body.Replace("^", " ").Trim();
                return body;
            });
            s = Regex.Replace(s, @"\\[A-Za-z][^;]*;", string.Empty);
            s = s.Replace("{", string.Empty).Replace("}", string.Empty);
            s = Regex.Replace(s, @"\\[LlOoKk]", string.Empty);
            s = s.Replace("\uE000", "\\").Replace("\uE001", "{").Replace("\uE002", "}");
            s = DecodeAutoCadControlCodes(s);
            s = Regex.Replace(s, @"[ \t]+", " ");
            return s.Trim();
        }

        public static string GetMTextPlain(MText mt)
        {
            if (mt == null) return string.Empty;
            string raw = mt.Value ?? string.Empty;
            if (raw.IndexOf("%<\\", StringComparison.Ordinal) >= 0 ||
                (mt.XDictionary != null && mt.XDictionary.TryGetEntry("ACAD_FIELD", out ACadSharp.Objects.CadDictionary _)))
            {
                string resolved = DwgFieldEvaluator.ResolveEntityText(mt, raw, mt.Document);
                if (!string.IsNullOrEmpty(resolved) && resolved != raw)
                    return CleanMText(resolved);
            }
            // Always use CleanMText(raw): ACadSharp's MText.PlainText leaves \T0.9;, \W0.8;, \W0.7;, \W0.500000;
            // stripped of only the backslash as visible characters ("T0.9;", "W0.8;", ...).
            return CleanMText(raw);
        }

        public static string ExtractCellText(TableEntity.Cell cell)
        {
            if (cell == null) return string.Empty;
            var parts = new List<string>();
            if (cell.Content?.CadValue?.Value != null)
            {
                var txt = CleanMText(cell.Content.CadValue.Value.ToString());
                if (!string.IsNullOrWhiteSpace(txt)) parts.Add(txt);
            }
            if (cell.Contents != null)
            {
                foreach (var c in cell.Contents)
                {
                    var v = c?.CadValue?.Value?.ToString();
                    if (!string.IsNullOrWhiteSpace(v))
                    {
                        var cleaned = CleanMText(v);
                        if (!string.IsNullOrWhiteSpace(cleaned) && !parts.Contains(cleaned))
                            parts.Add(cleaned);
                    }
                }
            }
            return string.Join(" ", parts).Trim();
        }

        /// <summary>
        /// Extracts table title and 2D cell text grid from a TableEntity.
        /// First reads semantic TableEntity.Row/Cell contents; when ACadSharp DWG round-trip
        /// drops cell.Contents (all cells empty), transparently falls back to reading MText/TextEntity
        /// labels from the table's pre-rendered BlockRecord (*T_AIDWG_* or AutoCAD *T* block).
        /// </summary>
        public static List<List<string>> ExtractTableContent(TableEntity tbl, int maxRows, out string titleOut)
        {
            titleOut = string.Empty;
            var result = new List<List<string>>();
            if (tbl == null) return result;

            int rowCount = Math.Min(tbl.Rows?.Count ?? 0, Math.Max(1, maxRows));
            int colCount = tbl.Columns?.Count ?? 0;
            bool anySemanticText = false;

            for (int r = 0; r < rowCount; r++)
            {
                var rowCells = new List<string>();
                var row = tbl.Rows[r];
                if (row?.Cells != null)
                {
                    foreach (var cell in row.Cells)
                    {
                        var txt = ExtractCellText(cell);
                        if (!string.IsNullOrEmpty(txt)) anySemanticText = true;
                        rowCells.Add(txt);
                    }
                    if (rowCells.Count > colCount) colCount = rowCells.Count;
                }
                result.Add(rowCells);
            }

            // Collect rendered texts from tbl.Block (used for title caption and fallback when semantic cells are empty)
            var blockTexts = new List<(double x, double y, string text)>();
            if (tbl.Block?.Entities != null)
            {
                foreach (var be in tbl.Block.Entities)
                {
                    if (be is MText mt)
                    {
                        var t = GetMTextPlain(mt).Replace("\r\n", " ").Replace("\n", " ").Trim();
                        if (!string.IsNullOrEmpty(t))
                            blockTexts.Add((mt.InsertPoint.X, mt.InsertPoint.Y, t));
                    }
                    else if (be is TextEntity te)
                    {
                        var t = CleanMText(te.Value).Replace("\r\n", " ").Replace("\n", " ").Trim();
                        if (!string.IsNullOrEmpty(t))
                            blockTexts.Add((te.InsertPoint.X, te.InsertPoint.Y, t));
                    }
                }
            }

            if (blockTexts.Count == 0)
                return result;

            bool hasBelowZero = blockTexts.Any(b => b.y <= 0.01);
            var titleCandidates = hasBelowZero
                ? blockTexts.Where(b => b.y > 0.01).OrderByDescending(b => b.y).ThenBy(b => b.x).ToList()
                : new List<(double x, double y, string text)>();
            if (titleCandidates.Count > 0)
                titleOut = string.Join(" ", titleCandidates.Select(c => c.text)).Trim();

            if (anySemanticText)
                return result;

            var bodyTexts = hasBelowZero
                ? blockTexts.Where(b => b.y <= 0.01).ToList()
                : blockTexts;
            if (bodyTexts.Count == 0)
                return result;

            // Preferred path: map body texts onto exact (row, col) bands defined by tbl.Rows[r].Height & tbl.Columns[c].Width
            bool hasRowHeights = rowCount > 0 && tbl.Rows != null && tbl.Rows.Take(rowCount).All(r => r != null && r.Height > 1e-3);
            bool hasColWidths = colCount > 0 && tbl.Columns != null && tbl.Columns.Take(colCount).All(c => c != null && c.Width > 1e-3);

            if (hasRowHeights && hasColWidths && hasBelowZero)
            {
                var yTop = new double[rowCount];
                var yBot = new double[rowCount];
                double curY = 0.0;
                for (int r = 0; r < rowCount; r++)
                {
                    yTop[r] = curY;
                    curY -= tbl.Rows[r].Height;
                    yBot[r] = curY;
                }

                var xLeft = new double[colCount];
                var xRight = new double[colCount];
                double curX = 0.0;
                for (int c = 0; c < colCount; c++)
                {
                    xLeft[c] = curX;
                    curX += tbl.Columns[c].Width;
                    xRight[c] = curX;
                }

                var grid = new List<List<string>>(rowCount);
                for (int r = 0; r < rowCount; r++)
                {
                    var rr = new List<string>(colCount);
                    for (int c = 0; c < colCount; c++) rr.Add(string.Empty);
                    grid.Add(rr);
                }

                foreach (var bt in bodyTexts.OrderByDescending(b => b.y).ThenBy(b => b.x))
                {
                    int bestR = -1;
                    double bestRDist = double.MaxValue;
                    for (int r = 0; r < rowCount; r++)
                    {
                        if (bt.y <= yTop[r] + 0.5 && bt.y >= yBot[r] - 0.5)
                        {
                            bestR = r;
                            break;
                        }
                        double midY = 0.5 * (yTop[r] + yBot[r]);
                        double d = Math.Abs(bt.y - midY);
                        if (d < bestRDist) { bestRDist = d; bestR = r; }
                    }

                    int bestC = -1;
                    double bestCDist = double.MaxValue;
                    for (int c = 0; c < colCount; c++)
                    {
                        if (bt.x >= xLeft[c] - 0.5 && bt.x <= xRight[c] + 0.5)
                        {
                            bestC = c;
                            break;
                        }
                        double midX = 0.5 * (xLeft[c] + xRight[c]);
                        double d = Math.Abs(bt.x - midX);
                        if (d < bestCDist) { bestCDist = d; bestC = c; }
                    }

                    if (bestR >= 0 && bestC >= 0)
                    {
                        grid[bestR][bestC] = string.IsNullOrEmpty(grid[bestR][bestC])
                            ? bt.text
                            : (grid[bestR][bestC] + " " + bt.text);
                    }
                }
                return grid;
            }

            // Generic fallback (e.g. external AutoCAD table without explicit row heights): cluster texts by Y descending
            var clustered = new List<List<string>>();
            var sorted = bodyTexts.OrderByDescending(b => b.y).ThenBy(b => b.x).ToList();
            double rowTol = 1.5;
            var curCluster = new List<(double x, double y, string text)>();
            double curClusterY = sorted[0].y;
            foreach (var bt in sorted)
            {
                if (Math.Abs(bt.y - curClusterY) > rowTol && curCluster.Count > 0)
                {
                    clustered.Add(curCluster.OrderBy(i => i.x).Select(i => i.text).ToList());
                    if (clustered.Count >= maxRows) break;
                    curCluster.Clear();
                    curClusterY = bt.y;
                }
                curCluster.Add(bt);
            }
            if (curCluster.Count > 0 && clustered.Count < maxRows)
                clustered.Add(curCluster.OrderBy(i => i.x).Select(i => i.text).ToList());

            return clustered;
        }

        public static ProxyReport DetectProxies(CadDocument doc)
        {
            var rep = new ProxyReport();
            var classSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var classStats = new Dictionary<string, ProxyClassStat>(StringComparer.OrdinalIgnoreCase);

            void RecordClassEntity(string className, bool hasValidGraphics)
            {
                string cn = string.IsNullOrWhiteSpace(className) ? "UnknownProxy" : className.Trim();
                classSet.Add(cn);
                if (!classStats.TryGetValue(cn, out var st))
                {
                    st = new ProxyClassStat { ClassName = cn };
                    classStats[cn] = st;
                }
                st.TotalCount++;
                if (hasValidGraphics)
                {
                    st.WithGraphicsCount++;
                    rep.ProxiesWithGraphicsCount++;
                }
                else
                {
                    st.EmptyCount++;
                    rep.EmptyProxiesCount++;
                }
            }

            bool HasDecodableProxyGraphics(Entity ent)
            {
                if (ent == null || !ent.HasProxyGeometries || ent.ProxyGeometries == null || ent.ProxyGeometries.Count == 0)
                    return false;
                try
                {
                    return Rendering.ProxyGraphicsRenderer.ComputeBounds(ent, Xform2D.Identity).IsValid;
                }
                catch
                {
                    return ent.ProxyGeometries.Count > 0;
                }
            }

            void ScanEntities(IEnumerable<Entity> entities)
            {
                if (entities == null) return;
                foreach (var e in entities)
                {
                    if (e == null) continue;
                    if (e is ProxyEntity pe)
                    {
                        rep.ProxyEntityCount++;
                        var cn = pe.DxfClass?.CppClassName ?? pe.DxfClass?.DxfName ?? $"ProxyClass#{pe.ProxyClassId}";
                        RecordClassEntity(cn, HasDecodableProxyGraphics(pe));
                    }
                    else if (e is UnknownEntity ue)
                    {
                        rep.UnknownEntityCount++;
                        var cn = ue.DxfClass?.CppClassName ?? ue.DxfClass?.DxfName ?? ue.ObjectName ?? "UnknownEntity";
                        RecordClassEntity(cn, HasDecodableProxyGraphics(ue));
                    }
                    else if (e is TableEntity teTbl)
                    {
                        bool isNativeAiTable = teTbl.Block?.Name != null &&
                            teTbl.Block.Name.StartsWith("*T_AIDWG", StringComparison.OrdinalIgnoreCase);
                        if (!isNativeAiTable)
                            rep.ComplexTableCount++;
                    }
                    else if (e.HasProxyGeometries)
                    {
                        rep.ProxyEntityCount++;
                        RecordClassEntity(e.ObjectName ?? e.GetType().Name, HasDecodableProxyGraphics(e));
                    }
                }
            }

            foreach (var br in doc.BlockRecords)
            {
                if (br == null) continue;
                ScanEntities(br.Entities);
            }

            // Also check registered custom vertical classes (SPDS / Civil 3D / MagiCAD / nanoCAD)
            if (doc.Classes != null)
            {
                foreach (var cls in doc.Classes)
                {
                    var app = cls?.ApplicationName ?? "";
                    var dxf = cls?.DxfName ?? "";
                    if (app.IndexOf("SPDS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        app.IndexOf("CSoft", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        app.IndexOf("Civil", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        app.IndexOf("MagiCAD", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        app.IndexOf("nanoCAD", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        dxf.StartsWith("MCS", StringComparison.OrdinalIgnoreCase) ||
                        dxf.StartsWith("Aecc", StringComparison.OrdinalIgnoreCase))
                    {
                        rep.CustomProxyClassCount++;
                        classSet.Add(string.IsNullOrWhiteSpace(app) ? dxf : $"{dxf} ({app})");
                    }
                }
            }

            // Scan RootDictionary (NOD) for non-standard vertical proxy dictionaries/objects
            if (doc.RootDictionary != null)
            {
                try
                {
                    foreach (var entry in doc.RootDictionary)
                    {
                        if (entry == null) continue;
                        string key = entry.Name ?? "";
                        if (key.IndexOf("SPDS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            key.IndexOf("MCS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            key.IndexOf("AECC", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            key.IndexOf("MAGICAD", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            entry is ACadSharp.Objects.NonGraphicalObject ngo &&
                            ngo.GetType().Name.IndexOf("Proxy", StringComparison.OrdinalIgnoreCase) >= 0)
                        {
                            rep.NodProxyObjectCount++;
                            if (!string.IsNullOrWhiteSpace(key)) classSet.Add($"NOD:{key}");
                        }
                    }
                }
                catch { }
            }

            rep.ProxyClasses = classSet.OrderBy(s => s).Take(25).ToList();
            rep.ClassDetails = classStats.Values
                .OrderByDescending(s => s.TotalCount)
                .ThenBy(s => s.ClassName, StringComparer.OrdinalIgnoreCase)
                .Take(25)
                .ToList();
            return rep;
        }

        public static bool IsDimensionOverriddenMismatch(Dimension dim, out string overrideText, out double parsedOverride)
        {
            overrideText = CleanMText(dim?.Text ?? string.Empty);
            parsedOverride = 0;
            if (dim == null || string.IsNullOrWhiteSpace(overrideText)) return false;

            // "<>" means AutoCAD inserts the real measurement dynamically (e.g. "Ø<>" or "<> мм")
            if (overrideText.Contains("<>")) return false;

            var m = NumberRegex.Match(overrideText);
            if (!m.Success) return false;

            var numStr = m.Value.Replace(',', '.');
            if (!double.TryParse(numStr, NumberStyles.Float, CultureInfo.InvariantCulture, out parsedOverride))
                return false;

            double meas = dim.Measurement;
            if (double.IsNaN(meas) || double.IsInfinity(meas) || Math.Abs(meas) < 1e-6)
                return false;

            // Compare accounting for possible mm <-> m or cm unit scaling (10x / 100x / 1000x)
            double ratio = Math.Abs(parsedOverride) / Math.Abs(meas);
            if (Math.Abs(ratio - 1.0) <= 0.015) return false;
            if (Math.Abs(ratio - 0.001) <= 0.00002 || Math.Abs(ratio - 1000.0) <= 15.0) return false;
            if (Math.Abs(ratio - 0.01) <= 0.0002 || Math.Abs(ratio - 100.0) <= 1.5) return false;
            if (Math.Abs(ratio - 0.1) <= 0.002 || Math.Abs(ratio - 10.0) <= 0.15) return false;

            // For angular dimensions, Measurement can be in radians while Text is in degrees
            if (dim.IsAngular)
            {
                double deg = Math.Abs(meas * 180.0 / Math.PI);
                if (deg > 1e-6 && Math.Abs(Math.Abs(parsedOverride) - deg) / deg <= 0.02)
                    return false;
            }

            return true;
        }

        public static double ComputeLwPolylineLength(LwPolyline pl) =>
            GeometryMath2D.ComputeExactLwPolylineLength(pl);

        public static double ComputeLwPolylineArea(LwPolyline pl) =>
            GeometryMath2D.ComputeExactLwPolylineArea(pl);

        public static double ComputePolyline2DLength(Polyline2D pl)
        {
            return pl?.Vertices == null ? 0 : CurveFlattening.PathLength(CurveFlattening.PathVertices(pl), pl.IsClosed);
        }

        public static double ComputePolyline2DArea(Polyline2D pl)
        {
            return pl?.Vertices == null || !pl.IsClosed ? 0 : CurveFlattening.PathArea(CurveFlattening.PathVertices(pl), true);
        }

        /// <summary>
        /// Resolves the true dynamic block name for anonymous AutoCAD dynamic block instances (*U123).
        /// Inspects XData ("AcDbBlockRepBTag" / code 1005 handle) and ExtensionDictionary
        /// ("AcDbBlockRepresentation" / "AcDbBlockRepETag" / "ACDB_BLOCKREPRESENTATION_DATA") on both
        /// the anonymous BlockRecord and the Insert entity, with a safe fallback to ins.Block.Name.
        /// </summary>
        public static string ResolveEffectiveBlockName(Insert ins)
        {
            if (ins == null) return string.Empty;
            string rawName = ins.Block?.Name ?? string.Empty;
            if (string.IsNullOrWhiteSpace(rawName)) return string.Empty;
            if (!rawName.StartsWith("*U", StringComparison.OrdinalIgnoreCase))
                return rawName;

            CadDocument doc = ins.Document ?? ins.Block?.Document;

            bool TryLookupBlockByHandle(ulong handle, out string resolvedName)
            {
                resolvedName = null;
                if (handle == 0 || doc == null) return false;
                try
                {
                    if (doc.TryGetCadObject(handle, out BlockRecord br) &&
                        br != null && !string.IsNullOrWhiteSpace(br.Name) && !br.Name.StartsWith("*"))
                    {
                        resolvedName = br.Name;
                        return true;
                    }
                }
                catch { }
                try
                {
                    foreach (var br in doc.BlockRecords)
                    {
                        if (br != null && br.Handle == handle &&
                            !string.IsNullOrWhiteSpace(br.Name) && !br.Name.StartsWith("*"))
                        {
                            resolvedName = br.Name;
                            return true;
                        }
                    }
                }
                catch { }
                return false;
            }

            bool TryResolveRawValue(object val, out string resolvedName)
            {
                resolvedName = null;
                if (val == null) return false;
                if (val is BlockRecord br && !string.IsNullOrWhiteSpace(br.Name) && !br.Name.StartsWith("*"))
                {
                    resolvedName = br.Name;
                    return true;
                }
                if (val is CadObject co && co.Handle != 0 && TryLookupBlockByHandle(co.Handle, out resolvedName))
                    return true;
                if (val is ulong u && u != 0 && TryLookupBlockByHandle(u, out resolvedName))
                    return true;
                if (val is long l && l > 0 && TryLookupBlockByHandle((ulong)l, out resolvedName))
                    return true;
                if (val is string s && !string.IsNullOrWhiteSpace(s))
                {
                    string st = s.Trim();
                    if (TryParseHandle(st, out ulong h) && TryLookupBlockByHandle(h, out resolvedName))
                        return true;
                    if (doc != null && !st.StartsWith("*"))
                    {
                        foreach (var cand in doc.BlockRecords)
                        {
                            if (cand != null && string.Equals(cand.Name, st, StringComparison.OrdinalIgnoreCase) &&
                                !cand.Name.StartsWith("*"))
                            {
                                resolvedName = cand.Name;
                                return true;
                            }
                        }
                    }
                }
                return false;
            }

            bool TryResolveFromXData(ACadSharp.XData.ExtendedDataDictionary xdataDict, out string resolvedName)
            {
                resolvedName = null;
                if (xdataDict == null) return false;
                string fallbackStringName = null;
                try
                {
                    var appCandidates = new List<ACadSharp.XData.ExtendedData>();
                    if (xdataDict.TryGet("AcDbBlockRepBTag", out var bTag) && bTag != null)
                        appCandidates.Add(bTag);
                    if (xdataDict.TryGet("AcDbBlockRepETag", out var eTag) && eTag != null)
                        appCandidates.Add(eTag);
                    if (xdataDict.TryGet("AcDbBlockRepresentation", out var repTag) && repTag != null)
                        appCandidates.Add(repTag);
                    foreach (var kv in xdataDict)
                    {
                        string appName = kv.Key?.Name ?? "";
                        if (appName.IndexOf("BlockRep", StringComparison.OrdinalIgnoreCase) >= 0 &&
                            kv.Value != null && !appCandidates.Contains(kv.Value))
                            appCandidates.Add(kv.Value);
                    }

                    foreach (var xd in appCandidates)
                    {
                        if (xd?.Records == null) continue;
                        foreach (var rec in xd.Records)
                        {
                            if (rec == null) continue;
                            if (rec.Code == DxfCode.ExtendedDataHandle ||
                                rec.GetType().Name.IndexOf("Handle", StringComparison.OrdinalIgnoreCase) >= 0)
                            {
                                if (TryResolveRawValue(rec.RawValue, out resolvedName))
                                    return true;
                            }
                            else if (rec is ACadSharp.XData.ExtendedDataString eds && !string.IsNullOrWhiteSpace(eds.Value))
                            {
                                if (TryResolveRawValue(eds.Value, out resolvedName))
                                    return true;
                                string trimmed = eds.Value.Trim();
                                if (!trimmed.StartsWith("*") && fallbackStringName == null &&
                                    trimmed.IndexOf("AcDb", StringComparison.OrdinalIgnoreCase) < 0)
                                    fallbackStringName = trimmed;
                            }
                        }
                    }
                }
                catch { }
                if (!string.IsNullOrWhiteSpace(fallbackStringName))
                {
                    resolvedName = fallbackStringName;
                    return true;
                }
                return false;
            }

            bool TryResolveFromXRecord(XRecord xr, out string resolvedName)
            {
                resolvedName = null;
                if (xr?.Entries == null) return false;
                string fallbackStringName = null;
                try
                {
                    foreach (var entry in xr.Entries)
                    {
                        if (entry == null || entry.Value == null) continue;
                        int code = entry.Code;
                        if (code == 340 || code == 330 || code == 350 || code == 360 || code == 1005 || code == 5)
                        {
                            if (TryResolveRawValue(entry.Value, out resolvedName))
                                return true;
                        }
                        else if ((code == 1 || code == 2 || code == 300 || code == 1000) && entry.Value is string sv)
                        {
                            if (TryResolveRawValue(sv, out resolvedName))
                                return true;
                            string trimmed = sv.Trim();
                            if (!string.IsNullOrWhiteSpace(trimmed) && !trimmed.StartsWith("*") &&
                                trimmed.IndexOf("AcDb", StringComparison.OrdinalIgnoreCase) < 0 &&
                                fallbackStringName == null)
                                fallbackStringName = trimmed;
                        }
                    }
                }
                catch { }
                if (!string.IsNullOrWhiteSpace(fallbackStringName))
                {
                    resolvedName = fallbackStringName;
                    return true;
                }
                return false;
            }

            bool TryResolveFromDictionary(CadDictionary dict, int depth, out string resolvedName)
            {
                resolvedName = null;
                if (dict == null || depth > 3) return false;
                try
                {
                    var keyPriority = new[]
                    {
                        "AcDbBlockRepresentation",
                        "ACDB_BLOCKREPRESENTATION_DATA",
                        "AcDbBlockRepETag",
                        "AcDbBlockRepBTag",
                        "ACAD_ENHANCEDBLOCK"
                    };
                    foreach (var k in keyPriority)
                    {
                        if (dict.TryGetEntry(k, out NonGraphicalObject found) && found != null)
                        {
                            if (found is XRecord xr && TryResolveFromXRecord(xr, out resolvedName))
                                return true;
                            if (found is CadDictionary sub && TryResolveFromDictionary(sub, depth + 1, out resolvedName))
                                return true;
                            if (TryResolveRawValue(found, out resolvedName))
                                return true;
                        }
                    }
                    foreach (var entry in dict)
                    {
                        if (entry == null) continue;
                        string eName = (entry as NonGraphicalObject)?.Name ?? "";
                        bool isRepEntry = eName.IndexOf("BlockRep", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                          eName.IndexOf("EnhancedBlock", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                          depth > 0;
                        if (!isRepEntry) continue;
                        if (entry is XRecord xr && TryResolveFromXRecord(xr, out resolvedName))
                            return true;
                        if (entry is CadDictionary sub && TryResolveFromDictionary(sub, depth + 1, out resolvedName))
                            return true;
                    }
                }
                catch { }
                return false;
            }

            // 1. Check XData on anonymous BlockRecord (standard AutoCAD AcDbBlockRepBTag -> 1005 handle) and on Insert
            if (TryResolveFromXData(ins.Block?.ExtendedData, out string resolved) ||
                TryResolveFromXData(ins.ExtendedData, out resolved))
                return resolved;

            // 2. Check ExtensionDictionary on anonymous BlockRecord and Insert (AcDbBlockRepresentation / XRecord)
            if (TryResolveFromDictionary(ins.Block?.XDictionary, 0, out resolved) ||
                TryResolveFromDictionary(ins.XDictionary, 0, out resolved))
                return resolved;

            return rawName;
        }
    }
}
