using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    internal sealed class CadLinetypeDefinition
    {
        public string Name = "";
        public string Description = "";
        public List<double> Pattern = new List<double>();
        public double PatternLength => Pattern.Sum(v => Math.Abs(v));
    }

    internal sealed class CadPatLine
    {
        public double AngleDeg;
        public double OriginX, OriginY;
        public double DeltaX, DeltaY;
        public List<double> Dashes = new List<double>();
    }

    internal sealed class CadPatDefinition
    {
        public string Name = "";
        public string Description = "";
        public List<CadPatLine> Lines = new List<CadPatLine>();
    }

    /// <summary>
    /// NAT06: parser/generator for AutoCAD .lin (line types) and .pat (hatch patterns).
    /// Output text is always CRLF, matching Windows AutoCAD expectations.
    /// </summary>
    internal static class DwgPatternParser
    {
        private static double ParseNum(string s, double fallback = double.NaN)
        {
            double v;
            if (double.TryParse((s ?? "").Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out v)) return v;
            return fallback;
        }

        private static string ReadText(string path)
        {
            var bytes = File.ReadAllBytes(path);
            if (bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
                return Encoding.UTF8.GetString(bytes, 3, bytes.Length - 3);
            try { return new UTF8Encoding(false, true).GetString(bytes); }
            catch
            {
                try { return Encoding.GetEncoding(1251).GetString(bytes); }
                catch { return Encoding.Default.GetString(bytes); }
            }
        }

        internal static List<CadLinetypeDefinition> ParseLinText(string text, List<string> warnings = null)
        {
            var result = new List<CadLinetypeDefinition>();
            if (text == null) return result;
            var lines = text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            CadLinetypeDefinition cur = null;
            foreach (var raw in lines)
            {
                string t = raw.Trim();
                if (t.Length == 0 || t.StartsWith(";")) continue;
                if (t.StartsWith("*"))
                {
                    string body = t.Substring(1);
                    int comma = body.IndexOf(',');
                    cur = new CadLinetypeDefinition
                    {
                        Name = (comma >= 0 ? body.Substring(0, comma) : body).Trim(),
                        Description = comma >= 0 ? body.Substring(comma + 1).Trim() : ""
                    };
                    if (!string.IsNullOrEmpty(cur.Name)) result.Add(cur);
                    continue;
                }
                if (cur == null) continue;
                // Pattern line: A,12,-3,1.5,-3 (the alignment letter may be A or another code)
                int firstComma = t.IndexOf(',');
                string align = firstComma >= 0 ? t.Substring(0, firstComma).Trim() : "";
                if (align.Length != 1) continue;
                string rest = firstComma >= 0 ? t.Substring(firstComma + 1) : "";
                foreach (var tokRaw in rest.Split(','))
                {
                    string tok = tokRaw.Trim();
                    if (tok.Length == 0) continue;
                    if (tok.StartsWith("[") || char.IsLetter(tok[0]))
                    {
                        if (warnings != null) warnings.Add($"linetype '{cur.Name}': сложный элемент '{tok}' не импортирован в сегментную модель.");
                        break;
                    }
                    double v = ParseNum(tok);
                    if (double.IsNaN(v) || double.IsInfinity(v))
                    {
                        if (warnings != null) warnings.Add($"linetype '{cur.Name}': некорректный элемент паттерна '{tok}'.");
                        break;
                    }
                    cur.Pattern.Add(v);
                }
            }
            return result;
        }

        internal static List<CadPatDefinition> ParsePatText(string text, List<string> warnings = null)
        {
            var result = new List<CadPatDefinition>();
            if (text == null) return result;
            var lines = text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            CadPatDefinition cur = null;
            foreach (var raw in lines)
            {
                string t = raw.Trim();
                if (t.Length == 0 || t.StartsWith(";")) continue;
                if (t.StartsWith("*"))
                {
                    string body = t.Substring(1);
                    int comma = body.IndexOf(',');
                    cur = new CadPatDefinition
                    {
                        Name = (comma >= 0 ? body.Substring(0, comma) : body).Trim(),
                        Description = comma >= 0 ? body.Substring(comma + 1).Trim() : ""
                    };
                    if (!string.IsNullOrEmpty(cur.Name)) result.Add(cur);
                    continue;
                }
                if (cur == null) continue;
                // PAT line: angle, x-origin, y-origin, delta-x, delta-y [, dash1, dash2, ...]
                var parts = t.Split(',');
                if (parts.Length < 5) continue;
                double angle = ParseNum(parts[0]), ox = ParseNum(parts[1]), oy = ParseNum(parts[2]);
                double dx = ParseNum(parts[3]), dy = ParseNum(parts[4]);
                if (double.IsNaN(angle) || double.IsNaN(ox) || double.IsNaN(oy) || double.IsNaN(dx) || double.IsNaN(dy))
                {
                    if (warnings != null) warnings.Add($"hatch pattern '{cur.Name}': некорректная строка '{t}'.");
                    continue;
                }
                var line = new CadPatLine { AngleDeg = angle, OriginX = ox, OriginY = oy, DeltaX = dx, DeltaY = dy };
                for (int i = 5; i < parts.Length; i++)
                {
                    double v = ParseNum(parts[i]);
                    if (!double.IsNaN(v) && !double.IsInfinity(v)) line.Dashes.Add(v);
                }
                cur.Lines.Add(line);
            }
            return result;
        }

        public static JObject InspectFile(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) throw new ArgumentException("file_path обязателен для inspect_cad_pattern.");
            if (!File.Exists(path)) throw new FileNotFoundException("Файл .lin/.pat не найден: " + path, path);
            string ext = Path.GetExtension(path).TrimStart('.').ToLowerInvariant();
            var warnings = new List<string>();
            if (ext == "pat")
            {
                var defs = ParsePatText(ReadText(path), warnings);
                var arr = new JArray();
                foreach (var d in defs)
                {
                    var lines = new JArray();
                    foreach (var l in d.Lines)
                    {
                        lines.Add(new JObject
                        {
                            ["angle_deg"] = l.AngleDeg,
                            ["origin"] = new JArray(l.OriginX, l.OriginY),
                            ["delta"] = new JArray(l.DeltaX, l.DeltaY),
                            ["dashes"] = new JArray(l.Dashes)
                        });
                    }
                    arr.Add(new JObject
                    {
                        ["name"] = d.Name, ["description"] = d.Description,
                        ["lines_count"] = d.Lines.Count, ["lines"] = lines
                    });
                }
                return new JObject
                {
                    ["engine"] = "AiDwgCore (native .pat parser)",
                    ["format"] = "pat", ["file_path"] = Path.GetFullPath(path),
                    ["count"] = defs.Count, ["patterns"] = arr,
                    ["warnings"] = new JArray(warnings)
                };
            }
            else
            {
                var defs = ParseLinText(ReadText(path), warnings);
                var arr = new JArray();
                foreach (var d in defs)
                {
                    arr.Add(new JObject
                    {
                        ["name"] = d.Name, ["description"] = d.Description,
                        ["pattern"] = new JArray(d.Pattern),
                        ["pattern_length"] = Math.Round(d.PatternLength, 6)
                    });
                }
                return new JObject
                {
                    ["engine"] = "AiDwgCore (native .lin parser)",
                    ["format"] = "lin", ["file_path"] = Path.GetFullPath(path),
                    ["count"] = defs.Count, ["linetypes"] = arr,
                    ["warnings"] = new JArray(warnings)
                };
            }
        }

        public static JObject Inspect(JObject req)
        {
            return InspectFile((req?.Value<string>("file_path") ?? "").Trim());
        }

        internal static string SerializeLin(IEnumerable<CadLinetypeDefinition> defs)
        {
            var sb = new StringBuilder();
            foreach (var d in defs ?? Enumerable.Empty<CadLinetypeDefinition>())
            {
                sb.Append("*").Append(d.Name ?? "LT").Append(",").Append(d.Description ?? "").Append("\r\n");
                sb.Append("A,");
                sb.Append(string.Join(",", d.Pattern.Select(v => v.ToString("0.######", CultureInfo.InvariantCulture))));
                sb.Append("\r\n");
            }
            return sb.ToString();
        }

        internal static string SerializePat(IEnumerable<CadPatDefinition> defs)
        {
            var sb = new StringBuilder();
            foreach (var d in defs ?? Enumerable.Empty<CadPatDefinition>())
            {
                sb.Append("*").Append(d.Name ?? "PAT").Append(",").Append(d.Description ?? "").Append("\r\n");
                foreach (var l in d.Lines)
                {
                    var parts = new List<string>
                    {
                        l.AngleDeg.ToString("0.######", CultureInfo.InvariantCulture),
                        l.OriginX.ToString("0.######", CultureInfo.InvariantCulture),
                        l.OriginY.ToString("0.######", CultureInfo.InvariantCulture),
                        l.DeltaX.ToString("0.######", CultureInfo.InvariantCulture),
                        l.DeltaY.ToString("0.######", CultureInfo.InvariantCulture)
                    };
                    parts.AddRange(l.Dashes.Select(v => v.ToString("0.######", CultureInfo.InvariantCulture)));
                    sb.Append(string.Join(",", parts)).Append("\r\n");
                }
            }
            return sb.ToString();
        }

        public static JObject Export(JObject req)
        {
            string output = (req?.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(output)) throw new ArgumentException("output_path обязателен для export_cad_pattern.");
            string format = (req?.Value<string>("format") ?? Path.GetExtension(output).TrimStart('.')).Trim().ToLowerInvariant();
            string text;
            int count;
            if (format == "pat")
            {
                var defs = new List<CadPatDefinition>();
                foreach (var dv in (req?["patterns"] as JArray ?? new JArray()).OfType<JObject>())
                {
                    var d = new CadPatDefinition
                    {
                        Name = dv.Value<string>("name") ?? "PAT",
                        Description = dv.Value<string>("description") ?? ""
                    };
                    foreach (var lv in (dv["lines"] as JArray ?? new JArray()).OfType<JObject>())
                    {
                        var l = new CadPatLine
                        {
                            AngleDeg = lv.Value<double?>("angle_deg") ?? lv.Value<double?>("angle") ?? 0,
                            DeltaX = lv.Value<double?>("delta_x") ?? 0,
                            DeltaY = lv.Value<double?>("delta_y") ?? 0
                        };
                        var orig = lv["origin"] as JArray;
                        if (orig != null && orig.Count >= 2) { l.OriginX = orig[0].Value<double>(); l.OriginY = orig[1].Value<double>(); }
                        var delta = lv["delta"] as JArray;
                        if (delta != null && delta.Count >= 2) { l.DeltaX = delta[0].Value<double>(); l.DeltaY = delta[1].Value<double>(); }
                        foreach (var dv2 in (lv["dashes"] as JArray ?? new JArray())) l.Dashes.Add(dv2.Value<double>());
                        d.Lines.Add(l);
                    }
                    defs.Add(d);
                }
                text = SerializePat(defs);
                count = defs.Count;
            }
            else
            {
                var defs = new List<CadLinetypeDefinition>();
                foreach (var lv in (req?["linetypes"] as JArray ?? req?["patterns"] as JArray ?? new JArray()).OfType<JObject>())
                {
                    var d = new CadLinetypeDefinition
                    {
                        Name = lv.Value<string>("name") ?? "LT",
                        Description = lv.Value<string>("description") ?? ""
                    };
                    var pat = lv["pattern"] as JArray;
                    if (pat != null) foreach (var pv in pat) d.Pattern.Add(pv.Value<double>());
                    defs.Add(d);
                }
                text = SerializeLin(defs);
                count = defs.Count;
            }
            string full = Path.GetFullPath(output);
            Directory.CreateDirectory(Path.GetDirectoryName(full) ?? ".");
            string tmp = full + ".aicore_tmp_" + Guid.NewGuid().ToString("N").Substring(0, 8);
            try
            {
                File.WriteAllBytes(tmp, new UTF8Encoding(false).GetBytes(text));
                if (File.Exists(full)) File.Replace(tmp, full, null); else File.Move(tmp, full);
            }
            finally { try { if (File.Exists(tmp)) File.Delete(tmp); } catch { } }
            return new JObject
            {
                ["engine"] = "AiDwgCore (native .lin/.pat generator)",
                ["saved"] = true, ["output_path"] = full, ["format"] = format == "pat" ? "pat" : "lin",
                ["count"] = count, ["bytes_written"] = Encoding.UTF8.GetByteCount(text)
            };
        }
    }
}
