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

        private static double ComputeSignedAreaMm2(List<double[]> pts)
        {
            if (pts == null || pts.Count < 3) return 0.0;
            double sum = 0.0;
            int n = pts.Count;
            for (int i = 0; i < n; i++)
            {
                var a = pts[i];
                var b = pts[(i + 1) % n];
                sum += a[0] * b[1] - b[0] * a[1];
            }
            return 0.5 * sum;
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
                            double areaM2 = Math.Abs(ComputeSignedAreaMm2(pts)) / 1000000.0;
                            bool roomLike = IsRoomLayer(lyr);
                            if (roomLike || (areaM2 >= 0.5 && !IsWallLayer(lyr)))
                            {
                                var cappedPts = pts.Count <= 64 ? pts : pts.Take(64).ToList();
                                closedContours.Add(new ClosedContourItem
                                {
                                    Handle = hStr,
                                    Layer = lyr,
                                    MinX = minX,
                                    MinY = minY,
                                    MaxX = maxX,
                                    MaxY = maxY,
                                    AreaM2 = Math.Round(areaM2, 3),
                                    Vertices = cappedPts,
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
                            double areaM2 = Math.Abs(ComputeSignedAreaMm2(pts)) / 1000000.0;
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
                                    Vertices = pts.Count <= 64 ? pts : pts.Take(64).ToList(),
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
                                    Name = (rName ?? "").Trim(),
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

                foreach (var al in axisLines)
                {
                    if (al.IsVertical)
                    {
                        double dx = Math.Abs(al.Coord - b.X);
                        if (dx <= 120.0)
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
                        if (dy <= 120.0)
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
                else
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
                }
                else
                {
                    rObj["has_bounds_mm"] = false;
                }
                roomsArr.Add(rObj);
            }

            // Include unmatched room-like closed contours as unnamed closed rooms
            int unnamedIdx = 1;
            foreach (var c in closedContours)
            {
                if (!c.IsRoomLikeLayer || usedContourHandles.Contains(c.Handle)) continue;
                roomsArr.Add(new JObject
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
                });
                unnamedIdx++;
            }

            var contoursArr = new JArray();
            foreach (var c in closedContours)
            {
                var vArr = new JArray();
                foreach (var pt in c.Vertices)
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

            return new JObject
            {
                ["file_path"] = Path.GetFullPath(filePath),
                ["file_name"] = Path.GetFileName(filePath),
                ["file_sha256"] = fileSha256,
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
