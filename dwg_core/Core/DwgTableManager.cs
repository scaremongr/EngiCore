using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// NAT04: multi-pass native PURGE and style/table management (linetypes, text styles,
    /// dimension styles, layouts with PlotSettings). Never touches source DWG; proxy-protected.
    /// </summary>
    internal static class DwgTableManager
    {
        private static readonly string[] ProtectedLayers = { "0", "Defpoints" };
        private static readonly string[] ProtectedLineTypes = { "Continuous", "ByLayer", "ByBlock" };

        private static bool IsProtectedLayer(string name)
        {
            if (ProtectedLayers.Any(p => p.Equals(name, StringComparison.OrdinalIgnoreCase))) return true;
            return string.IsNullOrEmpty(name);
        }

        private static IEnumerable<Entity> AllEntities(CadDocument doc)
        {
            if (doc?.BlockRecords == null) yield break;
            foreach (var br in doc.BlockRecords)
            {
                if (br?.Entities == null) continue;
                foreach (var e in br.Entities)
                    if (e != null) yield return e;
            }
        }

        private sealed class UsedRefs
        {
            public readonly HashSet<string> Layers = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public readonly HashSet<string> LineTypes = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public readonly HashSet<string> TextStyles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public readonly HashSet<string> DimStyles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public readonly HashSet<string> Blocks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        }

        private static UsedRefs CollectUsed(CadDocument doc)
        {
            var u = new UsedRefs();
            u.Layers.Add("0");
            u.Layers.Add("Defpoints");
            u.LineTypes.Add("Continuous");
            u.TextStyles.Add("Standard");
            u.DimStyles.Add("Standard");
            if (!string.IsNullOrEmpty(doc.Header?.CurrentLayerName)) u.Layers.Add(doc.Header.CurrentLayerName);
            if (doc.Layouts != null)
            {
                foreach (var lay in doc.Layouts)
                {
                    if (lay?.AssociatedBlock?.Name != null) u.Blocks.Add(lay.AssociatedBlock.Name);
                }
            }
            if (doc.ModelSpace?.Name != null) u.Blocks.Add(doc.ModelSpace.Name);
            u.Blocks.Add(DwgHelpers.FindPaperSpace(doc)?.Name ?? BlockRecord.PaperSpaceName);
            foreach (var lyr in doc.Layers)
            {
                if (lyr == null) continue;
                u.LineTypes.Add(lyr.LineType?.Name ?? "Continuous");
                if (lyr.Flags.HasFlag(LayerFlags.XrefDependent)) u.Layers.Add(lyr.Name);
            }
            foreach (var lt in doc.DimensionStyles)
            {
                if (lt == null) continue;
                if (lt.LineType != null) u.LineTypes.Add(lt.LineType.Name);
                if (lt.Style != null) u.TextStyles.Add(lt.Style.Name);
            }
            foreach (var e in AllEntities(doc))
            {
                if (e.Layer != null) u.Layers.Add(e.Layer.Name);
                if (e.LineType != null) u.LineTypes.Add(e.LineType.Name);
                switch (e)
                {
                    case AttributeDefinition ad:
                        if (ad.Style != null) u.TextStyles.Add(ad.Style.Name);
                        break;
                    case AttributeEntity ae:
                        if (ae.Style != null) u.TextStyles.Add(ae.Style.Name);
                        break;
                    case TextEntity te:
                        if (te.Style != null) u.TextStyles.Add(te.Style.Name);
                        break;
                    case MText mt:
                        if (mt.Style != null) u.TextStyles.Add(mt.Style.Name);
                        break;
                    case Dimension dim:
                        if (dim.Style != null) u.DimStyles.Add(dim.Style.Name);
                        break;
                }
            }
            // Block usage is reachability from the layout roots (unused block definitions and
            // blocks only referenced from other unused blocks must be purgeable iteratively).
            var queue = new Queue<string>();
            foreach (var b in u.Blocks) queue.Enqueue(b);
            var reachable = new HashSet<string>(u.Blocks, StringComparer.OrdinalIgnoreCase);
            while (queue.Count > 0)
            {
                string bn = queue.Dequeue();
                var br = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(bn, StringComparison.OrdinalIgnoreCase));
                if (br?.Entities == null) continue;
                foreach (var e in br.Entities)
                {
                    if (e is Insert ins && ins.Block != null && reachable.Add(ins.Block.Name)) queue.Enqueue(ins.Block.Name);
                }
            }
            u.Blocks.Clear();
            foreach (var b in reachable) u.Blocks.Add(b);
            return u;
        }

        private static JArray StringArray(IEnumerable<string> s) => new JArray(s.OrderBy(x => x, StringComparer.OrdinalIgnoreCase));

        private static JObject Purge(CadDocument doc, JObject req, List<string> warnings)
        {
            var types = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var typesTok = req["types"] ?? req["categories"];
            if (typesTok is JArray ta) foreach (var t in ta) types.Add((t?.ToString() ?? "").Trim().ToLowerInvariant());
            if (types.Count == 0)
            {
                types.Add("blocks"); types.Add("layers"); types.Add("linetypes"); types.Add("text_styles"); types.Add("dim_styles");
            }
            bool want(string n) => types.Contains(n) || (n == "linetypes" && types.Contains("line_types")) || (n == "text_styles" && types.Contains("textstyles")) || (n == "dim_styles" && types.Contains("dimstyles"));
            var counts = new JObject
            {
                ["blocks"] = 0, ["layers"] = 0, ["linetypes"] = 0, ["text_styles"] = 0, ["dim_styles"] = 0
            };
            var items = new JArray();
            int iterations = 0;
            for (int pass = 0; pass < 32; pass++)
            {
                var used = CollectUsed(doc);
                bool removedAny = false;

                if (want("blocks"))
                {
                    foreach (var br in doc.BlockRecords.ToList())
                    {
                        if (br == null || string.IsNullOrEmpty(br.Name)) continue;
                        if (br.Name.StartsWith("*", StringComparison.OrdinalIgnoreCase)) continue;
                        if (br.Flags.HasFlag(BlockTypeFlags.XRef) || br.Flags.HasFlag(BlockTypeFlags.XRefOverlay)) continue;
                        if (used.Blocks.Contains(br.Name)) continue;
                        string name = br.Name; ulong h = br.Handle;
                        if (doc.BlockRecords.Remove(name) != null)
                        {
                            counts["blocks"] = counts.Value<int>("blocks") + 1;
                            items.Add(new JObject { ["type"] = "block", ["name"] = name, ["handle"] = DwgHelpers.FormatHandle(h) });
                            removedAny = true;
                        }
                    }
                }
                if (want("layers"))
                {
                    foreach (var lyr in doc.Layers.ToList())
                    {
                        if (lyr == null) continue;
                        string name = lyr.Name ?? "";
                        if (IsProtectedLayer(name)) continue;
                        if (lyr.Flags.HasFlag(LayerFlags.XrefDependent)) continue;
                        if (used.Layers.Contains(name)) continue;
                        ulong h = lyr.Handle;
                        if (doc.Layers.Remove(name) != null)
                        {
                            counts["layers"] = counts.Value<int>("layers") + 1;
                            items.Add(new JObject { ["type"] = "layer", ["name"] = name, ["handle"] = DwgHelpers.FormatHandle(h) });
                            removedAny = true;
                        }
                    }
                }
                if (want("linetypes"))
                {
                    foreach (var lt in doc.LineTypes.ToList())
                    {
                        if (lt == null) continue;
                        string name = lt.Name ?? "";
                        if (ProtectedLineTypes.Any(p => p.Equals(name, StringComparison.OrdinalIgnoreCase))) continue;
                        if (used.LineTypes.Contains(name)) continue;
                        ulong h = lt.Handle;
                        if (doc.LineTypes.Remove(name) != null)
                        {
                            counts["linetypes"] = counts.Value<int>("linetypes") + 1;
                            items.Add(new JObject { ["type"] = "linetype", ["name"] = name, ["handle"] = DwgHelpers.FormatHandle(h) });
                            removedAny = true;
                        }
                    }
                }
                if (want("text_styles"))
                {
                    foreach (var ts in doc.TextStyles.ToList())
                    {
                        if (ts == null) continue;
                        string name = ts.Name ?? "";
                        if (name.Equals("Standard", StringComparison.OrdinalIgnoreCase)) continue;
                        if (used.TextStyles.Contains(name)) continue;
                        ulong h = ts.Handle;
                        if (doc.TextStyles.Remove(name) != null)
                        {
                            counts["text_styles"] = counts.Value<int>("text_styles") + 1;
                            items.Add(new JObject { ["type"] = "text_style", ["name"] = name, ["handle"] = DwgHelpers.FormatHandle(h) });
                            removedAny = true;
                        }
                    }
                }
                if (want("dim_styles"))
                {
                    foreach (var ds in doc.DimensionStyles.ToList())
                    {
                        if (ds == null) continue;
                        string name = ds.Name ?? "";
                        if (name.Equals("Standard", StringComparison.OrdinalIgnoreCase)) continue;
                        if (used.DimStyles.Contains(name)) continue;
                        ulong h = ds.Handle;
                        if (doc.DimensionStyles.Remove(name) != null)
                        {
                            counts["dim_styles"] = counts.Value<int>("dim_styles") + 1;
                            items.Add(new JObject { ["type"] = "dim_style", ["name"] = name, ["handle"] = DwgHelpers.FormatHandle(h) });
                            removedAny = true;
                        }
                    }
                }
                if (!removedAny) break;
                iterations = pass + 1;
            }
            int total = counts.Values().Sum(v => v.Value<int>());
            return new JObject
            {
                ["action"] = "purge",
                ["purged_counts"] = counts,
                ["purged_items"] = items,
                ["purged_total"] = total,
                ["iterations"] = iterations,
                ["no_effective_changes"] = total == 0
            };
        }

        private static string GetStr(JObject req, params string[] keys)
        {
            foreach (var k in keys)
            {
                var t = req[k];
                if (t != null && t.Type != JTokenType.Null) return t.ToString().Trim();
            }
            return "";
        }

        private static double? GetDouble(JObject req, params string[] keys)
        {
            foreach (var k in keys)
            {
                var t = req[k];
                if (t == null || t.Type == JTokenType.Null) continue;
                double v;
                try { return t.Value<double>(); } catch { }
                if (double.TryParse(t.ToString(), NumberStyles.Float, CultureInfo.InvariantCulture, out v)) return v;
            }
            return null;
        }

        private static bool? GetBool(JObject req, params string[] keys)
        {
            foreach (var k in keys)
            {
                var t = req[k];
                if (t == null || t.Type == JTokenType.Null) continue;
                if (t.Type == JTokenType.Boolean) return t.Value<bool>();
                string s = t.ToString().Trim().ToLowerInvariant();
                if (s == "true" || s == "1" || s == "yes") return true;
                if (s == "false" || s == "0" || s == "no") return false;
            }
            return null;
        }

        private static string NormalizeTable(string raw)
        {
            string s = (raw ?? "").Trim().ToLowerInvariant();
            if (s == "linetype" || s == "linetypes" || s == "lt" || s == "line_type") return "linetype";
            if (s == "text_style" || s == "text_styles" || s == "textstyle" || s == "text") return "text_style";
            if (s == "dim_style" || s == "dim_styles" || s == "dimstyle" || s == "dimension_style") return "dim_style";
            if (s == "layout" || s == "layouts" || s == "sheet") return "layout";
            return s;
        }

        private static void ReplaceLineTypeRefs(CadDocument doc, LineType oldLt, LineType newLt)
        {
            if (oldLt == null || newLt == null) return;
            foreach (var l in doc.Layers)
                if (l != null && ReferenceEquals(l.LineType, oldLt)) l.LineType = newLt;
            foreach (var d in doc.DimensionStyles)
                if (d != null && ReferenceEquals(d.LineType, oldLt)) d.LineType = newLt;
            foreach (var e in AllEntities(doc))
                if (e != null && ReferenceEquals(e.LineType, oldLt)) e.LineType = newLt;
        }

        private static bool DoubleEq(double a, double b) => Math.Abs(a - b) <= 1e-9;

        private static JObject UpsertLineType(CadDocument doc, JObject req, List<string> warnings)
        {
            string name = GetStr(req, "name", "style_name", "linetype_name");
            string linContent = GetStr(req, "lin_content");
            string linPath = GetStr(req, "lin_file_path", "lin_path");
            List<CadLinetypeDefinition> parsed = null;
            if (!string.IsNullOrEmpty(linPath))
            {
                if (!File.Exists(linPath)) throw new FileNotFoundException("Файл .lin не найден: " + linPath, linPath);
                parsed = DwgPatternParser.ParseLinText(File.ReadAllText(linPath), warnings);
            }
            else if (!string.IsNullOrEmpty(linContent))
                parsed = DwgPatternParser.ParseLinText(linContent, warnings);
            CadLinetypeDefinition def = null;
            if (parsed != null)
            {
                def = string.IsNullOrEmpty(name)
                    ? parsed.FirstOrDefault()
                    : parsed.FirstOrDefault(d => d.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (def == null) throw new ArgumentException($"В .lin не найден тип линии '{name}'.");
                if (string.IsNullOrEmpty(name)) name = def.Name;
            }
            if (string.IsNullOrEmpty(name)) throw new ArgumentException("Для upsert linetype требуется name или lin_file_path/lin_content с корректным *NAME.");
            var pattern = new List<double>();
            if (def != null) { pattern.AddRange(def.Pattern); }
            if (req["pattern"] is JArray pa) { pattern.Clear(); foreach (var v in pa) pattern.Add(v.Value<double>()); }
            else if (req["dashes"] is JArray da) { pattern.Clear(); foreach (var v in da) pattern.Add(v.Value<double>()); }
            else if (req["pattern_text"] != null)
            {
                string pt = req.Value<string>("pattern_text") ?? "";
                int fc = pt.IndexOf(',');
                string rest = fc >= 0 ? pt.Substring(fc + 1) : pt;
                pattern.Clear();
                foreach (var tok in rest.Split(','))
                {
                    double v;
                    if (double.TryParse(tok.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out v)) pattern.Add(v);
                }
            }
            string desc = GetStr(req, "description", "desc");
            if (string.IsNullOrEmpty(desc) && def != null) desc = def.Description ?? "";
            var existing = doc.LineTypes.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null)
            {
                var oldPat = existing.Segments.Where(s => s != null).Select(s => s.Length).ToList();
                bool same = string.Equals(existing.Description ?? "", desc, StringComparison.Ordinal) &&
                            oldPat.Count == pattern.Count &&
                            oldPat.Zip(pattern, (a, b) => Math.Abs(a - b) <= 1e-9).All(x => x);
                if (same) return new JObject { ["action"] = "upsert_style", ["table"] = "linetype", ["name"] = name, ["changed"] = false };
                var nl = new LineType(name) { Description = desc };
                foreach (double v in pattern) nl.AddSegment(new LineType.Segment { Length = v });
                doc.LineTypes.Remove(existing.Name);
                doc.LineTypes.Add(nl);
                ReplaceLineTypeRefs(doc, existing, nl);
                return new JObject { ["action"] = "upsert_style", ["table"] = "linetype", ["name"] = name, ["changed"] = true, ["pattern"] = new JArray(pattern) };
            }
            var created = new LineType(name) { Description = desc };
            foreach (double v in pattern) created.AddSegment(new LineType.Segment { Length = v });
            doc.LineTypes.Add(created);
            return new JObject { ["action"] = "upsert_style", ["table"] = "linetype", ["name"] = name, ["changed"] = true, ["created"] = true, ["pattern"] = new JArray(pattern) };
        }

        private static JObject UpsertTextStyle(CadDocument doc, JObject req)
        {
            string name = GetStr(req, "name", "style_name");
            if (string.IsNullOrEmpty(name)) throw new ArgumentException("Для upsert text_style требуется name.");
            var ts = doc.TextStyles.FirstOrDefault(t => t != null && t.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            bool created = ts == null;
            if (created) ts = new TextStyle(name);
            bool changed = false;
            string font = GetStr(req, "font", "filename", "font_file");
            if (!string.IsNullOrEmpty(font) && !string.Equals(ts.Filename ?? "", font, StringComparison.Ordinal)) { ts.Filename = font; changed = true; }
            string big = GetStr(req, "bigfont", "big_font", "bigfont_file");
            if (!string.IsNullOrEmpty(big) && !string.Equals(ts.BigFontFilename ?? "", big, StringComparison.Ordinal)) { ts.BigFontFilename = big; changed = true; }
            var h = GetDouble(req, "height", "text_height");
            if (h.HasValue && !DoubleEq(ts.Height, h.Value)) { ts.Height = h.Value; changed = true; }
            var w = GetDouble(req, "width_factor", "width");
            if (w.HasValue && !DoubleEq(ts.Width, w.Value)) { ts.Width = w.Value; changed = true; }
            var o = GetDouble(req, "oblique_angle", "oblique");
            if (o.HasValue && !DoubleEq(ts.ObliqueAngle, o.Value)) { ts.ObliqueAngle = o.Value; changed = true; }
            if (created) { doc.TextStyles.Add(ts); changed = true; }
            return new JObject { ["action"] = "upsert_style", ["table"] = "text_style", ["name"] = name, ["changed"] = changed && !(created && !changed), ["created"] = created };
        }

        private static JObject UpsertDimStyle(CadDocument doc, JObject req)
        {
            string name = GetStr(req, "name", "style_name");
            if (string.IsNullOrEmpty(name)) throw new ArgumentException("Для upsert dim_style требуется name.");
            var ds = doc.DimensionStyles.FirstOrDefault(d => d != null && d.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            bool created = ds == null;
            if (created) ds = new DimensionStyle(name);
            bool changed = false;
            var th = GetDouble(req, "text_height", "dim_text_height");
            if (th.HasValue && !DoubleEq(ds.TextHeight, th.Value)) { ds.TextHeight = th.Value; changed = true; }
            var ar = GetDouble(req, "arrow_size", "arrow");
            if (ar.HasValue && !DoubleEq(ds.ArrowSize, ar.Value)) { ds.ArrowSize = ar.Value; changed = true; }
            var sc = GetDouble(req, "scale", "scale_factor", "dimscale");
            if (sc.HasValue && !DoubleEq(ds.ScaleFactor, sc.Value)) { ds.ScaleFactor = sc.Value; changed = true; }
            var lf = GetDouble(req, "linear_scale_factor");
            if (lf.HasValue && !DoubleEq(ds.LinearScaleFactor, lf.Value)) { ds.LinearScaleFactor = lf.Value; changed = true; }
            var dp = GetDouble(req, "decimal_places", "precision");
            if (dp.HasValue && (int)ds.DecimalPlaces != (int)Math.Round(dp.Value)) { ds.DecimalPlaces = (short)Math.Round(dp.Value); changed = true; }
            string tsName = GetStr(req, "text_style", "style");
            if (!string.IsNullOrEmpty(tsName))
            {
                var tstyle = doc.TextStyles.FirstOrDefault(t => t != null && t.Name.Equals(tsName, StringComparison.OrdinalIgnoreCase));
                if (tstyle != null && !ReferenceEquals(ds.Style, tstyle)) { ds.Style = tstyle; changed = true; }
                else if (tstyle == null) throw new ArgumentException($"Text style '{tsName}' не найден в чертеже.");
            }
            string ltName = GetStr(req, "linetype", "line_type");
            if (!string.IsNullOrEmpty(ltName))
            {
                var lt = doc.LineTypes.FirstOrDefault(l => l != null && l.Name.Equals(ltName, StringComparison.OrdinalIgnoreCase));
                if (lt != null && !ReferenceEquals(ds.LineType, lt)) { ds.LineType = lt; changed = true; }
            }
            string units = GetStr(req, "units", "linear_unit_format", "unit_format");
            if (!string.IsNullOrEmpty(units))
            {
                ACadSharp.Types.Units.LinearUnitFormat lf2;
                if (Enum.TryParse<ACadSharp.Types.Units.LinearUnitFormat>(units, true, out lf2))
                {
                    if (ds.LinearUnitFormat != lf2) { ds.LinearUnitFormat = lf2; changed = true; }
                }
                else
                {
                    int ui;
                    if (int.TryParse(units, out ui) && Enum.IsDefined(typeof(ACadSharp.Types.Units.LinearUnitFormat), ui))
                    {
                        var val = (ACadSharp.Types.Units.LinearUnitFormat)ui;
                        if (ds.LinearUnitFormat != val) { ds.LinearUnitFormat = val; changed = true; }
                    }
                }
            }
            if (created) { doc.DimensionStyles.Add(ds); changed = true; }
            return new JObject { ["action"] = "upsert_style", ["table"] = "dim_style", ["name"] = name, ["changed"] = changed, ["created"] = created };
        }

        private static JToken LayoutValue(JObject req, JObject ps, string[] keys)
        {
            foreach (var k in keys)
            {
                if (req[k] != null && req[k].Type != JTokenType.Null) return req[k];
                if (ps != null && ps[k] != null && ps[k].Type != JTokenType.Null) return ps[k];
            }
            return null;
        }

        private static bool TryTokenDouble(JToken tok, out double v)
        {
            v = 0;
            if (tok == null) return false;
            try { v = tok.Value<double>(); return true; } catch { }
            return double.TryParse(tok.ToString(), NumberStyles.Float, CultureInfo.InvariantCulture, out v);
        }

        private static JObject UpsertLayout(CadDocument doc, JObject req)
        {
            string name = GetStr(req, "name", "layout_name", "new_name");
            string newName = GetStr(req, "new_name", "rename_to");
            if (string.IsNullOrEmpty(name) && string.IsNullOrEmpty(newName))
                throw new ArgumentException("Для upsert layout требуется name (и new_name для переименования).");
            JObject ps = req["plot_settings"] as JObject;
            bool changed = false;
            Layout lay = null;
            if (!string.IsNullOrEmpty(name))
                lay = doc.Layouts.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            bool created = false;
            if (lay == null)
            {
                if (string.IsNullOrEmpty(newName) && string.IsNullOrEmpty(name))
                    throw new ArgumentException("Не указано имя нового листа.");
                string createName = !string.IsNullOrEmpty(newName) ? newName : name;
                if (doc.Layouts.Any(l => l != null && l.Name.Equals(createName, StringComparison.OrdinalIgnoreCase)))
                    throw new ArgumentException($"Лист '{createName}' уже существует.");
                int n = doc.Layouts.Count() + 1;
                string blkName;
                do { blkName = "*Paper_Space" + n.ToString(CultureInfo.InvariantCulture); n++; }
                while (doc.BlockRecords.Any(b => b != null && b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase)));
                lay = new Layout(createName, blkName) { TabOrder = doc.Layouts.Count() };
                doc.Layouts.Add(lay);
                try { lay.UpdatePaperViewport(); } catch { }
                created = true; changed = true;
            }
            else if (!string.IsNullOrEmpty(newName) && !newName.Equals(lay.Name, StringComparison.OrdinalIgnoreCase))
            {
                if (lay.Name.Equals("Model", StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Лист Model нельзя переименовать.");
                if (doc.Layouts.Any(l => l != null && l.Name.Equals(newName, StringComparison.OrdinalIgnoreCase)))
                    throw new ArgumentException($"Лист '{newName}' уже существует.");
                lay.Name = newName; changed = true;
            }

            var tok = LayoutValue(req, ps, new[] { "paper_width", "width" });
            if (tok != null && TryTokenDouble(tok, out double pw)) { if (!DoubleEq(lay.PaperWidth, pw)) { lay.PaperWidth = pw; changed = true; } }
            tok = LayoutValue(req, ps, new[] { "paper_height", "height" });
            if (tok != null && TryTokenDouble(tok, out double ph)) { if (!DoubleEq(lay.PaperHeight, ph)) { lay.PaperHeight = ph; changed = true; } }
            tok = LayoutValue(req, ps, new[] { "paper_size", "page_name" });
            if (tok != null) { string v = tok.ToString(); if (!string.Equals(lay.PaperSize ?? "", v, StringComparison.Ordinal)) { lay.PaperSize = v; changed = true; } }
            tok = LayoutValue(req, ps, new[] { "style_sheet", "plot_style_name", "plot_style", "ctb", "stb" });
            if (tok != null) { string v = tok.ToString(); if (!string.Equals(lay.StyleSheet ?? "", v, StringComparison.Ordinal)) { lay.StyleSheet = v; changed = true; } }
            tok = LayoutValue(req, ps, new[] { "paper_units", "units" });
            if (tok != null)
            {
                string s = tok.ToString().Trim().ToLowerInvariant();
                PlotPaperUnits u = s.StartsWith("inch") ? PlotPaperUnits.Inches : (s.StartsWith("pixel") ? PlotPaperUnits.Pixels : PlotPaperUnits.Millimeters);
                if (lay.PaperUnits != u) { lay.PaperUnits = u; changed = true; }
            }
            tok = LayoutValue(req, ps, new[] { "paper_rotation", "rotation", "orientation" });
            if (tok != null)
            {
                string s = tok.ToString().Trim().ToLowerInvariant();
                PlotRotation r = lay.PaperRotation;
                if (s.Contains("90")) r = PlotRotation.Degrees90;
                else if (s.Contains("180")) r = PlotRotation.Degrees180;
                else if (s.Contains("270")) r = PlotRotation.Degrees270;
                else if (s.Contains("0") || s.Contains("no")) r = PlotRotation.NoRotation;
                if (lay.PaperRotation != r) { lay.PaperRotation = r; changed = true; }
            }
            tok = LayoutValue(req, ps, new[] { "plot_type", "type" });
            if (tok != null)
            {
                string s = tok.ToString().Trim().ToLowerInvariant();
                PlotType pt = lay.PlotType;
                if (s == "extents" || s == "drawing_extents" || s == "extents") pt = PlotType.DrawingExtents;
                else if (s == "limits" || s == "drawing_limits") pt = PlotType.DrawingLimits;
                else if (s == "window") pt = PlotType.Window;
                else if (s == "view") pt = PlotType.View;
                else if (s == "display" || s == "last_screen_display" || s == "screen") pt = PlotType.LastScreenDisplay;
                else if (s == "layout" || s == "layout_information" || s == "layoutinformation") pt = PlotType.LayoutInformation;
                if (lay.PlotType != pt) { lay.PlotType = pt; changed = true; }
            }
            foreach (var pair in new[]
            {
                new[] { "window_lower_left_x", "window_llx" }, new[] { "window_lower_left_y", "window_lly" },
                new[] { "window_upper_left_x", "window_ulx" }, new[] { "window_upper_left_y", "window_uly" },
                new[] { "plot_origin_x", "origin_x" }, new[] { "plot_origin_y", "origin_y" },
                new[] { "print_scale", "scale" }, new[] { "standard_scale" }, new[] { "numerator_scale", "numerator" },
                new[] { "denominator_scale", "denominator" }
            })
            {
                tok = LayoutValue(req, ps, pair);
                if (tok == null) continue;
                double v;
                if (!TryTokenDouble(tok, out v)) continue;
                switch (pair[0])
                {
                    case "window_lower_left_x": if (!DoubleEq(lay.WindowLowerLeftX, v)) { lay.WindowLowerLeftX = v; changed = true; } break;
                    case "window_lower_left_y": if (!DoubleEq(lay.WindowLowerLeftY, v)) { lay.WindowLowerLeftY = v; changed = true; } break;
                    case "window_upper_left_x": if (!DoubleEq(lay.WindowUpperLeftX, v)) { lay.WindowUpperLeftX = v; changed = true; } break;
                    case "window_upper_left_y": if (!DoubleEq(lay.WindowUpperLeftY, v)) { lay.WindowUpperLeftY = v; changed = true; } break;
                    case "plot_origin_x": if (!DoubleEq(lay.PlotOriginX, v)) { lay.PlotOriginX = v; changed = true; } break;
                    case "plot_origin_y": if (!DoubleEq(lay.PlotOriginY, v)) { lay.PlotOriginY = v; changed = true; } break;
                    case "standard_scale": if (!DoubleEq(lay.StandardScale, v)) { lay.StandardScale = v; changed = true; } break;
                    case "print_scale": if (v > 0 && !DoubleEq(lay.StandardScale, v)) { lay.StandardScale = v; changed = true; } break;
                    case "numerator_scale": if (!DoubleEq(lay.NumeratorScale, v)) { lay.NumeratorScale = v; changed = true; } break;
                    case "denominator_scale": if (!DoubleEq(lay.DenominatorScale, v)) { lay.DenominatorScale = v; changed = true; } break;
                }
            }
            return new JObject
            {
                ["action"] = "upsert_style", ["table"] = "layout",
                ["name"] = !string.IsNullOrEmpty(newName) ? newName : name, ["changed"] = changed, ["created"] = created
            };
        }

        private static JObject DeleteStyle(CadDocument doc, JObject req)
        {
            string table = NormalizeTable(GetStr(req, "table", "style_type", "kind", "type"));
            string name = GetStr(req, "name", "style_name");
            if (string.IsNullOrEmpty(name)) throw new ArgumentException("Для delete_style требуется name.");
            bool removed = false;
            if (table == "linetype")
            {
                if (ProtectedLineTypes.Any(p => p.Equals(name, StringComparison.OrdinalIgnoreCase))) throw new ArgumentException($"Системный тип линии '{name}' удалить нельзя.");
                var used = CollectUsed(doc);
                if (used.LineTypes.Contains(name)) throw new ArgumentException($"Тип линии '{name}' используется в чертеже — удаление отклонено (PURGE-семантика).");
                removed = doc.LineTypes.Remove(name) != null;
            }
            else if (table == "text_style")
            {
                if (name.Equals("Standard", StringComparison.OrdinalIgnoreCase)) throw new ArgumentException("Системный текстовый стиль Standard удалить нельзя.");
                var used = CollectUsed(doc);
                if (used.TextStyles.Contains(name)) throw new ArgumentException($"Текстовый стиль '{name}' используется в чертеже — удаление отклонено.");
                removed = doc.TextStyles.Remove(name) != null;
            }
            else if (table == "dim_style")
            {
                if (name.Equals("Standard", StringComparison.OrdinalIgnoreCase)) throw new ArgumentException("Системный размерный стиль Standard удалить нельзя.");
                var used = CollectUsed(doc);
                if (used.DimStyles.Contains(name)) throw new ArgumentException($"Размерный стиль '{name}' используется в чертеже — удаление отклонено.");
                removed = doc.DimensionStyles.Remove(name) != null;
            }
            else if (table == "layout")
            {
                var lay = doc.Layouts.FirstOrDefault(l => l != null && l.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (lay == null) return new JObject { ["action"] = "delete_style", ["table"] = "layout", ["name"] = name, ["changed"] = false };
                if (lay.Name.Equals("Model", StringComparison.OrdinalIgnoreCase)) throw new ArgumentException("Лист Model удалить нельзя.");
                int paperCount = doc.Layouts.Count(l => l != null && !string.Equals(l.Name, "Model", StringComparison.OrdinalIgnoreCase));
                if (paperCount <= 1) throw new ArgumentException("Нельзя удалить последний лист пространства листа.");
                removed = doc.Layouts.Remove(lay.Name);
            }
            else throw new ArgumentException($"Неизвестная таблица '{table}' для delete_style (допустимо: linetype, text_style, dim_style, layout).");
            return new JObject { ["action"] = "delete_style", ["table"] = table, ["name"] = name, ["changed"] = removed, ["removed"] = removed };
        }

        private static JObject ListTables(CadDocument doc)
        {
            return new JObject
            {
                ["action"] = "list",
                ["linetypes"] = StringArray(doc.LineTypes.Where(l => l != null).Select(l => l.Name)),
                ["text_styles"] = StringArray(doc.TextStyles.Where(l => l != null).Select(l => l.Name)),
                ["dim_styles"] = StringArray(doc.DimensionStyles.Where(l => l != null).Select(l => l.Name)),
                ["layers"] = StringArray(doc.Layers.Where(l => l != null).Select(l => l.Name)),
                ["layouts"] = StringArray(doc.Layouts.Where(l => l != null).Select(l => l.Name))
            };
        }

        public static JObject Manage(JObject req)
        {
            string path = GetStr(req, "file_path", "input_path");
            if (string.IsNullOrEmpty(path)) throw new ArgumentException("file_path обязателен для manage_tables.");
            if (!File.Exists(path)) throw new FileNotFoundException("Исходный чертёж не найден: " + path, path);
            string action = GetStr(req, "action").ToLowerInvariant();
            if (action == "list")
            {
                var w0 = new List<string>();
                return ListTables(DwgHelpers.LoadDocument(path, w0));
            }
            if (action != "purge" && action != "upsert_style" && action != "delete_style")
                throw new ArgumentException($"Неизвестное действие manage_tables: '{action}'. Допустимо: purge | upsert_style | delete_style | list.");

            string outPath = GetStr(req, "output_path");
            var warnings = new List<string>();
            var doc = DwgHelpers.LoadDocument(path, warnings, forMutation: true);
            bool allowProxySave = GetBool(req, "allow_proxy_save") ?? false;
            var proxies = DwgHelpers.DetectProxies(doc);
            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["engine"] = "AiDwgCore Table Manager (ACadSharp)",
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["saved"] = false,
                    ["output_path"] = "",
                    ["reason"] = "В чертеже обнаружены прокси-объекты — управление таблицами через автономное ядро требует allow_proxy_save=true (или run_autocad_script)."
                };
            }

            JObject result;
            if (action == "purge") result = Purge(doc, req, warnings);
            else if (action == "upsert_style")
            {
                string table = NormalizeTable(GetStr(req, "table", "style_type", "kind", "type"));
                if (table == "linetype") result = UpsertLineType(doc, req, warnings);
                else if (table == "text_style") result = UpsertTextStyle(doc, req);
                else if (table == "dim_style") result = UpsertDimStyle(doc, req);
                else if (table == "layout") result = UpsertLayout(doc, req);
                else throw new ArgumentException($"Неизвестная таблица '{table}' для upsert_style (допустимо: linetype, text_style, dim_style, layout).");
            }
            else result = DeleteStyle(doc, req);

            bool noEffective = result.Value<bool?>("no_effective_changes") ?? !(result.Value<bool?>("changed") ?? false);
            if (noEffective)
            {
                return new JObject
                {
                    ["engine"] = "AiDwgCore Table Manager (ACadSharp)",
                    ["saved"] = false, ["no_effective_changes"] = true, ["output_path"] = "",
                    ["has_proxies"] = proxies.HasProxies,
                    ["action"] = action,
                    ["result"] = result,
                    ["purged_counts"] = result["purged_counts"], ["purged_items"] = result["purged_items"],
                    ["changed"] = false,
                    ["parser_warnings"] = new JArray(warnings)
                };
            }
            if (string.IsNullOrEmpty(outPath))
                outPath = Path.Combine(Path.GetTempPath(), "dwg_tables_" + Guid.NewGuid().ToString("N") + ".dwg");
            if (string.Equals(Path.GetFullPath(outPath), Path.GetFullPath(path), StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("output_path не может совпадать с исходным file_path.");
            bool overwrite = GetBool(req, "overwrite_existing") ?? true;
            DwgHelpers.SaveDocument(doc, outPath, warnings, overwrite);
            result["saved"] = true;
            result["output_path"] = Path.GetFullPath(outPath);
            result["no_effective_changes"] = false;
            result["has_proxies"] = proxies.HasProxies;
            result["parser_warnings"] = new JArray(warnings);
            result["engine"] = "AiDwgCore Table Manager (ACadSharp)";
            // Promote common top-level fields for tooling convenience.
            return new JObject
            {
                ["engine"] = "AiDwgCore Table Manager (ACadSharp)",
                ["saved"] = true,
                ["no_effective_changes"] = false,
                ["output_path"] = Path.GetFullPath(outPath),
                ["has_proxies"] = proxies.HasProxies,
                ["action"] = action,
                ["changed"] = true,
                ["result"] = result,
                ["table"] = result["table"] ?? "",
                ["name"] = result["name"] ?? "",
                ["purged_counts"] = result["purged_counts"] ?? new JObject(),
                ["purged_items"] = result["purged_items"] ?? new JArray(),
                ["iterations"] = result["iterations"] ?? 0,
                ["purged_total"] = result["purged_total"] ?? 0,
                ["parser_warnings"] = new JArray(warnings)
            };
        }
    }
}
