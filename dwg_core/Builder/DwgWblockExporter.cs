using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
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
    /// NAT05: native WBLOCK exporter. Copies selected entities (handles / layer / bbox /
    /// block definition) into a clean DWG, shifting coordinates by base_point to (0,0) and
    /// carrying over only the layers, line types, text/dim styles and nested blocks really used.
    /// </summary>
    internal static class DwgWblockExporter
    {
        private sealed class Maps
        {
            public readonly Dictionary<string, Layer> Layers = new Dictionary<string, Layer>(StringComparer.OrdinalIgnoreCase);
            public readonly Dictionary<string, LineType> LineTypes = new Dictionary<string, LineType>(StringComparer.OrdinalIgnoreCase);
            public readonly Dictionary<string, TextStyle> TextStyles = new Dictionary<string, TextStyle>(StringComparer.OrdinalIgnoreCase);
            public readonly Dictionary<string, DimensionStyle> DimStyles = new Dictionary<string, DimensionStyle>(StringComparer.OrdinalIgnoreCase);
            public readonly Dictionary<string, BlockRecord> Blocks = new Dictionary<string, BlockRecord>(StringComparer.OrdinalIgnoreCase);
        }

        private static Layer ZeroLayer(CadDocument doc) =>
            doc.Layers.FirstOrDefault(l => l != null && l.Name.Equals("0", StringComparison.OrdinalIgnoreCase));

        private static LineType EnsureLineType(CadDocument src, CadDocument dst, LineType slt, Maps maps)
        {
            if (slt == null) return dst.LineTypes.FirstOrDefault(l => l != null && l.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase));
            string name = slt.Name ?? "Continuous";
            if (maps.LineTypes.TryGetValue(name, out var mapped)) return mapped;
            var existing = dst.LineTypes.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) { maps.LineTypes[name] = existing; return existing; }
            var nl = new LineType(name) { Description = slt.Description ?? "" };
            if (slt.Segments != null)
            {
                foreach (var seg in slt.Segments)
                {
                    if (seg == null) continue;
                    try
                    {
                        nl.AddSegment(new LineType.Segment
                        {
                            Length = seg.Length, Offset = seg.Offset, Flags = seg.Flags,
                            Rotation = seg.Rotation, Scale = seg.Scale,
                            ShapeNumber = seg.ShapeNumber, Text = seg.Text
                        });
                    }
                    catch { }
                }
            }
            dst.LineTypes.Add(nl);
            maps.LineTypes[name] = nl;
            return nl;
        }

        private static TextStyle EnsureTextStyle(CadDocument src, CadDocument dst, TextStyle sts, Maps maps)
        {
            if (sts == null) return dst.TextStyles.FirstOrDefault(t => t != null && t.Name.Equals("Standard", StringComparison.OrdinalIgnoreCase));
            string name = sts.Name ?? "Standard";
            if (maps.TextStyles.TryGetValue(name, out var mapped)) return mapped;
            var existing = dst.TextStyles.FirstOrDefault(t => t != null && t.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) { maps.TextStyles[name] = existing; return existing; }
            var nt = new TextStyle(name)
            {
                Filename = sts.Filename ?? "", BigFontFilename = sts.BigFontFilename ?? "",
                Height = sts.Height, Width = sts.Width, ObliqueAngle = sts.ObliqueAngle
            };
            dst.TextStyles.Add(nt);
            maps.TextStyles[name] = nt;
            return nt;
        }

        private static DimensionStyle EnsureDimStyle(CadDocument src, CadDocument dst, DimensionStyle sds, Maps maps)
        {
            if (sds == null) return dst.DimensionStyles.FirstOrDefault(d => d != null && d.Name.Equals("Standard", StringComparison.OrdinalIgnoreCase));
            string name = sds.Name ?? "Standard";
            if (maps.DimStyles.TryGetValue(name, out var mapped)) return mapped;
            var existing = dst.DimensionStyles.FirstOrDefault(d => d != null && d.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) { maps.DimStyles[name] = existing; return existing; }
            var nd = new DimensionStyle(name)
            {
                TextHeight = sds.TextHeight, ArrowSize = sds.ArrowSize, ScaleFactor = sds.ScaleFactor,
                LinearScaleFactor = sds.LinearScaleFactor, DecimalPlaces = sds.DecimalPlaces,
                LinearUnitFormat = sds.LinearUnitFormat,
                Style = EnsureTextStyle(src, dst, sds.Style, maps),
                LineType = EnsureLineType(src, dst, sds.LineType, maps)
            };
            dst.DimensionStyles.Add(nd);
            maps.DimStyles[name] = nd;
            return nd;
        }

        private static Layer EnsureLayer(CadDocument src, CadDocument dst, string name, Maps maps)
        {
            name = string.IsNullOrEmpty(name) ? "0" : name;
            if (maps.Layers.TryGetValue(name, out var mapped)) return mapped;
            var existing = dst.Layers.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) { maps.Layers[name] = existing; return existing; }
            var sl = src.Layers.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (sl == null)
            {
                var zero = ZeroLayer(dst);
                if (zero != null) { maps.Layers[name] = zero; return zero; }
                return null;
            }
            if (name.Equals("0", StringComparison.OrdinalIgnoreCase))
            {
                var zero = ZeroLayer(dst);
                if (zero != null) { maps.Layers[name] = zero; return zero; }
            }
            var nl = new Layer(name)
            {
                Color = GostStandards.SanitizeLayerColor(sl.Color),
                LineWeight = sl.LineWeight,
                IsOn = sl.IsOn,
                PlotFlag = sl.PlotFlag,
                LineType = EnsureLineType(src, dst, sl.LineType, maps)
            };
            try { nl.Flags = sl.Flags & (LayerFlags.Frozen | LayerFlags.FrozenNewViewports | LayerFlags.Locked); } catch { }
            dst.Layers.Add(nl);
            maps.Layers[name] = nl;
            return nl;
        }

        private static BlockRecord EnsureBlock(CadDocument src, CadDocument dst, BlockRecord sblk, Maps maps, HashSet<string> visiting, List<string> warnings, out bool created)
        {
            created = false;
            if (sblk == null || string.IsNullOrEmpty(sblk.Name)) return null;
            string name = sblk.Name;
            if (maps.Blocks.TryGetValue(name, out var mapped)) return mapped;
            var existing = dst.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) { maps.Blocks[name] = existing; return existing; }
            if (!visiting.Add(name))
            {
                warnings.Add($"wblock: циклическая ссылка блока '{name}' остановлена.");
                return null;
            }
            var nb = new BlockRecord(name);
            dst.BlockRecords.Add(nb);
            maps.Blocks[name] = nb;
            created = true;
            foreach (var child in sblk.Entities ?? Enumerable.Empty<Entity>())
            {
                if (child == null) continue;
                var clone = CloneEntity(src, dst, child, maps, visiting, warnings);
                if (clone != null) nb.Entities.Add(clone);
            }
            visiting.Remove(name);
            return nb;
        }

        private static Entity CloneEntity(CadDocument src, CadDocument dst, Entity sen, Maps maps,
            HashSet<string> visiting, List<string> warnings)
        {
            if (sen == null) return null;
            Entity den;
            try { den = sen.Clone() as Entity; }
            catch (Exception ex)
            {
                warnings.Add($"wblock: не удалось клонировать {sen.GetType().Name} #{DwgHelpers.FormatHandle(sen.Handle)}: {ex.Message}");
                return null;
            }
            if (den == null) return null;
            try { den.Layer = EnsureLayer(src, dst, sen.Layer?.Name ?? "0", maps); } catch { }
            try { if (sen.LineType != null) den.LineType = EnsureLineType(src, dst, sen.LineType, maps); } catch { }
            switch (sen)
            {
                case Insert si:
                {
                    if (si.Block == null) { warnings.Add("wblock: вставка без определения блока пропущена."); return null; }
                    bool created;
                    var mappedBlock = EnsureBlock(src, dst, si.Block, maps, visiting, warnings, out created);
                    if (mappedBlock == null) { warnings.Add($"wblock: не удалось перенести определение блока '{si.Block.Name}'."); return null; }
                    var ni = new Insert(mappedBlock)
                    {
                        InsertPoint = si.InsertPoint, Rotation = si.Rotation,
                        XScale = si.XScale, YScale = si.YScale, ZScale = si.ZScale,
                        Normal = si.Normal, Color = si.Color, LineWeight = si.LineWeight,
                        LineTypeScale = si.LineTypeScale > 0 ? si.LineTypeScale : 1.0,
                        Layer = EnsureLayer(src, dst, si.Layer?.Name ?? "0", maps)
                    };
                    if (si.LineType != null) ni.LineType = EnsureLineType(src, dst, si.LineType, maps);
                    try
                    {
                        if (si.Attributes != null)
                        {
                            foreach (var a in si.Attributes)
                            {
                                if (a?.Clone() is AttributeEntity ca)
                                {
                                    try { ca.Layer = EnsureLayer(src, dst, a.Layer?.Name ?? "0", maps); } catch { }
                                    if (a.LineType != null) { try { ca.LineType = EnsureLineType(src, dst, a.LineType, maps); } catch { } }
                                    ni.Attributes.Add(ca);
                                }
                            }
                        }
                    }
                    catch { }
                    den = ni;
                    break;
                }
                case AttributeDefinition sad when den is AttributeDefinition dad:
                    dad.Style = EnsureTextStyle(src, dst, sad.Style, maps);
                    break;
                case AttributeEntity sae when den is AttributeEntity dae:
                    dae.Style = EnsureTextStyle(src, dst, sae.Style, maps);
                    break;
                case TextEntity ste when den is TextEntity dte:
                    dte.Style = EnsureTextStyle(src, dst, ste.Style, maps);
                    break;
                case MText smt when den is MText dmt:
                    dmt.Style = EnsureTextStyle(src, dst, smt.Style, maps);
                    break;
                case Dimension sd when den is Dimension dd:
                    dd.Style = EnsureDimStyle(src, dst, sd.Style, maps);
                    if (sd.Block != null)
                    {
                        bool created;
                        dd.Block = EnsureBlock(src, dst, sd.Block, maps, visiting, warnings, out created);
                    }
                    break;
            }
            return den;
        }

        private static bool BboxValid(JToken tok, out Box2D box)
        {
            box = Box2D.Empty;
            if (!(tok is JArray a) || a.Count < 4) return false;
            try
            {
                double x0 = a[0].Value<double>(), y0 = a[1].Value<double>(), x1 = a[2].Value<double>(), y1 = a[3].Value<double>();
                box = new Box2D(Math.Min(x0, x1), Math.Min(y0, y1), Math.Max(x0, x1), Math.Max(y0, y1));
                return true;
            }
            catch { return false; }
        }

        public static JObject Export(JObject req)
        {
            string path = (req?.Value<string>("file_path") ?? "").Trim();
            string outPath = (req?.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(path)) throw new ArgumentException("file_path обязателен для wblock_export.");
            if (string.IsNullOrEmpty(outPath)) throw new ArgumentException("output_path обязателен для wblock_export.");
            if (!File.Exists(path)) throw new FileNotFoundException("Исходный чертёж не найден: " + path, path);
            if (string.Equals(Path.GetFullPath(path), Path.GetFullPath(outPath), StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("output_path не может совпадать с исходным file_path.");

            var warnings = new List<string>();
            var src = DwgHelpers.LoadDocument(path, warnings);

            XY basePoint = XY.Zero;
            if (req?["base_point"] is JArray bp && bp.Count >= 2)
            {
                try { basePoint = new XY(bp[0].Value<double>(), bp[1].Value<double>()); } catch { warnings.Add("wblock: некорректный base_point — принят [0,0]."); }
            }

            var selected = new List<(Entity entity, string origin)>();
            var handles = new List<ulong>();
            if (req?["handles"] is JArray ha)
                foreach (var h in ha) if (DwgHelpers.TryParseHandle(h?.ToString(), out ulong hv) && hv != 0 && !handles.Contains(hv)) handles.Add(hv);
            if (handles.Count == 0 && req?["handle"] != null)
                if (DwgHelpers.TryParseHandle(req.Value<string>("handle"), out ulong one) && one != 0) handles.Add(one);

            string blockName = (req?.Value<string>("block_name") ?? "").Trim();
            string layerName = (req?.Value<string>("layer") ?? "").Trim();
            bool hasBbox = BboxValid(req?["bbox"], out Box2D bbox);

            if (handles.Count > 0)
            {
                foreach (var h in handles)
                {
                    Entity found = null;
                    foreach (var lay in DwgHelpers.GetLayouts(src))
                    {
                        found = lay.Block?.Entities?.FirstOrDefault(e => e != null && e.Handle == h);
                        if (found != null) break;
                    }
                    if (found == null)
                    {
                        foreach (var blk in src.BlockRecords)
                        {
                            found = blk.Entities?.FirstOrDefault(e => e != null && e.Handle == h);
                            if (found != null) break;
                        }
                    }
                    if (found != null) selected.Add((found, "handle"));
                    else warnings.Add($"wblock: объект с handle '{DwgHelpers.FormatHandle(h)}' не найден.");
                }
            }
            else if (!string.IsNullOrEmpty(blockName))
            {
                var br = src.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(blockName, StringComparison.OrdinalIgnoreCase));
                if (br == null) throw new ArgumentException($"Блок '{blockName}' не найден в чертеже.");
                foreach (var e in br.Entities ?? Enumerable.Empty<Entity>())
                    if (e != null) selected.Add((e, "block"));
            }
            else if (!string.IsNullOrEmpty(layerName))
            {
                foreach (var e in src.ModelSpace?.Entities ?? Enumerable.Empty<Entity>())
                    if (e != null && e.Layer != null && e.Layer.Name.Equals(layerName, StringComparison.OrdinalIgnoreCase))
                        selected.Add((e, "layer"));
            }
            else if (hasBbox)
            {
                foreach (var e in src.ModelSpace?.Entities ?? Enumerable.Empty<Entity>())
                {
                    if (e == null) continue;
                    var eb = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity);
                    if (eb.IsValid && eb.Intersects(bbox)) selected.Add((e, "bbox"));
                }
            }
            else
            {
                throw new ArgumentException("Укажите handles[], layer, bbox [x0,y0,x1,y1] или block_name для wblock_export.");
            }
            if (selected.Count == 0)
                throw new ArgumentException("WBLOCK: не выбрано ни одного объекта по заданному фильтру.");

            var outDoc = new CadDocument(ACadVersion.AC1032);
            try { outDoc.Header.InsUnits = src.Header.InsUnits; } catch { }
            var maps = new Maps();
            var visiting = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            Entity[] added;
            var tempBlocksBefore = new HashSet<string>(outDoc.BlockRecords.Where(b => b != null).Select(b => b.Name), StringComparer.OrdinalIgnoreCase);
            var tempLayersBefore = new HashSet<string>(outDoc.Layers.Where(l => l != null).Select(l => l.Name), StringComparer.OrdinalIgnoreCase);
            var tempLineTypesBefore = new HashSet<string>(outDoc.LineTypes.Where(l => l != null).Select(l => l.Name), StringComparer.OrdinalIgnoreCase);
            var tempTextBefore = new HashSet<string>(outDoc.TextStyles.Where(t => t != null).Select(t => t.Name), StringComparer.OrdinalIgnoreCase);
            var tempDimBefore = new HashSet<string>(outDoc.DimensionStyles.Where(d => d != null).Select(d => d.Name), StringComparer.OrdinalIgnoreCase);

            foreach (var (sen, origin) in selected)
            {
                var clone = CloneEntity(src, outDoc, sen, maps, visiting, warnings);
                if (clone != null) outDoc.ModelSpace.Entities.Add(clone);
            }
            // Shift every top-level entity to base point (0,0).
            if (Math.Abs(basePoint.X) > 1e-12 || Math.Abs(basePoint.Y) > 1e-12)
            {
                var shift = Transform.CreateTranslation(new XYZ(-basePoint.X, -basePoint.Y, 0));
                foreach (var e in outDoc.ModelSpace.Entities)
                {
                    if (e == null) continue;
                    try { e.ApplyTransform(shift); } catch (Exception ex) { warnings.Add("wblock: сдвиг " + e.GetType().Name + ": " + ex.Message); }
                }
            }
            added = outDoc.ModelSpace.Entities.ToArray();
            if (added.Length == 0) throw new InvalidOperationException("WBLOCK: в выходной чертёж не удалось перенести ни одного объекта.");

            bool overwrite = req?.Value<bool?>("overwrite_existing") ?? true;
            DwgHelpers.SaveDocument(outDoc, outPath, warnings, overwrite);
            return new JObject
            {
                ["engine"] = "AiDwgCore native WBLOCK exporter",
                ["saved"] = true,
                ["output_path"] = Path.GetFullPath(outPath),
                ["entities_count"] = added.Length,
                ["layers_copied"] = outDoc.Layers.Count(l => l != null && !tempLayersBefore.Contains(l.Name)),
                ["blocks_copied"] = outDoc.BlockRecords.Count(b => b != null && !tempBlocksBefore.Contains(b.Name)),
                ["linetypes_copied"] = outDoc.LineTypes.Count(l => l != null && !tempLineTypesBefore.Contains(l.Name)),
                ["text_styles_copied"] = outDoc.TextStyles.Count(t => t != null && !tempTextBefore.Contains(t.Name)),
                ["dim_styles_copied"] = outDoc.DimensionStyles.Count(d => d != null && !tempDimBefore.Contains(d.Name)),
                ["base_point"] = new JArray(basePoint.X, basePoint.Y),
                ["selection"] = new JObject
                {
                    ["handles"] = handles.Count,
                    ["layer"] = layerName,
                    ["block_name"] = blockName,
                    ["bbox"] = hasBbox ? (JToken)new JArray(bbox.MinX, bbox.MinY, bbox.MaxX, bbox.MaxY) : JValue.CreateNull(),
                    ["source_entities"] = selected.Count
                },
                ["source_entities"] = selected.Count,
                ["parser_warnings"] = new JArray(warnings)
            };
        }
    }
}
