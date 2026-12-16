using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Full XRef lifecycle manager for AiDwgCore:
    /// - AttachXref: attaches an external DWG/DXF (geodetic topobase, AR/KR underlay) as native AutoCAD XRef
    ///   (Overlay or Attach), with auto unit-scale matching (m <-> mm), rotation, and native XCLIP (SpatialFilter).
    /// - BindXref: embeds an external XRef's layers, blocks, and ModelSpace geometry into the host DWG
    ///   (standard Bind with Xref$0$Layer prefix or Insert mode) for self-contained delivery to customers/expertise.
    /// - DetachXref: removes all inserts and BlockRecord of an XRef.
    /// - FixXrefPaths: converts absolute XRef paths to relative paths or applies explicit path_map replacements.
    /// </summary>
    internal static class XrefManager
    {
        public static Insert AttachXref(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            string hostOutputPath,
            Dictionary<string, string> xrefMapOut = null,
            FileBoundaryGuard boundaryGuard = null)
        {
            if (doc == null || targetBlock == null || spec == null) return null;

            string rawPath = (spec.Value<string>("file_path") ?? spec.Value<string>("path") ?? "").Trim();
            if (string.IsNullOrEmpty(rawPath))
                throw new ArgumentException("Укажите file_path (или path) для прикрепления внешней ссылки XRef.");
            if (boundaryGuard != null && !boundaryGuard.IsReadAllowed(rawPath, "", out string boundaryErr))
                throw new UnauthorizedAccessException(boundaryErr);

            string xrefName = (spec.Value<string>("name") ?? spec.Value<string>("block_name") ?? "").Trim();
            if (string.IsNullOrEmpty(xrefName))
                xrefName = Path.GetFileNameWithoutExtension(rawPath);
            xrefName = SanitizeBlockName(xrefName);

            bool isOverlay = !(spec.Value<string>("mode") ?? "overlay").Trim().Equals("attach", StringComparison.OrdinalIgnoreCase);
            bool useRelative = spec.Value<bool?>("relative_path") ?? true;

            string storedPath = rawPath;
            if (useRelative && !string.IsNullOrEmpty(hostOutputPath) && Path.IsPathRooted(rawPath))
            {
                string rel = TryMakeRelativePath(Path.GetDirectoryName(Path.GetFullPath(hostOutputPath)), Path.GetFullPath(rawPath));
                if (!string.IsNullOrEmpty(rel)) storedPath = rel;
            }

            if (xrefMapOut != null && File.Exists(rawPath))
                xrefMapOut[xrefName] = Path.GetFullPath(rawPath);

            // Create or update XRef BlockRecord (never clobber an existing non-XRef block that contains geometry!)
            BlockRecord br = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(xrefName, StringComparison.OrdinalIgnoreCase));
            if (br != null && !XrefResolver.IsXrefBlock(br) && br.Entities != null && br.Entities.Count > 0)
            {
                string baseName = xrefName;
                int suffix = 1;
                while (doc.BlockRecords.Any(b => b != null && b.Name.Equals(xrefName, StringComparison.OrdinalIgnoreCase)))
                    xrefName = $"{baseName}_XREF_{suffix++}";
                br = null;
            }
            if (br == null)
            {
                br = new BlockRecord(xrefName);
                doc.BlockRecords.Add(br);
            }

            br.Flags = BlockTypeFlags.XRef | (isOverlay ? BlockTypeFlags.XRefOverlay : BlockTypeFlags.None);
            br.IsUnloaded = false;
            if (br.BlockEntity != null)
            {
                br.BlockEntity.XRefPath = storedPath;
                br.BlockEntity.Flags = br.Flags;
                br.BlockEntity.IsUnloaded = false;
            }

            // Compute scale (supports numeric scale or "auto" unit conversion e.g. Meters geobase -> Millimeters host!)
            double sx = 1.0, sy = 1.0, sz = 1.0;
            var scaleTok = spec["scale"];
            if (scaleTok != null && scaleTok.Type != JTokenType.Null)
            {
                if (scaleTok.Type == JTokenType.String &&
                    scaleTok.ToString().Trim().Equals("auto", StringComparison.OrdinalIgnoreCase))
                {
                    if (File.Exists(rawPath))
                    {
                        var w = new List<string>();
                        var xdoc = DwgHelpers.LoadDocument(rawPath, w);
                        double uf = XrefContext.ComputeUnitConversionFactor(xdoc.Header.InsUnits, doc.Header.InsUnits);
                        sx = sy = sz = uf;
                    }
                }
                else
                {
                    double s = PrimitiveBuilder.ToDouble(scaleTok, 1.0);
                    if (Math.Abs(s) > 1e-6) sx = sy = sz = s;
                }
            }
            if (spec["scale_x"] != null) sx = PrimitiveBuilder.ToDouble(spec["scale_x"], sx);
            if (spec["scale_y"] != null) sy = PrimitiveBuilder.ToDouble(spec["scale_y"], sy);

            var pos = PrimitiveBuilder.ParseXYZ(spec["pos"] ?? spec["insert_point"] ?? spec["origin"]);
            double rotRad = GeometryMath2D.DegToRad(PrimitiveBuilder.ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0));
            string layerName = (spec.Value<string>("layer") ?? "СПДС_Подоснова").Trim();
            var layer = GostStandards.EnsureLayer(doc, layerName, 8, 0.18, "Continuous", true);

            var ins = new Insert(br)
            {
                InsertPoint = pos,
                XScale = sx,
                YScale = sy,
                ZScale = sz,
                Rotation = rotRad,
                Layer = layer
            };
            ins.Attributes.Clear();

            // Optional native XCLIP (SpatialFilter) — rectangular [minX,minY,maxX,maxY] or polygon [[x,y],...]
            if (spec["xclip"] != null && spec["xclip"].Type != JTokenType.Null)
            {
                var clipPts = ParseXClipBoundary(spec["xclip"], ins);
                if (clipPts.Count >= 2)
                {
                    var sf = new SpatialFilter
                    {
                        DisplayBoundary = spec.Value<bool?>("display_clip_boundary") ?? true,
                        Origin = XYZ.Zero,
                        Normal = XYZ.AxisZ
                    };
                    foreach (var p in clipPts)
                        sf.BoundaryPoints.Add(p);
                    ins.SpatialFilter = sf;
                }
            }

            targetBlock.Entities.Add(ins);
            return ins;
        }

        public static int BindXref(
            CadDocument doc,
            string xrefName,
            bool insertMode,
            string hostFilePath,
            JObject req)
        {
            if (doc == null || string.IsNullOrWhiteSpace(xrefName)) return 0;

            var br = doc.BlockRecords.FirstOrDefault(b =>
                b != null && XrefResolver.IsXrefBlock(b) &&
                b.Name.Equals(xrefName.Trim(), StringComparison.OrdinalIgnoreCase));
            if (br == null) return 0;

            int clonedCount = 0;
            using (var ctx = XrefResolver.BeginScope(hostFilePath, req, resolveOverride: true))
            {
                string hostDir = !string.IsNullOrEmpty(hostFilePath) ? Path.GetDirectoryName(Path.GetFullPath(hostFilePath)) : "";
                var rec = ctx.Resolve(br, doc, hostDir, 0);
                if (rec == null || rec.Status != "resolved" || rec.Document?.ModelSpace?.Entities == null)
                    throw new FileNotFoundException($"Не удалось найти файл внешней ссылки '{xrefName}' ({br.BlockEntity?.XRefPath}) для встраивания (BIND).");

                var xdoc = rec.Document;
                string prefix = insertMode ? "" : (br.Name + "$0$");

                // 1. Copy / map layers
                var layerMap = new Dictionary<string, Layer>(StringComparer.OrdinalIgnoreCase);
                foreach (var xl in xdoc.Layers)
                {
                    if (xl == null) continue;
                    string targetName = xl.Name.Equals("0", StringComparison.OrdinalIgnoreCase)
                        ? "0"
                        : (prefix + xl.Name);
                    var dstLyr = doc.Layers.FirstOrDefault(l => l != null && l.Name.Equals(targetName, StringComparison.OrdinalIgnoreCase));
                    if (dstLyr == null)
                    {
                        dstLyr = new Layer(targetName)
                        {
                            Color = xl.Color,
                            LineWeight = xl.LineWeight,
                            LineType = GostStandards.ResolveLineType(doc, xl.LineType?.Name ?? "Continuous"),
                            IsOn = xl.IsOn,
                            PlotFlag = xl.PlotFlag
                        };
                        doc.Layers.Add(dstLyr);
                    }
                    layerMap[xl.Name] = dstLyr;
                }

                // 2. Copy non-system block definitions used by XRef ModelSpace
                var blockMap = new Dictionary<string, BlockRecord>(StringComparer.OrdinalIgnoreCase);
                foreach (var xbr in xdoc.BlockRecords)
                {
                    if (xbr == null || xbr.Name.StartsWith("*", StringComparison.OrdinalIgnoreCase) || XrefResolver.IsXrefBlock(xbr))
                        continue;
                    string targetBlkName = prefix + xbr.Name;
                    var dstBr = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(targetBlkName, StringComparison.OrdinalIgnoreCase));
                    if (dstBr == null)
                    {
                        dstBr = new BlockRecord(targetBlkName);
                        foreach (var sub in xbr.Entities)
                        {
                            if (TryCloneEntityForHost(sub, doc, layerMap, null, out var clonedSub))
                                dstBr.Entities.Add(clonedSub);
                        }
                        doc.BlockRecords.Add(dstBr);
                    }
                    blockMap[xbr.Name] = dstBr;
                }

                // 3. Convert XRef BlockRecord into a normal internal block & populate with cloned entities
                br.Flags = BlockTypeFlags.None;
                br.IsUnloaded = false;
                if (br.BlockEntity != null)
                {
                    br.BlockEntity.XRefPath = "";
                    br.BlockEntity.Flags = BlockTypeFlags.None;
                    br.BlockEntity.IsUnloaded = false;
                }
                br.Entities.Clear();

                foreach (var ent in xdoc.ModelSpace.Entities)
                {
                    if (TryCloneEntityForHost(ent, doc, layerMap, blockMap, out var cloned))
                    {
                        br.Entities.Add(cloned);
                        clonedCount++;
                    }
                }
            }

            return clonedCount;
        }

        public static int DetachXref(CadDocument doc, string xrefName)
        {
            if (doc == null || string.IsNullOrWhiteSpace(xrefName)) return 0;

            int removedInserts = 0;
            // Remove inserts from ALL BlockRecords (layouts AND nested block definitions) to prevent dangling refs
            foreach (var blk in doc.BlockRecords)
            {
                if (blk?.Entities == null) continue;
                var toDel = blk.Entities
                    .OfType<Insert>()
                    .Where(i => i.Block != null && i.Block.Name.Equals(xrefName.Trim(), StringComparison.OrdinalIgnoreCase))
                    .ToList();
                foreach (var ins in toDel)
                {
                    blk.Entities.Remove(ins);
                    removedInserts++;
                }
            }

            var br = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(xrefName.Trim(), StringComparison.OrdinalIgnoreCase));
            if (br != null)
            {
                try { doc.BlockRecords.Remove(br.Name); }
                catch
                {
                    // Fallback if referenced elsewhere: mark detached
                    br.Flags = BlockTypeFlags.None;
                    if (br.BlockEntity != null) br.BlockEntity.XRefPath = "";
                }
            }
            return removedInserts;
        }

        public static int FixXrefPaths(CadDocument doc, string hostFilePath, JObject spec)
        {
            if (doc == null) return 0;
            string hostDir = !string.IsNullOrEmpty(hostFilePath) ? Path.GetDirectoryName(Path.GetFullPath(hostFilePath)) : "";
            var pathMap = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (spec?["path_map"] is JObject pm)
            {
                foreach (var p in pm.Properties())
                    pathMap[p.Name.Trim()] = p.Value?.ToString()?.Trim() ?? "";
            }
            string subdir = (spec?.Value<string>("relative_subdir") ?? "").Trim();

            int updated = 0;
            foreach (var br in doc.BlockRecords)
            {
                if (br == null || !XrefResolver.IsXrefBlock(br) || br.BlockEntity == null) continue;
                string cur = (br.BlockEntity.XRefPath ?? "").Trim();
                if (string.IsNullOrEmpty(cur)) continue;

                string next = cur;
                if (pathMap.TryGetValue(br.Name, out var mapped) && !string.IsNullOrEmpty(mapped))
                {
                    next = mapped;
                }
                else if (Path.IsPathRooted(cur) || cur.StartsWith("\\\\"))
                {
                    string rel = !string.IsNullOrEmpty(hostDir) ? TryMakeRelativePath(hostDir, cur) : null;
                    if (!string.IsNullOrEmpty(rel))
                    {
                        next = rel;
                    }
                    else
                    {
                        string fn = Path.GetFileName(cur.Replace('/', '\\'));
                        next = string.IsNullOrEmpty(subdir) ? (".\\" + fn) : (".\\" + subdir.Trim('\\', '/') + "\\" + fn);
                    }
                }

                if (!string.Equals(next, cur, StringComparison.Ordinal))
                {
                    br.BlockEntity.XRefPath = next;
                    updated++;
                }
            }
            return updated;
        }

        private static bool TryCloneEntityForHost(
            Entity src,
            CadDocument hostDoc,
            Dictionary<string, Layer> layerMap,
            Dictionary<string, BlockRecord> blockMap,
            out Entity cloned)
        {
            cloned = null;
            if (src == null || src is Viewport) return false;
            try
            {
                if (src is Insert srcIns && blockMap != null && srcIns.Block != null &&
                    blockMap.TryGetValue(srcIns.Block.Name, out var dstBlk))
                {
                    var newIns = new Insert(dstBlk)
                    {
                        InsertPoint = srcIns.InsertPoint,
                        XScale = srcIns.XScale,
                        YScale = srcIns.YScale,
                        ZScale = srcIns.ZScale,
                        Rotation = srcIns.Rotation,
                        Color = srcIns.Color,
                        LineWeight = srcIns.LineWeight
                    };
                    newIns.Attributes.Clear();
                    if (srcIns.Attributes != null)
                    {
                        foreach (var a in srcIns.Attributes)
                        {
                            if (a?.Clone() is AttributeEntity ca)
                                newIns.Attributes.Add(ca);
                        }
                    }
                    cloned = newIns;
                }
                else if (src.Clone() is Entity c)
                {
                    cloned = c;
                }

                if (cloned != null)
                {
                    string srcLyr = src.Layer?.Name ?? "0";
                    if (layerMap != null && layerMap.TryGetValue(srcLyr, out var mappedLyr))
                        cloned.Layer = mappedLyr;
                    else
                        cloned.Layer = hostDoc.Layers["0"];
                    return true;
                }
            }
            catch { }
            return false;
        }

        private static List<XY> ParseXClipBoundary(JToken tok, Insert ins)
        {
            var worldPts = new List<XY>();
            if (tok is JArray arr)
            {
                if (arr.Count == 4 && (arr[0].Type == JTokenType.Float || arr[0].Type == JTokenType.Integer))
                {
                    double x1 = PrimitiveBuilder.ToDouble(arr[0]), y1 = PrimitiveBuilder.ToDouble(arr[1]);
                    double x2 = PrimitiveBuilder.ToDouble(arr[2]), y2 = PrimitiveBuilder.ToDouble(arr[3]);
                    worldPts.Add(new XY(Math.Min(x1, x2), Math.Min(y1, y2)));
                    worldPts.Add(new XY(Math.Max(x1, x2), Math.Max(y1, y2)));
                }
                else
                {
                    foreach (var item in arr)
                        worldPts.Add(PrimitiveBuilder.ParseXY(item));
                }
            }

            // Convert requested host-world coordinates into XRef-local coordinates so SpatialFilter applies cleanly with Insert transform
            var insXf = Xform2D.FromInsert(ins);
            if (!TryInvertXform2D(insXf, out var inv))
                return worldPts;
            return worldPts.Select(p => inv.Apply(p)).ToList();
        }

        private static bool TryInvertXform2D(Xform2D xf, out Xform2D inv)
        {
            double det = xf.M11 * xf.M22 - xf.M12 * xf.M21;
            if (Math.Abs(det) < 1e-12)
            {
                inv = Xform2D.Identity;
                return false;
            }
            double i11 = xf.M22 / det;
            double i12 = -xf.M12 / det;
            double i21 = -xf.M21 / det;
            double i22 = xf.M11 / det;
            double idx = -(i11 * xf.Dx + i12 * xf.Dy);
            double idy = -(i21 * xf.Dx + i22 * xf.Dy);
            inv = new Xform2D { M11 = i11, M12 = i12, Dx = idx, M21 = i21, M22 = i22, Dy = idy };
            return true;
        }

        private static string TryMakeRelativePath(string baseDir, string targetPath)
        {
            try
            {
                if (string.IsNullOrEmpty(baseDir) || string.IsNullOrEmpty(targetPath)) return null;
                if (!string.Equals(Path.GetPathRoot(baseDir), Path.GetPathRoot(targetPath), StringComparison.OrdinalIgnoreCase))
                    return null;
                if (!baseDir.EndsWith(Path.DirectorySeparatorChar.ToString()))
                    baseDir += Path.DirectorySeparatorChar;
                var u1 = new Uri(baseDir);
                var u2 = new Uri(targetPath);
                string rel = Uri.UnescapeDataString(u1.MakeRelativeUri(u2).ToString()).Replace('/', '\\');
                if (!rel.StartsWith(".") && !rel.StartsWith("\\")) rel = ".\\" + rel;
                return rel;
            }
            catch { return null; }
        }

        private static string SanitizeBlockName(string name)
        {
            if (string.IsNullOrWhiteSpace(name)) return "XREF_BASE";
            var chars = name.Trim().Select(c =>
                (char.IsLetterOrDigit(c) || c == '_' || c == '-' || c == ' ') ? c : '_').ToArray();
            string s = new string(chars).Trim();
            return string.IsNullOrEmpty(s) ? "XREF_BASE" : s;
        }
    }
}
