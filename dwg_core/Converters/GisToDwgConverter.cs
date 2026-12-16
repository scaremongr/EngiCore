using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Converters
{
    /// <summary>
    /// Converts GeoJSON (FeatureCollection/Features) and Geodetic Survey CSV/TXT (N, X, Y, H, Code)
    /// into native GOST-layered DWG/DXF site plans / topobase drawings (op: "import_gis_to_dwg").
    /// Supports:
    /// - Automatic WGS84 (lon/lat) -> local tangent metric projection (meters or mm).
    /// - Geodetic coordinate axis convention (X = North -> CAD Y, Y = East -> CAD X).
    /// - Automatic local origin shift for large MSK coordinates to keep CAD precision & readability.
    /// - 1:500 geodetic coordinate cross grid + picket elevation annotations + code-based polyline routing.
    /// </summary>
    internal static class GisToDwgConverter
    {
        public static JObject ImportGisToDwg(JObject req)
        {
            string inputPath = (req.Value<string>("file_path") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            string format = (req.Value<string>("format") ?? "auto").Trim().ToLowerInvariant();
            double unitMultiplier = req.Value<double?>("unit_multiplier") ?? 1000.0; // meters -> mm by default (1.0 for meters)
            bool autoOriginShift = req.Value<bool?>("auto_origin_shift") ?? true;
            bool drawGrid = req.Value<bool?>("draw_grid") ?? true;
            double gridStepM = Math.Max(5.0, req.Value<double?>("grid_step_m") ?? 50.0);
            double scaleDenom = Math.Max(1.0, req.Value<double?>("scale_denominator") ?? 500.0);

            if (string.IsNullOrEmpty(inputPath) || !File.Exists(inputPath))
                throw new FileNotFoundException("Файл GeoJSON/CSV не найден.", inputPath);
            if (string.IsNullOrEmpty(outputPath))
                outputPath = Path.ChangeExtension(inputPath, ".dwg");

            if (format == "auto")
            {
                string ext = (Path.GetExtension(inputPath) ?? "").ToLowerInvariant();
                if (ext == ".geojson" || ext == ".json")
                    format = "geojson";
                else
                    format = "csv";
            }

            if (format == "geojson" || format == "json")
                return ImportGeoJson(inputPath, outputPath, req, unitMultiplier, autoOriginShift, drawGrid, gridStepM, scaleDenom);

            return ImportGeodeticCsv(inputPath, outputPath, req, unitMultiplier, autoOriginShift, drawGrid, gridStepM, scaleDenom);
        }

        private static JObject ImportGeoJson(
            string inputPath,
            string outputPath,
            JObject req,
            double unitMultiplier,
            bool autoOriginShift,
            bool drawGrid,
            double gridStepM,
            double scaleDenom)
        {
            string raw = File.ReadAllText(inputPath, Encoding.UTF8);
            var root = JObject.Parse(raw);

            string layerProp = (req.Value<string>("layer_property") ?? "layer").Trim();
            string labelProp = (req.Value<string>("label_property") ?? "name").Trim();

            var features = new List<JObject>();
            string rootType = (root.Value<string>("type") ?? "").Trim();
            if (rootType.Equals("FeatureCollection", StringComparison.OrdinalIgnoreCase) && root["features"] is JArray fArr)
                features.AddRange(fArr.OfType<JObject>());
            else if (rootType.Equals("Feature", StringComparison.OrdinalIgnoreCase))
                features.Add(root);
            else if (root["coordinates"] != null)
                features.Add(new JObject { ["type"] = "Feature", ["geometry"] = root, ["properties"] = new JObject() });

            // Scan all raw coordinates to detect WGS84 degrees vs projected meters & compute origin
            var allRawPts = new List<(double x, double y)>();
            foreach (var f in features)
                CollectGeoJsonCoords(f["geometry"] as JObject, allRawPts);

            if (allRawPts.Count == 0)
                throw new InvalidOperationException("В GeoJSON не найдено координат.");

            bool isWgs84 = allRawPts.All(p => Math.Abs(p.x) <= 180.0 && Math.Abs(p.y) <= 90.0);
            double refLon = allRawPts.Average(p => p.x);
            double refLat = allRawPts.Average(p => p.y);
            double metersPerDegLat = 111132.92;
            double metersPerDegLon = 111320.0 * Math.Cos(refLat * Math.PI / 180.0);

            double originX = 0, originY = 0;
            if (!isWgs84 && autoOriginShift)
            {
                double minX = allRawPts.Min(p => p.x);
                double minY = allRawPts.Min(p => p.y);
                if (Math.Abs(minX) > 10000 || Math.Abs(minY) > 10000)
                {
                    originX = Math.Floor(minX / gridStepM) * gridStepM;
                    originY = Math.Floor(minY / gridStepM) * gridStepM;
                }
            }

            XY Project(double rx, double ry)
            {
                if (isWgs84)
                {
                    double mx = (rx - refLon) * metersPerDegLon;
                    double my = (ry - refLat) * metersPerDegLat;
                    return new XY(mx * unitMultiplier, my * unitMultiplier);
                }
                return new XY((rx - originX) * unitMultiplier, (ry - originY) * unitMultiplier);
            }

            var doc = new CadDocument { Header = { Version = ACadVersion.AC1032 } };
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            GostStandards.EnsureStandardSpdsLayers(doc);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            double effScale = (unitMultiplier >= 500.0) ? scaleDenom : (scaleDenom * 0.001);
            double txtH = 2.5 * effScale;

            int pointsCnt = 0, linesCnt = 0, polysCnt = 0, labelsCnt = 0;
            var worldBounds = Box2D.Empty;
            var layerPalette = new short[] { 7, 1, 3, 5, 6, 4, 2, 30 };
            var layerColorIdx = new Dictionary<string, short>(StringComparer.OrdinalIgnoreCase);

            Layer ResolveFeatureLayer(JObject props)
            {
                string rawLyr = props?.Value<string>(layerProp)
                    ?? props?.Value<string>("category")
                    ?? props?.Value<string>("type")
                    ?? props?.Value<string>("highway")
                    ?? "ГП_Объекты";
                if (string.IsNullOrWhiteSpace(rawLyr)) rawLyr = "ГП_Объекты";
                string lyrName = rawLyr.StartsWith("ГП_") || rawLyr.StartsWith("ГИС_") ? rawLyr : ("ГП_" + rawLyr);
                var lyr = GostStandards.EnsureLayer(doc, lyrName);
                if (!layerColorIdx.ContainsKey(lyrName))
                {
                    short aci = layerPalette[layerColorIdx.Count % layerPalette.Length];
                    layerColorIdx[lyrName] = aci;
                    lyr.Color = new Color(aci);
                }
                return lyr;
            }

            void EmitGeometry(JObject geom, Layer lyr, string label)
            {
                if (geom == null) return;
                string gType = (geom.Value<string>("type") ?? "").Trim();
                var coords = geom["coordinates"];

                XY? labelPos = null;

                if (gType.Equals("Point", StringComparison.OrdinalIgnoreCase) && coords is JArray pa && pa.Count >= 2)
                {
                    var p = Project(pa[0].Value<double>(), pa[1].Value<double>());
                    worldBounds.Include(p);
                    AddSurveyCross(doc, lyr, p, 1.5 * effScale);
                    pointsCnt++;
                    labelPos = new XY(p.X + 2.0 * effScale, p.Y + 1.5 * effScale);
                }
                else if (gType.Equals("MultiPoint", StringComparison.OrdinalIgnoreCase) && coords is JArray mpa)
                {
                    foreach (var ptArr in mpa.OfType<JArray>())
                    {
                        if (ptArr.Count < 2) continue;
                        var p = Project(ptArr[0].Value<double>(), ptArr[1].Value<double>());
                        worldBounds.Include(p);
                        AddSurveyCross(doc, lyr, p, 1.5 * effScale);
                        pointsCnt++;
                        if (labelPos == null) labelPos = new XY(p.X + 2.0 * effScale, p.Y + 1.5 * effScale);
                    }
                }
                else if (gType.Equals("LineString", StringComparison.OrdinalIgnoreCase) && coords is JArray la)
                {
                    var pts = ReadRing(la, Project, ref worldBounds);
                    if (pts.Count >= 2)
                    {
                        var pl = new LwPolyline { IsClosed = false, Layer = lyr, ConstantWidth = 0.25 * effScale };
                        foreach (var pt in pts) pl.Vertices.Add(new LwPolyline.Vertex(pt));
                        doc.Entities.Add(pl);
                        linesCnt++;
                        labelPos = pts[pts.Count / 2];
                    }
                }
                else if (gType.Equals("MultiLineString", StringComparison.OrdinalIgnoreCase) && coords is JArray mla)
                {
                    foreach (var lineArr in mla.OfType<JArray>())
                    {
                        var pts = ReadRing(lineArr, Project, ref worldBounds);
                        if (pts.Count >= 2)
                        {
                            var pl = new LwPolyline { IsClosed = false, Layer = lyr, ConstantWidth = 0.25 * effScale };
                            foreach (var pt in pts) pl.Vertices.Add(new LwPolyline.Vertex(pt));
                            doc.Entities.Add(pl);
                            linesCnt++;
                            if (labelPos == null) labelPos = pts[pts.Count / 2];
                        }
                    }
                }
                else if (gType.Equals("Polygon", StringComparison.OrdinalIgnoreCase) && coords is JArray pga)
                {
                    var rings = ExtractPolygonRings(pga, Project, ref worldBounds);
                    if (rings.Count > 0)
                    {
                        foreach (var r in rings)
                        {
                            var pl = new LwPolyline { IsClosed = true, Layer = lyr, ConstantWidth = 0.35 * effScale };
                            foreach (var pt in r) pl.Vertices.Add(new LwPolyline.Vertex(pt));
                            doc.Entities.Add(pl);
                        }
                        polysCnt++;
                        var b = Box2D.Empty;
                        foreach (var pt in rings[0]) b.Include(pt);
                        labelPos = b.Center;
                    }
                }
                else if (gType.Equals("MultiPolygon", StringComparison.OrdinalIgnoreCase) && coords is JArray mpga)
                {
                    foreach (var polyArr in mpga.OfType<JArray>())
                    {
                        var rings = ExtractPolygonRings(polyArr, Project, ref worldBounds);
                        if (rings.Count > 0)
                        {
                            foreach (var r in rings)
                            {
                                var pl = new LwPolyline { IsClosed = true, Layer = lyr, ConstantWidth = 0.35 * effScale };
                                foreach (var pt in r) pl.Vertices.Add(new LwPolyline.Vertex(pt));
                                doc.Entities.Add(pl);
                            }
                            polysCnt++;
                            if (labelPos == null)
                            {
                                var b = Box2D.Empty;
                                foreach (var pt in rings[0]) b.Include(pt);
                                labelPos = b.Center;
                            }
                        }
                    }
                }
                else if (gType.Equals("GeometryCollection", StringComparison.OrdinalIgnoreCase) && geom["geometries"] is JArray gc)
                {
                    foreach (var subG in gc.OfType<JObject>())
                        EmitGeometry(subG, lyr, "");
                }

                if (!string.IsNullOrWhiteSpace(label) && labelPos.HasValue)
                {
                    var lblLyr = GostStandards.EnsureLayer(doc, "ГП_Подписи");
                    doc.Entities.Add(new TextEntity
                    {
                        Value = label,
                        InsertPoint = new XYZ(labelPos.Value.X, labelPos.Value.Y, 0),
                        AlignmentPoint = new XYZ(labelPos.Value.X, labelPos.Value.Y, 0),
                        Height = txtH,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = textStyle,
                        Layer = lblLyr
                    });
                    labelsCnt++;
                }
            }

            foreach (var f in features)
            {
                var props = f["properties"] as JObject;
                var lyr = ResolveFeatureLayer(props);
                string label = props?.Value<string>(labelProp) ?? props?.Value<string>("label") ?? props?.Value<string>("id") ?? "";
                EmitGeometry(f["geometry"] as JObject, lyr, label?.Trim());
            }

            if (drawGrid && worldBounds.IsValid)
                DrawGeodeticGrid(doc, textStyle, worldBounds, gridStepM * unitMultiplier, originX, originY, unitMultiplier, effScale, isWgs84);

            DwgHelpers.SaveDocument(doc, outputPath);

            return new JObject
            {
                ["saved"] = true,
                ["engine"] = "AiDwgCore GeoJSON -> DWG",
                ["source_format"] = "geojson",
                ["source_file"] = inputPath,
                ["output_path"] = outputPath,
                ["features_imported"] = features.Count,
                ["points_created"] = pointsCnt,
                ["polylines_created"] = linesCnt,
                ["polygons_created"] = polysCnt,
                ["labels_created"] = labelsCnt,
                ["wgs84_projected"] = isWgs84,
                ["reference_lon"] = isWgs84 ? Math.Round(refLon, 6) : 0,
                ["reference_lat"] = isWgs84 ? Math.Round(refLat, 6) : 0,
                ["origin_offset_x_m"] = Math.Round(originX, 3),
                ["origin_offset_y_m"] = Math.Round(originY, 3),
                ["unit_multiplier"] = unitMultiplier
            };
        }

        private static JObject ImportGeodeticCsv(
            string inputPath,
            string outputPath,
            JObject req,
            double unitMultiplier,
            bool autoOriginShift,
            bool drawGrid,
            double gridStepM,
            double scaleDenom)
        {
            bool geodeticSwap = req.Value<bool?>("geodetic_xy_swap") ?? true; // In Russian geodesy: X=North (CAD Y), Y=East (CAD X)
            bool connectByCode = req.Value<bool?>("connect_by_code") ?? true;

            var lines = File.ReadAllLines(inputPath, Encoding.UTF8)
                .Select(l => l.Trim())
                .Where(l => !string.IsNullOrWhiteSpace(l) && !l.StartsWith("#") && !l.StartsWith("//"))
                .ToList();

            if (lines.Count == 0)
                throw new InvalidOperationException("CSV/TXT файл с координатами пуст.");

            char sep = DetectDelimiter(lines[0]);
            var records = new List<(string num, double rawX, double rawY, double? z, string code)>();

            int startIdx = 0;
            var headerTokens = SplitLine(lines[0], sep);
            int idxN = -1, idxX = -1, idxY = -1, idxZ = -1, idxCode = -1;

            bool hasHeader = headerTokens.Any(t => !TryParseDouble(t, out _)) &&
                             (headerTokens.Any(t => t.Equals("X", StringComparison.OrdinalIgnoreCase) || t.Equals("North", StringComparison.OrdinalIgnoreCase) || t.Equals("Север", StringComparison.OrdinalIgnoreCase)) ||
                              headerTokens.Any(t => t.Equals("Y", StringComparison.OrdinalIgnoreCase) || t.Equals("East", StringComparison.OrdinalIgnoreCase) || t.Equals("Восток", StringComparison.OrdinalIgnoreCase)));

            if (hasHeader)
            {
                startIdx = 1;
                for (int c = 0; c < headerTokens.Length; c++)
                {
                    string h = headerTokens[c].Trim().ToUpperInvariant();
                    if (h == "N" || h == "ID" || h == "NAME" || h == "PT" || h == "ПК" || h == "НОМЕР" || h == "ТОЧКА") idxN = c;
                    else if (h == "X" || h == "NORTH" || h == "N_COORD" || h == "СЕВЕР") idxX = c;
                    else if (h == "Y" || h == "EAST" || h == "E_COORD" || h == "ВОСТОК") idxY = c;
                    else if (h == "Z" || h == "H" || h == "ELEV" || h == "ELEVATION" || h == "ОТМЕТКА") idxZ = c;
                    else if (h == "CODE" || h == "LAYER" || h == "КОД" || h == "СЛОЙ" || h == "ТИП") idxCode = c;
                }
            }

            for (int i = startIdx; i < lines.Count; i++)
            {
                var cols = SplitLine(lines[i], sep);
                if (cols.Length < 2) continue;

                string num = (i - startIdx + 1).ToString(CultureInfo.InvariantCulture);
                double x = 0, y = 0;
                double? z = null;
                string code = "ТОЧКИ";

                if (hasHeader && idxX >= 0 && idxY >= 0 && idxX < cols.Length && idxY < cols.Length)
                {
                    if (!TryParseDouble(cols[idxX], out x) || !TryParseDouble(cols[idxY], out y)) continue;
                    if (idxN >= 0 && idxN < cols.Length && !string.IsNullOrWhiteSpace(cols[idxN])) num = cols[idxN].Trim();
                    if (idxZ >= 0 && idxZ < cols.Length && TryParseDouble(cols[idxZ], out double zv)) z = zv;
                    if (idxCode >= 0 && idxCode < cols.Length && !string.IsNullOrWhiteSpace(cols[idxCode])) code = cols[idxCode].Trim();
                }
                else
                {
                    // Auto-detect positional formats: [N, X, Y, H, Code] or [X, Y, H]
                    if (cols.Length >= 4 && !TryParseDouble(cols[0], out _) && TryParseDouble(cols[1], out x) && TryParseDouble(cols[2], out y))
                    {
                        num = cols[0].Trim();
                        if (TryParseDouble(cols[3], out double zv)) z = zv;
                        if (cols.Length >= 5) code = cols[4].Trim();
                    }
                    else if (cols.Length >= 3 && TryParseDouble(cols[0], out double v0) && TryParseDouble(cols[1], out double v1) && TryParseDouble(cols[2], out double v2))
                    {
                        // Heuristic: if col 0 is small sequential integer (1,2,3...) and cols 1,2 are coords
                        if (cols.Length >= 4 && TryParseDouble(cols[3], out double v3) && Math.Abs(v0 - (i - startIdx + 1)) <= 2)
                        {
                            num = cols[0].Trim();
                            x = v1; y = v2; z = v3;
                            if (cols.Length >= 5) code = cols[4].Trim();
                        }
                        else
                        {
                            x = v0; y = v1; z = v2;
                            if (cols.Length >= 4) code = cols[3].Trim();
                        }
                    }
                    else if (TryParseDouble(cols[0], out x) && TryParseDouble(cols[1], out y))
                    {
                        if (cols.Length >= 3 && TryParseDouble(cols[2], out double zv)) z = zv;
                    }
                    else continue;
                }

                records.Add((num, x, y, z, string.IsNullOrWhiteSpace(code) ? "ТОЧКИ" : code));
            }

            if (records.Count == 0)
                throw new InvalidOperationException("Не удалось разобрать ни одной координатной точки в CSV/TXT.");

            // Map raw (X, Y) to CAD (cadX_m, cadY_m)
            var mappedMeters = records.Select(r => new
            {
                r.num,
                cadX = geodeticSwap ? r.rawY : r.rawX,
                cadY = geodeticSwap ? r.rawX : r.rawY,
                r.z,
                r.code
            }).ToList();

            double originX = 0, originY = 0;
            if (autoOriginShift)
            {
                double minX = mappedMeters.Min(m => m.cadX);
                double minY = mappedMeters.Min(m => m.cadY);
                if (Math.Abs(minX) > 10000 || Math.Abs(minY) > 10000)
                {
                    originX = Math.Floor(minX / gridStepM) * gridStepM;
                    originY = Math.Floor(minY / gridStepM) * gridStepM;
                }
            }

            var doc = new CadDocument { Header = { Version = ACadVersion.AC1032 } };
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            GostStandards.EnsureStandardSpdsLayers(doc);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            double effScale = (unitMultiplier >= 500.0) ? scaleDenom : (scaleDenom * 0.001);
            double txtH = 3.0 * effScale;

            var lyrPts = GostStandards.EnsureLayer(doc, "ГП_Пикеты");
            var lyrElev = GostStandards.EnsureLayer(doc, "ГП_Отметки");
            lyrPts.Color = new Color(1);
            lyrElev.Color = new Color(7);

            var worldBounds = Box2D.Empty;
            var byCode = new Dictionary<string, List<XY>>(StringComparer.OrdinalIgnoreCase);

            foreach (var m in mappedMeters)
            {
                var p = new XY((m.cadX - originX) * unitMultiplier, (m.cadY - originY) * unitMultiplier);
                worldBounds.Include(p);

                AddSurveyCross(doc, lyrPts, p, 1.3 * effScale);

                string label = m.z.HasValue
                    ? $"{m.num} ({m.z.Value.ToString("0.00", CultureInfo.InvariantCulture)})"
                    : m.num;
                doc.Entities.Add(new TextEntity
                {
                    Value = label,
                    InsertPoint = new XYZ(p.X + 1.8 * effScale, p.Y + 0.8 * effScale, 0),
                    AlignmentPoint = new XYZ(p.X + 1.8 * effScale, p.Y + 0.8 * effScale, 0),
                    Height = txtH,
                    WidthFactor = 0.85,
                    Style = textStyle,
                    Layer = lyrElev
                });

                if (connectByCode && !string.IsNullOrWhiteSpace(m.code) && !m.code.Equals("ТОЧКИ", StringComparison.OrdinalIgnoreCase))
                {
                    if (!byCode.TryGetValue(m.code, out var lst))
                    {
                        lst = new List<XY>();
                        byCode[m.code] = lst;
                    }
                    lst.Add(p);
                }
            }

            int routesCreated = 0;
            short[] codeColors = { 5, 3, 6, 4, 30, 2 };
            int cIdx = 0;
            foreach (var kv in byCode)
            {
                if (kv.Value.Count < 2) continue;
                var lyr = GostStandards.EnsureLayer(doc, "ГП_" + kv.Key);
                lyr.Color = new Color(codeColors[cIdx++ % codeColors.Length]);

                bool closeLoop = kv.Value.Count >= 4 &&
                                 GeometryMath2D.Distance(kv.Value[0], kv.Value[kv.Value.Count - 1]) < 0.5 * unitMultiplier;
                var pl = new LwPolyline
                {
                    IsClosed = closeLoop,
                    Layer = lyr,
                    ConstantWidth = 0.3 * effScale
                };
                int count = closeLoop ? kv.Value.Count - 1 : kv.Value.Count;
                for (int i = 0; i < count; i++)
                    pl.Vertices.Add(new LwPolyline.Vertex(kv.Value[i]));
                doc.Entities.Add(pl);
                routesCreated++;
            }

            if (drawGrid && worldBounds.IsValid)
                DrawGeodeticGrid(doc, textStyle, worldBounds, gridStepM * unitMultiplier, originX, originY, unitMultiplier, effScale, false);

            DwgHelpers.SaveDocument(doc, outputPath);

            return new JObject
            {
                ["saved"] = true,
                ["engine"] = "AiDwgCore Geodetic CSV -> DWG",
                ["source_format"] = "csv",
                ["source_file"] = inputPath,
                ["output_path"] = outputPath,
                ["points_imported"] = records.Count,
                ["routes_created"] = routesCreated,
                ["geodetic_xy_swap"] = geodeticSwap,
                ["origin_offset_cad_x_m"] = Math.Round(originX, 3),
                ["origin_offset_cad_y_m"] = Math.Round(originY, 3),
                ["unit_multiplier"] = unitMultiplier
            };
        }

        private static void AddSurveyCross(CadDocument doc, Layer lyr, XY pt, double r)
        {
            doc.Entities.Add(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = r * 0.45, Layer = lyr });
            doc.Entities.Add(new Line(new XYZ(pt.X - r, pt.Y, 0), new XYZ(pt.X + r, pt.Y, 0)) { Layer = lyr });
            doc.Entities.Add(new Line(new XYZ(pt.X, pt.Y - r, 0), new XYZ(pt.X, pt.Y + r, 0)) { Layer = lyr });
        }

        private static void DrawGeodeticGrid(
            CadDocument doc,
            TextStyle textStyle,
            Box2D bounds,
            double step,
            double originX,
            double originY,
            double unitMult,
            double effScale,
            bool isLocalProjected)
        {
            var gridLyr = GostStandards.EnsureLayer(doc, "ГП_Сетка_Координат");
            gridLyr.Color = new Color(8);
            gridLyr.LineWeight = LineWeightType.W13;

            double pad = Math.Max(step * 0.4, Math.Max(bounds.Width, bounds.Height) * 0.08);
            double x0 = Math.Floor((bounds.MinX - pad) / step) * step;
            double x1 = Math.Ceiling((bounds.MaxX + pad) / step) * step;
            double y0 = Math.Floor((bounds.MinY - pad) / step) * step;
            double y1 = Math.Ceiling((bounds.MaxY + pad) / step) * step;

            int nx = (int)Math.Round((x1 - x0) / step);
            int ny = (int)Math.Round((y1 - y0) / step);
            if (nx > 40 || ny > 40 || nx < 1 || ny < 1) return;

            double crossHalf = 2.5 * effScale;
            double lblH = 2.8 * effScale;

            for (double gx = x0; gx <= x1 + 1e-3; gx += step)
            {
                for (double gy = y0; gy <= y1 + 1e-3; gy += step)
                {
                    doc.Entities.Add(new Line(new XYZ(gx - crossHalf, gy, 0), new XYZ(gx + crossHalf, gy, 0)) { Layer = gridLyr });
                    doc.Entities.Add(new Line(new XYZ(gx, gy - crossHalf, 0), new XYZ(gx, gy + crossHalf, 0)) { Layer = gridLyr });
                }

                double realEastM = originX + gx / unitMult;
                doc.Entities.Add(new TextEntity
                {
                    Value = (isLocalProjected ? "E=" : "Y=") + Math.Round(realEastM, 1).ToString(CultureInfo.InvariantCulture),
                    InsertPoint = new XYZ(gx, y0 - 7.5 * effScale, 0),
                    AlignmentPoint = new XYZ(gx, y0 - 7.5 * effScale, 0),
                    Height = lblH,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    Style = textStyle,
                    Layer = gridLyr
                });
            }

            for (double gy = y0; gy <= y1 + 1e-3; gy += step)
            {
                double realNorthM = originY + gy / unitMult;
                doc.Entities.Add(new TextEntity
                {
                    Value = (isLocalProjected ? "N=" : "X=") + Math.Round(realNorthM, 1).ToString(CultureInfo.InvariantCulture),
                    InsertPoint = new XYZ(x0 - 6.0 * effScale, gy, 0),
                    AlignmentPoint = new XYZ(x0 - 6.0 * effScale, gy, 0),
                    Height = lblH,
                    HorizontalAlignment = TextHorizontalAlignment.Right,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = textStyle,
                    Layer = gridLyr
                });
            }
        }

        private static void CollectGeoJsonCoords(JObject geom, List<(double x, double y)> acc)
        {
            if (geom == null) return;
            if (geom["geometries"] is JArray gc)
            {
                foreach (var g in gc.OfType<JObject>()) CollectGeoJsonCoords(g, acc);
                return;
            }
            CollectNestedArrayCoords(geom["coordinates"] as JArray, acc);
        }

        private static void CollectNestedArrayCoords(JArray arr, List<(double x, double y)> acc)
        {
            if (arr == null || arr.Count == 0) return;
            if (arr[0].Type == JTokenType.Float || arr[0].Type == JTokenType.Integer)
            {
                if (arr.Count >= 2)
                    acc.Add((arr[0].Value<double>(), arr[1].Value<double>()));
                return;
            }
            foreach (var child in arr.OfType<JArray>())
                CollectNestedArrayCoords(child, acc);
        }

        private static List<List<XY>> ExtractPolygonRings(JArray pga, Func<double, double, XY> project, ref Box2D bounds)
        {
            var rings = new List<List<XY>>();
            if (pga == null || pga.Count == 0) return rings;
            // Handle both standard 3-level [[[x,y],...]] and flattened 2-level [[x,y],...]
            if (pga[0] is JArray first && first.Count > 0 && (first[0].Type == JTokenType.Float || first[0].Type == JTokenType.Integer))
            {
                var r = ReadRing(pga, project, ref bounds);
                if (r.Count >= 3) rings.Add(r);
                return rings;
            }
            foreach (var ringArr in pga.OfType<JArray>())
            {
                var r = ReadRing(ringArr, project, ref bounds);
                if (r.Count >= 3) rings.Add(r);
            }
            return rings;
        }

        private static List<XY> ReadRing(JArray arr, Func<double, double, XY> project, ref Box2D bounds)
        {
            var pts = new List<XY>();
            if (arr == null) return pts;
            foreach (var item in arr.OfType<JArray>())
            {
                if (item.Count < 2) continue;
                var p = project(item[0].Value<double>(), item[1].Value<double>());
                bounds.Include(p);
                pts.Add(p);
            }
            if (pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) < 1e-6)
                pts.RemoveAt(pts.Count - 1);
            return pts;
        }

        private static char DetectDelimiter(string line)
        {
            int sc = line.Count(c => c == ';');
            int cm = line.Count(c => c == ',');
            int tb = line.Count(c => c == '\t');
            if (tb >= sc && tb >= cm && tb > 0) return '\t';
            if (sc >= cm && sc > 0) return ';';
            if (cm > 0) return ',';
            return ' ';
        }

        private static string[] SplitLine(string line, char sep)
        {
            if (sep == ' ')
                return line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            return line.Split(sep).Select(s => s.Trim().Trim('"')).ToArray();
        }

        private static bool TryParseDouble(string s, out double val)
        {
            val = 0;
            if (string.IsNullOrWhiteSpace(s)) return false;
            return double.TryParse(s.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out val);
        }
    }
}
