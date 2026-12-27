using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Entities;
using Newtonsoft.Json.Linq;
using AiDwgCore.Builder;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// SYNC06 reverse DWG -> IR extractor: extracts datums (grid axes), closed contours,
    /// room tags/spaces, raw wall segments, block inserts, tables, and Paper Space title-block metadata
    /// from an arbitrary existing DWG into a deterministic JSON structure for AiTwinDwgExtractor.
    /// </summary>
    internal static class TwinDwgExtractor
    {
        private const int MaxClosedContours = 500;
        private const int MaxWallSegments = 2000;
        private const int MaxBlockGroups = 120;
        private const int MaxBlockSamplesPerGroup = 12;

        private sealed class AxisLineCandidate
        {
            public bool IsVertical;
            public double Coord;
            public double SpanMin;
            public double SpanMax;
            public double Length;
            public string Layer;
            public string Handle;
            public bool Matched;
        }

        private sealed class BubbleCandidate
        {
            public string Label;
            public double X;
            public double Y;
            public string Layer;
            public string Handle;
            public string BlockName;
            public double TextHeight; // > 0: a plain text, a name only next to the end of an axis line
        }

        private sealed class ClosedContourItem
        {
            public string Handle;
            public string Layer;
            public double MinX;
            public double MinY;
            public double MaxX;
            public double MaxY;
            public double AreaM2;
            public List<double[]> Vertices;
            public bool IsRoomLikeLayer;
        }

        private sealed class RoomLabelItem
        {
            public string Number;
            public string Name;
            public double AreaM2;
            public double X;
            public double Y;
            public string Handle;
            public string Source;
        }

        private sealed class BlockGroupAcc
        {
            public string Name;
            public string Layer;
            public int Count;
            public JArray SamplePositions = new JArray();
            public JObject SampleAttributes;
        }

        private static bool ContainsCI(string source, string part)
        {
            if (string.IsNullOrEmpty(source) || string.IsNullOrEmpty(part)) return false;
            return source.IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool EqualsCI(string a, string b)
        {
            return string.Equals(a ?? "", b ?? "", StringComparison.OrdinalIgnoreCase);
        }

        private static bool IsAxisLayer(string layer)
        {
            return ContainsCI(layer, "ОСИ") ||
                   ContainsCI(layer, "ОСЬ") ||
                   ContainsCI(layer, "AXIS") ||
                   ContainsCI(layer, "GRID") ||
                   ContainsCI(layer, "AXES");
        }

        private static bool IsAxisBubbleBlockName(string name)
        {
            return ContainsCI(name, "SPDS_AXIS") ||
                   ContainsCI(name, "AXIS_BUBBLE") ||
                   ContainsCI(name, "AXIS") ||
                   ContainsCI(name, "GRID") ||
                   ContainsCI(name, "ОСЬ");
        }

        private static bool IsRoomLayer(string layer)
        {
            return ContainsCI(layer, "ПОМЕЩ") ||
                   ContainsCI(layer, "ROOM") ||
                   ContainsCI(layer, "A-AREA") ||
                   ContainsCI(layer, "SPACE") ||
                   ContainsCI(layer, "ZONE");
        }

        private static bool IsWallLayer(string layer)
        {
            return ContainsCI(layer, "СТЕН") ||
                   ContainsCI(layer, "ПЕРЕГОРОД") ||
                   ContainsCI(layer, "WALL") ||
                   ContainsCI(layer, "PARTIT");
        }

        private static bool IsDoorName(string name)
        {
            return ContainsCI(name, "ДВЕР") ||
                   ContainsCI(name, "DOOR") ||
                   ContainsCI(name, "OPENING_DOOR") ||
                   ContainsCI(name, "ДВ-") ||
                   ContainsCI(name, "ДВ_") ||
                   ContainsCI(name, "DS-") ||
                   ContainsCI(name, "DR_");
        }

        private static bool IsWindowName(string name)
        {
            return ContainsCI(name, "ОКН") ||
                   ContainsCI(name, "WINDOW") ||
                   ContainsCI(name, "WIN_") ||
                   ContainsCI(name, "WIN-") ||
                   ContainsCI(name, "ОК-") ||
                   ContainsCI(name, "ОК_") ||
                   ContainsCI(name, "GLAZ");
        }

        private static bool IsContourCandidateLayer(string layer)
        {
            if (IsAxisLayer(layer) || ContainsCI(layer, "РАЗМЕР") || ContainsCI(layer, "DIM") ||
                ContainsCI(layer, "DEFPOINTS") || ContainsCI(layer, "ШТРИХ") || ContainsCI(layer, "HATCH"))
                return false;
            return true;
        }

        private static bool IsStampBlockName(string name)
        {
            return ContainsCI(name, "ШТАМП") ||
                   ContainsCI(name, "STAMP") ||
                   ContainsCI(name, "TITLE") ||
                   ContainsCI(name, "ГОСТ");
        }

        private static string CleanText(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return string.Empty;
            var s = DwgHelpers.CleanMText(raw);
            return (s ?? "").Replace("\r", " ").Replace("\n", " ").Trim();
        }

        private static bool TryParsePositiveDouble(string raw, out double value)
        {
            value = 0.0;
            if (string.IsNullOrWhiteSpace(raw)) return false;
            var m = Regex.Match(raw.Trim(), @"\d+(?:[.,]\d+)?");
            if (!m.Success) return false;
            var norm = m.Value.Replace(',', '.');
            if (!double.TryParse(norm, NumberStyles.Float, CultureInfo.InvariantCulture, out value))
                return false;
            return value > 0.0 && !double.IsNaN(value) && !double.IsInfinity(value);
        }

        private static string ComputeSha256Hex(string filePath, out long fileSize)
        {
            var fi = new FileInfo(filePath);
            fileSize = fi.Length;
            using (var sha = SHA256.Create())
            using (var fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                var hash = sha.ComputeHash(fs);
                var sb = new StringBuilder(hash.Length * 2);
                for (int i = 0; i < hash.Length; i++)
                {
                    sb.Append(hash[i].ToString("x2", CultureInfo.InvariantCulture));
                }
                return sb.ToString();
            }
        }

        private static bool PointInContourBboxOrPoly(double px, double py, ClosedContourItem c)
        {
            if (px < c.MinX - 1e-3 || px > c.MaxX + 1e-3 || py < c.MinY - 1e-3 || py > c.MaxY + 1e-3)
                return false;
            if (c.Vertices == null || c.Vertices.Count < 3)
                return true;

            bool inside = false;
            int n = c.Vertices.Count;
            for (int i = 0, j = n - 1; i < n; j = i++)
            {
                double xi = c.Vertices[i][0];
                double yi = c.Vertices[i][1];
                double xj = c.Vertices[j][0];
                double yj = c.Vertices[j][1];
                bool intersect = ((yi > py) != (yj > py)) &&
                    (px < (xj - xi) * (py - yi) / ((yj - yi) == 0.0 ? 1e-12 : (yj - yi)) + xi);
                if (intersect) inside = !inside;
            }
            return inside;
        }

        private static List<(string label, double coord, string source, string layer)> NormalizeDatums(
            List<(string label, double coord, string source, string layer, bool isAuto)> raw,
            bool isX)
        {
            var sorted = raw.OrderBy(r => r.coord).ToList();
            var deduped = new List<(string label, double coord, string source, string layer, bool isAuto)>();
            for (int i = 0; i < sorted.Count; i++)
            {
                var cur = sorted[i];
                if (deduped.Count == 0)
                {
                    deduped.Add(cur);
                    continue;
                }
                var prev = deduped[deduped.Count - 1];
                if (Math.Abs(cur.coord - prev.coord) <= 25.0)
                {
                    if (prev.isAuto && !cur.isAuto)
                    {
                        deduped[deduped.Count - 1] = cur;
                    }
                    continue;
                }
                deduped.Add(cur);
            }

            var usedLabels = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var item in deduped)
            {
                if (!item.isAuto && !string.IsNullOrWhiteSpace(item.label))
                {
                    usedLabels.Add(item.label.Trim());
                }
            }

            string[] yAlpha =
            {
                "А", "Б", "В", "Г", "Д", "Е", "Ж", "И", "К", "Л", "М", "Н", "П", "Р", "С", "Т", "У", "Ф", "Х", "Ш", "Щ", "Э", "Ю", "Я"
            };
            int autoCounter = 1;
            int alphaCounter = 0;

            var result = new List<(string label, double coord, string source, string layer)>();
            for (int i = 0; i < deduped.Count; i++)
            {
                var item = deduped[i];
                string lbl = (item.label ?? "").Trim();
                if (item.isAuto || string.IsNullOrEmpty(lbl))
                {
                    if (isX)
                    {
                        do
                        {
                            lbl = autoCounter.ToString(CultureInfo.InvariantCulture);
                            autoCounter++;
                        } while (usedLabels.Contains(lbl));
                    }
                    else
                    {
                        do
                        {
                            lbl = alphaCounter < yAlpha.Length
                                ? yAlpha[alphaCounter]
                                : ("Y" + (alphaCounter + 1).ToString(CultureInfo.InvariantCulture));
                            alphaCounter++;
                        } while (usedLabels.Contains(lbl));
                    }
                    usedLabels.Add(lbl);
                }
                else
                {
                    if (!usedLabels.Contains(lbl))
                    {
                        usedLabels.Add(lbl);
                    }
                    else
                    {
                        // Ensure no collision within same direction if DWG has duplicate text bubbles
                        int countPrev = result.Count(r => EqualsCI(r.label, lbl));
                        if (countPrev > 0)
                        {
                            lbl = lbl + "_" + (countPrev + 1).ToString(CultureInfo.InvariantCulture);
                        }
                    }
                }
                result.Add((lbl, Math.Round(item.coord, 3), item.source, item.layer));
            }
            return result;
        }

        private static bool LooksLikeNumericAxisLabel(string lbl)
        {
            if (string.IsNullOrWhiteSpace(lbl)) return false;
            var t = lbl.Trim();
            return Regex.IsMatch(t, @"^\d+(?:[./-]\d+)?$");
        }

        private static readonly Dictionary<string, double> MillimetresPerUnit = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase)
        {
            ["mm"] = 1.0, ["cm"] = 10.0, ["m"] = 1000.0, ["in"] = 25.4, ["ft"] = 304.8
        };

        /// <summary>
        /// Median distance between the two lines of a wall, its median ratio to the line length and the extent of all walls,
        /// in drawing units. Zero thickness if fewer than four lines have a parallel neighbour.
        /// </summary>
        private static void WallProportions(CadDocument doc, out double thickness, out double ratio, out double extent)
        {
            thickness = ratio = extent = 0.0;
            var segs = new List<double[]>();
            void Add(double x0, double y0, double x1, double y1)
            {
                double len = Math.Sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
                if (len > 1e-9 && segs.Count < 2000) segs.Add(new[] { x0, y0, x1, y1, len });
            }
            if (doc.ModelSpace == null) return;
            foreach (var ent in doc.ModelSpace.Entities)
            {
                if (ent.Layer == null || !IsWallLayer(ent.Layer.Name)) continue;
                if (ent is Line ln) Add(ln.StartPoint.X, ln.StartPoint.Y, ln.EndPoint.X, ln.EndPoint.Y);
                else if (ent is LwPolyline pl && pl.Vertices != null)
                    for (int i = 0; i < (pl.IsClosed ? pl.Vertices.Count : pl.Vertices.Count - 1); ++i)
                    {
                        var a = pl.Vertices[i].Location;
                        var b = pl.Vertices[(i + 1) % pl.Vertices.Count].Location;
                        Add(a.X, a.Y, b.X, b.Y);
                    }
            }
            if (segs.Count < 4) return;
            extent = Math.Max(segs.Max(s => Math.Max(s[0], s[2])) - segs.Min(s => Math.Min(s[0], s[2])),
                              segs.Max(s => Math.Max(s[1], s[3])) - segs.Min(s => Math.Min(s[1], s[3])));
            var gaps = new List<double>();
            var ratios = new List<double>();
            foreach (var s in segs)
            {
                double ux = (s[2] - s[0]) / s[4], uy = (s[3] - s[1]) / s[4], best = double.MaxValue;
                foreach (var o in segs)
                {
                    double ox = (o[2] - o[0]) / o[4], oy = (o[3] - o[1]) / o[4];
                    if (Math.Abs(ux * oy - uy * ox) > 0.01) continue;
                    double gap = Math.Abs((o[0] - s[0]) * uy - (o[1] - s[1]) * ux);
                    if (gap <= extent * 1e-6 || gap >= best) continue;
                    double t0 = (o[0] - s[0]) * ux + (o[1] - s[1]) * uy, t1 = (o[2] - s[0]) * ux + (o[3] - s[1]) * uy;
                    double overlap = Math.Min(s[4], Math.Max(t0, t1)) - Math.Max(0.0, Math.Min(t0, t1));
                    if (overlap >= 0.5 * Math.Min(s[4], o[4])) best = gap;
                }
                if (best < double.MaxValue) { gaps.Add(best); ratios.Add(best / s[4]); }
            }
            if (gaps.Count < 4) return;
            gaps.Sort();
            ratios.Sort();
            thickness = gaps[gaps.Count / 2];
            ratio = ratios[ratios.Count / 2];
        }

        /// <summary>
        /// Brings the model space to millimetres. Units come from the request, otherwise from $INSUNITS.
        /// The scaled drawing is saved to scaled_copy_path, so that the following queries see the same coordinates.
        /// </summary>
        private static JObject NormalizeUnits(CadDocument doc, JObject req, List<string> warnings)
        {
            string asked = (req.Value<string>("units") ?? "").Trim();
            string declared = doc.Header == null ? "Unitless" : doc.Header.InsUnits.ToString();
            double headerMetres = DwgHelpers.GetUnitToMetersFromHeader(doc, 0.0);
            double factor = headerMetres > 0.0 ? headerMetres * 1000.0 : 1.0;
            if (asked.Length > 0 && !MillimetresPerUnit.TryGetValue(asked, out factor))
                throw new ArgumentException($"Неизвестные единицы units='{asked}'. Допустимо: mm, cm, m, in, ft.");
            string source = asked.Length > 0 ? "units" : headerMetres > 0.0 ? "INSUNITS" : "assumed";
            string doubt = "";
            if (source == "INSUNITS" && Math.Abs(factor - 1.0) > 1e-9)
            {
                // Templates often say "inches" while the plan is drawn in millimetres. The wall thickness shows which one is true.
                WallProportions(doc, out double thickness, out double ratio, out double extent);
                bool IsThickness(double mm) => mm >= 50.0 && mm <= 1000.0;
                if (IsThickness(thickness) && !IsThickness(thickness * factor) && ratio < 0.15 && extent >= 2000.0 && extent <= 500000.0)
                {
                    warnings.Add($"в файле указаны единицы {declared}, но с ними толщина стен была бы {Math.Round(thickness * factor)} мм. Размеры приняты в миллиметрах (толщина стен {Math.Round(thickness)} мм). Если это не так, передайте units.");
                    factor = 1.0;
                    source = "wall_thickness";
                }
                else if (extent * factor > 300000.0)
                {
                    doubt = $" Стены занимают {Math.Round(extent * factor / 1000.0)} м, это много для здания: проверьте единицы.";
                }
            }
            var info = new JObject
            {
                ["declared"] = declared,
                ["source"] = source,
                ["mm_per_unit"] = factor
            };
            if (asked.Length == 0 && headerMetres <= 0.0)
                warnings.Add($"единицы чертежа не указаны (INSUNITS = {declared}): размеры приняты в миллиметрах. Если это не так, передайте units (mm, cm, m, in, ft).");
            if (Math.Abs(factor - 1.0) < 1e-9 || doc.ModelSpace == null) return info;

            int lost = 0;
            foreach (var ent in doc.ModelSpace.Entities.ToList())
            {
                try
                {
                    var text = ent as TextEntity;
                    var align = text == null ? new CSMath.XYZ() : text.AlignmentPoint;
                    ProceduralGeometry.ScaleEntity2D(ent, 0.0, 0.0, factor);
                    if (text != null) text.AlignmentPoint = new CSMath.XYZ(align.X * factor, align.Y * factor, align.Z);
                }
                catch (Exception)
                {
                    // An object left in the old scale would be a false wall, so it is taken out.
                    doc.ModelSpace.Entities.Remove(ent);
                    ++lost;
                }
            }
            if (lost > 0) warnings.Add($"не пересчитаны в миллиметры и пропущены объекты: {lost}.");
            warnings.Add($"чертёж пересчитан в миллиметры: 1 единица = {factor.ToString(CultureInfo.InvariantCulture)} мм ({(asked.Length > 0 ? "параметр units" : "INSUNITS = " + declared)}). Если размеры неверны, передайте units." + doubt);
            string copy = req.Value<string>("scaled_copy_path") ?? "";
            if (copy.Length > 0)
            {
                try
                {
                    doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                    if (!doc.DimensionStyles.Any(d => d != null && EqualsCI(d.Name, doc.Header.CurrentDimensionStyleName)))
                        doc.Header.CurrentDimensionStyleName = "Standard";
                    DwgHelpers.SaveDocument(doc, copy);
                    info["scaled_copy"] = true;
                }
                catch (Exception ex)
                {
                    warnings.Add("уточнение геометрии после пересчёта единиц не выполнено: " + ex.Message);
                }
            }
            return info;
        }

        private static readonly Regex AxisNameRegex = new Regex(@"^(?:\d{1,3}|\p{L}{1,2})(?:[/.'-]?\w{1,2})?$");
        private static readonly Regex AreaOnlyRegex = new Regex(@"^\D{0,4}\d+(?:[.,]\d+)?\s*(?:м2|м²|m2)\.?$", RegexOptions.IgnoreCase);
        private static readonly Regex OpeningMarkRegex = new Regex(@"^(?:ОК|OK|О|O|В|W|WN|WD|Д|D|ДВ|ДН|ДГ|ДО|ДУ|DR|БД|БК|ПР)[-–. ]?\d{1,3}(?:[-.]?[\p{L}\d]{1,3})?$", RegexOptions.IgnoreCase);

        private static double[] TextCenter(Entity ent)
        {
            var box = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
            if (box.IsValid) return new[] { (box.MinX + box.MaxX) * 0.5, (box.MinY + box.MaxY) * 0.5 };
            return ent is MText mt ? new[] { mt.InsertPoint.X, mt.InsertPoint.Y } : new[] { ((TextEntity)ent).InsertPoint.X, ((TextEntity)ent).InsertPoint.Y };
        }

        public static JObject ExtractFromFile(JObject req)
        {
            var filePath = req.Value<string>("file_path")?.Trim();
            if (string.IsNullOrWhiteSpace(filePath))
                throw new ArgumentException("Параметр file_path обязателен для операции extract_twin_from_dwg.");
            if (!File.Exists(filePath))
                throw new FileNotFoundException("Файл чертежа не найден.", filePath);

            var warnings = new List<string>();
            long fileSize = 0;
            string fileSha256 = ComputeSha256Hex(filePath, out fileSize);
            CadDocument doc = DwgHelpers.LoadDocument(filePath, warnings);
            if (warnings.Count > 3)
            {
                // Notes of the file parser: a hundred of them would hide what matters.
                int more = warnings.Count - 2;
                warnings.RemoveRange(2, more);
                warnings.Add($"ещё сообщений при чтении файла: {more}.");
            }
            JObject unitsInfo = NormalizeUnits(doc, req, warnings);
            var markTexts = new JArray();
            int skippedContours = 0;

            var projectMeta = new JObject
            {
                ["code"] = "",
                ["name"] = "",
                ["building"] = "",
                ["title"] = "",
                ["stage"] = "",
                ["sheet"] = "",
                ["scale"] = ""
            };

            var layoutsArr = new JArray();
            var tablesArr = new JArray();
            var rawStampTexts = new JObject();

            var axisLines = new List<AxisLineCandidate>();
            var bubbleCandidates = new List<BubbleCandidate>();
            var closedContours = new List<ClosedContourItem>();
            var roomLabels = new List<RoomLabelItem>();
            var wallsRaw = new JArray();
            var doorArcs = new List<(string handle, string layer, double cx, double cy, double radius, double startDeg, double endDeg)>();
            var openingBlockCandidates = new List<(string handle, string blockName, string layer, string kind, double x, double y, double widthMm, double heightMm, double sillMm, double rotDeg)>();
            var blockGroups = new Dictionary<string, BlockGroupAcc>(StringComparer.OrdinalIgnoreCase);
            int totalBlockInserts = 0;

            var slices = DwgHelpers.GetLayouts(doc);
            foreach (var lay in slices)
            {
                double paperW = 0.0;
                double paperH = 0.0;
                var plotInfo = DwgRenderer.DescribeLayoutPlotSettings(lay);
                if (plotInfo != null)
                {
                    paperW = plotInfo.Value<double?>("paper_width_mm") ?? 0.0;
                    paperH = plotInfo.Value<double?>("paper_height_mm") ?? 0.0;
                }
                layoutsArr.Add(new JObject
                {
                    ["name"] = lay.Name ?? "",
                    ["is_paper_space"] = lay.IsPaperSpace,
                    ["paper_width_mm"] = Math.Round(paperW, 2),
                    ["paper_height_mm"] = Math.Round(paperH, 2)
                });

                if (lay.Block?.Entities == null) continue;

                foreach (var ent in lay.Block.Entities)
                {
                    string lyr = ent.Layer?.Name ?? "0";
                    string hStr = DwgHelpers.FormatHandle(ent.Handle);

                    // Extract Tables from both ModelSpace and PaperSpace
                    if (ent is TableEntity tbl)
                    {
                        var rows = DwgHelpers.ExtractTableContent(tbl, 60, out string tblTitle);
                        var jRows = new JArray();
                        int maxCols = tbl.Columns?.Count ?? 0;
                        foreach (var r in rows)
                        {
                            if (r.Count > maxCols) maxCols = r.Count;
                            jRows.Add(new JArray(r));
                        }
                        var tblBox = GeometryMath2D.ComputeEntityBounds(tbl, Xform2D.Identity);
                        double tblX = tblBox.IsValid ? tblBox.MinX : 0.0;
                        double tblY = tblBox.IsValid ? tblBox.MaxY : 0.0;
                        tablesArr.Add(new JObject
                        {
                            ["handle"] = hStr,
                            ["layout"] = lay.Name ?? "",
                            ["is_paper_space"] = lay.IsPaperSpace,
                            ["layer"] = lyr,
                            ["title"] = tblTitle ?? "",
                            ["row_count"] = rows.Count,
                            ["col_count"] = maxCols,
                            ["pos_mm"] = new JArray(Math.Round(tblX, 2), Math.Round(tblY, 2)),
                            ["rows"] = jRows
                        });
                        continue;
                    }

                    // Paper Space metadata (title block stamps)
                    if (lay.IsPaperSpace)
                    {
                        if (ent is Insert psIns)
                        {
                            string bName = psIns.Block?.Name ?? "";
                            if (IsStampBlockName(bName) || (psIns.Attributes != null && psIns.Attributes.Count > 0))
                            {
                                foreach (var att in psIns.Attributes)
                                {
                                    if (att == null) continue;
                                    string tag = (att.Tag ?? "").Trim();
                                    string val = CleanText(att.Value);
                                    if (string.IsNullOrEmpty(tag) || string.IsNullOrEmpty(val)) continue;
                                    rawStampTexts[tag] = val;

                                    if ((EqualsCI(tag, "ШИФР") || EqualsCI(tag, "CODE") || EqualsCI(tag, "OBOZN")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("code")))
                                        projectMeta["code"] = val;
                                    else if ((EqualsCI(tag, "ОБЪЕКТ") || EqualsCI(tag, "PROJECT") || EqualsCI(tag, "PROJECT_NAME")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("name")))
                                        projectMeta["name"] = val;
                                    else if ((EqualsCI(tag, "ЗДАНИЕ") || EqualsCI(tag, "BUILDING")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("building")))
                                        projectMeta["building"] = val;
                                    else if ((EqualsCI(tag, "НАИМ") || EqualsCI(tag, "НАИМЕНОВАНИЕ") || EqualsCI(tag, "TITLE") || EqualsCI(tag, "DRAWING_TITLE")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("title")))
                                        projectMeta["title"] = val;
                                    else if ((EqualsCI(tag, "СТАДИЯ") || EqualsCI(tag, "STAGE")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("stage")))
                                        projectMeta["stage"] = val;
                                    else if ((EqualsCI(tag, "ЛИСТ") || EqualsCI(tag, "SHEET")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("sheet")))
                                        projectMeta["sheet"] = val;
                                    else if ((EqualsCI(tag, "МАСШТАБ") || EqualsCI(tag, "SCALE")) &&
                                        string.IsNullOrEmpty(projectMeta.Value<string>("scale")))
                                        projectMeta["scale"] = val;
                                }
                            }
                        }
                        continue;
                    }

                    // ModelSpace only below
                    if (ent is TextEntity || ent is MText)
                    {
                        string shortText = CleanText(ent is MText smt ? DwgHelpers.GetMTextPlain(smt) : ((TextEntity)ent).Value);
                        if (IsAxisLayer(lyr) && AxisNameRegex.IsMatch(shortText))
                        {
                            var at = TextCenter(ent);
                            bubbleCandidates.Add(new BubbleCandidate
                            {
                                Label = shortText, X = at[0], Y = at[1], Layer = lyr, Handle = hStr, BlockName = "",
                                TextHeight = Math.Max(1.0, ent is MText hmt ? hmt.Height : ((TextEntity)ent).Height)
                            });
                        }
                        else if (markTexts.Count < 2000 && OpeningMarkRegex.IsMatch(shortText))
                        {
                            var at = TextCenter(ent);
                            markTexts.Add(new JObject { ["text"] = shortText, ["x"] = Math.Round(at[0], 1), ["y"] = Math.Round(at[1], 1) });
                        }
                    }
                    if (ent is Line ln)
                    {
                        double dx = Math.Abs(ln.EndPoint.X - ln.StartPoint.X);
                        double dy = Math.Abs(ln.EndPoint.Y - ln.StartPoint.Y);
                        double len = Math.Sqrt(dx * dx + dy * dy);

                        if (IsAxisLayer(lyr) && len >= 1000.0)
                        {
                            if (dx <= 15.0)
                            {
                                axisLines.Add(new AxisLineCandidate
                                {
                                    IsVertical = true,
                                    Coord = (ln.StartPoint.X + ln.EndPoint.X) * 0.5,
                                    SpanMin = Math.Min(ln.StartPoint.Y, ln.EndPoint.Y),
                                    SpanMax = Math.Max(ln.StartPoint.Y, ln.EndPoint.Y),
                                    Length = len,
                                    Layer = lyr,
                                    Handle = hStr
                                });
                            }
                            else if (dy <= 15.0)
                            {
                                axisLines.Add(new AxisLineCandidate
                                {
                                    IsVertical = false,
                                    Coord = (ln.StartPoint.Y + ln.EndPoint.Y) * 0.5,
                                    SpanMin = Math.Min(ln.StartPoint.X, ln.EndPoint.X),
                                    SpanMax = Math.Max(ln.StartPoint.X, ln.EndPoint.X),
                                    Length = len,
                                    Layer = lyr,
                                    Handle = hStr
                                });
                            }
                        }
                        if (IsWallLayer(lyr) && wallsRaw.Count < MaxWallSegments && len >= 50.0)
                        {
                            wallsRaw.Add(new JObject
                            {
                                ["handle"] = hStr,
                                ["layer"] = lyr,
                                ["p1"] = new JArray(Math.Round(ln.StartPoint.X, 2), Math.Round(ln.StartPoint.Y, 2)),
                                ["p2"] = new JArray(Math.Round(ln.EndPoint.X, 2), Math.Round(ln.EndPoint.Y, 2)),
                                ["length_mm"] = Math.Round(len, 2)
                            });
                        }
                    }
                    else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                    {
                        var pts = new List<double[]>(lwp.Vertices.Count);
                        foreach (var v in lwp.Vertices)
                            pts.Add(new[] { v.Location.X, v.Location.Y });

                        bool closed = lwp.IsClosed;
                        if (!closed && pts.Count >= 3)
                        {
                            double gap = Math.Sqrt(Math.Pow(pts[0][0] - pts[pts.Count - 1][0], 2) +
                                                   Math.Pow(pts[0][1] - pts[pts.Count - 1][1], 2));
                            if (gap <= 5.0) closed = true;
                        }

                        if (!closed && IsAxisLayer(lyr) && pts.Count == 2)
                        {
                            double dx = Math.Abs(pts[1][0] - pts[0][0]);
                            double dy = Math.Abs(pts[1][1] - pts[0][1]);
                            double len = Math.Sqrt(dx * dx + dy * dy);
                            if (len >= 1000.0 && dx <= 15.0)
                            {
                                axisLines.Add(new AxisLineCandidate
                                {
                                    IsVertical = true,
                                    Coord = (pts[0][0] + pts[1][0]) * 0.5,
                                    SpanMin = Math.Min(pts[0][1], pts[1][1]),
                                    SpanMax = Math.Max(pts[0][1], pts[1][1]),
                                    Length = len,
                                    Layer = lyr,
                                    Handle = hStr
                                });
                            }
                            else if (len >= 1000.0 && dy <= 15.0)
                            {
                                axisLines.Add(new AxisLineCandidate
                                {
                                    IsVertical = false,
                                    Coord = (pts[0][1] + pts[1][1]) * 0.5,
                                    SpanMin = Math.Min(pts[0][0], pts[1][0]),
                                    SpanMax = Math.Max(pts[0][0], pts[1][0]),
                                    Length = len,
                                    Layer = lyr,
                                    Handle = hStr
                                });
                            }
                        }

                        if (closed && pts.Count >= 3 && IsContourCandidateLayer(lyr) && closedContours.Count >= MaxClosedContours) ++skippedContours;
                        if (closed && pts.Count >= 3 && IsContourCandidateLayer(lyr) && closedContours.Count < MaxClosedContours)
                        {
                            double minX = double.MaxValue, minY = double.MaxValue;
                            double maxX = double.MinValue, maxY = double.MinValue;
                            for (int i = 0; i < pts.Count; i++)
                            {
                                if (pts[i][0] < minX) minX = pts[i][0];
                                if (pts[i][1] < minY) minY = pts[i][1];
                                if (pts[i][0] > maxX) maxX = pts[i][0];
                                if (pts[i][1] > maxY) maxY = pts[i][1];
                            }
                            double areaM2 = CurveFlattening.PathArea(CurveFlattening.PathVertices(ent), true) / 1000000.0;
                            bool roomLike = IsRoomLayer(lyr);
                            if (roomLike || (areaM2 >= 0.5 && !IsWallLayer(lyr)))
                            {
                                closedContours.Add(new ClosedContourItem
                                {
                                    Handle = hStr,
                                    Layer = lyr,
                                    MinX = minX,
                                    MinY = minY,
                                    MaxX = maxX,
                                    MaxY = maxY,
                                    AreaM2 = Math.Round(areaM2, 3),
                                    Vertices = pts,
                                    IsRoomLikeLayer = roomLike
                                });
                            }
                            else if (IsWallLayer(lyr) && wallsRaw.Count < MaxWallSegments)
                            {
                                double w = maxX - minX;
                                double h = maxY - minY;
                                bool horiz = w >= h;
                                double cx0 = horiz ? minX : (minX + maxX) * 0.5;
                                double cy0 = horiz ? (minY + maxY) * 0.5 : minY;
                                double cx1 = horiz ? maxX : (minX + maxX) * 0.5;
                                double cy1 = horiz ? (minY + maxY) * 0.5 : maxY;
                                wallsRaw.Add(new JObject
                                {
                                    ["handle"] = hStr,
                                    ["layer"] = lyr,
                                    ["p1"] = new JArray(Math.Round(cx0, 2), Math.Round(cy0, 2)),
                                    ["p2"] = new JArray(Math.Round(cx1, 2), Math.Round(cy1, 2)),
                                    ["length_mm"] = Math.Round(Math.Max(w, h), 2),
                                    ["thickness_mm"] = Math.Round(Math.Min(w, h), 2)
                                });
                            }
                        }
                        else if (IsWallLayer(lyr) && pts.Count >= 2 && wallsRaw.Count < MaxWallSegments)
                        {
                            for (int pi = 0; pi + 1 < pts.Count && wallsRaw.Count < MaxWallSegments; ++pi)
                            {
                                double segLen = Math.Sqrt(Math.Pow(pts[pi + 1][0] - pts[pi][0], 2) +
                                                          Math.Pow(pts[pi + 1][1] - pts[pi][1], 2));
                                if (segLen < 50.0) continue;
                                wallsRaw.Add(new JObject
                                {
                                    ["handle"] = hStr + ":" + pi.ToString(CultureInfo.InvariantCulture),
                                    ["layer"] = lyr,
                                    ["p1"] = new JArray(Math.Round(pts[pi][0], 2), Math.Round(pts[pi][1], 2)),
                                    ["p2"] = new JArray(Math.Round(pts[pi + 1][0], 2), Math.Round(pts[pi + 1][1], 2)),
                                    ["length_mm"] = Math.Round(segLen, 2)
                                });
                            }
                        }
                    }
                    else if (ent is Polyline2D p2d && p2d.Vertices != null && p2d.Vertices.Count >= 3)
                    {
                        var pts = new List<double[]>(p2d.Vertices.Count);
                        foreach (var v in p2d.Vertices)
                            pts.Add(new[] { v.Location.X, v.Location.Y });
                        bool closed = p2d.IsClosed;
                        if (!closed)
                        {
                            double gap = Math.Sqrt(Math.Pow(pts[0][0] - pts[pts.Count - 1][0], 2) +
                                                   Math.Pow(pts[0][1] - pts[pts.Count - 1][1], 2));
                            if (gap <= 5.0) closed = true;
                        }
                        if (closed && IsContourCandidateLayer(lyr) && closedContours.Count < MaxClosedContours)
                        {
                            double minX = double.MaxValue, minY = double.MaxValue;
                            double maxX = double.MinValue, maxY = double.MinValue;
                            for (int i = 0; i < pts.Count; i++)
                            {
                                if (pts[i][0] < minX) minX = pts[i][0];
                                if (pts[i][1] < minY) minY = pts[i][1];
                                if (pts[i][0] > maxX) maxX = pts[i][0];
                                if (pts[i][1] > maxY) maxY = pts[i][1];
                            }
                            double areaM2 = CurveFlattening.PathArea(CurveFlattening.PathVertices(ent), true) / 1000000.0;
                            bool roomLike = IsRoomLayer(lyr);
                            if (roomLike || (areaM2 >= 0.5 && !IsWallLayer(lyr)))
                            {
                                closedContours.Add(new ClosedContourItem
                                {
                                    Handle = hStr,
                                    Layer = lyr,
                                    MinX = minX,
                                    MinY = minY,
                                    MaxX = maxX,
                                    MaxY = maxY,
                                    AreaM2 = Math.Round(areaM2, 3),
                                    Vertices = pts,
                                    IsRoomLikeLayer = roomLike
                                });
                            }
                        }
                    }
                    else if (ent is Insert ins)
                    {
                        totalBlockInserts++;
                        string bName = (ins.Block?.Name ?? "").Trim();
                        double bx = ins.InsertPoint.X;
                        double by = ins.InsertPoint.Y;

                        var attrMap = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                        var attrJson = new JObject();
                        if (ins.Attributes != null)
                        {
                            foreach (var att in ins.Attributes)
                            {
                                if (att == null) continue;
                                string tag = (att.Tag ?? "").Trim();
                                string val = CleanText(att.Value);
                                if (!string.IsNullOrEmpty(tag))
                                {
                                    attrMap[tag] = val;
                                    attrJson[tag] = val;
                                }
                            }
                        }

                        string grpKey = bName + "|" + lyr;
                        if (!blockGroups.TryGetValue(grpKey, out var acc))
                        {
                            if (blockGroups.Count < MaxBlockGroups)
                            {
                                acc = new BlockGroupAcc { Name = bName, Layer = lyr, SampleAttributes = attrJson };
                                blockGroups[grpKey] = acc;
                            }
                        }
                        if (acc != null)
                        {
                            acc.Count++;
                            if (acc.SamplePositions.Count < MaxBlockSamplesPerGroup)
                            {
                                acc.SamplePositions.Add(new JArray(Math.Round(bx, 2), Math.Round(by, 2)));
                            }
                            if ((acc.SampleAttributes == null || acc.SampleAttributes.Count == 0) && attrJson.Count > 0)
                            {
                                acc.SampleAttributes = attrJson;
                            }
                        }

                        // Axis bubble insert detection
                        if (IsAxisBubbleBlockName(bName) || IsAxisLayer(lyr))
                        {
                            string axisLbl = "";
                            foreach (var k in new[] { "AXIS", "LABEL", "NAME", "NUM", "TAG", "MARK" })
                            {
                                if (attrMap.TryGetValue(k, out var v) && !string.IsNullOrWhiteSpace(v))
                                {
                                    axisLbl = v.Trim();
                                    break;
                                }
                            }
                            if (string.IsNullOrEmpty(axisLbl) && attrMap.Count == 1)
                            {
                                axisLbl = attrMap.Values.FirstOrDefault()?.Trim() ?? "";
                            }
                            if (!string.IsNullOrEmpty(axisLbl))
                            {
                                bubbleCandidates.Add(new BubbleCandidate
                                {
                                    Label = axisLbl,
                                    X = bx,
                                    Y = by,
                                    Layer = lyr,
                                    Handle = hStr,
                                    BlockName = bName
                                });
                            }
                        }

                        // Room tag insert detection
                        if (ContainsCI(bName, "SPDS_ROOM_TAG") || ContainsCI(bName, "ROOM") || ContainsCI(bName, "ПОМЕЩ"))
                        {
                            attrMap.TryGetValue("NUM", out var rNum);
                            if (string.IsNullOrEmpty(rNum)) attrMap.TryGetValue("NO", out rNum);
                            if (string.IsNullOrEmpty(rNum)) attrMap.TryGetValue("NUMBER", out rNum);
                            attrMap.TryGetValue("NAME", out var rName);
                            if (string.IsNullOrEmpty(rName)) attrMap.TryGetValue("TITLE", out rName);
                            attrMap.TryGetValue("AREA", out var rAreaStr);
                            if (string.IsNullOrEmpty(rAreaStr)) attrMap.TryGetValue("S", out rAreaStr);

                            double parsedArea = 0.0;
                            TryParsePositiveDouble(rAreaStr, out parsedArea);

                            if (!string.IsNullOrWhiteSpace(rNum) || !string.IsNullOrWhiteSpace(rName))
                            {
                                roomLabels.Add(new RoomLabelItem
                                {
                                    Number = (rNum ?? "").Trim(),
                                    Name = (rName ?? "").Replace("\\P", " ").Replace("\r", "").Replace("\n", " ").Trim(), // a wrapped name
                                    AreaM2 = parsedArea,
                                    X = bx,
                                    Y = by,
                                    Handle = hStr,
                                    Source = "insert:" + bName
                                });
                            }
                        }
                    }
                    else if ((ent is TextEntity || ent is MText) && IsRoomLayer(lyr))
                    {
                        string textVal = ent is MText mt ? DwgHelpers.GetMTextPlain(mt) : ((TextEntity)ent).Value;
                        string cleaned = CleanText(textVal);
                        if (!string.IsNullOrEmpty(cleaned) && cleaned.Length <= 120)
                        {
                            double tx = ent is MText mtp ? mtp.InsertPoint.X : ((TextEntity)ent).InsertPoint.X;
                            double ty = ent is MText mtp2 ? mtp2.InsertPoint.Y : ((TextEntity)ent).InsertPoint.Y;
                            double parsedArea = 0.0;
                            var am = Regex.Match(cleaned, @"(\d+(?:[.,]\d+)?)\s*(?:м2|м²|m2)\b", RegexOptions.IgnoreCase);
                            if (am.Success) TryParsePositiveDouble(am.Groups[1].Value, out parsedArea);

                            // Detect simple "<num> <name>" text on room layer when no SPDS_ROOM_TAG inserts were placed near it
                            roomLabels.Add(new RoomLabelItem
                            {
                                Number = "",
                                Name = cleaned,
                                AreaM2 = parsedArea,
                                X = tx,
                                Y = ty,
                                Handle = hStr,
                                Source = "text:" + lyr
                            });
                        }
                    }
                    else if (ent is Arc arc && !lay.IsPaperSpace)
                    {
                        double rad = arc.Radius;
                        double startDeg = arc.StartAngle * 180.0 / Math.PI;
                        double endDeg = arc.EndAngle * 180.0 / Math.PI;
                        double sweep = endDeg - startDeg;
                        while (sweep < 0.0) sweep += 360.0;
                        while (sweep > 360.0) sweep -= 360.0;
                        if (rad >= 400.0 && rad <= 1500.0 && sweep >= 60.0 && sweep <= 120.0 && doorArcs.Count < 400)
                        {
                            doorArcs.Add((hStr, lyr, arc.Center.X, arc.Center.Y, rad, startDeg, endDeg));
                        }
                    }
                    // Also check door/window inserts via generic Insert capture below (from blockGroups after loop)
                }
            }

            // 1. Resolve datums (X / Y grid axes)
            var rawX = new List<(string label, double coord, string source, string layer, bool isAuto)>();
            var rawY = new List<(string label, double coord, string source, string layer, bool isAuto)>();

            var seenBubblePairs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var b in bubbleCandidates)
            {
                AxisLineCandidate bestVert = null;
                double bestVertScore = double.MaxValue;
                AxisLineCandidate bestHoriz = null;
                double bestHorizScore = double.MaxValue;

                double nameTol = Math.Max(120.0, b.TextHeight);
                foreach (var al in axisLines)
                {
                    if (b.TextHeight > 0.0)
                    {
                        double p = al.IsVertical ? b.Y : b.X;
                        double toEnd = Math.Min(Math.Abs(p - al.SpanMin), Math.Abs(p - al.SpanMax));
                        if (toEnd > Math.Max(1000.0, 6.0 * b.TextHeight)) continue;
                    }
                    if (al.IsVertical)
                    {
                        double dx = Math.Abs(al.Coord - b.X);
                        if (dx <= nameTol)
                        {
                            double distToSpan = (b.Y < al.SpanMin) ? (al.SpanMin - b.Y) : (b.Y > al.SpanMax ? b.Y - al.SpanMax : 0.0);
                            double sc = dx * 5.0 + distToSpan;
                            if (distToSpan <= 8000.0 && sc < bestVertScore)
                            {
                                bestVertScore = sc;
                                bestVert = al;
                            }
                        }
                    }
                    else
                    {
                        double dy = Math.Abs(al.Coord - b.Y);
                        if (dy <= nameTol)
                        {
                            double distToSpan = (b.X < al.SpanMin) ? (al.SpanMin - b.X) : (b.X > al.SpanMax ? b.X - al.SpanMax : 0.0);
                            double sc = dy * 5.0 + distToSpan;
                            if (distToSpan <= 8000.0 && sc < bestHorizScore)
                            {
                                bestHorizScore = sc;
                                bestHoriz = al;
                            }
                        }
                    }
                }

                if (bestVert != null && (bestHoriz == null || bestVertScore <= bestHorizScore))
                {
                    bestVert.Matched = true;
                    string dk = "X|" + b.Label + "|" + Math.Round(bestVert.Coord / 25.0).ToString(CultureInfo.InvariantCulture);
                    if (seenBubblePairs.Add(dk))
                        rawX.Add((b.Label, bestVert.Coord, "axis_bubble+line", b.Layer, false));
                }
                else if (bestHoriz != null)
                {
                    bestHoriz.Matched = true;
                    string dk = "Y|" + b.Label + "|" + Math.Round(bestHoriz.Coord / 25.0).ToString(CultureInfo.InvariantCulture);
                    if (seenBubblePairs.Add(dk))
                        rawY.Add((b.Label, bestHoriz.Coord, "axis_bubble+line", b.Layer, false));
                }
                else if (b.TextHeight <= 0.0)
                {
                    // Bubble without matching axis line: use SPDS convention (numeric => X, alpha => Y)
                    bool isX = LooksLikeNumericAxisLabel(b.Label);
                    if (isX)
                    {
                        string dk = "X|" + b.Label + "|" + Math.Round(b.X / 25.0).ToString(CultureInfo.InvariantCulture);
                        if (seenBubblePairs.Add(dk))
                            rawX.Add((b.Label, b.X, "axis_bubble", b.Layer, false));
                    }
                    else
                    {
                        string dk = "Y|" + b.Label + "|" + Math.Round(b.Y / 25.0).ToString(CultureInfo.InvariantCulture);
                        if (seenBubblePairs.Add(dk))
                            rawY.Add((b.Label, b.Y, "axis_bubble", b.Layer, false));
                    }
                }
            }

            foreach (var al in axisLines)
            {
                if (al.Matched) continue;
                if (al.IsVertical)
                    rawX.Add(("", al.Coord, "axis_line", al.Layer, true));
                else
                    rawY.Add(("", al.Coord, "axis_line", al.Layer, true));
            }

            var normX = NormalizeDatums(rawX, true);
            var normY = NormalizeDatums(rawY, false);

            var autoNames = normX.Concat(normY).Where(d => d.source == "axis_line").Select(d => d.label).ToList();
            if (autoNames.Count > 0)
                warnings.Add("имена осей на чертеже не найдены, присвоены по порядку: " + string.Join(", ", autoNames.Take(30)) + ".");
            if (skippedContours > 0) warnings.Add($"учтены первые {MaxClosedContours} замкнутых контуров, пропущено: {skippedContours}.");
            if (wallsRaw.Count >= MaxWallSegments) warnings.Add($"учтены первые {MaxWallSegments} отрезков стен, остальные пропущены.");

            var xArr = new JArray();
            foreach (var d in normX)
            {
                xArr.Add(new JObject
                {
                    ["id"] = d.label,
                    ["coord_mm"] = d.coord,
                    ["source"] = d.source,
                    ["layer"] = d.layer
                });
            }
            var yArr = new JArray();
            foreach (var d in normY)
            {
                yArr.Add(new JObject
                {
                    ["id"] = d.label,
                    ["coord_mm"] = d.coord,
                    ["source"] = d.source,
                    ["layer"] = d.layer
                });
            }

            // 2. Correlate room labels with closed contours
            var roomsArr = new JArray();
            var usedContourHandles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            // Prioritize block inserts over plain room-layer texts if both sit at almost the same spot
            var orderedLabels = roomLabels
                .OrderByDescending(r => r.Source.StartsWith("insert:", StringComparison.Ordinal))
                .ThenBy(r => r.Number, StringComparer.OrdinalIgnoreCase)
                .ToList();

            // An area written apart from the room name belongs to the nearest name (within 1.5 m), it is not a room of its own.
            bool IsAreaText(RoomLabelItem r) => r.AreaM2 > 0.0 && r.Source.StartsWith("text:", StringComparison.Ordinal) && AreaOnlyRegex.IsMatch(r.Name);
            foreach (var area in orderedLabels.Where(IsAreaText).ToList())
            {
                var owner = orderedLabels
                    .Where(r => r.AreaM2 <= 0.0 && r.Source.StartsWith("text:", StringComparison.Ordinal))
                    .Select(r => (r, d: Math.Sqrt((r.X - area.X) * (r.X - area.X) + (r.Y - area.Y) * (r.Y - area.Y))))
                    .Where(p => p.d <= 1500.0).OrderBy(p => p.d).Select(p => p.r).FirstOrDefault();
                if (owner == null) continue;
                owner.AreaM2 = area.AreaM2;
                orderedLabels.Remove(area);
            }

            var textRooms = new Dictionary<string, JObject>(StringComparer.OrdinalIgnoreCase);
            foreach (var rl in orderedLabels)
            {
                // Skip plain text if an insert room tag already exists within 600mm
                if (rl.Source.StartsWith("text:", StringComparison.Ordinal))
                {
                    bool dupInsertNear = roomLabels.Any(other =>
                        other.Source.StartsWith("insert:", StringComparison.Ordinal) &&
                        Math.Abs(other.X - rl.X) <= 600.0 && Math.Abs(other.Y - rl.Y) <= 600.0);
                    if (dupInsertNear) continue;
                }

                ClosedContourItem bestContour = null;
                double bestContourArea = double.MaxValue;
                foreach (var c in closedContours)
                {
                    if (!PointInContourBboxOrPoly(rl.X, rl.Y, c)) continue;
                    double cArea = Math.Max(0.01, c.AreaM2);
                    // Prefer room-like layers or smallest enclosing contour
                    double score = cArea * (c.IsRoomLikeLayer ? 0.5 : 1.0);
                    if (score < bestContourArea)
                    {
                        bestContourArea = score;
                        bestContour = c;
                    }
                }

                bool fromText = rl.Source.StartsWith("text:", StringComparison.Ordinal);
                if (fromText && Regex.IsMatch(rl.Name, @"^\d{1,4}[\p{L}.\-\d]{0,5}$"))
                {
                    rl.Number = rl.Name;
                    rl.Name = "";
                }
                if (fromText && bestContour != null && textRooms.TryGetValue(bestContour.Handle, out var sameRoom))
                {
                    // Number, name and area written as separate texts inside one contour are one room.
                    if (rl.Number.Length > 0 && string.IsNullOrEmpty(sameRoom.Value<string>("number"))) sameRoom["number"] = rl.Number;
                    if (rl.AreaM2 > 0.0) sameRoom["area_m2"] = Math.Round(rl.AreaM2, 2);
                    else if (rl.Name.Length > 0) sameRoom["name"] = (sameRoom.Value<string>("name") + " " + rl.Name).Trim();
                    continue;
                }
                if (fromText && rl.AreaM2 > 0.0 && bestContour != null && AreaOnlyRegex.IsMatch(rl.Name)) rl.Name = "";

                double finalArea = rl.AreaM2 > 0.0 ? rl.AreaM2 : (bestContour != null ? bestContour.AreaM2 : 0.0);
                var rObj = new JObject
                {
                    ["number"] = rl.Number,
                    ["name"] = rl.Name,
                    ["area_m2"] = Math.Round(finalArea, 2),
                    ["center_mm"] = new JArray(Math.Round(rl.X, 2), Math.Round(rl.Y, 2)),
                    ["source_handle"] = rl.Handle,
                    ["source"] = rl.Source
                };
                if (bestContour != null)
                {
                    usedContourHandles.Add(bestContour.Handle);
                    rObj["has_bounds_mm"] = true;
                    rObj["bounds_mm"] = new JArray(
                        Math.Round(bestContour.MinX, 2),
                        Math.Round(bestContour.MinY, 2),
                        Math.Round(bestContour.MaxX, 2),
                        Math.Round(bestContour.MaxY, 2));
                    rObj["contour_handle"] = bestContour.Handle;
                    if (bestContour.Vertices != null && bestContour.Vertices.Count >= 3)
                    {
                        var polyArr = new JArray();
                        foreach (var vp in bestContour.Vertices)
                        {
                            polyArr.Add(new JArray(Math.Round(vp[0], 2), Math.Round(vp[1], 2)));
                        }
                        rObj["polygon_mm"] = polyArr;
                    }
                }
                else
                {
                    rObj["has_bounds_mm"] = false;
                }
                if (fromText && bestContour != null) textRooms[bestContour.Handle] = rObj;
                roomsArr.Add(rObj);
            }

            // Include unmatched room-like closed contours as unnamed closed rooms
            int unnamedIdx = 1;
            foreach (var c in closedContours)
            {
                if (!c.IsRoomLikeLayer || usedContourHandles.Contains(c.Handle)) continue;
                var uObj = new JObject
                {
                    ["number"] = "R" + unnamedIdx.ToString(CultureInfo.InvariantCulture),
                    ["name"] = "Помещение " + unnamedIdx.ToString(CultureInfo.InvariantCulture),
                    ["area_m2"] = Math.Round(c.AreaM2, 2),
                    ["center_mm"] = new JArray(Math.Round((c.MinX + c.MaxX) * 0.5, 2), Math.Round((c.MinY + c.MaxY) * 0.5, 2)),
                    ["has_bounds_mm"] = true,
                    ["bounds_mm"] = new JArray(Math.Round(c.MinX, 2), Math.Round(c.MinY, 2), Math.Round(c.MaxX, 2), Math.Round(c.MaxY, 2)),
                    ["contour_handle"] = c.Handle,
                    ["source_handle"] = c.Handle,
                    ["source"] = "closed_contour"
                };
                if (c.Vertices != null && c.Vertices.Count >= 3)
                {
                    var polyArr = new JArray();
                    foreach (var vp in c.Vertices)
                    {
                        polyArr.Add(new JArray(Math.Round(vp[0], 2), Math.Round(vp[1], 2)));
                    }
                    uObj["polygon_mm"] = polyArr;
                }
                roomsArr.Add(uObj);
                unnamedIdx++;
            }

            var contoursArr = new JArray();
            foreach (var c in closedContours)
            {
                var vArr = new JArray();
                foreach (var pt in c.Vertices.Take(64))
                    vArr.Add(new JArray(Math.Round(pt[0], 2), Math.Round(pt[1], 2)));
                contoursArr.Add(new JObject
                {
                    ["handle"] = c.Handle,
                    ["layer"] = c.Layer,
                    ["is_room_layer"] = c.IsRoomLikeLayer,
                    ["area_m2"] = c.AreaM2,
                    ["bbox_mm"] = new JArray(Math.Round(c.MinX, 2), Math.Round(c.MinY, 2), Math.Round(c.MaxX, 2), Math.Round(c.MaxY, 2)),
                    ["vertex_count"] = c.Vertices.Count,
                    ["vertices_mm"] = vArr
                });
            }

            var blockItemsArr = new JArray();
            foreach (var bg in blockGroups.Values.OrderByDescending(b => b.Count).ThenBy(b => b.Name, StringComparer.OrdinalIgnoreCase))
            {
                blockItemsArr.Add(new JObject
                {
                    ["name"] = bg.Name,
                    ["layer"] = bg.Layer,
                    ["count"] = bg.Count,
                    ["sample_positions_mm"] = bg.SamplePositions,
                    ["sample_attributes"] = bg.SampleAttributes ?? new JObject()
                });
            }

            if (rawStampTexts.Count > 0)
            {
                projectMeta["raw_attributes"] = rawStampTexts;
            }

            // 4. W3-16: Pair parallel wall segments into centerline walls with thickness, then snap door arcs & door/window blocks
            var wallsOutArr = new JArray();
            var wallRecords = new List<(string id, string layer, double x1, double y1, double x2, double y2, double length, double thickness)>();
            var unpairedSegs = new List<(string handle, string layer, double x1, double y1, double x2, double y2, double length)>();

            foreach (var tok in wallsRaw)
            {
                var wo = tok as JObject;
                if (wo == null) continue;
                var p1a = wo["p1"] as JArray;
                var p2a = wo["p2"] as JArray;
                if (p1a == null || p2a == null || p1a.Count < 2 || p2a.Count < 2) continue;
                double x1 = p1a[0].Value<double>();
                double y1 = p1a[1].Value<double>();
                double x2 = p2a[0].Value<double>();
                double y2 = p2a[1].Value<double>();
                double len = Math.Sqrt((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1));
                if (len < 100.0) continue;
                string wLyr = wo.Value<string>("layer") ?? "";
                double? explicitThick = wo.Value<double?>("thickness_mm");
                if (explicitThick.HasValue && explicitThick.Value >= 40.0 && explicitThick.Value <= 1000.0)
                {
                    string wid = "W_EX_" + (wallRecords.Count + 1).ToString(CultureInfo.InvariantCulture);
                    wallRecords.Add((wid, wLyr, x1, y1, x2, y2, len, explicitThick.Value));
                }
                else
                {
                    unpairedSegs.Add((wo.Value<string>("handle") ?? "", wLyr, x1, y1, x2, y2, len));
                }
            }

            var usedSeg = new bool[unpairedSegs.Count];
            for (int i = 0; i < unpairedSegs.Count; ++i)
            {
                if (usedSeg[i]) continue;
                var a = unpairedSegs[i];
                double adx = (a.x2 - a.x1) / a.length;
                double ady = (a.y2 - a.y1) / a.length;
                double anx = -ady;
                double any = adx;

                int bestJ = -1;
                double bestThick = double.MaxValue;
                double bestT0 = 0.0, bestT1 = 0.0, bestSignedOff = 0.0;

                for (int j = i + 1; j < unpairedSegs.Count; ++j)
                {
                    if (usedSeg[j]) continue;
                    var b = unpairedSegs[j];
                    double bdx = (b.x2 - b.x1) / b.length;
                    double bdy = (b.y2 - b.y1) / b.length;
                    double dot = Math.Abs(adx * bdx + ady * bdy);
                    if (dot < 0.985) continue; // ~10 deg tolerance

                    double off1 = (b.x1 - a.x1) * anx + (b.y1 - a.y1) * any;
                    double off2 = (b.x2 - a.x1) * anx + (b.y2 - a.y1) * any;
                    double perpDist = Math.Abs(0.5 * (off1 + off2));
                    if (perpDist < 50.0 || perpDist > 600.0) continue;

                    double tb1 = (b.x1 - a.x1) * adx + (b.y1 - a.y1) * ady;
                    double tb2 = (b.x2 - a.x1) * adx + (b.y2 - a.y1) * ady;
                    double ov0 = Math.Max(0.0, Math.Min(tb1, tb2));
                    double ov1 = Math.Min(a.length, Math.Max(tb1, tb2));
                    if (ov1 - ov0 < 200.0) continue;

                    if (perpDist < bestThick)
                    {
                        bestThick = perpDist;
                        bestJ = j;
                        bestT0 = ov0;
                        bestT1 = ov1;
                        bestSignedOff = 0.5 * (off1 + off2);
                    }
                }

                if (bestJ >= 0)
                {
                    usedSeg[i] = true;
                    usedSeg[bestJ] = true;
                    double cx1 = a.x1 + adx * bestT0 + anx * (bestSignedOff * 0.5);
                    double cy1 = a.y1 + ady * bestT0 + any * (bestSignedOff * 0.5);
                    double cx2 = a.x1 + adx * bestT1 + anx * (bestSignedOff * 0.5);
                    double cy2 = a.y1 + ady * bestT1 + any * (bestSignedOff * 0.5);
                    double cLen = Math.Sqrt((cx2 - cx1) * (cx2 - cx1) + (cy2 - cy1) * (cy2 - cy1));
                    string wid = "W_EX_" + (wallRecords.Count + 1).ToString(CultureInfo.InvariantCulture);
                    wallRecords.Add((wid, a.layer, cx1, cy1, cx2, cy2, cLen, Math.Round(bestThick, 0)));
                }
            }

            foreach (var w in wallRecords)
            {
                wallsOutArr.Add(new JObject
                {
                    ["id"] = w.id,
                    ["layer"] = w.layer,
                    ["p1"] = new JArray(Math.Round(w.x1, 2), Math.Round(w.y1, 2)),
                    ["p2"] = new JArray(Math.Round(w.x2, 2), Math.Round(w.y2, 2)),
                    ["length_mm"] = Math.Round(w.length, 2),
                    ["thickness_mm"] = Math.Round(w.thickness, 2)
                });
            }

            // Collect opening candidates from door/window block groups as well
            foreach (var biTok in blockItemsArr)
            {
                var bio = biTok as JObject;
                if (bio == null) continue;
                string bName = bio.Value<string>("block_name") ?? "";
                string bLyr = bio.Value<string>("layer") ?? "";
                string oKind = "";
                if (IsDoorName(bName) || IsDoorName(bLyr)) oKind = "door";
                else if (IsWindowName(bName) || IsWindowName(bLyr)) oKind = "window";
                if (oKind.Length == 0) continue;
                var samples = bio["sample_positions_mm"] as JArray;
                if (samples == null) continue;
                int si = 0;
                foreach (var sp in samples)
                {
                    var sa = sp as JArray;
                    if (sa == null || sa.Count < 2) continue;
                    double sx = sa[0].Value<double>();
                    double sy = sa[1].Value<double>();
                    double defW = oKind == "door" ? 900.0 : 1200.0;
                    double defH = oKind == "door" ? 2100.0 : 1500.0;
                    double defSill = oKind == "door" ? 0.0 : 900.0;
                    openingBlockCandidates.Add((bName + "#" + si.ToString(CultureInfo.InvariantCulture), bName, bLyr, oKind, sx, sy, defW, defH, defSill, 0.0));
                    si++;
                }
            }

            var openingsOutArr = new JArray();
            void TrySnapOpening(string opHandle, string opKind, double px, double py, double widthMm, double heightMm, double sillMm, string swing)
            {
                int bestIdx = -1;
                double bestDist = 800.0;
                double bestOffset = 0.0;
                for (int wi = 0; wi < wallRecords.Count; ++wi)
                {
                    var w = wallRecords[wi];
                    double dx = (w.x2 - w.x1) / w.length;
                    double dy = (w.y2 - w.y1) / w.length;
                    double t = (px - w.x1) * dx + (py - w.y1) * dy;
                    if (t < 0.0 || t > w.length) continue;
                    double perp = Math.Abs((px - w.x1) * (-dy) + (py - w.y1) * dx);
                    if (perp < bestDist)
                    {
                        bestDist = perp;
                        bestIdx = wi;
                        bestOffset = t;
                    }
                }
                if (bestIdx < 0) return;
                var hw = wallRecords[bestIdx];
                double effW = Math.Min(widthMm, Math.Max(300.0, hw.length - 200.0));
                double offStart = Math.Max(100.0, Math.Min(bestOffset - effW * 0.5, hw.length - effW - 100.0));
                if (offStart + effW > hw.length - 50.0) return;
                openingsOutArr.Add(new JObject
                {
                    ["id"] = (opKind == "door" ? "D_EX_" : "WN_EX_") + (openingsOutArr.Count + 1).ToString(CultureInfo.InvariantCulture),
                    ["kind"] = opKind,
                    ["host_wall_id"] = hw.id,
                    ["offset_mm"] = Math.Round(offStart, 1),
                    ["width_mm"] = Math.Round(effW, 1),
                    ["height_mm"] = Math.Round(heightMm, 1),
                    ["sill_mm"] = Math.Round(sillMm, 1),
                    ["swing"] = swing,
                    ["source_handle"] = opHandle
                });
            }

            foreach (var da in doorArcs)
            {
                TrySnapOpening(da.handle, "door", da.cx, da.cy, da.radius, 2100.0, 0.0, "in_left");
            }
            foreach (var ob in openingBlockCandidates)
            {
                TrySnapOpening(ob.handle, ob.kind, ob.x, ob.y, ob.widthMm, ob.heightMm, ob.sillMm, ob.kind == "door" ? "in_left" : "fixed");
            }

            return new JObject
            {
                ["file_path"] = Path.GetFullPath(filePath),
                ["file_name"] = Path.GetFileName(filePath),
                ["file_sha256"] = fileSha256,
                ["units"] = unitsInfo,
                ["mark_texts"] = markTexts,
                ["file_size_bytes"] = fileSize,
                ["project_meta"] = projectMeta,
                ["layouts"] = layoutsArr,
                ["datums"] = new JObject
                {
                    ["x"] = xArr,
                    ["y"] = yArr
                },
                ["rooms"] = roomsArr,
                ["closed_contours"] = contoursArr,
                ["walls_raw"] = wallsRaw,
                ["walls"] = wallsOutArr,
                ["openings"] = openingsOutArr,
                ["block_inserts"] = new JObject
                {
                    ["total_count"] = totalBlockInserts,
                    ["unique_groups"] = blockItemsArr.Count,
                    ["items"] = blockItemsArr
                },
                ["tables"] = tablesArr,
                ["warnings"] = new JArray(warnings)
            };
        }
    }
}
