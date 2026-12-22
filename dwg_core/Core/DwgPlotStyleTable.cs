using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using AiDwgCore.Rendering;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// NAT02: native parser/generator for AutoCAD plot style tables .ctb / .stb.
    /// Container: 48-byte ASCII prefix + 12-byte LE header (adler32 of compressed body,
    /// uncompressed text length, compressed body length) + zlib stream.
    /// Text body is a small brace tree: aci_table / plot_style / custom_lineweight_table.
    /// </summary>
    internal static class DwgPlotStyleTable
    {
        public const int ObjectColor = -1;

        internal static readonly double[] DefaultLineWeights =
        {
            0.00, 0.05, 0.09, 0.10, 0.13, 0.15, 0.18, 0.20, 0.25, 0.30, 0.35, 0.40, 0.45, 0.50,
            0.53, 0.60, 0.65, 0.70, 0.80, 0.90, 1.00, 1.06, 1.20, 1.40, 1.58, 2.00, 2.11
        };

        internal sealed class PlotStyleEntry
        {
            public int Index;
            public string Name = "";
            public string LocalizedName = "";
            public string Description = "";
            public int Color = ObjectColor;
            public int ModeColor;
            public int ColorPolicy = 1;
            public int PhysicalPenNumber = 0;
            public int VirtualPenNumber = 0;
            public int Screen = 100;
            public double LinepatternSize = 0.5;
            public int Linetype = 31;
            public bool AdaptiveLinetype = true;
            public int Lineweight;
            public int FillStyle = 73;
            public int EndStyle = 4;
            public int JoinStyle = 5;

            public bool HasExplicitColor => Color != ObjectColor;
            public bool Grayscale => (ColorPolicy & 2) != 0;
            public bool Dithering => (ColorPolicy & 1) != 0;
        }

        internal sealed class PlotStyleFile
        {
            public string Kind = "ctb"; // ctb | stb
            public string Description = "";
            public double ScaleFactor = 1.0;
            public bool ApplyFactor = false;
            public int CustomLineweightDisplayUnits = 0;
            public readonly List<double> LineWeights = DefaultLineWeights.ToList();
            public readonly List<PlotStyleEntry> Styles = new List<PlotStyleEntry>();
            public readonly List<string> Warnings = new List<string>();

            public PlotStyleEntry ByAci(int aci)
            {
                if (Kind != "ctb" || aci < 1 || aci > 255) return null;
                return Styles.FirstOrDefault(s => s.Index == aci - 1);
            }

            public PlotStyleEntry ByName(string styleName)
            {
                if (Kind != "stb" || Styles.Count == 0) return null;
                string want = (styleName ?? "").Trim();
                if (!string.IsNullOrEmpty(want))
                {
                    var exact = Styles.FirstOrDefault(s =>
                        string.Equals(s.Name, want, StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(s.LocalizedName, want, StringComparison.OrdinalIgnoreCase));
                    if (exact != null) return exact;
                }
                return Styles.FirstOrDefault(s =>
                    string.Equals(s.Name, "Normal", StringComparison.OrdinalIgnoreCase) ||
                    string.Equals(s.LocalizedName, "Normal", StringComparison.OrdinalIgnoreCase)) ?? Styles[0];
            }

            public double LineWeightMmForIndex(int index)
            {
                if (index < 0 || index >= LineWeights.Count) return 0.0;
                return LineWeights[index];
            }

            public bool TryResolvePen(int aci, RgbColor baseColor, out RgbColor color, out double? lineWeightMm)
            {
                return ApplyStyleEntry(ByAci(aci), baseColor, out color, out lineWeightMm);
            }

            public bool TryResolveNamedPen(string styleName, RgbColor baseColor, out RgbColor color, out double? lineWeightMm)
            {
                return ApplyStyleEntry(ByName(styleName), baseColor, out color, out lineWeightMm);
            }

            private bool ApplyStyleEntry(PlotStyleEntry style, RgbColor baseColor, out RgbColor color, out double? lineWeightMm)
            {
                color = baseColor;
                lineWeightMm = null;
                if (style == null) return false;
                bool any = false;

                bool hasColor = style.HasExplicitColor && (byte)((style.Color >> 24) & 0xFF) == 0xC2;
                if (hasColor)
                {
                    color = new RgbColor(
                        (byte)((style.Color >> 16) & 0xFF),
                        (byte)((style.Color >> 8) & 0xFF),
                        (byte)(style.Color & 0xFF),
                        baseColor.A);
                    any = true;
                }
                if (style.Grayscale)
                {
                    byte g = (byte)Math.Round(0.299 * color.R + 0.587 * color.G + 0.114 * color.B);
                    color = new RgbColor(g, g, g, color.A);
                    any = true;
                }
                if (style.Screen < 100)
                {
                    double f = Math.Max(0.0, Math.Min(100.0, style.Screen)) / 100.0;
                    color = new RgbColor(
                        (byte)Math.Round(color.R * f + 255.0 * (1 - f)),
                        (byte)Math.Round(color.G * f + 255.0 * (1 - f)),
                        (byte)Math.Round(color.B * f + 255.0 * (1 - f)),
                        color.A);
                    any = true;
                }
                if (style.Lineweight > 0 && style.Lineweight < LineWeights.Count)
                {
                    double mm = LineWeights[style.Lineweight];
                    if (mm > 1e-9)
                    {
                        if (ApplyFactor && ScaleFactor > 0) mm *= ScaleFactor;
                        lineWeightMm = mm;
                        any = true;
                    }
                }
                return any;
            }
        }

        // ───────────────────────── zlib (DeflateStream + manual zlib wrapper) ─────────────────────────

        private static uint Adler32(byte[] data)
        {
            const uint mod = 65521;
            uint a = 1, b = 0;
            foreach (byte x in data)
            {
                a = (a + x) % mod;
                b = (b + a) % mod;
            }
            return (b << 16) | a;
        }

        internal static byte[] ZlibCompress(byte[] raw)
        {
            using (var ms = new MemoryStream())
            {
                ms.WriteByte(0x78);
                ms.WriteByte(0x9C);
                using (var ds = new DeflateStream(ms, CompressionLevel.Optimal, true))
                {
                    ds.Write(raw, 0, raw.Length);
                }
                uint adler = Adler32(raw);
                ms.WriteByte((byte)(adler >> 24));
                ms.WriteByte((byte)(adler >> 16));
                ms.WriteByte((byte)(adler >> 8));
                ms.WriteByte((byte)adler);
                return ms.ToArray();
            }
        }

        private static byte[] ZlibDecompress(byte[] data, int offset, int count)
        {
            if (count <= 0) return new byte[0];
            int start = offset, len = count;
            if (len >= 6)
            {
                int cmf = data[start];
                int flg = data[start + 1];
                if ((cmf & 0x0F) == 8 && ((cmf << 8) + flg) % 31 == 0)
                {
                    start += 2;
                    len -= 6; // strip zlib header and adler32 trailer
                }
            }
            if (len <= 0) return new byte[0];
            try
            {
                using (var input = new MemoryStream(data, start, len))
                using (var ds = new DeflateStream(input, CompressionMode.Decompress))
                using (var output = new MemoryStream())
                {
                    ds.CopyTo(output);
                    return output.ToArray();
                }
            }
            catch
            {
                // Some producers embed raw deflate without the 2-byte zlib header. Retry from the raw payload.
                using (var input = new MemoryStream(data, offset, count))
                using (var ds = new DeflateStream(input, CompressionMode.Decompress))
                using (var output = new MemoryStream())
                {
                    ds.CopyTo(output);
                    return output.ToArray();
                }
            }
        }

        private static uint ReadU32(byte[] b, int o) =>
            (uint)(b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24));

        private static void WriteU32(byte[] b, int o, uint v)
        {
            b[o] = (byte)v; b[o + 1] = (byte)(v >> 8); b[o + 2] = (byte)(v >> 16); b[o + 3] = (byte)(v >> 24);
        }

        private static string GuessKind(string path)
        {
            return path != null && path.EndsWith(".stb", StringComparison.OrdinalIgnoreCase) ? "stb" : "ctb";
        }

        internal static PlotStyleFile Load(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) throw new ArgumentException("Не указан путь к файлу .ctb/.stb.");
            if (!File.Exists(path)) throw new FileNotFoundException("Файл таблицы стилей печати не найден: " + path, path);
            var bytes = File.ReadAllBytes(path);
            var file = new PlotStyleFile { Kind = GuessKind(path) };
            if (bytes.Length < 60)
                throw new ArgumentException("Некорректный CTB/STB: файл короче 60-байтного заголовка.");

            string prefix = Encoding.ASCII.GetString(bytes, 0, 48);
            if (!prefix.StartsWith("PIAFILEVERSION", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Некорректный CTB/STB: отсутствует заголовок PIAFILEVERSION.");
            if (prefix.IndexOf("STBVER", StringComparison.OrdinalIgnoreCase) >= 0) file.Kind = "stb";
            else if (prefix.IndexOf("CTBVER", StringComparison.OrdinalIgnoreCase) >= 0) file.Kind = "ctb";

            int textLen = (int)Math.Min(int.MaxValue, ReadU32(bytes, 52));
            int compLen = (int)Math.Min(int.MaxValue, ReadU32(bytes, 56));
            if (compLen <= 0 || 60L + compLen > bytes.LongLength)
            {
                // Tolerant fallback: use all remaining bytes as payload.
                compLen = bytes.Length - 60;
            }
            byte[] raw = ZlibDecompress(bytes, 60, compLen);
            if (textLen > 0 && Math.Abs(raw.Length - textLen) > 4)
                file.Warnings.Add($"CTB/STB: заявленная длина текста {textLen} не совпадает с фактической {raw.Length}.");
            string text = Encoding.GetEncoding(1252).GetString(raw);
            text = text.Replace("\0", "");
            ParseText(file, text, path);
            return file;
        }

        private static string Unquote(string v)
        {
            v = (v ?? "").Trim();
            if (v.Length >= 2 && v.StartsWith("\"") && v.EndsWith("\"")) return v.Substring(1, v.Length - 2);
            if (v.StartsWith("\"")) return v.Substring(1);
            return v;
        }

        private static void ApplyKey(PlotStyleFile file, PlotStyleEntry st, string key, string value)
        {
            key = (key ?? "").Trim().ToLowerInvariant();
            string val = Unquote(value);
            if (st != null)
            {
                switch (key)
                {
                    case "name": st.Name = val; break;
                    case "localized_name": st.LocalizedName = val; break;
                    case "description": st.Description = val; break;
                    case "color": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.Color); break;
                    case "mode_color": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.ModeColor); break;
                    case "color_policy": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.ColorPolicy); break;
                    case "physical_pen_number": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.PhysicalPenNumber); break;
                    case "virtual_pen_number": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.VirtualPenNumber); break;
                    case "screen": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.Screen); break;
                    case "linepattern_size": double.TryParse(val, NumberStyles.Float, CultureInfo.InvariantCulture, out st.LinepatternSize); break;
                    case "linetype": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.Linetype); break;
                    case "adaptive_linetype": st.AdaptiveLinetype = string.Equals(val, "true", StringComparison.OrdinalIgnoreCase) || val == "1"; break;
                    case "lineweight": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.Lineweight); break;
                    case "fill_style": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.FillStyle); break;
                    case "end_style": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.EndStyle); break;
                    case "join_style": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out st.JoinStyle); break;
                }
                return;
            }
            switch (key)
            {
                case "description": file.Description = val; break;
                case "scale_factor": double.TryParse(val, NumberStyles.Float, CultureInfo.InvariantCulture, out file.ScaleFactor); break;
                case "apply_factor": file.ApplyFactor = string.Equals(val, "true", StringComparison.OrdinalIgnoreCase) || val == "1"; break;
                case "custom_lineweight_display_units": int.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out file.CustomLineweightDisplayUnits); break;
            }
        }

        private static void ParseText(PlotStyleFile file, string text, string path)
        {
            var lines = text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            int i = 0;
            while (i < lines.Length)
            {
                string trimmed = lines[i].Trim();
                i++;
                if (trimmed.Length == 0 || trimmed.StartsWith(";")) continue;
                if (trimmed.EndsWith("{") && !trimmed.Contains("="))
                {
                    string section = trimmed.Substring(0, trimmed.Length - 1).Trim().ToLowerInvariant();
                    if (section == "plot_style")
                    {
                        while (i < lines.Length)
                        {
                            string sline = lines[i].Trim();
                            i++;
                            if (sline == "}") break;
                            if (sline.Length == 0) continue;
                            if (!sline.EndsWith("{")) continue;
                            string idxTxt = sline.Substring(0, sline.Length - 1).Trim();
                            int idx;
                            if (!int.TryParse(idxTxt, NumberStyles.Integer, CultureInfo.InvariantCulture, out idx)) continue;
                            var st = new PlotStyleEntry { Index = idx };
                            while (i < lines.Length)
                            {
                                string fline = lines[i].Trim();
                                i++;
                                if (fline == "}") break;
                            int eqIdx = fline.IndexOf('=');
                            if (eqIdx <= 0) continue;
                            ApplyKey(file, st, fline.Substring(0, eqIdx), fline.Substring(eqIdx + 1));
                            }
                            if (string.IsNullOrEmpty(st.Name)) st.Name = "Color_" + (st.Index + 1).ToString(CultureInfo.InvariantCulture);
                            if (string.IsNullOrEmpty(st.LocalizedName)) st.LocalizedName = st.Name;
                            file.Styles.Add(st);
                        }
                    }
                    else if (section == "custom_lineweight_table")
                    {
                        var entries = new Dictionary<int, double>();
                        while (i < lines.Length)
                        {
                            string lline = lines[i].Trim();
                            i++;
                            if (lline == "}") break;
                            int eqIdx = lline.IndexOf('=');
                            if (eqIdx <= 0) continue;
                            int idx;
                            double w;
                            if (int.TryParse(lline.Substring(0, eqIdx).Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out idx) &&
                                double.TryParse(lline.Substring(eqIdx + 1).Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out w))
                                entries[idx] = w;
                        }
                        if (entries.Count > 0)
                        {
                            int max = entries.Keys.Max();
                            file.LineWeights.Clear();
                            for (int k = 0; k <= max; k++) file.LineWeights.Add(entries.ContainsKey(k) ? entries[k] : 0.0);
                        }
                    }
                    else
                    {
                        // aci_table / unknown section: skip to closing brace.
                        while (i < lines.Length)
                        {
                            string lline = lines[i].Trim();
                            i++;
                            if (lline == "}") break;
                        }
                    }
                    continue;
                }
                int eq = trimmed.IndexOf('=');
                if (eq > 0) ApplyKey(file, null, trimmed.Substring(0, eq), trimmed.Substring(eq + 1));
            }
            if (file.Styles.Count == 0)
                file.Warnings.Add("CTB/STB: в файле не найдено ни одного стиля пера.");
            if (file.Kind == "ctb")
            {
                // CTB must contain all 255 styles; fill missing indices with defaults for robust reading.
                var byIndex = file.Styles.ToDictionary(s => s.Index);
                for (int idx = 0; idx < 255; idx++)
                {
                    if (byIndex.ContainsKey(idx)) continue;
                    file.Styles.Add(new PlotStyleEntry { Index = idx, Name = "Color_" + (idx + 1).ToString(CultureInfo.InvariantCulture) });
                }
                file.Styles.Sort((a, b) => a.Index.CompareTo(b.Index));
            }
        }

        // ───────────────────────── generator ─────────────────────────

        private static string F(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);

        private static int PackRgb(byte r, byte g, byte b) => unchecked((int)(0xC2000000u | ((uint)r << 16) | ((uint)g << 8) | b));

        private static bool TryParseRgb(JToken tok, out int packed)
        {
            packed = 0;
            if (tok == null || tok.Type == JTokenType.Null) return false;
            if (tok.Type == JTokenType.Integer)
            {
                packed = tok.Value<int>();
                return true;
            }
            if (tok is JArray arr && arr.Count >= 3)
            {
                try
                {
                    byte r = (byte)Math.Max(0, Math.Min(255, arr[0].Value<int>()));
                    byte g = (byte)Math.Max(0, Math.Min(255, arr[1].Value<int>()));
                    byte b = (byte)Math.Max(0, Math.Min(255, arr[2].Value<int>()));
                    packed = PackRgb(r, g, b);
                    return true;
                }
                catch { return false; }
            }
            string s = tok.ToString().Trim();
            if (s.StartsWith("#")) s = s.Substring(1);
            if (s.Length == 6)
            {
                int v;
                if (int.TryParse(s, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out v))
                {
                    packed = PackRgb((byte)((v >> 16) & 0xFF), (byte)((v >> 8) & 0xFF), (byte)(v & 0xFF));
                    return true;
                }
            }
            // "r,g,b" or "255 128 0"
            var parts = s.Split(new[] { ',', ';', ' ' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length == 3)
            {
                try
                {
                    packed = PackRgb((byte)int.Parse(parts[0], CultureInfo.InvariantCulture),
                        (byte)int.Parse(parts[1], CultureInfo.InvariantCulture),
                        (byte)int.Parse(parts[2], CultureInfo.InvariantCulture));
                    return true;
                }
                catch { }
            }
            return false;
        }

        private static byte[] StandardAciRgb(int aci)
        {
            try
            {
                var c = new ACadSharp.Color((short)aci);
                return new[] { c.R, c.G, c.B };
            }
            catch
            {
                return new byte[] { 0, 0, 0 };
            }
        }

        internal static PlotStyleFile BuildPreset(string preset, double scaleFactor = 1.0, bool applyFactor = false)
        {
            string p = (preset ?? "").Trim().ToLowerInvariant();
            if (p == "monochrome" || p == "bw" || p == "black_white") p = "monochrome_gost";
            if (p == "color") p = "color_gost";
            if (p != "monochrome_gost" && p != "grayscale" && p != "color_gost")
                throw new ArgumentException("Неизвестный пресет таблицы печати: '" + preset + "'. Допустимо: monochrome_gost, grayscale, color_gost.");

            var file = new PlotStyleFile
            {
                Kind = "ctb",
                Description = p == "monochrome_gost" ? "GOST monochrome plot style"
                    : (p == "grayscale" ? "Grayscale plot style" : "GOST color plot style"),
                ScaleFactor = scaleFactor,
                ApplyFactor = applyFactor
            };
            for (int aci = 1; aci <= 255; aci++)
            {
                var st = new PlotStyleEntry
                {
                    Index = aci - 1,
                    Name = "Color_" + aci.ToString(CultureInfo.InvariantCulture),
                    LocalizedName = "Color_" + aci.ToString(CultureInfo.InvariantCulture)
                };
                // Default thickness classes (mm), configurable via export JSON.
                double mm = aci <= 9 ? (aci == 8 || aci == 9 ? 0.18 : 0.35) : 0.25;
                st.Lineweight = EnsureLineWeightIndex(file, mm);
                if (p == "monochrome_gost")
                {
                    st.Color = PackRgb(0, 0, 0);
                    st.ModeColor = st.Color;
                    st.ColorPolicy = 1;
                }
                else if (p == "grayscale")
                {
                    var rgb = StandardAciRgb(aci);
                    byte g = (byte)Math.Round(0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2]);
                    st.Color = PackRgb(g, g, g);
                    st.ModeColor = st.Color;
                    st.ColorPolicy = 3;
                }
                file.Styles.Add(st);
            }
            return file;
        }

        private static int EnsureLineWeightIndex(PlotStyleFile file, double mm)
        {
            int bestIdx = -1;
            double bestDiff = double.MaxValue;
            for (int i = 0; i < file.LineWeights.Count; i++)
            {
                double d = Math.Abs(file.LineWeights[i] - mm);
                if (d < bestDiff) { bestDiff = d; bestIdx = i; }
            }
            if (bestIdx >= 0 && bestDiff <= 0.004) return bestIdx;
            double rounded = Math.Round(mm, 2);
            int existing = file.LineWeights.FindIndex(w => Math.Abs(w - rounded) <= 0.004);
            if (existing >= 0) return existing;
            file.LineWeights.Add(rounded);
            return file.LineWeights.Count - 1;
        }

        private static string SerializeText(PlotStyleFile file)
        {
            var sb = new StringBuilder();
            void L(string s) { sb.Append(s).Append("\r\n"); }
            string Q(string s) => "\"" + (s ?? "") + "\"";
            L("description=" + Q(file.Description));
            L("aci_table_available=" + (file.Kind == "ctb" ? "TRUE" : "FALSE"));
            L("scale_factor=" + file.ScaleFactor.ToString("0.0", CultureInfo.InvariantCulture));
            L("apply_factor=" + (file.ApplyFactor ? "TRUE" : "FALSE"));
            L("custom_lineweight_display_units=" + file.CustomLineweightDisplayUnits.ToString(CultureInfo.InvariantCulture));
            if (file.Kind == "ctb")
            {
                L("aci_table{");
                for (int i = 0; i < 255; i++) L(" " + i.ToString(CultureInfo.InvariantCulture) + "=" + Q("Color_" + (i + 1).ToString(CultureInfo.InvariantCulture)));
                L("}");
            }
            L("plot_style{");
            foreach (var st in file.Styles.OrderBy(s => s.Index))
            {
                L(" " + st.Index.ToString(CultureInfo.InvariantCulture) + "{");
                L("  name=" + Q(st.Name ?? ""));
                L("  localized_name=" + Q(st.LocalizedName ?? st.Name ?? ""));
                L("  description=" + Q(st.Description ?? ""));
                L("  color=" + st.Color.ToString(CultureInfo.InvariantCulture));
                if (st.Color != ObjectColor) L("  mode_color=" + (st.ModeColor != 0 ? st.ModeColor : st.Color).ToString(CultureInfo.InvariantCulture));
                L("  color_policy=" + st.ColorPolicy.ToString(CultureInfo.InvariantCulture));
                L("  physical_pen_number=" + st.PhysicalPenNumber.ToString(CultureInfo.InvariantCulture));
                L("  virtual_pen_number=" + st.VirtualPenNumber.ToString(CultureInfo.InvariantCulture));
                L("  screen=" + st.Screen.ToString(CultureInfo.InvariantCulture));
                L("  linepattern_size=" + F(st.LinepatternSize));
                L("  linetype=" + st.Linetype.ToString(CultureInfo.InvariantCulture));
                L("  adaptive_linetype=" + (st.AdaptiveLinetype ? "TRUE" : "FALSE"));
                L("  lineweight=" + st.Lineweight.ToString(CultureInfo.InvariantCulture));
                L("  fill_style=" + st.FillStyle.ToString(CultureInfo.InvariantCulture));
                L("  end_style=" + st.EndStyle.ToString(CultureInfo.InvariantCulture));
                L("  join_style=" + st.JoinStyle.ToString(CultureInfo.InvariantCulture));
                L(" }");
            }
            L("}");
            L("custom_lineweight_table{");
            for (int i = 0; i < file.LineWeights.Count; i++)
                L(" " + i.ToString(CultureInfo.InvariantCulture) + "=" + file.LineWeights[i].ToString("0.00", CultureInfo.InvariantCulture));
            L("}");
            return sb.ToString();
        }

        internal static void Save(PlotStyleFile file, string path)
        {
            string full = Path.GetFullPath(path);
            string dir = Path.GetDirectoryName(full);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            string text = SerializeText(file) + "\0";
            byte[] raw = Encoding.GetEncoding(1252).GetBytes(text);
            byte[] comp = ZlibCompress(raw);
            string prefix = "PIAFILEVERSION_2.0," + (file.Kind == "stb" ? "STBVER1" : "CTBVER1") + ",compress\r\npmzlibcodec";
            if (prefix.Length != 48)
                throw new InvalidOperationException("Внутренняя ошибка CTB/STB заголовка: длина префикса " + prefix.Length);
            byte[] header = new byte[60];
            Encoding.ASCII.GetBytes(prefix, 0, 48, header, 0);
            WriteU32(header, 48, Adler32(comp));
            WriteU32(header, 52, (uint)raw.Length);
            WriteU32(header, 56, (uint)comp.Length);
            byte[] all = new byte[60 + comp.Length];
            Buffer.BlockCopy(header, 0, all, 0, 60);
            Buffer.BlockCopy(comp, 0, all, 60, comp.Length);
            string tmp = full + ".aicore_tmp_" + Guid.NewGuid().ToString("N").Substring(0, 8);
            try
            {
                File.WriteAllBytes(tmp, all);
                if (File.Exists(full)) File.Replace(tmp, full, null);
                else File.Move(tmp, full);
            }
            finally
            {
                try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
            }
        }

        private static JObject EntryToJson(PlotStyleEntry st)
        {
            var o = new JObject
            {
                ["index"] = st.Index,
                ["aci"] = st.Index + 1,
                ["name"] = st.Name,
                ["localized_name"] = st.LocalizedName,
                ["description"] = st.Description,
                ["color"] = st.Color,
                ["color_policy"] = st.ColorPolicy,
                ["dithering"] = st.Dithering,
                ["grayscale"] = st.Grayscale,
                ["physical_pen_number"] = st.PhysicalPenNumber,
                ["virtual_pen_number"] = st.VirtualPenNumber,
                ["screening"] = st.Screen,
                ["linepattern_size"] = Math.Round(st.LinepatternSize, 6),
                ["linetype"] = st.Linetype,
                ["adaptive_linetype"] = st.AdaptiveLinetype,
                ["lineweight_index"] = st.Lineweight,
                ["fill_style"] = st.FillStyle,
                ["end_style"] = st.EndStyle,
                ["join_style"] = st.JoinStyle
            };
            if (st.HasExplicitColor && (byte)((st.Color >> 24) & 0xFF) == 0xC2)
                o["rgb"] = new JArray((st.Color >> 16) & 0xFF, (st.Color >> 8) & 0xFF, st.Color & 0xFF);
            return o;
        }

        public static JObject Inspect(JObject req)
        {
            string path = (req?.Value<string>("file_path") ?? req?.Value<string>("plot_style_path") ?? "").Trim();
            if (string.IsNullOrEmpty(path))
                throw new ArgumentException("file_path (путь к .ctb/.stb) обязателен для inspect_plot_style.");
            var file = Load(path);
            var stylesArr = new JArray();
            foreach (var st in file.Styles.OrderBy(s => s.Index))
            {
                var jo = EntryToJson(st);
                if (file.Kind == "ctb")
                    jo["lineweight_mm"] = Math.Round(file.LineWeightMmForIndex(st.Lineweight), 4);
                stylesArr.Add(jo);
            }
            var tbody = JArray.FromObject(file.LineWeights.Select(w => Math.Round(w, 4)));
            return new JObject
            {
                ["engine"] = "AiDwgCore (native CTB/STB)",
                ["format"] = file.Kind == "stb" ? "AutoCAD STB (named plot styles)" : "AutoCAD CTB (color-dependent plot styles)",
                ["file_path"] = Path.GetFullPath(path),
                ["kind"] = file.Kind,
                ["description"] = file.Description,
                ["scale_factor"] = Math.Round(file.ScaleFactor, 6),
                ["apply_factor"] = file.ApplyFactor,
                ["custom_lineweight_display_units"] = file.CustomLineweightDisplayUnits,
                ["lineweight_table"] = tbody,
                ["styles_count"] = file.Styles.Count,
                ["styles"] = stylesArr,
                ["warnings"] = new JArray(file.Warnings)
            };
        }

        public static JObject Export(JObject req)
        {
            string output = (req?.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(output))
                throw new ArgumentException("output_path обязателен для export_plot_style.");
            string kind = (req?.Value<string>("format") ?? Path.GetExtension(output).TrimStart('.')).Trim().ToLowerInvariant();
            if (kind != "ctb" && kind != "stb") kind = "ctb";
            string preset = (req?.Value<string>("preset") ?? "color_gost").Trim();
            double scaleFactor = req?.Value<double?>("scale_factor") ?? 1.0;
            bool applyFactor = req?.Value<bool?>("apply_factor") ?? false;
            var file = BuildPreset(preset, scaleFactor, applyFactor);
            file.Kind = kind;
            if (req?["description"] != null) file.Description = req.Value<string>("description") ?? file.Description;

            if (req?["lineweights"] is JArray lwArr)
            {
                file.LineWeights.Clear();
                foreach (var w in lwArr) file.LineWeights.Add(w.Value<double>());
            }
            if (req?["lineweights_mm"] is JArray lwmmArr)
            {
                file.LineWeights.Clear();
                foreach (var w in lwmmArr) file.LineWeights.Add(w.Value<double>());
            }

            // Per-ACI color overrides: {"1":"#000000", "2":[r,g,b], ...} (or "aci_1": ...).
            void ApplyColorOverrides(JObject obj)
            {
                foreach (var prop in obj.Properties())
                {
                    string k = prop.Name.Trim();
                    if (k.StartsWith("aci_", StringComparison.OrdinalIgnoreCase)) k = k.Substring(4);
                    int aci;
                    if (!int.TryParse(k, NumberStyles.Integer, CultureInfo.InvariantCulture, out aci) || aci < 1 || aci > 255) continue;
                    int packed;
                    if (!TryParseRgb(prop.Value, out packed)) continue;
                    var st = file.Styles.FirstOrDefault(s => s.Index == aci - 1);
                    if (st == null) continue;
                    st.Color = packed;
                    st.ModeColor = packed;
                }
            }
            if (req?["colors"] is JObject colorsObj) ApplyColorOverrides(colorsObj);
            if (req?["aci_colors"] is JObject aciColorsObj) ApplyColorOverrides(aciColorsObj);

            void ApplyLineWeightOverrides(JObject obj)
            {
                foreach (var prop in obj.Properties())
                {
                    string k = prop.Name.Trim();
                    if (k.StartsWith("aci_", StringComparison.OrdinalIgnoreCase)) k = k.Substring(4);
                    int aci;
                    if (!int.TryParse(k, NumberStyles.Integer, CultureInfo.InvariantCulture, out aci) || aci < 1 || aci > 255) continue;
                    double mm;
                    try { mm = prop.Value.Value<double>(); }
                    catch { if (!double.TryParse(prop.Value.ToString(), NumberStyles.Float, CultureInfo.InvariantCulture, out mm)) continue; }
                    if (mm < 0) continue;
                    var st = file.Styles.FirstOrDefault(s => s.Index == aci - 1);
                    if (st != null) st.Lineweight = EnsureLineWeightIndex(file, mm);
                }
            }
            if (req?["lineweight_mm_by_aci"] is JObject lwmObj) ApplyLineWeightOverrides(lwmObj);
            if (req?["thickness_mm"] is JObject thickObj) ApplyLineWeightOverrides(thickObj);

            if (req?["styles"] is JArray stylesArr)
            {
                foreach (var sv in stylesArr.OfType<JObject>())
                {
                    int aci = sv.Value<int?>("aci") ?? (sv.Value<int?>("index").HasValue ? sv.Value<int>("index") + 1 : 0);
                    if (aci < 1 || aci > 255) continue;
                    var st = file.Styles.FirstOrDefault(s => s.Index == aci - 1);
                    if (st == null) continue;
                    if (sv["name"] != null) st.Name = sv.Value<string>("name") ?? st.Name;
                    if (sv["description"] != null) st.Description = sv.Value<string>("description") ?? "";
                    if (sv["color"] != null)
                    {
                        int packed;
                        if (TryParseRgb(sv["color"], out packed)) { st.Color = packed; st.ModeColor = packed; }
                    }
                    if (sv["screening"] != null) st.Screen = Math.Max(0, Math.Min(100, sv.Value<int>("screening")));
                    if (sv["screen"] != null) st.Screen = Math.Max(0, Math.Min(100, sv.Value<int>("screen")));
                    if (sv["lineweight_mm"] != null)
                    {
                        double mm = sv.Value<double>("lineweight_mm");
                        if (mm >= 0) st.Lineweight = EnsureLineWeightIndex(file, mm);
                    }
                    else if (sv["lineweight"] != null)
                    {
                        int li = sv.Value<int>("lineweight");
                        if (li >= 0 && li < file.LineWeights.Count) st.Lineweight = li;
                    }
                    if (sv["linetype"] != null) st.Linetype = sv.Value<int>("linetype");
                    if (sv["fill_style"] != null) st.FillStyle = sv.Value<int>("fill_style");
                    if (sv["color_policy"] != null) st.ColorPolicy = sv.Value<int>("color_policy");
                    if (sv["grayscale"] != null && sv.Value<bool>("grayscale")) st.ColorPolicy |= 2;
                }
            }

            Save(file, output);
            return new JObject
            {
                ["engine"] = "AiDwgCore (native CTB/STB)",
                ["saved"] = true,
                ["output_path"] = Path.GetFullPath(output),
                ["kind"] = kind,
                ["preset"] = preset,
                ["styles_count"] = file.Styles.Count,
                ["lineweight_table_count"] = file.LineWeights.Count,
                ["description"] = file.Description,
                ["scale_factor"] = file.ScaleFactor,
                ["apply_factor"] = file.ApplyFactor
            };
        }

        /// <summary>Resolve file path relative to the drawing directory if needed (used by renderers).</summary>
        internal static string ResolvePath(string rawPath, string drawingPath)
        {
            if (string.IsNullOrWhiteSpace(rawPath)) return "";
            string p = rawPath.Trim();
            if (File.Exists(p)) return Path.GetFullPath(p);
            if (!Path.IsPathRooted(p) && !string.IsNullOrEmpty(drawingPath))
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(drawingPath));
                if (!string.IsNullOrEmpty(dir))
                {
                    string cand = Path.Combine(dir, p);
                    if (File.Exists(cand)) return Path.GetFullPath(cand);
                }
            }
            return p;
        }
    }
}
