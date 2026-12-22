using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Objects;
using ACadSharp.Tables;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// ECO01: native AutoCAD Layer State (.las) parser / generator plus extended drawing
    /// configuration inspection (linetypes, text styles, dimension styles, layer states).
    ///
    /// The .las format is the text group-code format produced by AutoCAD
    /// LAYERSTATE / layerstate-export: a header
    ///  0 LAYERSTATEDICTIONARY, 0 LAYERSTATE, 1 name, 91 mask, 301 description,
    ///  290 hidden, 302 current layer
    /// followed by repeating layer blocks starting with group code 8 (layer name):
    ///  90 state bits (1=Off, 2=Frozen, 4=Locked, 8=Plottable, 16=NewViewportFrozen),
    ///  62 ACI color, 420 optional TrueColor, 370 lineweight, 6 linetype,
    ///  2 plot style, 440 transparency, 4 description.
    /// </summary>
    internal static class DwgLayerState
    {
        private const int LayerStateMaskAll = 0x7FF;

        private sealed class LayerData
        {
            public string Name = "";
            public bool On = true;
            public bool Frozen;
            public bool Locked;
            public bool Plot = true;
            public bool NewViewportFrozen;
            public int Flags;
            public int ColorIndex = 7;
            public int? TrueColor;
            public string LineType = "Continuous";
            public int LineWeight = -3;
            public string PlotStyle = "";
            public int Transparency; // 0..90 percent, 0 = opaque
            public int TransparencyRaw;
            public string Description = "";
        }

        private sealed class StateData
        {
            public string Name = "LayerState";
            public string Description = "";
            public bool Hidden;
            public string CurrentLayer = "";
            public int Mask = LayerStateMaskAll;
            public readonly List<LayerData> Layers = new List<LayerData>();
        }

        private static string ReadTextFile(string path)
        {
            var bytes = File.ReadAllBytes(path);
            if (bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
                return Encoding.UTF8.GetString(bytes, 3, bytes.Length - 3);
            if (bytes.Length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE)
                return Encoding.Unicode.GetString(bytes, 2, bytes.Length - 2);
            if (bytes.Length >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF)
                return Encoding.BigEndianUnicode.GetString(bytes, 2, bytes.Length - 2);
            try
            {
                return new UTF8Encoding(false, true).GetString(bytes);
            }
            catch
            {
                try
                {
                    return Encoding.GetEncoding(1251).GetString(bytes);
                }
                catch
                {
                    return Encoding.Default.GetString(bytes);
                }
            }
        }

        private static List<KeyValuePair<int, string>> ParsePairs(string text, List<string> warnings)
        {
            var pairs = new List<KeyValuePair<int, string>>();
            var lines = (text ?? "").Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            int i = 0;
            while (i < lines.Length)
            {
                string raw = lines[i];
                string trimmed = raw.Trim();
                if (trimmed.Length == 0 || trimmed.StartsWith(";") || trimmed.StartsWith("#"))
                {
                    i++;
                    continue;
                }
                int code;
                if (!int.TryParse(trimmed, NumberStyles.Integer, CultureInfo.InvariantCulture, out code))
                {
                    // Tolerate comment-like free text between groups but warn once.
                    if (warnings != null && warnings.Count < 20)
                        warnings.Add($"LAS: строка {i + 1} не является групповым кодом и пропущена: '{trimmed}'.");
                    i++;
                    continue;
                }
                string value = (i + 1 < lines.Length) ? lines[i + 1] : "";
                if (value.EndsWith("\r")) value = value.Substring(0, value.Length - 1);
                pairs.Add(new KeyValuePair<int, string>(code, value));
                i += 2;
            }
            return pairs;
        }

        private static int ParseInt(string s, int fallback)
        {
            int v;
            return int.TryParse((s ?? "").Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out v) ? v : fallback;
        }

        private static bool ParseBool(string s)
        {
            int v = ParseInt(s, 0);
            return v != 0;
        }

        private static int NormalizeTransparencyRaw(int raw)
        {
            // DXF transparency: 0x020000TT where TT is opacity (255 = opaque, 0 = invisible).
            if (raw == 0) return 0;
            if ((raw & 0x02000000) != 0)
            {
                int opacity = raw & 0xFF;
                int percent = (int)Math.Round((255 - opacity) * 100.0 / 255.0);
                return Math.Max(0, Math.Min(90, percent));
            }
            if (raw > 0 && raw <= 90) return raw;
            return 0;
        }

        private static int PercentToRaw(int percent)
        {
            if (percent <= 0) return 0;
            percent = Math.Max(0, Math.Min(90, percent));
            int opacity = (int)Math.Round(255.0 * (100 - percent) / 100.0);
            opacity = Math.Max(0, Math.Min(255, opacity));
            return 0x02000000 | opacity;
        }

        private static StateData ParseLas(string path)
        {
            if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
                throw new FileNotFoundException("LAS-файл не найден: " + path, path);
            var warnings = new List<string>();
            var pairs = ParsePairs(ReadTextFile(path), warnings);
            if (pairs.Count < 2 ||
                pairs[0].Key != 0 || !pairs[0].Value.Trim().Equals("LAYERSTATEDICTIONARY", StringComparison.OrdinalIgnoreCase) ||
                pairs[1].Key != 0 || !pairs[1].Value.Trim().Equals("LAYERSTATE", StringComparison.OrdinalIgnoreCase))
            {
                throw new ArgumentException("Некорректный формат LAS: отсутствует заголовок LAYERSTATEDICTIONARY/LAYERSTATE.");
            }

            var state = new StateData();
            int idx = 2;
            LayerData current = null;
            while (idx < pairs.Count)
            {
                int code = pairs[idx].Key;
                string val = pairs[idx].Value;
                idx++;
                if (code == 0 && val.Trim().Equals("LAYERSTATE", StringComparison.OrdinalIgnoreCase))
                    continue;
                if (code == 8)
                {
                    current = new LayerData { Name = val.Trim() };
                    if (string.IsNullOrEmpty(current.Name))
                        throw new ArgumentException("Некорректный формат LAS: пустое имя слоя в блоке 8.");
                    state.Layers.Add(current);
                    continue;
                }
                if (current == null)
                {
                    switch (code)
                    {
                        case 1: state.Name = val.Trim(); break;
                        case 91: state.Mask = ParseInt(val, LayerStateMaskAll); break;
                        case 301: state.Description = val; break;
                        case 290: state.Hidden = ParseBool(val); break;
                        case 302: state.CurrentLayer = val.Trim(); break;
                    }
                    continue;
                }
                switch (code)
                {
                    case 90:
                        current.Flags = ParseInt(val, 8);
                        current.On = (current.Flags & 1) == 0;
                        current.Frozen = (current.Flags & 2) != 0;
                        current.Locked = (current.Flags & 4) != 0;
                        current.Plot = (current.Flags & 8) != 0;
                        current.NewViewportFrozen = (current.Flags & 16) != 0;
                        break;
                    case 62:
                        current.ColorIndex = Math.Abs(ParseInt(val, 7));
                        break;
                    case 420:
                        current.TrueColor = ParseInt(val, -1) >= 0 ? ParseInt(val, -1) : (int?)null;
                        break;
                    case 370:
                        current.LineWeight = ParseInt(val, -3);
                        break;
                    case 6:
                        current.LineType = val.Trim();
                        break;
                    case 2:
                        current.PlotStyle = val.Trim();
                        break;
                    case 440:
                        current.TransparencyRaw = ParseInt(val, 0);
                        current.Transparency = NormalizeTransparencyRaw(current.TransparencyRaw);
                        break;
                    case 4:
                    case 300:
                        // 4 = AcDbLayerTableRecord description; 300 accepted as a legacy alias.
                        if (string.IsNullOrEmpty(current.Description)) current.Description = val;
                        break;
                }
            }
            if (state.Layers.Count == 0)
                throw new ArgumentException("Некорректный формат LAS: не найдено ни одного блока слоя (код 8).");
            if (string.IsNullOrEmpty(state.CurrentLayer)) state.CurrentLayer = state.Layers[0].Name;
            return state;
        }

        private static void AppendPair(StringBuilder sb, int code, string value)
        {
            string clean = (value ?? "").Replace("\r\n", " ").Replace('\r', ' ').Replace('\n', ' ');
            sb.Append(code.ToString(CultureInfo.InvariantCulture)).Append("\r\n");
            sb.Append(clean).Append("\r\n");
        }

        private static string SerializeLas(StateData state)
        {
            var sb = new StringBuilder();
            AppendPair(sb, 0, "LAYERSTATEDICTIONARY");
            AppendPair(sb, 0, "LAYERSTATE");
            AppendPair(sb, 1, state.Name);
            AppendPair(sb, 91, state.Mask.ToString(CultureInfo.InvariantCulture));
            AppendPair(sb, 301, state.Description);
            AppendPair(sb, 290, state.Hidden ? "1" : "0");
            AppendPair(sb, 302, state.CurrentLayer);
            foreach (var l in state.Layers)
            {
                int flags = 0;
                if (!l.On) flags |= 1;
                if (l.Frozen) flags |= 2;
                if (l.Locked) flags |= 4;
                if (l.Plot) flags |= 8;
                if (l.NewViewportFrozen) flags |= 16;
                AppendPair(sb, 8, l.Name);
                AppendPair(sb, 90, flags.ToString(CultureInfo.InvariantCulture));
                AppendPair(sb, 62, Math.Max(1, l.ColorIndex).ToString(CultureInfo.InvariantCulture));
                if (l.TrueColor.HasValue)
                    AppendPair(sb, 420, (l.TrueColor.Value & 0xFFFFFF).ToString(CultureInfo.InvariantCulture));
                AppendPair(sb, 370, l.LineWeight.ToString(CultureInfo.InvariantCulture));
                AppendPair(sb, 6, string.IsNullOrEmpty(l.LineType) ? "Continuous" : l.LineType);
                AppendPair(sb, 2, string.IsNullOrEmpty(l.PlotStyle) ? ("Color_" + Math.Max(1, l.ColorIndex).ToString(CultureInfo.InvariantCulture)) : l.PlotStyle);
                AppendPair(sb, 440, PercentToRaw(l.Transparency).ToString(CultureInfo.InvariantCulture));
                if (!string.IsNullOrEmpty(l.Description))
                    AppendPair(sb, 4, l.Description);
            }
            return sb.ToString();
        }

        private static int WriteTextAtomic(string outputPath, string text, string encodingName, out string effectiveEncoding)
        {
            string norm = (encodingName ?? "").Trim().ToLowerInvariant();
            Encoding enc;
            switch (norm)
            {
                case "utf-16":
                case "utf-16le":
                case "utf16":
                case "utf16le":
                case "unicode":
                    enc = new UnicodeEncoding(bigEndian: false, byteOrderMark: true);
                    effectiveEncoding = "utf-16le";
                    break;
                case "cp1251":
                case "windows-1251":
                case "win1251":
                case "ansi":
                case "1251":
                    try
                    {
                        enc = Encoding.GetEncoding(1251);
                        effectiveEncoding = "cp1251";
                    }
                    catch
                    {
                        enc = new UTF8Encoding(true);
                        effectiveEncoding = "utf-8-bom";
                    }
                    break;
                case "utf-8-nobom":
                case "utf8-nobom":
                case "utf-8":
                case "utf8":
                    enc = new UTF8Encoding(false);
                    effectiveEncoding = "utf-8";
                    break;
                default:
                    // UTF-8 with BOM (EF BB BF): AutoCAD AcFILE/AdCharFormatter requires a BOM
                    // to detect UTF-8; without a BOM AutoCAD treats .las as ANSI (CP1251) and
                    // corrupts Cyrillic layer names into mojibake.
                    enc = new UTF8Encoding(true);
                    effectiveEncoding = "utf-8-bom";
                    break;
            }

            var preamble = enc.GetPreamble();
            var body = enc.GetBytes(text ?? "");
            var bytes = new byte[preamble.Length + body.Length];
            if (preamble.Length > 0)
                Buffer.BlockCopy(preamble, 0, bytes, 0, preamble.Length);
            if (body.Length > 0)
                Buffer.BlockCopy(body, 0, bytes, preamble.Length, body.Length);

            string full = Path.GetFullPath(outputPath);
            string dir = Path.GetDirectoryName(full);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            string tmp = full + ".aicore_tmp_" + Guid.NewGuid().ToString("N").Substring(0, 8);
            try
            {
                File.WriteAllBytes(tmp, bytes);
                if (File.Exists(full))
                    File.Replace(tmp, full, null);
                else
                    File.Move(tmp, full);
            }
            finally
            {
                try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
            }
            return bytes.Length;
        }

        private static string TrimName(string s) { return (s ?? "").Trim(); }

        private static bool TryParseHexColor(string s, out int rgb)
        {
            rgb = 0;
            string t = (s ?? "").Trim();
            if (t.StartsWith("#")) t = t.Substring(1);
            if (t.Length != 6 && t.Length != 8) return false;
            if (t.Length == 8) t = t.Substring(2); // AARRGGBB -> RRGGBB
            int v;
            if (!int.TryParse(t, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out v)) return false;
            rgb = v & 0xFFFFFF;
            return true;
        }

        private static int? ReadTrueColorToken(JObject obj, int colorIndex, out int? newColorIndex)
        {
            newColorIndex = null;
            foreach (var key in new[] { "true_color", "truecolor", "trueColor", "rgb_hex" })
            {
                var tok = obj[key];
                if (tok == null) continue;
                if (tok.Type == JTokenType.Integer)
                    return tok.Value<int>() & 0xFFFFFF;
                if (tok.Type == JTokenType.String)
                {
                    string s = tok.Value<string>();
                    int hex;
                    if (TryParseHexColor(s, out hex)) return hex;
                    int num;
                    if (int.TryParse(s.Trim(), out num)) return num & 0xFFFFFF;
                }
            }
            var rgbArr = obj["rgb"] as JArray;
            if (rgbArr != null && rgbArr.Count >= 3)
            {
                try
                {
                    int r = Math.Max(0, Math.Min(255, rgbArr[0].Value<int>()));
                    int g = Math.Max(0, Math.Min(255, rgbArr[1].Value<int>()));
                    int b = Math.Max(0, Math.Min(255, rgbArr[2].Value<int>()));
                    return (r << 16) | (g << 8) | b;
                }
                catch { }
            }
            var colorTok = obj["color"];
            if (colorTok != null)
            {
                if (colorTok.Type == JTokenType.String)
                {
                    int hex;
                    if (TryParseHexColor(colorTok.Value<string>(), out hex)) return hex;
                }
                else if (colorTok.Type == JTokenType.Array && ((JArray)colorTok).Count >= 3)
                {
                    try
                    {
                        var ca = (JArray)colorTok;
                        return (ca[0].Value<int>() << 16) | (ca[1].Value<int>() << 8) | ca[2].Value<int>();
                    }
                    catch { }
                }
            }
            return null;
        }

        private static LayerData FromJson(JObject o, List<string> warnings)
        {
            if (o == null) return null;
            var l = new LayerData();
            l.Name = TrimName(GetStr(o, "name", "layer", "layer_name"));
            if (string.IsNullOrEmpty(l.Name))
                throw new ArgumentException("В элементе layers[] не указано имя слоя (name).");

            l.On = true;
            if (o["is_on"] != null) l.On = ToBool(o["is_on"], true);
            if (o["on"] != null) l.On = ToBool(o["on"], true);
            if (o["off"] != null) l.On = !ToBool(o["off"], false);
            if (o["frozen"] != null) l.Frozen = ToBool(o["frozen"], false);
            if (o["is_frozen"] != null) l.Frozen = ToBool(o["is_frozen"], false);
            if (o["locked"] != null) l.Locked = ToBool(o["locked"], false);
            if (o["is_locked"] != null) l.Locked = ToBool(o["is_locked"], false);

            l.Plot = true;
            if (o["plot"] != null) l.Plot = ToBool(o["plot"], true);
            if (o["is_plot"] != null) l.Plot = ToBool(o["is_plot"], true);
            if (o["plottable"] != null) l.Plot = ToBool(o["plottable"], true);
            if (o["is_plottable"] != null) l.Plot = ToBool(o["is_plottable"], true);
            if (o["new_viewport_frozen"] != null) l.NewViewportFrozen = ToBool(o["new_viewport_frozen"], false);
            if (o["newvp_frozen"] != null) l.NewViewportFrozen = ToBool(o["newvp_frozen"], false);

            int colorIdx = 7;
            if (o["color_index"] != null) colorIdx = Math.Abs(ToInt(o["color_index"], 7));
            else if (o["color"] != null && (o["color"].Type == JTokenType.Integer))
                colorIdx = Math.Abs(o["color"].Value<int>());
            l.ColorIndex = colorIdx <= 0 ? 7 : colorIdx;
            int? newColorIdx;
            l.TrueColor = ReadTrueColorToken(o, l.ColorIndex, out newColorIdx);

            l.LineType = GetStr(o, "linetype", "line_type", "lineType");
            if (string.IsNullOrEmpty(l.LineType)) l.LineType = "Continuous";
            l.LineWeight = ToInt(o["lineweight"] ?? o["line_weight"], -3);
            l.PlotStyle = GetStr(o, "plot_style", "plotstyle");
            l.Description = GetStr(o, "description", "desc");
            int transp = ToInt(o["transparency_in_percent"] ?? o["transparency_percent"], -1);
            if (transp < 0)
            {
                var ttok = o["transparency"];
                if (ttok != null && ttok.Type == JTokenType.Integer)
                {
                    int raw = ttok.Value<int>();
                    if (raw > 0x2000000) transp = NormalizeTransparencyRaw(raw);
                    else transp = NormalizeTransparencyRaw(PercentToRaw(Math.Max(0, raw)));
                }
                else if (ttok != null && ttok.Type == JTokenType.Float)
                {
                    transp = (int)Math.Round(ttok.Value<double>());
                }
            }
            l.Transparency = Math.Max(0, Math.Min(90, transp < 0 ? 0 : transp));
            return l;
        }

        private static JToken GetToken(JObject o, params string[] keys)
        {
            foreach (var k in keys)
                if (o[k] != null) return o[k];
            return null;
        }

        private static string GetStr(JObject o, params string[] keys)
        {
            var t = GetToken(o, keys);
            if (t == null || t.Type == JTokenType.Null) return "";
            return t.ToString().Trim();
        }

        private static bool ToBool(JToken t, bool def)
        {
            if (t == null || t.Type == JTokenType.Null) return def;
            if (t.Type == JTokenType.Boolean) return t.Value<bool>();
            if (t.Type == JTokenType.Integer) return t.Value<int>() != 0;
            string s = t.ToString().Trim().ToLowerInvariant();
            if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
            if (s == "false" || s == "0" || s == "no" || s == "off") return false;
            return def;
        }

        private static int ToInt(JToken t, int def)
        {
            if (t == null || t.Type == JTokenType.Null) return def;
            if (t.Type == JTokenType.Integer) return t.Value<int>();
            if (t.Type == JTokenType.Float) return (int)Math.Round(t.Value<double>());
            int v;
            if (int.TryParse(t.ToString().Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out v)) return v;
            return def;
        }

        private static void ApplyOverrides(LayerData l, JObject o)
        {
            if (o == null) return;
            if (o["is_on"] != null) l.On = ToBool(o["is_on"], l.On);
            if (o["on"] != null) l.On = ToBool(o["on"], l.On);
            if (o["off"] != null) l.On = !ToBool(o["off"], !l.On);
            if (o["frozen"] != null) l.Frozen = ToBool(o["frozen"], l.Frozen);
            if (o["is_frozen"] != null) l.Frozen = ToBool(o["is_frozen"], l.Frozen);
            if (o["locked"] != null) l.Locked = ToBool(o["locked"], l.Locked);
            if (o["is_locked"] != null) l.Locked = ToBool(o["is_locked"], l.Locked);
            if (o["plot"] != null) l.Plot = ToBool(o["plot"], l.Plot);
            if (o["plottable"] != null) l.Plot = ToBool(o["plottable"], l.Plot);
            if (o["is_plottable"] != null) l.Plot = ToBool(o["is_plottable"], l.Plot);
            if (o["new_viewport_frozen"] != null) l.NewViewportFrozen = ToBool(o["new_viewport_frozen"], l.NewViewportFrozen);
            if (o["color_index"] != null) l.ColorIndex = Math.Abs(ToInt(o["color_index"], l.ColorIndex));
            int? newIdx;
            var tc = ReadTrueColorToken(o, l.ColorIndex, out newIdx);
            if (tc.HasValue) l.TrueColor = tc;
            else if (o["clear_true_color"] != null && ToBool(o["clear_true_color"], false)) l.TrueColor = null;
            var lt = GetStr(o, "linetype", "line_type", "lineType");
            if (!string.IsNullOrEmpty(lt)) l.LineType = lt;
            if (o["lineweight"] != null) l.LineWeight = ToInt(o["lineweight"], l.LineWeight);
            if (o["line_weight"] != null) l.LineWeight = ToInt(o["line_weight"], l.LineWeight);
            var ps = GetStr(o, "plot_style", "plotstyle");
            if (!string.IsNullOrEmpty(ps)) l.PlotStyle = ps;
            var desc = GetStr(o, "description", "desc");
            if (!string.IsNullOrEmpty(desc)) l.Description = desc;
            if (o["transparency"] != null) l.Transparency = Math.Max(0, Math.Min(90, ToInt(o["transparency"], l.Transparency)));
            if (o["transparency_percent"] != null) l.Transparency = Math.Max(0, Math.Min(90, ToInt(o["transparency_percent"], l.Transparency)));
        }

        private static bool WildcardMatch(string name, string pattern)
        {
            if (string.IsNullOrEmpty(pattern)) return true;
            string rx = "^" + Regex.Escape(pattern).Replace("\\*", ".*").Replace("\\?", ".") + "$";
            return Regex.IsMatch(name ?? "", rx, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        }

        private static JObject LayerToJson(LayerData l)
        {
            var o = new JObject
            {
                ["name"] = l.Name,
                ["on"] = l.On,
                ["off"] = !l.On,
                ["frozen"] = l.Frozen,
                ["locked"] = l.Locked,
                ["plot"] = l.Plot,
                ["plottable"] = l.Plot,
                ["new_viewport_frozen"] = l.NewViewportFrozen,
                ["flags"] = BuildFlags(l),
                ["color_index"] = l.ColorIndex,
                ["linetype"] = l.LineType,
                ["lineweight"] = l.LineWeight,
                ["plot_style"] = l.PlotStyle,
                ["transparency"] = l.Transparency,
                ["description"] = l.Description
            };
            if (l.TrueColor.HasValue)
            {
                int v = l.TrueColor.Value & 0xFFFFFF;
                o["true_color"] = v;
                o["rgb"] = new JArray((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
            }
            return o;
        }

        private static int BuildFlags(LayerData l)
        {
            int flags = 0;
            if (!l.On) flags |= 1;
            if (l.Frozen) flags |= 2;
            if (l.Locked) flags |= 4;
            if (l.Plot) flags |= 8;
            if (l.NewViewportFrozen) flags |= 16;
            return flags;
        }

        private static JObject MaskToJson(int mask)
        {
            return new JObject
            {
                ["on"] = (mask & 0x1) != 0,
                ["frozen"] = (mask & 0x2) != 0,
                ["locked"] = (mask & 0x4) != 0,
                ["plot"] = (mask & 0x8) != 0,
                ["new_viewport"] = (mask & 0x10) != 0,
                ["color"] = (mask & 0x20) != 0,
                ["linetype"] = (mask & 0x40) != 0,
                ["lineweight"] = (mask & 0x80) != 0,
                ["plot_style"] = (mask & 0x100) != 0,
                ["current_viewport"] = (mask & 0x200) != 0,
                ["transparency"] = (mask & 0x400) != 0
            };
        }

        private static LayerData LayerToData(Layer lyr, string overrideName = null)
        {
            var l = new LayerData();
            l.Name = overrideName ?? (lyr.Name ?? "");
            l.On = lyr.IsOn;
            l.Frozen = lyr.Flags.HasFlag(LayerFlags.Frozen);
            l.Locked = lyr.Flags.HasFlag(LayerFlags.Locked);
            l.NewViewportFrozen = lyr.Flags.HasFlag(LayerFlags.FrozenNewViewports);
            l.Plot = lyr.PlotFlag;
            var col = lyr.Color;
            if (col.IsTrueColor)
            {
                l.TrueColor = ((int)col.R << 16) | ((int)col.G << 8) | (int)col.B;
                l.ColorIndex = Math.Max(1, (int)col.GetApproxIndex());
            }
            else
            {
                int idx = col.Index;
                l.ColorIndex = (idx <= 0 || idx > 255) ? Math.Max(1, (int)col.GetApproxIndex()) : idx;
            }
            l.LineType = lyr.LineType?.Name ?? "Continuous";
            l.LineWeight = (int)lyr.LineWeight;
            l.PlotStyle = "Color_" + l.ColorIndex.ToString(CultureInfo.InvariantCulture);
            return l;
        }

        private static void CollectXrefLayersRecursive(
            CadDocument curDoc,
            string curHostDir,
            string prefix,
            int depth,
            XrefContext xrefCtx,
            Dictionary<string, LayerData> byName,
            List<JObject> xrefSummaryOut,
            List<string> warnings)
        {
            if (curDoc == null || xrefCtx == null || depth > 8) return;
            foreach (var br in curDoc.BlockRecords.OrderBy(b => b?.Name ?? "", StringComparer.OrdinalIgnoreCase))
            {
                if (br == null || !XrefResolver.IsXrefBlock(br)) continue;
                var rec = xrefCtx.Resolve(br, curDoc, curHostDir, depth);
                if (rec == null) continue;

                string nextPrefix = string.IsNullOrEmpty(prefix) ? rec.BlockName : (prefix + "|" + rec.BlockName);
                int addedForThisXref = 0;
                int hostOverridesForThisXref = 0;

                if (rec.Status == "resolved" && rec.Document != null && xrefCtx.TryEnterFile(rec.ResolvedPath))
                {
                    try
                    {
                        foreach (var xLyr in rec.Document.Layers.OrderBy(x => x?.Name ?? "", StringComparer.OrdinalIgnoreCase))
                        {
                            if (xLyr == null || string.IsNullOrWhiteSpace(xLyr.Name)) continue;
                            if (xLyr.Name.Equals("0", StringComparison.OrdinalIgnoreCase) ||
                                xLyr.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase))
                                continue;
                            string fullName = nextPrefix + "|" + xLyr.Name;
                            if (byName.ContainsKey(fullName))
                            {
                                hostOverridesForThisXref++;
                                continue;
                            }
                            byName[fullName] = LayerToData(xLyr, fullName);
                            addedForThisXref++;
                        }

                        string childDir = Path.GetDirectoryName(rec.ResolvedPath) ?? curHostDir;
                        CollectXrefLayersRecursive(rec.Document, childDir, nextPrefix, depth + 1, xrefCtx, byName, xrefSummaryOut, warnings);
                    }
                    finally
                    {
                        xrefCtx.ExitFile(rec.ResolvedPath);
                    }
                }
                else if (rec.Status != "resolved" && warnings != null)
                {
                    warnings.Add($"Внешняя ссылка '{nextPrefix}' ({rec.RawPath}): статус '{rec.Status}' — её слои не удалось загрузить" +
                        (string.IsNullOrEmpty(rec.Error) ? "." : (": " + rec.Error)));
                }

                xrefSummaryOut?.Add(new JObject
                {
                    ["name"] = rec.BlockName,
                    ["prefix"] = nextPrefix,
                    ["path"] = rec.RawPath ?? "",
                    ["resolved_path"] = rec.ResolvedPath ?? "",
                    ["status"] = rec.Status ?? "",
                    ["is_overlay"] = rec.IsOverlay,
                    ["is_unloaded"] = rec.IsUnloaded,
                    ["layers_added"] = addedForThisXref,
                    ["host_overrides_used"] = hostOverridesForThisXref
                });
            }
        }

        public static JObject ExportLayerState(JObject req)
        {
            string inputPath = GetStr(req, "file_path", "input_path", "dwg_path");
            string outputPath = GetStr(req, "output_path", "output");
            if (string.IsNullOrEmpty(outputPath))
                throw new ArgumentException("output_path обязателен для export_layer_state.");

            var warnings = new List<string>();
            var state = new StateData();
            state.Name = GetStr(req, "state_name", "name");
            if (string.IsNullOrEmpty(state.Name)) state.Name = "LayerState";
            state.Description = GetStr(req, "description", "state_description");
            state.Mask = ToInt(req["mask"], LayerStateMaskAll);
            if ((state.Mask & 0xFFF) == 0) state.Mask = LayerStateMaskAll;

            bool includeXrefLayers = ToBool(req["include_xref_layers"], true);
            string requestedEncoding = GetStr(req, "encoding", "charset");
            var xrefSummary = new List<JObject>();
            int hostLayersCount = 0;
            int xrefLayersCount = 0;

            bool usedDwg = false;
            if (!string.IsNullOrEmpty(inputPath))
            {
                if (!File.Exists(inputPath))
                    throw new FileNotFoundException("Исходный чертёж не найден: " + inputPath, inputPath);
                var doc = DwgHelpers.LoadDocument(inputPath, warnings);
                usedDwg = true;

                var byName = new Dictionary<string, LayerData>(StringComparer.OrdinalIgnoreCase);
                foreach (var lyr in doc.Layers.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                {
                    if (lyr == null || string.IsNullOrEmpty(lyr.Name)) continue;
                    byName[lyr.Name] = LayerToData(lyr);
                }

                if (includeXrefLayers)
                {
                    using (var xrefCtx = XrefResolver.BeginScope(inputPath, req))
                    {
                        string hostDir = Path.GetDirectoryName(Path.GetFullPath(inputPath)) ?? "";
                        CollectXrefLayersRecursive(doc, hostDir, "", 0, xrefCtx, byName, xrefSummary, warnings);
                    }
                }

                foreach (var l in byName.Values.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                {
                    state.Layers.Add(l);
                    if (l.Name.IndexOf('|') >= 0) xrefLayersCount++;
                    else hostLayersCount++;
                }
            }
            else
            {
                var layersArr = req["layers"] as JArray;
                if (layersArr == null || layersArr.Count == 0)
                    throw new ArgumentException("Укажите file_path существующего DWG/DXF или непустой массив layers[] с state_name для синтеза LAS.");
                foreach (var lv in layersArr.OfType<JObject>())
                {
                    var l = FromJson(lv, warnings);
                    if (l != null)
                    {
                        state.Layers.Add(l);
                        if (l.Name.IndexOf('|') >= 0) xrefLayersCount++;
                        else hostLayersCount++;
                    }
                }
                if (state.Layers.Count == 0)
                    throw new ArgumentException("Массив layers[] не содержит ни одного корректного слоя.");
            }

            // Optional filter by layer names / wildcards.
            var filterArr = new List<string>();
            if (req["layer_filter"] is JArray)
                foreach (var f in (JArray)req["layer_filter"]) filterArr.Add(f.ToString());
            else if (req["layer_filter"] is JValue && req["layer_filter"].Type == JTokenType.String)
                filterArr.Add(req.Value<string>("layer_filter"));
            else if (req["filter"] != null)
            {
                if (req["filter"] is JArray) foreach (var f in (JArray)req["filter"]) filterArr.Add(f.ToString());
                else filterArr.Add(req["filter"].ToString());
            }
            if (filterArr.Count > 0)
            {
                state.Layers.RemoveAll(l => !filterArr.Any(p => WildcardMatch(l.Name, p)));
                hostLayersCount = state.Layers.Count(l => l.Name.IndexOf('|') < 0);
                xrefLayersCount = state.Layers.Count(l => l.Name.IndexOf('|') >= 0);
            }

            // Optional per-layer overrides: {"LayerName": {"on": false, ...}} or [{"name": "...", ...}].
            var overridesObj = req["overrides"] as JObject;
            if (overridesObj != null)
            {
                foreach (var prop in overridesObj.Properties())
                {
                    var l = state.Layers.FirstOrDefault(x => x.Name.Equals(prop.Name, StringComparison.OrdinalIgnoreCase));
                    if (l != null && prop.Value is JObject) ApplyOverrides(l, (JObject)prop.Value);
                }
            }
            else if (req["overrides"] is JArray)
            {
                foreach (var ov in ((JArray)req["overrides"]).OfType<JObject>())
                {
                    string n = GetStr(ov, "name", "layer", "layer_name");
                    var l = state.Layers.FirstOrDefault(x => x.Name.Equals(n, StringComparison.OrdinalIgnoreCase));
                    if (l != null) ApplyOverrides(l, ov);
                }
            }

            if (state.Layers.Count == 0)
                throw new ArgumentException("После фильтрации не осталось слоёв для экспорта LAS.");
            string cur = GetStr(req, "current_layer", "current");
            state.CurrentLayer = !string.IsNullOrEmpty(cur)
                ? cur
                : (state.Layers.Any(x => x.Name.Equals("0", StringComparison.OrdinalIgnoreCase)) ? "0" : state.Layers[0].Name);

            string lasText = SerializeLas(state);
            int bytesWritten = WriteTextAtomic(outputPath, lasText, requestedEncoding, out string effectiveEncoding);

            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["format"] = "AutoCAD Layer State (LAS)",
                ["saved"] = true,
                ["no_effective_changes"] = false,
                ["output_path"] = Path.GetFullPath(outputPath),
                ["state_name"] = state.Name,
                ["description"] = state.Description,
                ["mask"] = state.Mask,
                ["encoding"] = effectiveEncoding,
                ["layers_count"] = state.Layers.Count,
                ["host_layers_count"] = hostLayersCount,
                ["xref_layers_count"] = xrefLayersCount,
                ["xrefs"] = new JArray(xrefSummary),
                ["layers"] = new JArray(state.Layers.Select(LayerToJson)),
                ["source"] = usedDwg ? Path.GetFullPath(inputPath) : "json",
                ["from_dwg"] = usedDwg,
                ["bytes_written"] = bytesWritten,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        public static JObject InspectLayerState(JObject req)
        {
            string path = GetStr(req, "file_path", "las_path", "state_path", "layer_state_path");
            if (string.IsNullOrEmpty(path))
                throw new ArgumentException("file_path (путь к .las) обязателен для inspect_layer_state.");
            var warnings = new List<string>();
            ParsePairs(ReadTextFile(path), warnings); // collect tolerant parse warnings
            var state = ParseLas(path);
            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["format"] = "AutoCAD Layer State (LAS)",
                ["file_path"] = Path.GetFullPath(path),
                ["state_name"] = state.Name,
                ["description"] = state.Description,
                ["hidden"] = state.Hidden,
                ["current_layer"] = state.CurrentLayer,
                ["mask"] = state.Mask,
                ["mask_bits"] = MaskToJson(state.Mask),
                ["layers_count"] = state.Layers.Count,
                ["layers"] = new JArray(state.Layers.Select(LayerToJson)),
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private static bool TryGetEntryObject(CadDictionary dict, string name, out CadObject obj)
        {
            obj = null;
            if (dict == null) return false;
            try
            {
                if (!dict.ContainsKey(name)) return false;
                var found = dict.GetEntry<NonGraphicalObject>(name);
                obj = found as CadObject;
                return obj != null;
            }
            catch
            {
                return false;
            }
        }

        private static JArray ReadNativeLayerStates(CadDocument doc, List<string> warnings)
        {
            var result = new JArray();
            try
            {
                var layerDict = doc?.Layers?.XDictionary;
                if (layerDict == null) return result;
                CadDictionary lsDict = null;
                try
                {
                    if (layerDict.ContainsKey("ACAD_LAYERSTATES"))
                    {
                        lsDict = layerDict.GetEntry<CadDictionary>("ACAD_LAYERSTATES");
                    }
                }
                catch { }
                if (lsDict == null)
                {
                    foreach (var o in layerDict)
                    {
                        var d = o as CadDictionary;
                        if (d != null && !string.IsNullOrEmpty(d.Name) &&
                            d.Name.Equals("ACAD_LAYERSTATES", StringComparison.OrdinalIgnoreCase))
                        {
                            lsDict = d;
                            break;
                        }
                    }
                }
                if (lsDict == null) return result;

                foreach (var o in lsDict)
                {
                    var xr = o as XRecord;
                    if (xr == null) continue;
                    string name = string.IsNullOrEmpty(xr.Name) ? "LayerState" : xr.Name;
                    string desc = "";
                    int mask = LayerStateMaskAll;
                    bool hidden = false;
                    string current = "";
                    int layerCount = 0;
                    var layerNames = new JArray();
                    string lastLayer = "";
                    try
                    {
                        if (xr.Entries == null) continue;
                        foreach (var e in xr.Entries)
                        {
                            int code = e.Code;
                            object v = e.Value;
                            string s = v == null ? "" : Convert.ToString(v, CultureInfo.InvariantCulture);
                            if (code == 91 && !int.TryParse(s, out mask)) mask = LayerStateMaskAll;
                            if (code == 301) desc = s;
                            if (code == 290) hidden = s == "1" || s.Equals("true", StringComparison.OrdinalIgnoreCase);
                            if (code == 302) current = s;
                            if (code == 330)
                            {
                                layerCount++;
                                if (layerNames.Count < 500) layerNames.Add(lastLayer);
                            }
                        }
                    }
                    catch { }
                    result.Add(new JObject
                    {
                        ["name"] = name,
                        ["description"] = desc,
                        ["mask"] = mask,
                        ["hidden"] = hidden,
                        ["current_layer"] = current,
                        ["layers_count"] = layerCount
                    });
                }
            }
            catch (Exception ex)
            {
                if (warnings != null) warnings.Add("layer_states: " + ex.Message);
            }
            return result;
        }

        /// <summary>
        /// Extended drawing configuration for DwgInspector.Inspect: linetypes, text styles,
        /// dimension styles and native named layer states (ACAD_LAYERSTATES XRecords).
        /// </summary>
        public static JObject BuildExtendedInspection(CadDocument doc, List<string> warnings)
        {
            var outObj = new JObject();
            var linetypes = new JArray();
            try
            {
                foreach (var lt in doc.LineTypes.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                {
                    if (lt == null) continue;
                    linetypes.Add(new JObject
                    {
                        ["name"] = lt.Name ?? "",
                        ["description"] = lt.Description ?? "",
                        ["pattern_length"] = Math.Round(lt.PatternLength, 6),
                        ["is_complex"] = lt.IsComplex
                    });
                }
            }
            catch (Exception ex) { if (warnings != null) warnings.Add("linetypes: " + ex.Message); }
            outObj["linetypes"] = linetypes;

            var textStyles = new JArray();
            try
            {
                foreach (var ts in doc.TextStyles.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                {
                    if (ts == null) continue;
                    var resolved = TextMetrics.ResolveCadTextStyle(ts, null, ts.ObliqueAngle);
                    textStyles.Add(new JObject
                    {
                        ["name"] = ts.Name ?? "",
                        ["font"] = ts.Filename ?? "",
                        ["font_family"] = resolved.FontFamily ?? "",
                        ["bold"] = resolved.Bold,
                        ["italic"] = resolved.Italic,
                        ["bigfont"] = ts.BigFontFilename ?? "",
                        ["height"] = Math.Round(ts.Height, 6),
                        ["width_factor"] = Math.Round(ts.Width, 6),
                        ["oblique_angle"] = Math.Round(ts.ObliqueAngle, 6)
                    });
                }
            }
            catch (Exception ex) { if (warnings != null) warnings.Add("text_styles: " + ex.Message); }
            outObj["text_styles"] = textStyles;

            var dimStyles = new JArray();
            try
            {
                foreach (var ds in doc.DimensionStyles.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                {
                    if (ds == null) continue;
                    dimStyles.Add(new JObject
                    {
                        ["name"] = ds.Name ?? "",
                        ["dimscale"] = Math.Round(ds.ScaleFactor, 6),
                        ["text_height"] = Math.Round(ds.TextHeight, 6),
                        ["arrow_size"] = Math.Round(ds.ArrowSize, 6),
                        ["decimal_places"] = (int)ds.DecimalPlaces,
                        ["linear_scale_factor"] = Math.Round(ds.LinearScaleFactor, 6),
                        ["linetype"] = ds.LineType?.Name ?? ""
                    });
                }
            }
            catch (Exception ex) { if (warnings != null) warnings.Add("dim_styles: " + ex.Message); }
            outObj["dim_styles"] = dimStyles;
            outObj["layer_states"] = ReadNativeLayerStates(doc, warnings);
            return outObj;
        }

        /// <summary>
        /// NAT04: store the named layer state as XRecord inside the ACAD_LAYERSTATES dictionary
        /// of the layer table extension dictionary (same structure AutoCAD uses).
        /// </summary>
        private static void WriteLayerStateDictionary(CadDocument doc, StateData state, List<string> warnings,
            out int writtenLayers, out string error)
        {
            writtenLayers = 0;
            error = "";
            try
            {
                CadDictionary ext = doc.Layers.XDictionary;
                if (ext == null)
                {
                    ext = doc.Layers.CreateExtendedDictionary();
                }
                if (ext == null)
                {
                    error = "ACadSharp не смог создать extension dictionary таблицы слоёв.";
                    return;
                }
                CadDictionary lsDict = null;
                if (ext.ContainsKey("ACAD_LAYERSTATES"))
                {
                    try { lsDict = ext.GetEntry<CadDictionary>("ACAD_LAYERSTATES"); } catch { }
                }
                if (lsDict == null)
                {
                    foreach (var o in ext)
                    {
                        var d = o as CadDictionary;
                        if (d != null && d.Name != null &&
                            (d.Name.Equals("ACAD_LAYERSTATES", StringComparison.OrdinalIgnoreCase) ||
                             d.Name.Equals("ACAD_LAYERSTATE", StringComparison.OrdinalIgnoreCase)))
                        {
                            lsDict = d;
                            break;
                        }
                    }
                }
                if (lsDict == null)
                {
                    lsDict = new CadDictionary("ACAD_LAYERSTATES");
                    ext.Add(lsDict);
                }
                if (lsDict.ContainsKey(state.Name))
                    lsDict.Remove(state.Name);
                var xr = new XRecord(state.Name);
                xr.CreateEntry(91, state.Mask);
                xr.CreateEntry(301, state.Description ?? "");
                xr.CreateEntry(290, state.Hidden ? 1 : 0);
                xr.CreateEntry(302, state.CurrentLayer ?? "");
                foreach (var saved in state.Layers)
                {
                    Layer layer = doc.Layers.FirstOrDefault(l => l != null && l.Name.Equals(saved.Name, StringComparison.OrdinalIgnoreCase));
                    if (layer == null) continue;
                    int flags = 0;
                    if (!saved.On) flags |= 1;
                    if (saved.Frozen) flags |= 2;
                    if (saved.Locked) flags |= 4;
                    if (saved.Plot) flags |= 8;
                    if (saved.NewViewportFrozen) flags |= 16;
                    LineType lt = null;
                    if (!string.IsNullOrEmpty(saved.LineType))
                        lt = doc.LineTypes.FirstOrDefault(x => x != null && x.Name.Equals(saved.LineType, StringComparison.OrdinalIgnoreCase));
                    if (lt == null) lt = layer.LineType;
                    xr.CreateEntry(330, layer);
                    xr.CreateEntry(90, flags);
                    xr.CreateEntry(62, (short)Math.Max(1, Math.Min(255, saved.ColorIndex)));
                    if (saved.TrueColor.HasValue)
                        xr.CreateEntry(92, unchecked((int)(0xC2000000u | (uint)(saved.TrueColor.Value & 0xFFFFFF))));
                    xr.CreateEntry(370, (short)saved.LineWeight);
                    if (lt != null) xr.CreateEntry(331, lt);
                    xr.CreateEntry(1, string.IsNullOrEmpty(saved.PlotStyle)
                        ? "Color_" + Math.Max(1, saved.ColorIndex).ToString(CultureInfo.InvariantCulture)
                        : saved.PlotStyle);
                    if (saved.Transparency > 0)
                        xr.CreateEntry(440, PercentToRaw(saved.Transparency));
                    writtenLayers++;
                }
                lsDict.Add(xr);
            }
            catch (Exception ex)
            {
                error = ex.Message;
                warnings.Add("ACAD_LAYERSTATES: " + ex.Message);
            }
        }

        public static JObject ApplyLayerState(JObject req)
        {
            string srcPath = GetStr(req, "file_path", "input_path", "dwg_path", "source_path");
            string lasPath = GetStr(req, "las_path", "state_path", "layer_state_path", "layer_state_file");
            if (!string.IsNullOrEmpty(srcPath) && lasPath.Length == 0 &&
                srcPath.EndsWith(".las", StringComparison.OrdinalIgnoreCase))
            {
                lasPath = srcPath;
                srcPath = GetStr(req, "dwg_path", "input_dwg_path", "source_dwg_path");
            }
            if (string.IsNullOrEmpty(srcPath))
                throw new ArgumentException("file_path (исходный DWG/DXF) обязателен для apply_layer_state.");
            if (string.IsNullOrEmpty(lasPath))
                throw new ArgumentException("las_path (файл .las) обязателен для apply_layer_state.");
            if (!File.Exists(srcPath))
                throw new FileNotFoundException("Исходный чертёж не найден: " + srcPath, srcPath);
            string outPath = GetStr(req, "output_path", "output");
            bool parseOnly = ToBool(req["dry_run"] ?? req["preview_only"] ?? req["inspect_only"], false);
            if (string.IsNullOrEmpty(outPath) && !parseOnly)
                throw new ArgumentException("output_path обязателен для apply_layer_state (исходный DWG не перезаписывается).");
            if (!string.IsNullOrEmpty(outPath) &&
                string.Equals(Path.GetFullPath(outPath), Path.GetFullPath(srcPath), StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается.");

            var warnings = new List<string>();
            var state = ParseLas(lasPath);
            var doc = DwgHelpers.LoadDocument(srcPath, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);
            bool allowProxySave = ToBool(req["allow_proxy_save"], false);
            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["engine"] = "AiDwgCore (ACadSharp)",
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["saved"] = false,
                    ["output_path"] = "",
                    ["reason"] = "В чертеже обнаружены прокси-объекты или сложные таблицы — для 100% сохранности требуется AutoCAD Core Console (run_autocad_script) или явный флаг allow_proxy_save=true."
                };
            }

            var changes = new JArray();
            var unmatched = new JArray();
            var skippedProps = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var matchedNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            int applied = 0;
            int createdXrefLayers = 0;

            var attachedXrefNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var br in doc.BlockRecords)
            {
                if (br != null && XrefResolver.IsXrefBlock(br) && !string.IsNullOrWhiteSpace(br.Name))
                    attachedXrefNames.Add(br.Name);
            }

            int mask = state.Mask;
            bool applyAll = mask == LayerStateMaskAll || mask == 0;
            bool ApplyBit(int bit) { return applyAll || (mask & bit) != 0; }

            foreach (var saved in state.Layers)
            {
                var layer = doc.Layers.FirstOrDefault(l => l != null && l.Name.Equals(saved.Name, StringComparison.OrdinalIgnoreCase));
                bool createdOverride = false;
                if (layer == null)
                {
                    int pipeIdx = saved.Name.IndexOf('|');
                    if (pipeIdx > 0 && pipeIdx < saved.Name.Length - 1)
                    {
                        string xrefRoot = saved.Name.Substring(0, pipeIdx);
                        if (attachedXrefNames.Contains(xrefRoot))
                        {
                            layer = new Layer(saved.Name)
                            {
                                Flags = LayerFlags.XrefDependent | LayerFlags.XrefResolved,
                                IsOn = true,
                                PlotFlag = true
                            };
                            doc.Layers.Add(layer);
                            createdOverride = true;
                            createdXrefLayers++;
                        }
                    }
                }
                if (layer == null)
                {
                    unmatched.Add(saved.Name);
                    continue;
                }
                matchedNames.Add(layer.Name);
                var changed = new JArray();
                var before = new JObject();
                var after = new JObject();
                if (createdOverride)
                {
                    changed.Add("created_xref_override");
                    before["exists_in_host"] = false;
                    after["exists_in_host"] = true;
                }

                if (ApplyBit(0x20) && (saved.TrueColor.HasValue || saved.ColorIndex > 0))
                {
                    string oldCol = (layer.Color.IsTrueColor ? "rgb(" + layer.Color.R + "," + layer.Color.G + "," + layer.Color.B + ")" : layer.Color.Index.ToString(CultureInfo.InvariantCulture));
                    if (saved.TrueColor.HasValue)
                    {
                        int v = saved.TrueColor.Value & 0xFFFFFF;
                        layer.Color = new Color((byte)((v >> 16) & 0xFF), (byte)((v >> 8) & 0xFF), (byte)(v & 0xFF));
                    }
                    else
                    {
                        layer.Color = new Color((short)Math.Max(1, Math.Min(255, saved.ColorIndex)));
                    }
                    string newCol = (layer.Color.IsTrueColor ? "rgb(" + layer.Color.R + "," + layer.Color.G + "," + layer.Color.B + ")" : layer.Color.Index.ToString(CultureInfo.InvariantCulture));
                    if (oldCol != newCol) { changed.Add("color"); before["color"] = oldCol; after["color"] = newCol; }
                }
                if (ApplyBit(0x1) && layer.IsOn != saved.On)
                {
                    layer.IsOn = saved.On;
                    changed.Add("on");
                    before["on"] = !saved.On; after["on"] = saved.On;
                }
                if (ApplyBit(0x2) && layer.Flags.HasFlag(LayerFlags.Frozen) != saved.Frozen)
                {
                    layer.Flags = saved.Frozen ? (layer.Flags | LayerFlags.Frozen) : (layer.Flags & ~LayerFlags.Frozen);
                    changed.Add("frozen"); before["frozen"] = !saved.Frozen; after["frozen"] = saved.Frozen;
                }
                if (ApplyBit(0x4) && layer.Flags.HasFlag(LayerFlags.Locked) != saved.Locked)
                {
                    layer.Flags = saved.Locked ? (layer.Flags | LayerFlags.Locked) : (layer.Flags & ~LayerFlags.Locked);
                    changed.Add("locked"); before["locked"] = !saved.Locked; after["locked"] = saved.Locked;
                }
                if (ApplyBit(0x8) && layer.PlotFlag != saved.Plot)
                {
                    layer.PlotFlag = saved.Plot;
                    changed.Add("plot"); before["plot"] = !saved.Plot; after["plot"] = saved.Plot;
                }
                // NOTE: ACadSharp rewrites FrozenNewViewports when a layer is frozen during DWG save;
                // trying to toggle it here makes the same .las non-idempotent. Keep it visible in
                // export/inspect but report it as a skipped property for apply.
                if (ApplyBit(0x10) && layer.Flags.HasFlag(LayerFlags.FrozenNewViewports) != saved.NewViewportFrozen)
                {
                    skippedProps.Add("new_viewport_frozen");
                }
                if (ApplyBit(0x40) && !string.IsNullOrEmpty(saved.LineType) &&
                    !string.Equals(layer.LineType?.Name ?? "", saved.LineType, StringComparison.OrdinalIgnoreCase))
                {
                    var lt = doc.LineTypes.FirstOrDefault(x => x != null && x.Name.Equals(saved.LineType, StringComparison.OrdinalIgnoreCase));
                    if (lt != null)
                    {
                        string oldLt = layer.LineType?.Name ?? "";
                        layer.LineType = lt;
                        changed.Add("linetype"); before["linetype"] = oldLt; after["linetype"] = lt.Name;
                    }
                    else
                    {
                        skippedProps.Add("linetype:" + saved.LineType);
                        warnings.Add($"Линия '{saved.LineType}' не найдена в чертеже — свойство linetype слоя '{layer.Name}' не применено.");
                    }
                }
                if (ApplyBit(0x80) && (int)layer.LineWeight != saved.LineWeight &&
                    Enum.IsDefined(typeof(LineWeightType), (short)saved.LineWeight))
                {
                    int oldLw = (int)layer.LineWeight;
                    layer.LineWeight = (LineWeightType)saved.LineWeight;
                    changed.Add("lineweight"); before["lineweight"] = oldLw; after["lineweight"] = saved.LineWeight;
                }
                if ((ApplyBit(0x400) && saved.Transparency != 0) || !string.IsNullOrEmpty(saved.Description))
                {
                    // ACadSharp 3.8.67 does not model Layer transparency / description; keep them visible as skipped.
                    if (ApplyBit(0x400) && saved.Transparency != 0) skippedProps.Add("transparency");
                    if (!string.IsNullOrEmpty(saved.Description)) skippedProps.Add("description:" + layer.Name);
                }
                applied++;
                if (changed.Count > 0)
                {
                    changes.Add(new JObject
                    {
                        ["name"] = layer.Name,
                        ["is_xref_layer"] = layer.Name.IndexOf('|') >= 0,
                        ["changed_properties"] = changed,
                        ["before"] = before,
                        ["after"] = after
                    });
                }
            }

            bool currentLayerChanged = false;
            if (!string.IsNullOrEmpty(state.CurrentLayer) &&
                !string.Equals(doc.Header?.CurrentLayerName ?? "", state.CurrentLayer, StringComparison.OrdinalIgnoreCase) &&
                doc.Layers.Any(l => l != null && l.Name.Equals(state.CurrentLayer, StringComparison.OrdinalIgnoreCase)))
            {
                try
                {
                    doc.Header.CurrentLayerName = state.CurrentLayer;
                    currentLayerChanged = true;
                }
                catch (Exception ex) { warnings.Add("current_layer: " + ex.Message); }
            }

            bool saveIntoDictionary = ToBool(req["save_into_dwg_dictionary"] ?? req["save_to_dwg_dictionary"] ?? req["save_into_dwg"], false);
            bool dictionarySaved = false;
            string dictionaryError = "";
            int dictionaryLayers = 0;
            if (saveIntoDictionary && !parseOnly)
            {
                WriteLayerStateDictionary(doc, state, warnings, out dictionaryLayers, out dictionaryError);
                dictionarySaved = string.IsNullOrEmpty(dictionaryError);
            }

            if (parseOnly)
            {
                return new JObject
                {
                    ["engine"] = "AiDwgCore (ACadSharp)",
                    ["saved"] = false,
                    ["no_effective_changes"] = changes.Count == 0 && !currentLayerChanged,
                    ["dry_run"] = true,
                    ["state_name"] = state.Name,
                    ["matched_layers_count"] = applied,
                    ["created_xref_layers_count"] = createdXrefLayers,
                    ["unmatched_layers"] = unmatched,
                    ["changes_count"] = changes.Count,
                    ["changes"] = changes,
                    ["dictionary_saved"] = false,
                    ["dictionary_layers_count"] = 0,
                    ["dictionary_error"] = dictionaryError,
                    ["skipped_properties"] = new JArray(skippedProps.OrderBy(x => x, StringComparer.OrdinalIgnoreCase)),
                    ["parser_warnings"] = new JArray(warnings)
                };
            }

            if (changes.Count == 0 && !currentLayerChanged && !dictionarySaved)
            {
                return new JObject
                {
                    ["engine"] = "AiDwgCore (ACadSharp)",
                    ["saved"] = false,
                    ["no_effective_changes"] = true,
                    ["output_path"] = "",
                    ["state_name"] = state.Name,
                    ["matched_layers_count"] = applied,
                    ["created_xref_layers_count"] = createdXrefLayers,
                    ["unmatched_layers"] = unmatched,
                    ["changes_count"] = 0,
                    ["changes"] = changes,
                    ["dictionary_saved"] = false,
                    ["dictionary_layers_count"] = dictionaryLayers,
                    ["dictionary_error"] = dictionaryError,
                    ["skipped_properties"] = new JArray(skippedProps.OrderBy(x => x, StringComparer.OrdinalIgnoreCase)),
                    ["has_proxies"] = proxies.HasProxies,
                    ["parser_warnings"] = new JArray(warnings)
                };
            }

            bool overwriteExisting = ToBool(req["overwrite_existing"] ?? req["overwrite"], true);
            DwgHelpers.SaveDocument(doc, outPath, warnings, overwriteExisting);
            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["saved"] = true,
                ["no_effective_changes"] = false,
                ["output_path"] = Path.GetFullPath(outPath),
                ["state_name"] = state.Name,
                ["state_description"] = state.Description,
                ["mask"] = state.Mask,
                ["matched_layers_count"] = applied,
                ["created_xref_layers_count"] = createdXrefLayers,
                ["unmatched_layers"] = unmatched,
                ["changes_count"] = changes.Count,
                ["changes"] = changes,
                ["current_layer_changed"] = currentLayerChanged,
                ["current_layer"] = doc.Header?.CurrentLayerName ?? "",
                ["dictionary_saved"] = dictionarySaved,
                ["dictionary_layers_count"] = dictionaryLayers,
                ["dictionary_error"] = dictionaryError,
                ["skipped_properties"] = new JArray(skippedProps.OrderBy(x => x, StringComparer.OrdinalIgnoreCase)),
                ["has_proxies"] = proxies.HasProxies,
                ["parser_warnings"] = new JArray(warnings)
            };
        }
    }
}
