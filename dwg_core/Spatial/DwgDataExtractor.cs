using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// NAT05: universal DATAEXTRACTION-style table extractor for any DWG entities,
    /// with field projection, attribute columns, bbox/layer/type/layout filters,
    /// grouping (count / sum_length / sum_area) and CSV/JSON export.
    /// </summary>
    internal static class DwgDataExtractor
    {
        private static readonly string[] DefaultFields =
        {
            "handle", "type", "layer", "text", "block_name", "length", "area"
        };

        private static bool Wildcard(string value, string pattern)
        {
            if (string.IsNullOrEmpty(pattern)) return true;
            string rx = "^" + Regex.Escape(pattern).Replace("\\*", ".*").Replace("\\?", ".") + "$";
            return Regex.IsMatch(value ?? "", rx, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        }

        private static string TypeAlias(Entity e)
        {
            string n = (e?.GetType().Name ?? "").ToLowerInvariant();
            if (n == "lwpolyline") return "lwpolyline";
            if (n == "polyline2d") return "polyline2d";
            if (n == "insert") return "insert";
            return n;
        }

        private static bool TypeMatches(Entity e, List<string> filters)
        {
            if (filters == null || filters.Count == 0) return true;
            string n = TypeAlias(e);
            string objName = (e?.ObjectName ?? "").ToLowerInvariant();
            string objType = e != null ? e.ObjectType.ToString().ToLowerInvariant() : "";
            foreach (var fRaw in filters)
            {
                string f = (fRaw ?? "").Trim().ToLowerInvariant();
                if (f.Length == 0) continue;
                if (f == "polyline") f = "lwpolyline";
                if (f == "block" || f == "block_reference") f = "insert";
                if (f == "text" && (n == "textentity" || n == "mtext")) return true;
                if (f == "attrib" || f == "attribute") f = "attributeentity";
                if (n == f || objName == f || objType == f) return true;
                if (n.StartsWith(f) && f.Length >= 3) return true;
            }
            return false;
        }

        private static string ExtractText(Entity ent)
        {
            if (ent == null) return "";
            if (ent is TextEntity te) return te.Value ?? "";
            if (ent is MText mt) return DwgHelpers.GetMTextPlain(mt) ?? "";
            if (ent is AttributeEntity ae) return ae.Value ?? "";
            if (ent is AttributeDefinition ad) return ad.Value ?? "";
            if (ent is Dimension dim) return dim.Text ?? "";
            if (ent is TableEntity tbl)
            {
                try
                {
                    var rows = DwgHelpers.ExtractTableContent(tbl, 100, out string title);
                    var parts = new List<string>();
                    if (!string.IsNullOrWhiteSpace(title)) parts.Add(title);
                    parts.AddRange(rows.SelectMany(r => r).Where(s => !string.IsNullOrWhiteSpace(s)));
                    return string.Join(" | ", parts);
                }
                catch { }
            }
            return "";
        }

        private static double EntityLength(Entity e)
        {
            if (e == null) return 0;
            try
            {
                if (e is LwPolyline lwp) return GeometryMath2D.ComputeExactLwPolylineLength(lwp);
                var pieces = CurvePiece2D.Extract(e, Xform2D.Identity);
                if (pieces != null) return pieces.Sum(p => p.Length);
            }
            catch { }
            return 0;
        }

        private static double EntityArea(Entity e)
        {
            if (e == null) return 0;
            try
            {
                if (e is LwPolyline lwp) return lwp.IsClosed ? GeometryMath2D.ComputeExactLwPolylineArea(lwp) : 0;
                if (e is Polyline2D p2) return p2.IsClosed ? DwgHelpers.ComputePolyline2DArea(p2) : 0;
                if (e is Circle c) return Math.PI * c.Radius * c.Radius;
                if (e is Ellipse el)
                {
                    double a = Math.Sqrt(el.MajorAxisEndPoint.X * el.MajorAxisEndPoint.X + el.MajorAxisEndPoint.Y * el.MajorAxisEndPoint.Y);
                    return Math.PI * a * (a * el.RadiusRatio);
                }
                if (e is Hatch hatch && hatch.Paths != null)
                {
                    // Conservatively sum path bounds area when exact hatch boundary math isn't available.
                    var bb = GeometryMath2D.ComputeEntityBounds(hatch, Xform2D.Identity);
                    if (bb.IsValid) return bb.Width * bb.Height;
                }
            }
            catch { }
            return 0;
        }

        private static bool IsClosedCurve(Entity e)
        {
            if (e is LwPolyline lwp) return lwp.IsClosed;
            if (e is Polyline2D p2) return p2.IsClosed;
            if (e is Circle) return true;
            if (e is Ellipse el) return Math.Abs(Math.Abs(el.EndParameter - el.StartParameter) - 2 * Math.PI) < 1e-6;
            return false;
        }

        private static double? RotationDeg(Entity e)
        {
            try
            {
                double rad;
                if (e is TextEntity te) rad = te.Rotation;
                else if (e is MText mt) rad = mt.Rotation;
                else if (e is Insert ins) rad = ins.Rotation;
                else if (e is AttributeEntity ae) rad = ae.Rotation;
                else if (e is AttributeDefinition ad) rad = ad.Rotation;
                else if (e is Dimension dim) rad = dim.TextRotation;
                else return null;
                return rad * 180.0 / Math.PI;
            }
            catch { return null; }
        }

        private static string ColorField(ACadSharp.Color c)
        {
            if (c.IsTrueColor) return string.Format(CultureInfo.InvariantCulture, "#{0:X2}{1:X2}{2:X2}", c.R, c.G, c.B);
            return c.Index.ToString(CultureInfo.InvariantCulture);
        }

        private static JObject BuildRow(CadDocument doc, LayoutSlice layout, Entity ent)
        {
            var row = new JObject();
            var bounds = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
            row["handle"] = DwgHelpers.FormatHandle(ent.Handle);
            row["type"] = ent.GetType().Name;
            row["object_type"] = ent.ObjectType.ToString();
            row["layout"] = layout?.Name ?? "";
            row["layer"] = ent.Layer?.Name ?? "";
            var col = ent.Color;
            row["color"] = ColorField(col);
            if (!col.IsTrueColor) row["color_index"] = col.Index;
            if (col.IsTrueColor) row["true_color"] = ((int)col.R << 16) | ((int)col.G << 8) | (int)col.B;
            row["linetype"] = ent.LineType?.Name ?? "ByLayer";
            row["lineweight"] = Math.Round(GostStandards.ResolveLineWeightMm(ent, ent.Layer), 4);
            row["lineweight_code"] = (int)ent.LineWeight;
            double len = EntityLength(ent);
            double area = EntityArea(ent);
            row["length"] = Math.Round(len, 6);
            row["area"] = Math.Round(area, 6);
            row["perimeter"] = Math.Round(IsClosedCurve(ent) ? len : 0.0, 6);
            if (bounds.IsValid)
            {
                row["min_x"] = Math.Round(bounds.MinX, 6);
                row["min_y"] = Math.Round(bounds.MinY, 6);
                row["max_x"] = Math.Round(bounds.MaxX, 6);
                row["max_y"] = Math.Round(bounds.MaxY, 6);
                row["center_x"] = Math.Round((bounds.MinX + bounds.MaxX) * 0.5, 6);
                row["center_y"] = Math.Round((bounds.MinY + bounds.MaxY) * 0.5, 6);
            }
            else
            {
                row["min_x"] = null; row["min_y"] = null; row["max_x"] = null; row["max_y"] = null;
                row["center_x"] = null; row["center_y"] = null;
            }
            row["text"] = ExtractText(ent);
            var ins = ent as Insert;
            string effBlockName = ins != null ? DwgHelpers.ResolveEffectiveBlockName(ins) : "";
            row["block_name"] = effBlockName;
            row["effective_block_name"] = effBlockName;
            row["raw_block_name"] = ins?.Block?.Name ?? "";
            var rot = RotationDeg(ent);
            row["rotation_deg"] = rot.HasValue ? (JToken)Math.Round(rot.Value, 6) : JValue.CreateNull();
            row["scale_x"] = ins != null ? ins.XScale : 1.0;
            row["scale_y"] = ins != null ? ins.YScale : 1.0;
            row["is_closed"] = IsClosedCurve(ent);
            var attrs = new JObject();
            if (ins?.Attributes != null)
            {
                foreach (var ae in ins.Attributes)
                {
                    if (ae == null || string.IsNullOrEmpty(ae.Tag)) continue;
                    attrs[ae.Tag] = ae.Value ?? "";
                    row["attr:" + ae.Tag] = ae.Value ?? "";
                }
            }
            row["attributes"] = attrs;
            return row;
        }

        private static JToken ProjectValue(JToken v)
        {
            if (v == null) return JValue.CreateNull();
            if (v.Type == JTokenType.Object) return new JValue(v.ToString(Newtonsoft.Json.Formatting.None));
            if (v.Type == JTokenType.Array) return new JValue(v.ToString(Newtonsoft.Json.Formatting.None));
            return v;
        }

        private static string CsvCell(JToken v, string delimiter)
        {
            if (v == null || v.Type == JTokenType.Null || v.Type == JTokenType.Undefined) return "";
            string s;
            if (v.Type == JTokenType.Float) s = v.Value<double>().ToString("0.######", CultureInfo.InvariantCulture);
            else if (v.Type == JTokenType.Boolean) s = v.Value<bool>() ? "true" : "false";
            else if (v.Type == JTokenType.Object || v.Type == JTokenType.Array) s = v.ToString(Newtonsoft.Json.Formatting.None);
            else s = v.ToString();
            if (s.Contains("\"") || s.Contains("\n") || s.Contains("\r") || s.Contains(delimiter))
                s = "\"" + s.Replace("\"", "\"\"") + "\"";
            return s;
        }

        public static JObject Extract(JObject req)
        {
            string path = (req?.Value<string>("file_path") ?? "").Trim();
            if (string.IsNullOrEmpty(path)) throw new ArgumentException("file_path обязателен для extract_data.");
            if (!File.Exists(path)) throw new FileNotFoundException("Файл чертежа не найден: " + path, path);
            var warnings = new List<string>();
            var doc = DwgHelpers.LoadDocument(path, warnings);

            string layoutFilter = (req?.Value<string>("layout") ?? "").Trim();
            var typeFilters = new List<string>();
            if (req?["entity_types"] is JArray et) foreach (var v in et) typeFilters.Add(v.ToString());
            var layerFilters = new List<string>();
            if (req?["layers"] is JArray ly) foreach (var v in ly) layerFilters.Add(v.ToString());
            var blockFilters = new List<string>();
            if (req?["block_names"] is JArray bn) foreach (var v in bn) blockFilters.Add(v.ToString());
            Box2D bbox = Box2D.Empty;
            if (req?["bbox"] is JArray bb && bb.Count >= 4)
            {
                try
                {
                    double x0 = bb[0].Value<double>(), y0 = bb[1].Value<double>(), x1 = bb[2].Value<double>(), y1 = bb[3].Value<double>();
                    bbox = new Box2D(Math.Min(x0, x1), Math.Min(y0, y1), Math.Max(x0, x1), Math.Max(y0, y1));
                }
                catch { warnings.Add("extract_data: некорректный bbox — фильтр не применён."); }
            }
            var fields = new List<string>();
            if (req?["fields"] is JArray fa && fa.Count > 0) foreach (var f in fa) { string s = f.ToString().Trim(); if (s.Length > 0) fields.Add(s); }
            else fields.AddRange(DefaultFields);
            var groupBy = new List<string>();
            if (req?["group_by"] is JArray gb) foreach (var g in gb) { string s = g.ToString().Trim(); if (s.Length > 0) groupBy.Add(s); }
            int maxRows = Math.Max(1, Math.Min(200000, req?.Value<int?>("max_rows") ?? 50000));

            var fullRows = new List<JObject>();
            var projected = new JArray();
            bool truncated = false;
            foreach (var lay in DwgHelpers.GetLayouts(doc))
            {
                if (!string.IsNullOrEmpty(layoutFilter) && !string.Equals(lay.Name, layoutFilter, StringComparison.OrdinalIgnoreCase)) continue;
                if (lay?.Block?.Entities == null) continue;
                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null) continue;
                    if (!TypeMatches(ent, typeFilters)) continue;
                    if (layerFilters.Count > 0 && !layerFilters.Any(f => Wildcard(ent.Layer?.Name ?? "", f))) continue;
                    if (blockFilters.Count > 0)
                    {
                        var ins = ent as Insert;
                        if (ins == null) continue;
                        string effB = DwgHelpers.ResolveEffectiveBlockName(ins);
                        string rawB = ins.Block?.Name ?? "";
                        if (!blockFilters.Any(f => Wildcard(effB, f) || Wildcard(rawB, f))) continue;
                    }
                    if (bbox.IsValid)
                    {
                        var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                        if (!eb.IsValid || !eb.Intersects(bbox)) continue;
                    }
                    if (fullRows.Count >= maxRows) { truncated = true; break; }
                    var row = BuildRow(doc, lay, ent);
                    fullRows.Add(row);
                    var proj = new JObject();
                    foreach (var f in fields) proj[f] = ProjectValue(row[f]);
                    projected.Add(proj);
                }
                if (truncated) break;
            }

            var groups = new JArray();
            double totalLength = 0, totalArea = 0;
            foreach (var r in fullRows)
            {
                totalLength += r.Value<double?>("length") ?? 0;
                totalArea += r.Value<double?>("area") ?? 0;
            }
            if (groupBy.Count > 0)
            {
                var acc = new Dictionary<string, JObject>(StringComparer.Ordinal);
                var keys = new Dictionary<string, JObject>(StringComparer.Ordinal);
                foreach (var r in fullRows)
                {
                    var keyObj = new JObject();
                    var parts = new List<string>();
                    foreach (var g in groupBy)
                    {
                        var v = r[g];
                        keyObj[g] = v != null ? (JToken)v.DeepClone() : JValue.CreateNull();
                        parts.Add(v == null || v.Type == JTokenType.Null ? "" : v.ToString(Newtonsoft.Json.Formatting.None));
                    }
                    string k = string.Join("\u001f", parts);
                    if (!acc.TryGetValue(k, out var a))
                    {
                        a = new JObject
                        {
                            ["key"] = keyObj,
                            ["count"] = 0,
                            ["sum_length"] = 0.0,
                            ["sum_area"] = 0.0
                        };
                        acc[k] = a;
                        keys[k] = keyObj;
                    }
                    a["count"] = a.Value<int>("count") + 1;
                    a["sum_length"] = Math.Round(a.Value<double>("sum_length") + (r.Value<double?>("length") ?? 0), 6);
                    a["sum_area"] = Math.Round(a.Value<double>("sum_area") + (r.Value<double?>("area") ?? 0), 6);
                }
                foreach (var kv in acc.OrderBy(k => k.Key, StringComparer.Ordinal)) groups.Add(kv.Value);
            }

            JObject result = new JObject
            {
                ["engine"] = "AiDwgCore native DATAEXTRACTION",
                ["file_path"] = Path.GetFullPath(path),
                ["columns"] = new JArray(fields),
                ["rows"] = projected,
                ["row_count"] = projected.Count,
                ["truncated"] = truncated,
                ["total_length"] = Math.Round(totalLength, 6),
                ["total_area"] = Math.Round(totalArea, 6),
                ["groups"] = groups,
                ["group_by"] = new JArray(groupBy),
                ["parser_warnings"] = new JArray(warnings)
            };

            string csvPath = (req?.Value<string>("output_csv_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(csvPath))
            {
                string delimiter = (req?.Value<string>("csv_delimiter") ?? req?.Value<string>("delimiter") ?? ";").Trim();
                if (delimiter.Length == 0) delimiter = ";";
                if (delimiter.Length > 1) delimiter = delimiter.Substring(0, 1);
                var sb = new StringBuilder();
                sb.Append(string.Join(delimiter, fields.Select(f => CsvCell(new JValue(f), delimiter)))).Append("\r\n");
                foreach (var row in projected.OfType<JObject>())
                    sb.Append(string.Join(delimiter, fields.Select(f => CsvCell(row[f], delimiter)))).Append("\r\n");
                string fullCsv = Path.GetFullPath(csvPath);
                Directory.CreateDirectory(Path.GetDirectoryName(fullCsv) ?? ".");
                string tmpCsv = fullCsv + ".aicore_tmp_" + Guid.NewGuid().ToString("N").Substring(0, 8);
                try
                {
                    File.WriteAllText(tmpCsv, sb.ToString(), new UTF8Encoding(true)); // BOM + CRLF
                    if (File.Exists(fullCsv)) File.Replace(tmpCsv, fullCsv, null); else File.Move(tmpCsv, fullCsv);
                }
                finally { try { if (File.Exists(tmpCsv)) File.Delete(tmpCsv); } catch { } }
                result["output_csv_path"] = fullCsv;
            }
            string jsonPath = (req?.Value<string>("output_json_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(jsonPath))
            {
                string fullJson = Path.GetFullPath(jsonPath);
                Directory.CreateDirectory(Path.GetDirectoryName(fullJson) ?? ".");
                File.WriteAllText(fullJson, result.ToString(Newtonsoft.Json.Formatting.Indented), new UTF8Encoding(false));
                result["output_json_path"] = fullJson;
            }
            if (!string.IsNullOrEmpty(csvPath)) result["output_path"] = result.Value<string>("output_csv_path");
            else if (!string.IsNullOrEmpty(jsonPath)) result["output_path"] = result.Value<string>("output_json_path");
            result["saved"] = !string.IsNullOrEmpty(csvPath) || !string.IsNullOrEmpty(jsonPath);
            return result;
        }
    }
}
