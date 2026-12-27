using System;
using System.Collections.Generic;
using System.Globalization;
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
    /// Deterministic factory for all CAD primitives and compound GOST annotations.
    /// Accepts flexible coordinate formats ([x, y], [x, y, z], or {"x": x, "y": y}).
    /// </summary>
    internal static class PrimitiveBuilder
    {
        /// <summary>A required point: (0, 0) with a note when it is missing or unreadable.</summary>
        public static XY ParseXY(JToken tok)
        {
            var p = ParseXYZ(tok);
            return new XY(p.X, p.Y);
        }

        public static XY ParseXY(JToken tok, XY fallback)
        {
            var p = ParseXYZ(tok, new XYZ(fallback.X, fallback.Y, 0));
            return new XY(p.X, p.Y);
        }

        public static XYZ ParseXYZ(JToken tok)
        {
            if (tok == null || tok.Type == JTokenType.Null)
                BuildNotes.Missing("не задана точка");
            return ParseXYZ(tok, default);
        }

        public static XYZ ParseXYZ(JToken tok, XYZ fallback)
        {
            if (tok == null || tok.Type == JTokenType.Null)
                return fallback;

            var resolver = CoordinateAnchorResolver.Current;
            if (resolver != null && CoordinateAnchorResolver.TokenContainsSymbolicAnchor(tok))
            {
                if (resolver.TryResolvePoint(tok, out XYZ resolved, out _))
                    return resolved;
                BuildNotes.Missing($"привязка «{tok}» не найдена");
                return fallback;
            }

            if (tok is JArray arr && arr.Count >= 2)
                return new XYZ(ToDouble(arr[0]), ToDouble(arr[1]), arr.Count >= 3 ? ToDouble(arr[2]) : 0.0);

            if (tok is JObject obj)
            {
                var x = obj["x"] ?? obj["X"];
                var y = obj["y"] ?? obj["Y"];
                if (x == null || y == null) BuildNotes.Missing("у точки нет x или y");
                return new XYZ(ToDouble(x), ToDouble(y), ToDouble(obj["z"] ?? obj["Z"]));
            }

            BuildNotes.Unreadable(tok.ToString());
            return fallback;
        }

        /// <summary>The point of an object given as one field or as x, y of the object itself.</summary>
        private static XYZ PointOf(JObject spec, JToken tok)
        {
            if (tok == null && (spec["x"] != null || spec["y"] != null))
                tok = new JObject { ["x"] = spec["x"], ["y"] = spec["y"], ["z"] = spec["z"] };
            return ParseXYZ(tok);
        }

        private static double Required(JToken tok, string name)
        {
            if (tok == null || tok.Type == JTokenType.Null) BuildNotes.Missing($"не задано поле {name}");
            return ToDouble(tok);
        }

        public static List<XY> ParsePointList(JToken tok)
        {
            var list = new List<XY>();
            if (tok is JArray arr)
            {
                foreach (var item in arr)
                    list.Add(ParseXY(item));
            }
            return list;
        }

        public static double ToDouble(JToken tok, double fallback = 0.0)
        {
            if (tok == null || tok.Type == JTokenType.Null) return fallback;
            if (tok.Type == JTokenType.Float || tok.Type == JTokenType.Integer)
                return tok.Value<double>();
            string raw = tok.ToString().Trim();
            if (CoordinateAnchorResolver.IsSymbolicString(raw))
            {
                var resolver = CoordinateAnchorResolver.Current;
                if (resolver != null)
                {
                    double resolved;
                    string err;
                    if (resolver.TryResolveScalar(raw, '\0', out resolved, out err))
                        return resolved;
                    resolver.RecordUnresolved(raw, err);
                }
                BuildNotes.Missing($"привязка «{raw}» не найдена");
                return fallback;
            }
            string s = raw.Replace(',', '.');
            if (double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out double v) && !double.IsNaN(v) && !double.IsInfinity(v))
                return v;
            if (raw.Length > 0) BuildNotes.Unreadable(raw);
            return fallback;
        }

        public static void ApplyCommonTraits(CadDocument doc, Entity ent, JObject spec, string defaultLayerName = "0")
        {
            if (doc == null || ent == null) return;

            string layerName = spec?.Value<string>("layer");
            if (string.IsNullOrWhiteSpace(layerName))
                layerName = defaultLayerName;

            ent.Layer = GostStandards.EnsureLayer(doc, layerName);

            string ltName = spec?.Value<string>("linetype") ?? spec?.Value<string>("line_type");
            if (!string.IsNullOrWhiteSpace(ltName) && !ltName.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
            {
                var lt = GostStandards.ResolveLineType(doc, ltName);
                if (lt != null) ent.LineType = lt;
            }

            double? ltScale = spec?.Value<double?>("linetype_scale") ?? spec?.Value<double?>("lt_scale");
            if (ltScale.HasValue && ltScale.Value > 1e-4)
                ent.LineTypeScale = ltScale.Value;

            double? lwMm = spec?.Value<double?>("lineweight_mm") ?? spec?.Value<double?>("line_weight_mm");
            if (lwMm.HasValue && lwMm.Value > 0)
                ent.LineWeight = GostStandards.MillimetersToLineWeight(lwMm.Value);

            var colTok = spec?["color"] ?? spec?["color_index"];
            if (colTok != null && colTok.Type != JTokenType.Null)
            {
                if (colTok.Type == JTokenType.Integer)
                {
                    short idx = (short)Math.Max(1, Math.Min(255, colTok.Value<int>()));
                    ent.Color = new Color(idx);
                }
                else if (colTok is JArray rgb && rgb.Count >= 3)
                {
                    ent.Color = new Color(
                        (byte)Math.Max(0, Math.Min(255, rgb[0].Value<int>())),
                        (byte)Math.Max(0, Math.Min(255, rgb[1].Value<int>())),
                        (byte)Math.Max(0, Math.Min(255, rgb[2].Value<int>())));
                }
                else
                {
                    ent.Color = ParseNamedColor(colTok.ToString());
                }
            }
        }

        public static Color ParseNamedColor(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return Color.ByLayer;
            string s = raw.Trim().ToLowerInvariant();
            if (s == "bylayer") return Color.ByLayer;
            if (s == "byblock") return Color.ByBlock;
            if (s.StartsWith("#") && s.Length == 7 &&
                byte.TryParse(s.Substring(1, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte r) &&
                byte.TryParse(s.Substring(3, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte g) &&
                byte.TryParse(s.Substring(5, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte b))
            {
                return new Color(r, g, b);
            }
            switch (s)
            {
                case "red": case "красный": return new Color(1);
                case "yellow": case "желтый": case "жёлтый": return new Color(2);
                case "green": case "зеленый": case "зелёный": return new Color(3);
                case "cyan": case "голубой": return new Color(4);
                case "blue": case "синий": return new Color(5);
                case "magenta": case "пурпурный": return new Color(6);
                case "white": case "black": case "черный": case "чёрный": return new Color(7);
                case "gray": case "grey": case "серый": return new Color(8);
                case "lightgray": case "светло-серый": return new Color(9);
                default:
                    if (short.TryParse(s, out short idx) && idx >= 1 && idx <= 255)
                        return new Color(idx);
                    return Color.ByLayer;
            }
        }

        /// <summary>
        /// Builds one or more ACadSharp entities from a declarative JSON primitive object and adds them to targetBlock.
        /// Returns list of created entities (so caller can record handles and run layout checks).
        /// </summary>
        public static List<Entity> BuildAndAddPrimitive(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 100.0,
            List<string> warnings = null,
            DrawingStandardProfile profile = null)
        {
            if (doc == null || targetBlock == null || spec == null) return new List<Entity>();

            string kind = (spec.Value<string>("type") ?? "").Trim();
            int notesBefore = warnings?.Count ?? 0;
            List<Entity> created;
            List<string> bad;
            using (BuildNotes.CollectBadInput(out bad))
                created = BuildPrimitive(doc, targetBlock, spec, modelScale, warnings, profile);

            string problem = null;
            if (bad.Count > 0)
            {
                // Drawing with zeros instead of the missing numbers would be a wrong drawing.
                foreach (var e in created)
                {
                    targetBlock.Entities.Remove(e);
                    if (e is Dimension d && d.Block != null) doc.BlockRecords.Remove(d.Block.Name);
                }
                created = new List<Entity>();
                problem = string.Join("; ", bad);
            }
            else if (created.Count == 0 && kind.ToLowerInvariant() != "block_def" && (warnings == null || warnings.Count == notesBefore))
            {
                problem = "не хватает данных или размер равен нулю";
            }
            if (problem != null)
            {
                string note = $"{kind}: объект не построен, {problem}. Получены поля: {string.Join(", ", spec.Properties().Select(p => p.Name))}.";
                if (warnings != null) warnings.Add(note);
                else BuildNotes.Warn(note);
            }
            return created;
        }

        private static List<Entity> BuildPrimitive(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale,
            List<string> warnings,
            DrawingStandardProfile profile)
        {
            var created = new List<Entity>();
            DrawingStandardProfile effProfile = spec["standard_profile"] != null
                ? DrawingStandardProfile.ResolveFromToken(spec["standard_profile"])
                : profile;
            string type = (spec.Value<string>("type") ?? "").Trim().ToLowerInvariant();
            bool isPaper = targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase) ||
                           (doc.Layouts != null && doc.Layouts.Any(l => l.IsPaperSpace && l.AssociatedBlock == targetBlock));
            double rawScaleScalar = modelScale;
            var rawScaleTok = spec["scale"];
            if (rawScaleTok != null && rawScaleTok.Type != JTokenType.Array && rawScaleTok.Type != JTokenType.Object &&
                rawScaleTok.Type != JTokenType.Null)
            {
                rawScaleScalar = GostStandards.ParseScaleDenominator(rawScaleTok, 0.0);
                if (rawScaleScalar <= 0.0) { BuildNotes.Unreadable(rawScaleTok.ToString()); rawScaleScalar = modelScale; }
            }
            // textScale is the denominator of the scale, effScale the size of 1 mm of paper in drawing units.
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double textScale = isPaper ? 1.0 : Math.Max(0.1, rawScaleScalar);
            double dimScale = isPaper ? mmPerUnit : textScale;
            double effScale = isPaper ? 1.0 : textScale / mmPerUnit;

            void Emit(Entity e, string defaultLayer = "0")
            {
                if (e == null) return;
                if (e.Layer == null || e.Layer.Name == "0")
                    ApplyCommonTraits(doc, e, spec, defaultLayer);
                else
                    ApplyCommonTraits(doc, e, spec, e.Layer.Name);
                targetBlock.Entities.Add(e);
                CoordinateAnchorResolver.Current?.IndexEntity(e);
                created.Add(e);
            }

            switch (type)
            {
                case "line":
                {
                    XYZ p1, p2;
                    if (spec["points"] is JArray lp && lp.Count >= 2)
                    {
                        p1 = ParseXYZ(lp[0]);
                        p2 = ParseXYZ(lp[1]);
                    }
                    else if (spec["x1"] != null && spec["x2"] != null)
                    {
                        p1 = new XYZ(ToDouble(spec["x1"]), Required(spec["y1"], "y1"), 0);
                        p2 = new XYZ(ToDouble(spec["x2"]), Required(spec["y2"], "y2"), 0);
                    }
                    else
                    {
                        p1 = ParseXYZ(spec["start"] ?? spec["p1"] ?? spec["from"]);
                        p2 = ParseXYZ(spec["end"] ?? spec["p2"] ?? spec["to"]);
                    }
                    if (Math.Abs(p2.X - p1.X) < 1e-6 && Math.Abs(p2.Y - p1.Y) < 1e-6 && Math.Abs(p2.Z - p1.Z) < 1e-6)
                        warnings?.Add("line пропущена (нулевая длина): укажите p1/p2 или from/to с разными координатами.");
                    else
                        Emit(new Line(p1, p2));
                    break;
                }

                case "polyline":
                case "lwpolyline":
                case "polygon":
                {
                    var pl = BuildLwPolyline(spec, forceClosed: type == "polygon");
                    if (pl != null && pl.Vertices.Count >= 2)
                    {
                        Emit(pl);
                        string hatchMat = spec.Value<string>("hatch");
                        if (!string.IsNullOrWhiteSpace(hatchMat) && pl.IsClosed)
                        {
                            var h = BuildHatchFromPolyline(pl, hatchMat, spec.Value<double?>("hatch_scale") ?? effScale);
                            if (h != null) Emit(h, "АР_Штриховка");
                        }
                    }
                    else
                    {
                        warnings?.Add($"{type} пропущена: укажите массив points (минимум 2 точки [[x1,y1],[x2,y2],...]).");
                    }
                    break;
                }

                case "rect":
                case "rectangle":
                case "box":
                {
                    double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
                    bool parsed = false;

                    if (spec["bbox"] is JArray bb && bb.Count >= 4)
                    {
                        x1 = ToDouble(bb[0]); y1 = ToDouble(bb[1]);
                        x2 = ToDouble(bb[2]); y2 = ToDouble(bb[3]);
                        parsed = true;
                    }
                    else if (spec["x1"] != null && spec["x2"] != null)
                    {
                        x1 = ToDouble(spec["x1"]); y1 = ToDouble(spec["y1"]);
                        x2 = ToDouble(spec["x2"]); y2 = ToDouble(spec["y2"]);
                        parsed = true;
                    }
                    else
                    {
                        var cornerA = spec["p1"] ?? spec["from"] ?? spec["start"] ?? spec["min"] ?? spec["corner1"];
                        var cornerB = spec["p2"] ?? spec["to"] ?? spec["end"] ?? spec["max"] ?? spec["corner2"];
                        if (cornerA != null && cornerB != null)
                        {
                            var a = ParseXY(cornerA);
                            var b = ParseXY(cornerB);
                            x1 = a.X; y1 = a.Y;
                            x2 = b.X; y2 = b.Y;
                            parsed = true;
                        }
                    }

                    if (!parsed)
                    {
                        var origTok = spec["origin"] ?? spec["pos"] ?? spec["position"] ?? spec["point"] ?? spec["min"] ?? spec["p1"] ?? spec["from"];
                        var o = PointOf(spec, origTok);
                        double x = o.X, y = o.Y;
                        double w = ToDouble(spec["width"] ?? spec["w"]);
                        double h = ToDouble(spec["height"] ?? spec["h"]);
                        if (spec["size"] is JArray szArr && szArr.Count >= 2)
                        {
                            w = ToDouble(szArr[0]);
                            h = ToDouble(szArr[1]);
                        }
                        x1 = x; y1 = y;
                        x2 = x + w; y2 = y + h;
                    }

                    double minX = Math.Min(x1, x2), maxX = Math.Max(x1, x2);
                    double minY = Math.Min(y1, y2), maxY = Math.Max(y1, y2);
                    if (maxX - minX <= 1e-6 || maxY - minY <= 1e-6)
                    {
                        warnings?.Add("rect пропущен (нулевая ширина или высота): укажите p1/p2, from/to, bbox:[x1,y1,x2,y2] или pos:[x,y]+width/height.");
                        break;
                    }

                    var pl = new LwPolyline
                    {
                        IsClosed = true,
                        ConstantWidth = ToDouble(spec["line_width"] ?? spec["constant_width"], 0.0)
                    };
                    double cr = ToDouble(spec["fillet"] ?? spec["corner_radius"] ?? spec["radius"], 0.0);
                    double side = Math.Min(maxX - minX, maxY - minY);
                    if (cr < 0 || cr > side * 0.5 + 1e-9)
                    {
                        warnings?.Add($"rect: радиус скругления {cr:0.###} не помещается в прямоугольник, наибольший {side * 0.5:0.###}. Объект не построен.");
                        break;
                    }
                    double ang = GeometryMath2D.DegToRad(ToDouble(spec["rotation_deg"] ?? spec["angle_deg"] ?? spec["rotation"], 0.0));
                    double ca = Math.Cos(ang), sa = Math.Sin(ang);
                    void Corner(double x, double y, double inX, double inY, double outX, double outY)
                    {
                        // Rotation is about the first corner, as in the RECTANGLE command.
                        void Add(double vx, double vy, double bulge) => pl.Vertices.Add(new LwPolyline.Vertex(new XY(
                            minX + (vx - minX) * ca - (vy - minY) * sa, minY + (vx - minX) * sa + (vy - minY) * ca)) { Bulge = bulge });
                        if (cr < 1e-9) { Add(x, y, 0); return; }
                        Add(x - inX * cr, y - inY * cr, Math.Tan(Math.PI / 8));
                        Add(x + outX * cr, y + outY * cr, 0);
                    }
                    Corner(minX, minY, 0, -1, 1, 0);
                    Corner(maxX, minY, 1, 0, 0, 1);
                    Corner(maxX, maxY, 0, 1, -1, 0);
                    Corner(minX, maxY, -1, 0, 0, -1);
                    Emit(pl);

                    string hatchMat = spec.Value<string>("hatch");
                    if (!string.IsNullOrWhiteSpace(hatchMat))
                    {
                        var hatch = BuildHatchFromPolyline(pl, hatchMat, spec.Value<double?>("hatch_scale") ?? effScale);
                        if (hatch != null) Emit(hatch, "АР_Штриховка");
                    }
                    break;
                }

                case "circle":
                {
                    var c = PointOf(spec, spec["center"] ?? spec["pos"] ?? spec["point"]);
                    double r = spec["diameter"] != null
                        ? ToDouble(spec["diameter"]) * 0.5
                        : Required(spec["radius"] ?? spec["r"], "radius");
                    if (r > 1e-6)
                    {
                        var cir = new Circle { Center = c, Radius = r };
                        Emit(cir);
                        string hatchMat = spec.Value<string>("hatch");
                        if (!string.IsNullOrWhiteSpace(hatchMat))
                        {
                            var h = BuildHatchFromRings(CircleRing(c.X, c.Y, r), null, hatchMat, spec.Value<double?>("hatch_scale") ?? effScale);
                            if (h != null) Emit(h, "АР_Штриховка");
                        }
                    }
                    else
                    {
                        warnings?.Add("circle пропущен (radius <= 0).");
                    }
                    break;
                }

                case "arc":
                {
                    var c = PointOf(spec, spec["center"] ?? spec["pos"]);
                    double r = Required(spec["radius"] ?? spec["r"], "radius");
                    double a0 = GeometryMath2D.DegToRad(ToDouble(spec["start_angle_deg"] ?? spec["start_angle"], 0.0));
                    double a1 = GeometryMath2D.DegToRad(ToDouble(spec["end_angle_deg"] ?? spec["end_angle"], 90.0));
                    if (r > 1e-6)
                        Emit(new Arc { Center = c, Radius = r, StartAngle = a0, EndAngle = a1 });
                    break;
                }

                case "ellipse":
                {
                    var c = PointOf(spec, spec["center"] ?? spec["pos"]);
                    XYZ majorEnd;
                    double ratio;
                    double shift = 0;
                    if (spec["major_axis"] != null)
                    {
                        majorEnd = ParseXYZ(spec["major_axis"]);
                        ratio = Math.Max(1e-6, Math.Min(1.0, ToDouble(spec["radius_ratio"] ?? spec["ratio"], 0.5)));
                    }
                    else
                    {
                        double rx = Required(spec["rx"] ?? spec["major_radius"], "rx");
                        double ry = Required(spec["ry"] ?? spec["minor_radius"], "ry");
                        if (rx <= 0 || ry <= 0) { warnings?.Add("ellipse не построен: rx и ry должны быть больше нуля."); break; }
                        double rot = GeometryMath2D.DegToRad(ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0));
                        if (ry > rx)
                        {
                            double tmp = rx; rx = ry; ry = tmp;
                            rot += Math.PI * 0.5;
                            shift = -Math.PI * 0.5; // the angles are counted from the side of rx
                        }
                        majorEnd = new XYZ(rx * Math.Cos(rot), rx * Math.Sin(rot), 0);
                        ratio = Math.Min(1.0, ry / rx);
                    }

                    double t0 = GeometryMath2D.DegToRad(ToDouble(spec["start_angle_deg"], 0.0));
                    double t1 = GeometryMath2D.DegToRad(ToDouble(spec["end_angle_deg"], 360.0));
                    bool full = Math.Abs(t1 - t0 - 2.0 * Math.PI) < 1e-4;
                    Emit(new Ellipse
                    {
                        Center = c,
                        MajorAxisEndPoint = majorEnd,
                        RadiusRatio = ratio,
                        StartParameter = full ? 0.0 : t0 + shift,
                        EndParameter = full ? 2.0 * Math.PI : t1 + shift
                    });
                    break;
                }

                case "spline":
                {
                    var spl = BuildSpline(spec);
                    if (spl != null) Emit(spl);
                    break;
                }

                case "hatch":
                {
                    var h = BuildHatch(spec, effScale);
                    if (h != null) Emit(h, "АР_Штриховка");
                    break;
                }

                case "text":
                {
                    var te = BuildTextEntity(doc, spec, textScale, isPaper);
                    if (te != null) Emit(te, "СПДС_Текст");
                    break;
                }

                case "mtext":
                {
                    var mt = BuildMTextEntity(doc, spec, textScale, isPaper);
                    if (mt != null) Emit(mt, "СПДС_Текст");
                    break;
                }

                case "dimension":
                case "dim":
                case "dim_linear":
                case "dim_aligned":
                {
                    var dim = BuildDimension(doc, spec, dimScale);
                    if (dim != null) Emit(dim, "СПДС_Размеры");
                    break;
                }

                case "dim_chain":
                case "dimension_chain":
                {
                    foreach (var d in BuildDimensionChain(doc, spec, dimScale))
                        Emit(d, "СПДС_Размеры");
                    break;
                }

                case "dim_baseline":
                {
                    foreach (var d in BuildDimensionBaseline(doc, spec, dimScale))
                        Emit(d, "СПДС_Размеры");
                    break;
                }

                case "leader":
                case "mleader":
                {
                    foreach (var le in BuildGostLeader(doc, spec, effScale))
                        Emit(le, "СПДС_Выноски");
                    break;
                }

                case "table":
                case "gost_table":
                {
                    var tbl = Macros.GostTableGenerator.BuildTable(doc, spec, effScale);
                    if (tbl != null) Emit(tbl, "СПДС_Таблицы");
                    break;
                }

                case "block_def":
                {
                    BuildCustomBlockDefinition(doc, spec, modelScale, warnings);
                    break;
                }

                case "insert":
                case "block":
                case "symbol":
                {
                    var ins = BuildInsert(doc, spec, effScale, warnings, effProfile);
                    if (ins != null) Emit(ins);
                    break;
                }

                case "parametric_symbol":
                {
                    string role = (spec.Value<string>("role") ?? spec.Value<string>("symbol") ?? spec.Value<string>("block") ?? "").Trim();
                    if (string.IsNullOrEmpty(role))
                    {
                        warnings?.Add("parametric_symbol пропущен: укажите role или symbol.");
                        break;
                    }
                    var origin = ParseXY(spec["pos"] ?? spec["position"] ?? spec["point"]);
                    double pScale = spec["scale"] != null ? ToDouble(spec["scale"], effScale) : effScale;
                    double pSx = spec["x_scale"] != null ? ToDouble(spec["x_scale"], 0.0) : 0.0;
                    double pSy = spec["y_scale"] != null ? ToDouble(spec["y_scale"], 0.0) : 0.0;
                    double pRot = ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0);
                    string pLayer = spec.Value<string>("layer");
                    Dictionary<string, string> pAttrs = null;
                    if (spec["attributes"] is JObject pAttrObj)
                    {
                        pAttrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                        foreach (var prop in pAttrObj.Properties())
                            pAttrs[prop.Name] = prop.Value?.ToString() ?? "";
                    }
                    if (GostSymbols.EnsureProfileSymbolBlock(doc, role, effProfile) != null)
                    {
                        var ins = ParametricSymbolEngine.CreateStandardSymbol(
                            doc, targetBlock, role, effProfile, origin, pScale, pSx, pSy, pRot, pLayer, pAttrs);
                        if (ins != null) created.Add(ins);
                    }
                    else
                    {
                        double pw = ToDouble(spec["width"], 0.0);
                        double ph = ToDouble(spec["height"], 0.0);
                        double pf = ToDouble(spec["flange"], 0.0);
                        if (pw > 1e-4 && ph > 1e-4)
                        {
                            var inst = ParametricSymbolEngine.CreateEquipmentUnit(doc, targetBlock, role, origin, pw, ph, pf, pScale);
                            if (inst?.BlockInsert != null) created.Add(inst.BlockInsert);
                            if (inst?.WidthDimension != null) created.Add(inst.WidthDimension);
                            if (inst?.HeightDimension != null) created.Add(inst.HeightDimension);
                        }
                        else
                        {
                            warnings?.Add($"Неизвестный параметрический символ '{role}' без габаритов width/height.");
                        }
                    }
                    break;
                }

                case "revision_cloud":
                case "revcloud":
                {
                    foreach (var rc in BuildRevisionCloud(doc, spec, effScale))
                        Emit(rc, "СПДС_Изменения");
                    break;
                }

                case "wipeout":
                {
                    var wo = BuildWipeout(doc, spec);
                    if (wo != null) Emit(wo);
                    break;
                }

                case "elevation_mark":
                case "level_mark":
                {
                    var pos = ParseXYZ(spec["pos"] ?? spec["point"]);
                    string val = (spec.Value<string>("value") ?? spec.Value<string>("level") ?? spec.Value<string>("text") ?? "+0,000").Trim();
                    var blk = GostSymbols.EnsureProfileSymbolBlock(doc, "LEVEL_MARK", effProfile);
                    if (blk != null)
                    {
                        var lyr = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "СПДС_Отметки", 7, 0.25);
                        var ins = GostSymbols.CreateBlockInsert(blk, pos, lyr, effScale, effScale, 0.0,
                            new Dictionary<string, string> { ["LEVEL"] = val });
                        Emit(ins, "СПДС_Отметки");
                    }
                    break;
                }

                case "section_mark":
                case "section_cut":
                {
                    // GOST 2.305 / SPDS section cut line with thick end strokes, direction arrows, and labels (e.g. "1" — "1")
                    var p1 = ParseXY(spec["p1"] ?? spec["from"] ?? spec["start"]);
                    var p2 = ParseXY(spec["p2"] ?? spec["to"] ?? spec["end"]);
                    string lbl = (spec.Value<string>("label") ?? spec.Value<string>("name") ?? "1").Trim();
                    double dx = p2.X - p1.X, dy = p2.Y - p1.Y;
                    double len = Math.Sqrt(dx * dx + dy * dy);
                    if (len < 1e-3) { warnings?.Add("section_mark пропущен (p1 == p2)."); break; }
                    double ux = dx / len, uy = dy / len;
                    double dirSign = (spec.Value<string>("view_dir") ?? "+").Trim() == "-" ? -1.0 : 1.0;
                    double nx = -uy * dirSign, ny = ux * dirSign;

                    double strokeLen = 10.0 * effScale;
                    double arrowLen = 7.0 * effScale;
                    var ts = GostStandards.EnsureGostTextStyle(doc);

                    // Two thick end cut strokes (ГОСТ 2.303: 1.5*S = 0.70 mm)
                    var s1 = new Line(new XYZ(p1.X, p1.Y, 0), new XYZ(p1.X + ux * strokeLen, p1.Y + uy * strokeLen, 0))
                    { LineWeight = GostStandards.MillimetersToLineWeight(0.70) };
                    var s2 = new Line(new XYZ(p2.X, p2.Y, 0), new XYZ(p2.X - ux * strokeLen, p2.Y - uy * strokeLen, 0))
                    { LineWeight = GostStandards.MillimetersToLineWeight(0.70) };
                    Emit(s1, "СПДС_Оси"); Emit(s2, "СПДС_Оси");

                    // Sight direction stems, GOST 2.305 filled arrowheads & labels at both ends
                    foreach (var (ep, signU) in new[] { (p1, 1.0), (p2, -1.0) })
                    {
                        var basePt = new XY(ep.X + ux * signU * (strokeLen * 0.35), ep.Y + uy * signU * (strokeLen * 0.35));
                        var tailPt = new XY(basePt.X - nx * arrowLen, basePt.Y - ny * arrowLen);
                        Emit(new Line(new XYZ(tailPt.X, tailPt.Y, 0), new XYZ(basePt.X, basePt.Y, 0)), "СПДС_Оси");
                        // Filled triangular sight-direction arrowhead at basePt pointing toward (nx, ny)
                        double ahLen = 3.2 * effScale;
                        double ahHalfW = 0.85 * effScale;
                        var ahBase = new XY(basePt.X - nx * ahLen, basePt.Y - ny * ahLen);
                        Emit(new Solid
                        {
                            FirstCorner = new XYZ(basePt.X, basePt.Y, 0),
                            SecondCorner = new XYZ(ahBase.X + ux * ahHalfW, ahBase.Y + uy * ahHalfW, 0),
                            ThirdCorner = new XYZ(ahBase.X - ux * ahHalfW, ahBase.Y - uy * ahHalfW, 0),
                            FourthCorner = new XYZ(ahBase.X - ux * ahHalfW, ahBase.Y - uy * ahHalfW, 0)
                        }, "СПДС_Оси");
                        var lblPt = new XY(tailPt.X - nx * (2.5 * effScale), tailPt.Y - ny * (2.5 * effScale));
                        Emit(new TextEntity(lbl)
                        {
                            InsertPoint = new XYZ(lblPt.X, lblPt.Y, 0),
                            AlignmentPoint = new XYZ(lblPt.X, lblPt.Y, 0),
                            Height = 4.5 * effScale,
                            WidthFactor = 0.85,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = ts
                        }, "СПДС_Текст");
                    }
                    break;
                }

                case "node_callout":
                case "detail_callout":
                {
                    // GOST 21.101 detail bubble (dashed/thin circle + leader to shelf with label "А" and optional sheet ref)
                    var c = ParseXY(spec["center"] ?? spec["pos"]);
                    double r = ToDouble(spec["radius"] ?? spec["r"], 8.0 * effScale);
                    string lbl = (spec.Value<string>("label") ?? "А").Trim();
                    string sheetRef = (spec.Value<string>("sheet") ?? "").Trim();
                    double shelfDirX = ToDouble(spec["dir_x"], 1.0) >= 0 ? 1.0 : -1.0;
                    var shelfStart = new XY(c.X + shelfDirX * r * 1.35, c.Y + r * 1.15);
                    double shelfW = 14.0 * effScale;
                    var shelfEnd = new XY(shelfStart.X + shelfDirX * shelfW, shelfStart.Y);
                    var ringPt = new XY(c.X + shelfDirX * r * 0.707, c.Y + r * 0.707);

                    Emit(new Circle { Center = new XYZ(c.X, c.Y, 0), Radius = r, LineWeight = GostStandards.MillimetersToLineWeight(0.20) }, "СПДС_Выноски");
                    Emit(new Line(new XYZ(ringPt.X, ringPt.Y, 0), new XYZ(shelfStart.X, shelfStart.Y, 0)), "СПДС_Выноски");
                    Emit(new Line(new XYZ(shelfStart.X, shelfStart.Y, 0), new XYZ(shelfEnd.X, shelfEnd.Y, 0)), "СПДС_Выноски");

                    var ts = GostStandards.EnsureGostTextStyle(doc);
                    double midX = (shelfStart.X + shelfEnd.X) * 0.5;
                    Emit(new TextEntity(lbl)
                    {
                        InsertPoint = new XYZ(midX, shelfStart.Y + 1.0 * effScale, 0),
                        AlignmentPoint = new XYZ(midX, shelfStart.Y + 1.0 * effScale, 0),
                        Height = 4.0 * effScale, WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom, Style = ts
                    }, "СПДС_Выноски");
                    if (!string.IsNullOrEmpty(sheetRef))
                    {
                        Emit(new TextEntity($"л. {sheetRef}")
                        {
                            InsertPoint = new XYZ(midX, shelfStart.Y - 1.0 * effScale, 0),
                            AlignmentPoint = new XYZ(midX, shelfStart.Y - 1.0 * effScale, 0),
                            Height = 2.5 * effScale, WidthFactor = 0.85,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Top, Style = ts
                        }, "СПДС_Выноски");
                    }
                    break;
                }

                case "centerline":
                {
                    var p1 = ParseXYZ(spec["p1"] ?? spec["from"] ?? spec["start"]);
                    var p2 = ParseXYZ(spec["p2"] ?? spec["to"] ?? spec["end"]);
                    var ln = new Line(p1, p2)
                    {
                        LineType = GostStandards.ResolveLineType(doc, "DASHDOT"),
                        LineWeight = GostStandards.MillimetersToLineWeight(0.18)
                    };
                    Emit(ln, "СПДС_Оси");
                    break;
                }

                case "break_line":
                {
                    // GOST 2.303 zigzag cut/break line between p1 and p2
                    var p1 = ParseXY(spec["p1"] ?? spec["from"] ?? spec["start"]);
                    var p2 = ParseXY(spec["p2"] ?? spec["to"] ?? spec["end"]);
                    double dx = p2.X - p1.X, dy = p2.Y - p1.Y;
                    double len = Math.Sqrt(dx * dx + dy * dy);
                    if (len < 1e-3) break;
                    double ux = dx / len, uy = dy / len;
                    double nx = -uy, ny = ux;
                    double zigW = Math.Min(len * 0.12, 3.0 * effScale);
                    double zigH = Math.Min(len * 0.14, 3.5 * effScale);
                    var mid = new XY((p1.X + p2.X) * 0.5, (p1.Y + p2.Y) * 0.5);
                    var pl = new LwPolyline { IsClosed = false, LineWeight = GostStandards.MillimetersToLineWeight(0.18) };
                    pl.Vertices.Add(new LwPolyline.Vertex(p1));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(mid.X - ux * zigW, mid.Y - uy * zigW)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(mid.X - ux * zigW * 0.35 + nx * zigH, mid.Y - uy * zigW * 0.35 + ny * zigH)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(mid.X + ux * zigW * 0.35 - nx * zigH, mid.Y + uy * zigW * 0.35 - ny * zigH)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(mid.X + ux * zigW, mid.Y + uy * zigW)));
                    pl.Vertices.Add(new LwPolyline.Vertex(p2));
                    Emit(pl, "СПДС_Тонкие");
                    break;
                }

                default:
                {
                    if (!ProceduralGeometry.TryBuildProceduralEntity(doc, targetBlock, spec, type, effScale, modelScale, warnings, created))
                    {
                        warnings?.Add($"Неизвестный тип примитива '{type}'. Поддерживаются: line, polyline, rect, circle, arc, ellipse, spline, hatch, text, mtext, dimension, dim_chain, mleader, table, insert, revision_cloud, wipeout, offset_polyline, fillet_polyline, chamfer_polyline, bezier, parabola, truss_lattice, slope_hachures, station_ticks, linear_array, grid_array, polar_array, mirror_group.");
                    }
                    break;
                }
            }

            return created;
        }

        public static LwPolyline BuildLwPolyline(JObject spec, bool forceClosed = false)
        {
            var ptsArr = spec["points"] as JArray ?? spec["vertices"] as JArray ?? spec["pts"] as JArray;
            if (ptsArr == null || ptsArr.Count < 2) return null;

            var pl = new LwPolyline
            {
                IsClosed = forceClosed || (spec.Value<bool?>("closed") ?? spec.Value<bool?>("is_closed") ?? false),
                ConstantWidth = ToDouble(spec["width"] ?? spec["constant_width"], 0.0)
            };

            // [x, y, b] is a bulge, but [x, y, z] of a 3D point has the same form. A bulge above 10 is a 337 degree arc.
            var third = ptsArr.Select(t => t is JArray a && a.Count >= 3 ? ToDouble(a[2]) : 0.0).ToList();
            bool sameThird = third.All(v => Math.Abs(v - third[0]) < 1e-9);
            if (third.Any(v => Math.Abs(v) > 10) || (sameThird && third.Count >= 3 && Math.Abs(third[0]) > 1))
            {
                if (!sameThird)
                {
                    BuildNotes.Missing("точки лежат на разной высоте, плоская полилиния так не строится; дуги задавайте как {x, y, bulge}");
                    return null;
                }
                pl.Elevation = third[0];
                third = third.Select(_ => 0.0).ToList();
            }

            foreach (var tok in ptsArr)
            {
                if (tok is JObject vo)
                {
                    var v = new LwPolyline.Vertex(ParseXY(vo))
                    {
                        Bulge = ToDouble(vo["bulge"], 0.0),
                        StartWidth = ToDouble(vo["start_width"] ?? vo["w1"], 0.0),
                        EndWidth = ToDouble(vo["end_width"] ?? vo["w2"], 0.0)
                    };
                    pl.Vertices.Add(v);
                }
                else if (tok is JArray va && va.Count >= 2)
                {
                    var v = new LwPolyline.Vertex(ParseXY(new JArray(va[0], va[1])));
                    if (va.Count >= 3) v.Bulge = third[pl.Vertices.Count];
                    pl.Vertices.Add(v);
                }
                else if (tok != null && tok.Type == JTokenType.String && CoordinateAnchorResolver.IsSymbolicString(tok.Value<string>()))
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(ParseXY(tok)));
                }
            }

            return pl;
        }

        public static Spline BuildSpline(JObject spec)
        {
            int degree = Math.Max(1, Math.Min(5, spec.Value<int?>("degree") ?? 3));
            bool closed = spec.Value<bool?>("closed") ?? false;
            var fitPts = ParsePointList(spec["fit_points"]);
            var ctrlPts = ParsePointList(spec["control_points"] ?? spec["points"]);

            var spl = new Spline { Degree = degree, IsClosed = closed };

            if (fitPts.Count >= 2 && ctrlPts.Count == 0)
            {
                if (closed && GeometryMath2D.Distance(fitPts[0], fitPts[fitPts.Count - 1]) > 1e-9) fitPts.Add(fitPts[0]);
                foreach (var p in fitPts)
                    spl.FitPoints.Add(new XYZ(p.X, p.Y, 0));
                try { spl.UpdateFromFitPoints(50); }
                catch { }

                if (spl.ControlPoints.Count < 2)
                {
                    foreach (var p in fitPts)
                        spl.ControlPoints.Add(new XYZ(p.X, p.Y, 0));
                    PopulateClampedKnots(spl);
                }
                return spl;
            }

            if (ctrlPts.Count >= 2)
            {
                foreach (var p in ctrlPts)
                    spl.ControlPoints.Add(new XYZ(p.X, p.Y, 0));
                spl.Degree = Math.Min(degree, spl.ControlPoints.Count - 1);
                if (closed && ctrlPts.Count >= 3)
                {
                    // Periodic: the first control points are repeated and the knots are uniform, so the ends meet smoothly.
                    for (int i = 0; i < spl.Degree; i++) spl.ControlPoints.Add(spl.ControlPoints[i]);
                    for (int i = 0; i <= spl.ControlPoints.Count + spl.Degree; i++) spl.Knots.Add(i);
                    return spl;
                }
                PopulateClampedKnots(spl);
                return spl;
            }

            return null;
        }

        private static void PopulateClampedKnots(Spline spl)
        {
            int n = spl.ControlPoints.Count;
            int p = Math.Max(1, Math.Min(spl.Degree, n - 1));
            spl.Degree = p;
            spl.Knots.Clear();
            int m = n + p + 1;
            int internalSpan = Math.Max(1, n - p);
            for (int i = 0; i < m; i++)
            {
                if (i <= p) spl.Knots.Add(0.0);
                else if (i >= n) spl.Knots.Add(1.0);
                else spl.Knots.Add((double)(i - p) / internalSpan);
            }
        }

        public static Hatch BuildHatch(JObject spec, double effScale)
        {
            string patternName = spec.Value<string>("pattern") ?? spec.Value<string>("material") ?? "ANSI31";
            double? explicitStep = spec.Value<double?>("step") ?? spec.Value<double?>("spacing");
            double? explicitScale = spec.Value<double?>("scale") ?? spec.Value<double?>("pattern_scale");
            double angleRad = GeometryMath2D.DegToRad(ToDouble(spec["angle_deg"], 0.0));

            var outer = ParsePointList(spec["points"] ?? spec["boundary"] ?? spec["vertices"]);
            if (outer.Count == 0 && spec["bbox"] is JArray bb && bb.Count >= 4)
            {
                double x1 = ToDouble(bb[0]), y1 = ToDouble(bb[1]), x2 = ToDouble(bb[2]), y2 = ToDouble(bb[3]);
                outer.AddRange(new[] { new XY(x1, y1), new XY(x2, y1), new XY(x2, y2), new XY(x1, y2) });
            }
            if (outer.Count < 3) return null;

            double patScale;
            if (explicitStep.HasValue && explicitStep.Value > 1e-4)
            {
                // Base GOST pattern step is 2.8 units -> PatternScale = desiredWorldStep / 2.8
                patScale = explicitStep.Value / 2.8;
            }
            else if (explicitScale.HasValue && explicitScale.Value > 1e-5)
            {
                patScale = explicitScale.Value;
            }
            else
            {
                // Auto-guard for meter-unit drawings: if default mm-scale (e.g. effScale=100) makes
                // pattern step larger than 25% of polygon diagonal, auto-fit to ~16 crisp lines across diagonal!
                var ob = Box2D.Empty;
                foreach (var p in outer) ob.Include(p);
                double diag = ob.IsValid ? Math.Sqrt(ob.Width * ob.Width + ob.Height * ob.Height) : 0.0;
                patScale = effScale;
                if (diag > 1e-4 && patScale * 2.8 > diag * 0.25)
                {
                    patScale = Math.Max(0.001, diag / (16.0 * 2.8));
                }
            }

            List<List<XY>> holes = null;
            if (spec["holes"] is JArray hArr)
            {
                holes = new List<List<XY>>();
                foreach (var ht in hArr)
                {
                    var ring = ParsePointList(ht);
                    if (ring.Count >= 3) holes.Add(ring);
                }
            }

            var hatch = BuildHatchFromRings(outer, holes, patternName, patScale, ToDouble(spec["angle_deg"], 0.0));
            return hatch;
        }

        public static Hatch BuildHatchFromPolyline(LwPolyline pl, string materialOrPattern, double effScale)
        {
            if (pl == null || pl.Vertices.Count < (pl.Vertices.Any(v => v.Bulge != 0) ? 2 : 3)) return null;
            return BuildHatchFromRings(
                pl.Vertices.Select(v => new XYZ(v.Location.X, v.Location.Y, v.Bulge)).ToList(),
                null,
                materialOrPattern,
                effScale,
                0.0);
        }

        /// <summary>A circle as two semicircles: x, y and bulge.</summary>
        internal static List<XYZ> CircleRing(double cx, double cy, double r) =>
            new List<XYZ> { new XYZ(cx + r, cy, 1.0), new XYZ(cx - r, cy, 1.0) };

        public static Hatch BuildHatchFromRings(IList<XY> outer, IList<List<XY>> holes, string materialOrPattern, double effScale, double angleDeg = 0.0) =>
            BuildHatchFromRings(
                outer?.Select(p => new XYZ(p.X, p.Y, 0)).ToList(),
                holes?.Where(h => h != null).Select(h => h.Select(p => new XYZ(p.X, p.Y, 0)).ToList()).ToList(),
                materialOrPattern, effScale, angleDeg);

        /// <summary>Rings of x, y and bulge, so arcs stay arcs.</summary>
        public static Hatch BuildHatchFromRings(IList<XYZ> outer, IList<List<XYZ>> holes, string materialOrPattern, double effScale, double angleDeg = 0.0)
        {
            bool Usable(IList<XYZ> ring) => ring != null && ring.Count >= (ring.Any(p => p.Z != 0) ? 2 : 3);
            if (!Usable(outer)) return null;
            var pat = GostStandards.CreateGostHatchPattern(materialOrPattern, 2.8);
            bool isSolid = pat.Name.Equals("SOLID", StringComparison.OrdinalIgnoreCase);
            double angleRad = GeometryMath2D.DegToRad(angleDeg);
            double patScale = isSolid ? 1.0 : Math.Max(0.001, effScale);

            // The scale and angle setters of Hatch transform the pattern lines, so they must not be transformed here too.
            var hatch = new Hatch
            {
                IsSolid = isSolid,
                Pattern = pat,
                PatternType = isSolid ? HatchPatternType.SolidFill : HatchPatternType.Custom,
                PatternScale = patScale,
                PatternAngle = isSolid ? 0.0 : angleRad
            };

            var outerBp = new Hatch.BoundaryPath
            {
                Flags = BoundaryPathFlags.External | BoundaryPathFlags.Polyline
            };
            outerBp.Edges.Add(new Hatch.BoundaryPath.Polyline(outer, isClosed: true));
            hatch.Paths.Add(outerBp);

            if (holes != null)
            {
                foreach (var hole in holes)
                {
                    if (!Usable(hole)) continue;
                    var holeBp = new Hatch.BoundaryPath
                    {
                        Flags = BoundaryPathFlags.Outermost | BoundaryPathFlags.Polyline
                    };
                    holeBp.Edges.Add(new Hatch.BoundaryPath.Polyline(hole, isClosed: true));
                    hatch.Paths.Add(holeBp);
                }
            }
            return hatch;
        }

        private static double TextHeight(CadDocument doc, JObject spec, double scale, bool isPaper)
        {
            // Explicit height is in drawing units. Paper dimensions and the legacy floor are in mm.
            double mmPerUnit = isPaper ? 1.0 : DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double height = spec["height"] != null
                ? ToDouble(spec["height"])
                : ToDouble(spec["paper_height_mm"], 2.5) * scale / mmPerUnit;
            return Math.Max(0.5 / mmPerUnit, height);
        }

        public static TextEntity BuildTextEntity(CadDocument doc, JObject spec, double effScale, bool isPaper)
        {
            string val = spec.Value<string>("text") ?? spec.Value<string>("value") ?? spec.Value<string>("content") ?? spec.Value<string>("label") ?? "";
            if (string.IsNullOrEmpty(val)) return null;

            var posTok = spec["pos"] ?? spec["position"] ?? spec["point"] ?? spec["insert_point"];
            var pos = PointOf(spec, posTok);
            double rotRad = GeometryMath2D.DegToRad(ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0));
            double wf = ToDouble(spec["width_factor"], 0.85);

            ParseTextAlignment(
                spec.Value<string>("align") ?? spec.Value<string>("alignment"),
                out TextHorizontalAlignment hAlign,
                out TextVerticalAlignmentType vAlign);

            var style = GostStandards.EnsureGostTextStyle(doc);
            return new TextEntity(val)
            {
                InsertPoint = pos,
                AlignmentPoint = pos,
                Height = TextHeight(doc, spec, effScale, isPaper),
                Rotation = rotRad,
                WidthFactor = wf,
                HorizontalAlignment = hAlign,
                VerticalAlignment = vAlign,
                Style = style
            };
        }

        public static MText BuildMTextEntity(CadDocument doc, JObject spec, double effScale, bool isPaper)
        {
            string val = spec.Value<string>("text") ?? spec.Value<string>("value") ?? spec.Value<string>("content") ?? spec.Value<string>("label") ?? "";
            if (string.IsNullOrEmpty(val)) return null;

            var posTok = spec["pos"] ?? spec["position"] ?? spec["point"] ?? spec["insert_point"];
            var pos = PointOf(spec, posTok);
            double width = ToDouble(spec["width"] ?? spec["rect_width"], 0.0);
            double rotRad = GeometryMath2D.DegToRad(ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0));

            var mt = new MText(val.Replace("\r\n", "\n").Replace("\n", "\\P"))
            {
                InsertPoint = pos,
                Height = TextHeight(doc, spec, effScale, isPaper),
                RectangleWidth = width,
                AttachmentPoint = ParseAttachmentPoint(spec.Value<string>("anchor") ?? spec.Value<string>("align")),
                Style = GostStandards.EnsureGostTextStyle(doc)
            };

            if (Math.Abs(rotRad) > 1e-6)
                mt.AlignmentPoint = new XYZ(Math.Cos(rotRad), Math.Sin(rotRad), 0);

            if (spec.Value<bool?>("background_mask") ?? false)
            {
                mt.BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor;
                mt.BackgroundScale = 1.2;
            }
            return mt;
        }

        public static Dimension BuildDimension(CadDocument doc, JObject spec, double effScale)
        {
            string kind = (spec.Value<string>("kind") ?? spec.Value<string>("dim_type") ?? "linear").Trim().ToLowerInvariant();
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double paperMm = effScale / mmPerUnit; // 1 mm of paper in drawing units
            var dimStyle = GostStandards.ResolveActiveDimStyle(doc, effScale);
            string textOv = spec.Value<string>("text_override") ?? spec.Value<string>("text");
            string prefix = spec.Value<string>("prefix") ?? "";
            string suffix = spec.Value<string>("suffix") ?? "";
            if (string.IsNullOrEmpty(textOv) && (!string.IsNullOrEmpty(prefix) || !string.IsNullOrEmpty(suffix)))
                textOv = $"{prefix}<>{suffix}";

            Dimension dim;

            if (kind == "aligned")
            {
                var p1 = ParseXYZ(spec["p1"] ?? spec["start"] ?? spec["from"]);
                var p2 = ParseXYZ(spec["p2"] ?? spec["end"] ?? spec["to"]);
                double offset = ToDouble(spec["offset"], 8.0 * paperMm);
                XYZ defPt;
                if (spec["dim_point"] != null)
                {
                    defPt = ParseXYZ(spec["dim_point"]);
                }
                else
                {
                    double dx = p2.X - p1.X, dy = p2.Y - p1.Y;
                    double len = Math.Max(1e-6, Math.Sqrt(dx * dx + dy * dy));
                    defPt = new XYZ(p2.X - (dy / len) * offset, p2.Y + (dx / len) * offset, 0);
                }
                dim = new DimensionAligned
                {
                    FirstPoint = p1,
                    SecondPoint = p2,
                    DefinitionPoint = defPt,
                    Style = dimStyle
                };
            }
            else if (kind == "radius" || kind == "radial")
            {
                var center = ParseXYZ(spec["center"]);
                double r = Required(spec["radius"] ?? spec["r"], "radius");
                double ang = GeometryMath2D.DegToRad(ToDouble(spec["angle_deg"], 45.0));
                XYZ chordPt = spec["chord_point"] != null
                    ? ParseXYZ(spec["chord_point"])
                    : new XYZ(center.X + r * Math.Cos(ang), center.Y + r * Math.Sin(ang), 0);

                dim = new DimensionRadius
                {
                    DefinitionPoint = center,
                    AngleVertex = chordPt,
                    LeaderLength = 5.0 * paperMm,
                    Style = dimStyle,
                    Text = string.IsNullOrEmpty(textOv) ? "R<>" : textOv
                };
                textOv = dim.Text;
            }
            else if (kind == "diameter")
            {
                var center = ParseXYZ(spec["center"]);
                double r = spec["diameter"] != null ? ToDouble(spec["diameter"]) * 0.5 : Required(spec["radius"] ?? spec["r"], "radius");
                double ang = GeometryMath2D.DegToRad(ToDouble(spec["angle_deg"], 45.0));
                var p1 = new XYZ(center.X - r * Math.Cos(ang), center.Y - r * Math.Sin(ang), 0);
                var p2 = new XYZ(center.X + r * Math.Cos(ang), center.Y + r * Math.Sin(ang), 0);

                dim = new DimensionDiameter
                {
                    DefinitionPoint = p1,
                    AngleVertex = p2,
                    LeaderLength = 5.0 * paperMm,
                    Style = dimStyle,
                    Text = string.IsNullOrEmpty(textOv) ? "Ø<>" : textOv
                };
                textOv = dim.Text;
            }
            else if (kind == "angular")
            {
                var vtx = ParseXYZ(spec["vertex"] ?? spec["center"]);
                var p1 = ParseXYZ(spec["p1"]);
                var p2 = ParseXYZ(spec["p2"]);
                double arcR = ToDouble(spec["arc_radius"] ?? spec["offset"], 12.0 * paperMm);
                double a1 = Math.Atan2(p1.Y - vtx.Y, p1.X - vtx.X);
                double a2 = Math.Atan2(p2.Y - vtx.Y, p2.X - vtx.X);
                double midA = a1 + Math.IEEERemainder(a2 - a1, 2.0 * Math.PI) * 0.5; // the angle below 180 degrees

                dim = new DimensionAngular3Pt
                {
                    AngleVertex = vtx,
                    FirstPoint = p1,
                    SecondPoint = p2,
                    DefinitionPoint = new XYZ(vtx.X + arcR * Math.Cos(midA), vtx.Y + arcR * Math.Sin(midA), 0),
                    Style = dimStyle
                };
            }
            else if (kind == "ordinate")
            {
                var feat = ParseXYZ(spec["point"] ?? spec["feature"]);
                var lead = ParseXYZ(spec["leader_end"] ?? spec["dim_point"], new XYZ(feat.X + 10 * paperMm, feat.Y + 10 * paperMm, 0));
                dim = new DimensionOrdinate
                {
                    FeatureLocation = feat,
                    LeaderEndpoint = lead,
                    IsOrdinateTypeX = (spec.Value<string>("axis") ?? "X").Equals("X", StringComparison.OrdinalIgnoreCase),
                    Style = dimStyle
                };
            }
            else
            {
                // Default: horizontal / vertical / rotated linear dimension
                var p1 = ParseXYZ(spec["p1"] ?? spec["start"] ?? spec["from"]);
                var p2 = ParseXYZ(spec["p2"] ?? spec["end"] ?? spec["to"]);
                double rotRad;
                if (spec["angle_deg"] != null || spec["rotation_deg"] != null)
                {
                    rotRad = GeometryMath2D.DegToRad(ToDouble(spec["angle_deg"] ?? spec["rotation_deg"], 0.0));
                }
                else
                {
                    // Auto-detect horizontal vs vertical
                    rotRad = Math.Abs(p2.X - p1.X) >= Math.Abs(p2.Y - p1.Y) ? 0.0 : Math.PI * 0.5;
                }

                double offset = ToDouble(spec["offset"], 8.0 * paperMm);
                XYZ defPt;
                if (spec["dim_point"] != null)
                {
                    defPt = ParseXYZ(spec["dim_point"]);
                }
                else
                {
                    double nx = -Math.Sin(rotRad);
                    double ny = Math.Cos(rotRad);
                    defPt = new XYZ(p2.X + nx * offset, p2.Y + ny * offset, 0);
                }

                dim = new DimensionLinear
                {
                    FirstPoint = p1,
                    SecondPoint = p2,
                    DefinitionPoint = defPt,
                    Rotation = rotRad,
                    Style = dimStyle
                };
            }

            if (!string.IsNullOrEmpty(textOv))
                dim.Text = textOv;

            FinalizeDimension(doc, dim, effScale);
            return dim;
        }

        /// <summary>
        /// Ensures every generated Dimension has 100% AutoCAD/nanoCAD-valid DXF properties
        /// (AttachmentPoint=MiddleCenter(5), LineSpacingStyle=AtLeast(1), LineSpacingFactor=1.0,
        /// HorizontalDirection=AxisX, accurate TextMiddlePoint) AND a pre-built anonymous *D block
        /// with GOST/SPDS extension lines, 45° ticks / arrowheads, and masked MText so AutoCAD
        /// displays dimensions immediately without DIMUPDATE and bounds/clipping are exact.
        /// </summary>
        internal static void FinalizeDimension(CadDocument doc, Dimension dim, double effScale = 1.0, Layer overrideLayer = null)
        {
            if (doc == null || dim == null) return;

            dim.AttachmentPoint = AttachmentPointType.MiddleCenter;
            dim.LineSpacingStyle = LineSpacingStyleType.AtLeast;
            dim.LineSpacingFactor = 1.0;
            dim.HorizontalDirection = 0.0;

            var style = dim.Style ?? GostStandards.ResolveActiveDimStyle(doc, effScale);
            dim.Style = style;

            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            double styleScale = (style != null && style.ScaleFactor > 1e-6)
                ? style.ScaleFactor
                : Math.Max(1e-6, Math.Max(0.1, effScale) / mmPerUnit);
            double textH = ((style != null && style.TextHeight > 1e-6) ? style.TextHeight : 2.5) * styleScale;
            double tickSz = ((style != null && (style.TickSize > 1e-6 || style.ArrowSize > 1e-6))
                ? Math.Max(style.TickSize, style.ArrowSize)
                : 2.0) * styleScale;
            double extExo = (style?.ExtensionLineOffset ?? 1.5) * styleScale;
            double extExe = (style?.ExtensionLineExtension ?? 2.0) * styleScale;

            string styleName = style?.Name ?? "";
            bool isAsmeArch = styleName.StartsWith("ASME_ARCH_", StringComparison.OrdinalIgnoreCase);
            bool isAsmeDec = styleName.StartsWith("ASME_DEC_", StringComparison.OrdinalIgnoreCase);
            bool isIsoOrUniv = styleName.StartsWith("ISO_5457_", StringComparison.OrdinalIgnoreCase) ||
                               styleName.StartsWith("UNIV_", StringComparison.OrdinalIgnoreCase);
            bool useArrows = isAsmeArch || isAsmeDec || isIsoOrUniv;

            string defDimLayer = useArrows ? "DIMENSIONS" : "СПДС_Размеры";
            var lyr = overrideLayer ?? dim.Layer ?? GostStandards.EnsureLayer(doc, defDimLayer, 8, 0.18);
            var ts = style?.Style ?? GostStandards.EnsureGostTextStyle(doc);

            string FormatVal(double val)
            {
                string fmt;
                if (isAsmeArch)
                {
                    fmt = GostStandards.FormatImperialArchitectural(val * mmPerUnit / 25.4);
                }
                else if (isAsmeDec)
                {
                    fmt = GostStandards.FormatImperialDecimalInches(val * mmPerUnit / 25.4, 3);
                }
                else
                {
                    // The same digits AutoCAD shows after DIMREGEN: precision, separator and factor of the style.
                    int digits = Math.Max(0, Math.Min(8, (int)(style?.DecimalPlaces ?? 2)));
                    double factor = style != null && style.LinearScaleFactor > 0 ? style.LinearScaleFactor : 1.0;
                    char sep = style != null && style.DecimalSeparator != '\0' ? style.DecimalSeparator : ',';
                    fmt = Math.Round(val * factor, digits, MidpointRounding.AwayFromZero)
                        .ToString("0." + new string('#', digits), CultureInfo.InvariantCulture).Replace('.', sep);
                }
                if (!string.IsNullOrWhiteSpace(dim.Text) && dim.Text != "<>")
                    return DwgHelpers.CleanMText(dim.Text).Replace("<>", fmt);
                return fmt;
            }

            // Choose the first unused *D name in THIS document. A process-global counter is unsafe in
            // the persistent --server daemon: after many requests it can collide with an existing block.
            int dimBlkSeq = 1;
            string blkName = $"*D{dimBlkSeq++}";
            while (doc.BlockRecords.Any(b => b != null && b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase)))
                blkName = $"*D{dimBlkSeq++}";

            var blk = new BlockRecord(blkName);
            var lyrZero = doc.Layers["0"];

            void AddLine(XY a, XY b, double lwMm)
            {
                blk.Entities.Add(new Line(new XYZ(a.X, a.Y, 0), new XYZ(b.X, b.Y, 0))
                {
                    Layer = lyrZero,
                    Color = ACadSharp.Color.ByBlock,
                    LineWeight = GostStandards.MillimetersToLineWeight(lwMm)
                });
            }

            void AddTick(XY pt, double ang)
            {
                double half = tickSz * 0.52;
                double tAng = ang + Math.PI * 0.25;
                double dx = Math.Cos(tAng) * half;
                double dy = Math.Sin(tAng) * half;
                AddLine(new XY(pt.X - dx, pt.Y - dy), new XY(pt.X + dx, pt.Y + dy), 0.35);
            }

            void AddArrow(XY tip, XY fromPt, double len)
            {
                double dx = fromPt.X - tip.X, dy = fromPt.Y - tip.Y;
                double d = Math.Sqrt(dx * dx + dy * dy);
                if (d < 1e-6) return;
                double ux = dx / d, uy = dy / d;
                double wx = -uy * len * 0.22, wy = ux * len * 0.22;
                blk.Entities.Add(new Solid
                {
                    FirstCorner = new XYZ(tip.X, tip.Y, 0),
                    SecondCorner = new XYZ(tip.X + ux * len + wx, tip.Y + uy * len + wy, 0),
                    ThirdCorner = new XYZ(tip.X + ux * len - wx, tip.Y + uy * len - wy, 0),
                    FourthCorner = new XYZ(tip.X + ux * len - wx, tip.Y + uy * len - wy, 0),
                    Layer = lyrZero,
                    Color = ACadSharp.Color.ByBlock
                });
            }

            void AddDimText(string label, XY pos, double rotRad, AttachmentPointType att = AttachmentPointType.BottomCenter)
            {
                var mt = new MText(label)
                {
                    InsertPoint = new XYZ(pos.X, pos.Y, 0),
                    Height = textH,
                    AttachmentPoint = att,
                    Style = ts,
                    Layer = lyrZero,
                    Color = ACadSharp.Color.ByBlock,
                    BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                    BackgroundScale = 1.15
                };
                if (Math.Abs(rotRad) > 1e-6)
                    mt.AlignmentPoint = new XYZ(Math.Cos(rotRad), Math.Sin(rotRad), 0);
                blk.Entities.Add(mt);
                dim.TextMiddlePoint = new XYZ(pos.X, pos.Y, 0);
            }

            bool built = false;
            if (dim is DimensionAligned da)
            {
                XY p1 = new XY(da.FirstPoint.X, da.FirstPoint.Y);
                XY p2 = new XY(da.SecondPoint.X, da.SecondPoint.Y);
                XY def = new XY(da.DefinitionPoint.X, da.DefinitionPoint.Y);

                double angle = (dim is DimensionLinear dl)
                    ? dl.Rotation
                    : Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);

                XY dir = new XY(Math.Cos(angle), Math.Sin(angle));
                XY norm = new XY(-dir.Y, dir.X);

                double d1Off = (def.X - p1.X) * norm.X + (def.Y - p1.Y) * norm.Y;
                double d2Off = (def.X - p2.X) * norm.X + (def.Y - p2.Y) * norm.Y;
                XY d1 = new XY(p1.X + norm.X * d1Off, p1.Y + norm.Y * d1Off);
                XY d2 = new XY(p2.X + norm.X * d2Off, p2.Y + norm.Y * d2Off);

                // Dimension line with GOST overhang (or flush for arrows)
                double dimOverhang = useArrows ? 0.0 : extExe;
                AddLine(new XY(d1.X - dir.X * dimOverhang, d1.Y - dir.Y * dimOverhang),
                        new XY(d2.X + dir.X * dimOverhang, d2.Y + dir.Y * dimOverhang), 0.18);

                // Extension lines
                double s1 = Math.Sign(d1Off) == 0 ? 1 : Math.Sign(d1Off);
                double s2 = Math.Sign(d2Off) == 0 ? 1 : Math.Sign(d2Off);
                AddLine(new XY(p1.X + norm.X * s1 * Math.Min(Math.Abs(d1Off), extExo), p1.Y + norm.Y * s1 * Math.Min(Math.Abs(d1Off), extExo)),
                        new XY(d1.X + norm.X * s1 * extExe, d1.Y + norm.Y * s1 * extExe), 0.15);
                AddLine(new XY(p2.X + norm.X * s2 * Math.Min(Math.Abs(d2Off), extExo), p2.Y + norm.Y * s2 * Math.Min(Math.Abs(d2Off), extExo)),
                        new XY(d2.X + norm.X * s2 * extExe, d2.Y + norm.Y * s2 * extExe), 0.15);

                double meas = GeometryMath2D.Distance(d1, d2);
                if (useArrows)
                {
                    if (meas >= tickSz * 2.4)
                    {
                        AddArrow(d1, d2, tickSz);
                        AddArrow(d2, d1, tickSz);
                    }
                    else
                    {
                        AddArrow(d1, new XY(d1.X - (d2.X - d1.X), d1.Y - (d2.Y - d1.Y)), tickSz);
                        AddArrow(d2, new XY(d2.X - (d1.X - d2.X), d2.Y - (d1.Y - d2.Y)), tickSz);
                    }
                }
                else
                {
                    AddTick(d1, angle);
                    AddTick(d2, angle);
                }

                string label = FormatVal(meas > 1e-6 ? meas : dim.Measurement);

                double txtAngle = angle;
                XY txtNorm = norm;
                if (txtAngle > Math.PI * 0.5 + 1e-3 || txtAngle <= -Math.PI * 0.5 + 1e-3)
                {
                    txtAngle += Math.PI;
                    txtNorm = new XY(-norm.X, -norm.Y);
                }

                XY mid;
                if (dim.IsTextUserDefinedLocation && (Math.Abs(dim.TextMiddlePoint.X) > 1e-6 || Math.Abs(dim.TextMiddlePoint.Y) > 1e-6))
                {
                    mid = new XY(dim.TextMiddlePoint.X, dim.TextMiddlePoint.Y);
                }
                else
                {
                    double labelW = TextMetrics.MeasureLineWidth(label, textH, 0.85);
                    if (meas > 1e-3 && meas < labelW + tickSz * 1.1)
                    {
                        // Narrow dimension (e.g. 100 mm plinth at y=0..100): extend downward (-dir) when anchored at bottom
                        // so it NEVER collides upward into the adjacent upper dimension line!
                        bool extendNegative = Math.Abs(dir.Y) > 0.7 && Math.Min(p1.Y, p2.Y) <= 10.0;
                        double shelfSign = extendNegative ? -1.0 : 1.0;
                        XY anchorEnd = extendNegative ? d1 : d2;
                        double shelfOut = tickSz * 0.9 + labelW * 0.55;
                        XY shelfEndPt = new XY(anchorEnd.X + dir.X * shelfSign * (shelfOut + labelW * 0.55),
                                               anchorEnd.Y + dir.Y * shelfSign * (shelfOut + labelW * 0.55));
                        AddLine(anchorEnd, shelfEndPt, 0.16);
                        mid = new XY(anchorEnd.X + dir.X * shelfSign * shelfOut + txtNorm.X * textH * 0.35,
                                     anchorEnd.Y + dir.Y * shelfSign * shelfOut + txtNorm.Y * textH * 0.35);
                    }
                    else
                    {
                        mid = new XY((d1.X + d2.X) * 0.5 + txtNorm.X * textH * 0.35,
                                     (d1.Y + d2.Y) * 0.5 + txtNorm.Y * textH * 0.35);
                    }
                }
                AddDimText(label, mid, txtAngle);
                built = true;
            }
            else if (dim is DimensionRadius dr)
            {
                XY center = new XY(dr.DefinitionPoint.X, dr.DefinitionPoint.Y);
                XY rim = new XY(dr.AngleVertex.X, dr.AngleVertex.Y);
                double rVal = GeometryMath2D.Distance(center, rim);
                if (rVal > 1e-6)
                {
                    AddLine(center, rim, 0.18);
                    AddArrow(rim, center, tickSz * 1.4);
                    double ang = Math.Atan2(rim.Y - center.Y, rim.X - center.X);
                    double txtAng = (ang > Math.PI * 0.5 || ang <= -Math.PI * 0.5) ? ang + Math.PI : ang;
                    XY n = new XY(-Math.Sin(txtAng), Math.Cos(txtAng));
                    XY mid = new XY(center.X + (rim.X - center.X) * 0.60 + n.X * textH * 0.45,
                                    center.Y + (rim.Y - center.Y) * 0.60 + n.Y * textH * 0.45);
                    AddDimText(FormatVal(rVal), mid, txtAng);
                    built = true;
                }
            }
            else if (dim is DimensionDiameter dd)
            {
                XY p1 = new XY(dd.DefinitionPoint.X, dd.DefinitionPoint.Y);
                XY p2 = new XY(dd.AngleVertex.X, dd.AngleVertex.Y);
                double dVal = GeometryMath2D.Distance(p1, p2);
                if (dVal > 1e-6)
                {
                    AddLine(p1, p2, 0.18);
                    AddArrow(p1, p2, tickSz * 1.4);
                    AddArrow(p2, p1, tickSz * 1.4);
                    double ang = Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);
                    double txtAng = (ang > Math.PI * 0.5 || ang <= -Math.PI * 0.5) ? ang + Math.PI : ang;
                    XY n = new XY(-Math.Sin(txtAng), Math.Cos(txtAng));
                    XY mid = new XY((p1.X + p2.X) * 0.5 + n.X * textH * 0.45,
                                    (p1.Y + p2.Y) * 0.5 + n.Y * textH * 0.45);
                    AddDimText(FormatVal(dVal), mid, txtAng);
                    built = true;
                }
            }

            else if (dim is DimensionAngular3Pt || dim is DimensionAngular2Line)
            {
                built = DrawAngular();
            }
            else if (dim is DimensionOrdinate od)
            {
                XY feat = new XY(od.FeatureLocation.X, od.FeatureLocation.Y), lead = new XY(od.LeaderEndpoint.X, od.LeaderEndpoint.Y);
                AddLine(feat, lead, 0.15);
                double value = od.IsOrdinateTypeX ? feat.X - od.DefinitionPoint.X : feat.Y - od.DefinitionPoint.Y;
                AddDimText(FormatVal(value), lead, 0.0, lead.X >= feat.X ? AttachmentPointType.MiddleLeft : AttachmentPointType.MiddleRight);
                built = true;
            }

            bool DrawAngular()
            {
                XY vertex, a, b;
                XY arcPt = new XY(dim.DefinitionPoint.X, dim.DefinitionPoint.Y);
                if (dim is DimensionAngular3Pt a3)
                {
                    vertex = new XY(a3.AngleVertex.X, a3.AngleVertex.Y);
                    a = new XY(a3.FirstPoint.X, a3.FirstPoint.Y);
                    b = new XY(a3.SecondPoint.X, a3.SecondPoint.Y);
                }
                else
                {
                    // Lines first-second and vertex-definition point; the arc goes through DimensionArc.
                    var a2 = (DimensionAngular2Line)dim;
                    XY p1 = new XY(a2.FirstPoint.X, a2.FirstPoint.Y), p2 = new XY(a2.SecondPoint.X, a2.SecondPoint.Y);
                    XY q1 = new XY(a2.AngleVertex.X, a2.AngleVertex.Y), q2 = arcPt;
                    if (!PolygonBoolean2D.LineLineIntersection(p1, p2, q1, q2, out vertex)) return false;
                    arcPt = new XY(a2.DimensionArc.X, a2.DimensionArc.Y);
                    XY Side(XY s, XY e)
                    {
                        // Of the two rays of a line take the one on the side of the arc point.
                        XY far = GeometryMath2D.Distance(s, vertex) > GeometryMath2D.Distance(e, vertex) ? s : e;
                        double dot = (far.X - vertex.X) * (arcPt.X - vertex.X) + (far.Y - vertex.Y) * (arcPt.Y - vertex.Y);
                        return dot >= 0 ? far : new XY(2 * vertex.X - far.X, 2 * vertex.Y - far.Y);
                    }
                    a = Side(p1, p2);
                    b = Side(q1, q2);
                }
                double r = GeometryMath2D.Distance(vertex, arcPt);
                if (r < 1e-9 || GeometryMath2D.Distance(vertex, a) < 1e-9 || GeometryMath2D.Distance(vertex, b) < 1e-9) return false;
                double Ang(XY p) => Math.Atan2(p.Y - vertex.Y, p.X - vertex.X);
                double start = Ang(a), sweep = GeometryMath2D.PositiveSweep(Ang(b) - start);
                if (GeometryMath2D.PositiveSweep(Ang(arcPt) - start) > sweep) { start = Ang(b); sweep = 2 * Math.PI - sweep; }
                XY On(double ang, double rad) => new XY(vertex.X + rad * Math.Cos(ang), vertex.Y + rad * Math.Sin(ang));

                blk.Entities.Add(new Arc
                {
                    Center = new XYZ(vertex.X, vertex.Y, 0), Radius = r, StartAngle = start, EndAngle = start + sweep,
                    Layer = lyrZero, Color = ACadSharp.Color.ByBlock, LineWeight = GostStandards.MillimetersToLineWeight(0.18)
                });
                foreach (var end in new[] { (start, a, 1.0), (start + sweep, b, -1.0) })
                {
                    AddLine(On(end.Item1, Math.Min(r, GeometryMath2D.Distance(vertex, end.Item2))), On(end.Item1, r + extExe), 0.15);
                    AddArrow(On(end.Item1, r), On(end.Item1 + end.Item3 * Math.Min(sweep * 0.5, tickSz / r), r), tickSz * 1.4);
                }
                double mid = start + sweep * 0.5;
                int digits = style != null && style.AngularDecimalPlaces >= 0 ? Math.Min(8, (int)style.AngularDecimalPlaces) : 0;
                char sep = style != null && style.DecimalSeparator != '\0' ? style.DecimalSeparator : ',';
                string value = Math.Round(sweep * 180.0 / Math.PI, digits, MidpointRounding.AwayFromZero)
                    .ToString("0." + new string('#', digits), CultureInfo.InvariantCulture).Replace('.', sep) + "°";
                if (!string.IsNullOrWhiteSpace(dim.Text) && dim.Text != "<>")
                    value = DwgHelpers.CleanMText(dim.Text).Replace("<>", value);
                AddDimText(value, On(mid, r + textH * 0.9), 0.0, AttachmentPointType.MiddleCenter);
                return true;
            }

            if (built && blk.Entities.Count > 0)
            {
                doc.BlockRecords.Add(blk);
                dim.Block = blk;
            }
        }

        public static List<Dimension> BuildDimensionChain(CadDocument doc, JObject spec, double effScale)
        {
            var res = new List<Dimension>();
            double paperMm = effScale / (DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0);
            var pts = ParsePointList(spec["points"]);
            if (pts.Count < 2) return res;

            double angleDeg;
            if (spec["angle_deg"] != null)
                angleDeg = ToDouble(spec["angle_deg"]);
            else
                angleDeg = Math.Abs(pts[pts.Count - 1].X - pts[0].X) >= Math.Abs(pts[pts.Count - 1].Y - pts[0].Y) ? 0.0 : 90.0;

            double rotRad = GeometryMath2D.DegToRad(angleDeg);
            double offset = ToDouble(spec["offset"], 8.0 * paperMm);
            bool includeOverall = spec.Value<bool?>("include_overall") ?? (pts.Count >= 3);
            double overallGap = ToDouble(spec["overall_gap"], 7.0 * paperMm) * Math.Sign(offset == 0 ? 1 : offset);

            double nx = -Math.Sin(rotRad);
            double ny = Math.Cos(rotRad);
            // Common reference line passing through pts[0] + normal * offset
            XYZ chainLineRef = new XYZ(pts[0].X + nx * offset, pts[0].Y + ny * offset, 0);
            var dimStyle = GostStandards.ResolveActiveDimStyle(doc, effScale);

            for (int i = 0; i < pts.Count - 1; i++)
            {
                var d = new DimensionLinear
                {
                    FirstPoint = new XYZ(pts[i].X, pts[i].Y, 0),
                    SecondPoint = new XYZ(pts[i + 1].X, pts[i + 1].Y, 0),
                    DefinitionPoint = chainLineRef,
                    Rotation = rotRad,
                    Style = dimStyle
                };
                FinalizeDimension(doc, d, effScale);
                res.Add(d);
            }

            if (includeOverall && pts.Count >= 3)
            {
                XYZ overallRef = new XYZ(
                    pts[0].X + nx * (offset + overallGap),
                    pts[0].Y + ny * (offset + overallGap),
                    0);
                var dAll = new DimensionLinear
                {
                    FirstPoint = new XYZ(pts[0].X, pts[0].Y, 0),
                    SecondPoint = new XYZ(pts[pts.Count - 1].X, pts[pts.Count - 1].Y, 0),
                    DefinitionPoint = overallRef,
                    Rotation = rotRad,
                    Style = dimStyle
                };
                FinalizeDimension(doc, dAll, effScale);
                res.Add(dAll);
            }

            return res;
        }

        public static List<Dimension> BuildDimensionBaseline(CadDocument doc, JObject spec, double effScale)
        {
            var res = new List<Dimension>();
            double paperMm = effScale / (DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0);
            var pts = ParsePointList(spec["points"]);
            if (pts.Count < 2) return res;

            double angleDeg = spec["angle_deg"] != null
                ? ToDouble(spec["angle_deg"])
                : (Math.Abs(pts[pts.Count - 1].X - pts[0].X) >= Math.Abs(pts[pts.Count - 1].Y - pts[0].Y) ? 0.0 : 90.0);
            double rotRad = GeometryMath2D.DegToRad(angleDeg);
            double baseOffset = ToDouble(spec["offset"], 8.0 * paperMm);
            double stepGap = ToDouble(spec["step_gap"], 7.0 * paperMm) * Math.Sign(baseOffset == 0 ? 1 : baseOffset);

            double nx = -Math.Sin(rotRad), ny = Math.Cos(rotRad);
            var dimStyle = GostStandards.ResolveActiveDimStyle(doc, effScale);

            for (int i = 1; i < pts.Count; i++)
            {
                double curOff = baseOffset + (i - 1) * stepGap;
                var d = new DimensionLinear
                {
                    FirstPoint = new XYZ(pts[0].X, pts[0].Y, 0),
                    SecondPoint = new XYZ(pts[i].X, pts[i].Y, 0),
                    DefinitionPoint = new XYZ(pts[0].X + nx * curOff, pts[0].Y + ny * curOff, 0),
                    Rotation = rotRad,
                    Style = dimStyle
                };
                FinalizeDimension(doc, d, effScale);
                res.Add(d);
            }
            return res;
        }

        /// <summary>
        /// Builds a GOST 2.316-2008 leader callout with horizontal shelf, optional multi-arrow targets,
        /// arrow/dot/tick terminator, top text above shelf, and optional secondary text under shelf.
        /// </summary>
        public static List<Entity> BuildGostLeader(CadDocument doc, JObject spec, double effScale)
        {
            var res = new List<Entity>();
            string topText = spec.Value<string>("text") ?? "";
            string underText = spec.Value<string>("under_text") ?? spec.Value<string>("subtext") ?? "";
            double textH = spec["height"] != null ? ToDouble(spec["height"]) : 2.5 * effScale;

            double underH = Math.Max(textH * 0.9, Math.Min(textH, 2.5 * effScale));

            var targets = new List<XY>();
            if (spec["targets"] is JArray tArr)
                targets.AddRange(ParsePointList(tArr));
            else if (spec["target"] != null || spec["from"] != null || spec["p1"] != null)
                targets.Add(ParseXY(spec["target"] ?? spec["from"] ?? spec["p1"]));

            if (targets.Count == 0) return res;

            XY landing = spec["landing"] != null || spec["shelf_start"] != null || spec["p2"] != null
                ? ParseXY(spec["landing"] ?? spec["shelf_start"] ?? spec["p2"])
                : new XY(targets[0].X + 12.0 * effScale, targets[0].Y + 12.0 * effScale);

            string dirSpec = (spec.Value<string>("shelf_dir") ?? "").Trim().ToLowerInvariant();
            bool goRight = string.IsNullOrEmpty(dirSpec)
                ? (landing.X >= targets[0].X)
                : (dirSpec != "left");

            // Measure widest individual line (splitting on \n and \P) instead of total string length
            double MeasureMaxLineW(string raw, double h)
            {
                if (string.IsNullOrWhiteSpace(raw)) return 0.0;
                double maxW = 0.0;
                foreach (var ln in raw.Replace("\\P", "\n").Replace("\\p", "\n").Split('\n'))
                {
                    double w = TextMetrics.MeasureLineWidth(ln.Trim(), h, 0.85);
                    if (w > maxW) maxW = w;
                }
                return maxW;
            }
            double widestText = Math.Max(MeasureMaxLineW(topText, textH), MeasureMaxLineW(underText, underH));
            double shelfLen = Math.Max(10.0 * effScale, widestText + 3.0 * effScale);
            XY shelfEnd = new XY(landing.X + (goRight ? shelfLen : -shelfLen), landing.Y);

            var style = GostStandards.EnsureGostTextStyle(doc);

            // Leader legs + horizontal shelf
            foreach (var tgt in targets)
            {
                var leg = new LwPolyline();
                leg.Vertices.Add(new LwPolyline.Vertex(tgt));
                leg.Vertices.Add(new LwPolyline.Vertex(landing));
                res.Add(leg);

                string term = (spec.Value<string>("arrow") ?? "arrow").Trim().ToLowerInvariant();
                if (term == "dot" || term == "point")
                {
                    var dot = new Circle { Center = new XYZ(tgt.X, tgt.Y, 0), Radius = 0.7 * effScale };
                    res.Add(dot);
                    var h = BuildHatchFromRings(CircleRing(tgt.X, tgt.Y, 0.7 * effScale), null, "SOLID", 1.0);
                    if (h != null) res.Add(h);
                }
                else if (term == "tick" || term == "slash")
                {
                    double s = 1.1 * effScale;
                    res.Add(new Line(new XYZ(tgt.X - s, tgt.Y - s, 0), new XYZ(tgt.X + s, tgt.Y + s, 0)));
                }
                else if (term != "none")
                {
                    double dx = landing.X - tgt.X, dy = landing.Y - tgt.Y;
                    double len = Math.Sqrt(dx * dx + dy * dy);
                    if (len > 1e-4)
                    {
                        double al = Math.Min(2.8 * effScale, len * 0.4);
                        double ux = dx / len, uy = dy / len;
                        double wx = -uy * al * 0.22, wy = ux * al * 0.22;
                        res.Add(new Solid
                        {
                            FirstCorner = new XYZ(tgt.X, tgt.Y, 0),
                            SecondCorner = new XYZ(tgt.X + ux * al + wx, tgt.Y + uy * al + wy, 0),
                            ThirdCorner = new XYZ(tgt.X + ux * al - wx, tgt.Y + uy * al - wy, 0),
                            FourthCorner = new XYZ(tgt.X + ux * al - wx, tgt.Y + uy * al - wy, 0)
                        });
                    }
                }
            }

            res.Add(new Line(new XYZ(landing.X, landing.Y, 0), new XYZ(shelfEnd.X, shelfEnd.Y, 0)));

            double textLeftX = Math.Min(landing.X, shelfEnd.X) + 1.2 * effScale;
            if (!string.IsNullOrWhiteSpace(topText))
            {
                res.Add(new MText(topText.Replace("\n", "\\P"))
                {
                    InsertPoint = new XYZ(textLeftX, landing.Y + 0.8 * effScale, 0),
                    Height = textH,
                    AttachmentPoint = AttachmentPointType.BottomLeft,
                    Style = style,
                    BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                    BackgroundScale = 1.15
                });
            }

            if (!string.IsNullOrWhiteSpace(underText))
            {
                res.Add(new MText(underText.Replace("\n", "\\P"))
                {
                    InsertPoint = new XYZ(textLeftX, landing.Y - 0.8 * effScale, 0),
                    Height = underH,
                    AttachmentPoint = AttachmentPointType.TopLeft,
                    Style = style
                });
            }

            return res;
        }

        // Blocks described in the request are drawn in drawing units, symbols of the library in mm of paper.
        private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<BlockRecord, object> RealSizeBlocks =
            new System.Runtime.CompilerServices.ConditionalWeakTable<BlockRecord, object>();

        public static BlockRecord BuildCustomBlockDefinition(CadDocument doc, JObject spec, double effScale, List<string> warnings = null)
        {
            string name = (spec.Value<string>("name") ?? "").Trim();
            void Note(string text) { if (warnings != null) warnings.Add(text); else BuildNotes.Warn(text); }
            if (string.IsNullOrEmpty(name))
            {
                Note("Описание блока без имени (name) пропущено.");
                return null;
            }
            double paperMm = effScale / (DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0);

            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null)
            {
                Note($"Блок «{existing.Name}» уже есть в чертеже, новое описание не применено. Для другого содержимого задайте другое имя.");
                return existing;
            }

            var blk = new BlockRecord(name);
            RealSizeBlocks.Add(blk, null);
            if (spec["base_point"] != null && blk.BlockEntity != null)
                blk.BlockEntity.BasePoint = ParseXYZ(spec["base_point"]);

            if (spec["entities"] is JArray entArr)
            {
                foreach (var et in entArr.OfType<JObject>())
                    BuildAndAddPrimitive(doc, blk, et, effScale, warnings);
            }

            if (spec["attributes"] is JArray attrDefs)
            {
                var ts = GostStandards.EnsureGostTextStyle(doc);
                foreach (var ad in attrDefs.OfType<JObject>())
                {
                    string tag = (ad.Value<string>("tag") ?? "TAG").Trim();
                    string defVal = ad.Value<string>("default") ?? ad.Value<string>("value") ?? "";
                    var pt = ParseXYZ(ad["pos"] ?? ad["point"], XYZ.Zero);
                    double h = ToDouble(ad["height"], 2.5 * paperMm);
                    ParseTextAlignment(ad.Value<string>("align"), out var ha, out var va);

                    blk.Entities.Add(new AttributeDefinition
                    {
                        Tag = tag,
                        Prompt = ad.Value<string>("prompt") ?? tag,
                        Value = defVal,
                        InsertPoint = pt,
                        AlignmentPoint = pt,
                        Height = h,
                        WidthFactor = 0.85,
                        HorizontalAlignment = ha,
                        VerticalAlignment = va,
                        Style = ts,
                        Layer = doc.Layers["0"]
                    });
                }
            }

            doc.BlockRecords.Add(blk);
            return blk;
        }

        public static Insert BuildInsert(
            CadDocument doc,
            JObject spec,
            double effScale,
            List<string> warnings = null,
            DrawingStandardProfile profile = null)
        {
            string blockName = (spec.Value<string>("block") ?? spec.Value<string>("symbol") ?? spec.Value<string>("name") ?? "").Trim();
            if (string.IsNullOrEmpty(blockName)) return null;

            DrawingStandardProfile effProfile = spec["standard_profile"] != null
                ? DrawingStandardProfile.ResolveFromToken(spec["standard_profile"])
                : profile;
            var blk = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(blockName, StringComparison.OrdinalIgnoreCase))
                      ?? GostSymbols.EnsureProfileSymbolBlock(doc, blockName, effProfile);
            if (blk == null)
            {
                // Soft fallback instead of aborting the entire drawing on 1 unknown symbol typo!
                string fallbackName = GostSymbols.UnknownPrefix + System.Text.RegularExpressions.Regex.Replace(blockName, @"[^A-Za-zА-Яа-я0-9_]", "_");
                blk = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(fallbackName, StringComparison.OrdinalIgnoreCase));
                if (blk == null)
                {
                    blk = new BlockRecord(fallbackName);
                    var lyr0 = doc.Layers["0"];
                    var box = new LwPolyline { IsClosed = true, Layer = lyr0 };
                    box.Vertices.Add(new LwPolyline.Vertex(new XY(-2.5, -2.5)));
                    box.Vertices.Add(new LwPolyline.Vertex(new XY(2.5, -2.5)));
                    box.Vertices.Add(new LwPolyline.Vertex(new XY(2.5, 2.5)));
                    box.Vertices.Add(new LwPolyline.Vertex(new XY(-2.5, 2.5)));
                    blk.Entities.Add(box);
                    blk.Entities.Add(new Line(new XYZ(-2.5, -2.5, 0), new XYZ(2.5, 2.5, 0)) { Layer = lyr0 });
                    blk.Entities.Add(new Line(new XYZ(-2.5, 2.5, 0), new XYZ(2.5, -2.5, 0)) { Layer = lyr0 });
                    blk.Entities.Add(new TextEntity("?" + blockName)
                    {
                        InsertPoint = new XYZ(0, 3.0, 0),
                        AlignmentPoint = new XYZ(0, 3.0, 0),
                        Height = 1.8,
                        WidthFactor = 0.80,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = GostStandards.EnsureGostTextStyle(doc),
                        Layer = lyr0
                    });
                    doc.BlockRecords.Add(blk);
                }
                warnings?.Add($"Неизвестный символ УГО '{blockName}' заменён заглушкой. Доступные префиксы: EOM_*, OV_*, VK_*, SS_*, AR_*, KR_*, GP_*, SPDS_*.");
            }

            var pos = PointOf(spec, spec["pos"] ?? spec["position"] ?? spec["point"] ?? spec["insert_point"]);
            if (RealSizeBlocks.TryGetValue(blk, out _) || !GostSymbols.IsSymbolName(blk.Name)) effScale = 1.0;
            double scale = effScale;
            double sx = effScale;
            double sy = effScale;
            bool hasVecScale = false;
            var scaleTok = spec["scale"];
            if (scaleTok != null)
            {
                if (scaleTok is JArray sa && sa.Count >= 2)
                {
                    sx = ToDouble(sa[0], effScale);
                    sy = ToDouble(sa[1], sx);
                    scale = sx;
                    hasVecScale = true;
                }
                else if (scaleTok is JObject so)
                {
                    sx = ToDouble(so["x"] ?? so["sx"] ?? so["x_scale"] ?? so["scale_x"] ?? so["xscale"], effScale);
                    sy = ToDouble(so["y"] ?? so["sy"] ?? so["y_scale"] ?? so["scale_y"] ?? so["yscale"], sx);
                    scale = sx;
                    hasVecScale = true;
                }
                else
                {
                    scale = ToDouble(scaleTok, effScale);
                    sx = scale;
                    sy = scale;
                }
            }
            var sxTok = spec["x_scale"] ?? spec["scale_x"] ?? spec["xscale"] ?? spec["sx"];
            var syTok = spec["y_scale"] ?? spec["scale_y"] ?? spec["yscale"] ?? spec["sy"];
            if (sxTok != null) sx = ToDouble(sxTok, hasVecScale ? sx : scale);
            if (syTok != null) sy = ToDouble(syTok, hasVecScale ? sy : scale);
            double rotRad = GeometryMath2D.DegToRad(ToDouble(spec["rotation_deg"] ?? spec["angle_deg"], 0.0));

            Dictionary<string, string> attrs = null;
            if (spec["attributes"] is JObject attrObj)
            {
                attrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var p in attrObj.Properties())
                    attrs[p.Name] = p.Value?.ToString() ?? "";
            }
            else if (spec["tag"] != null)
            {
                attrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
                {
                    ["TAG"] = spec.Value<string>("tag")
                };
            }

            string layerName = spec.Value<string>("layer") ?? "0";
            var layer = GostStandards.EnsureLayer(doc, layerName);
            var ins = GostSymbols.CreateBlockInsert(blk, pos, layer, sx, sy, rotRad, attrs);

            if (spec["rows"] != null || spec["cols"] != null)
            {
                ins.RowCount = (ushort)Math.Max(1, spec.Value<int?>("rows") ?? 1);
                ins.ColumnCount = (ushort)Math.Max(1, spec.Value<int?>("cols") ?? 1);
                ins.RowSpacing = ToDouble(spec["row_spacing"], 0.0);
                ins.ColumnSpacing = ToDouble(spec["col_spacing"], 0.0);
            }
            return ins;
        }

        public static List<Entity> BuildRevisionCloud(CadDocument doc, JObject spec, double effScale)
        {
            var res = new List<Entity>();
            var ring = ParsePointList(spec["points"]);
            if (ring.Count < 3 && spec["bbox"] is JArray bb && bb.Count >= 4)
            {
                double x1 = Math.Min(ToDouble(bb[0]), ToDouble(bb[2]));
                double y1 = Math.Min(ToDouble(bb[1]), ToDouble(bb[3]));
                double x2 = Math.Max(ToDouble(bb[0]), ToDouble(bb[2]));
                double y2 = Math.Max(ToDouble(bb[1]), ToDouble(bb[3]));
                ring.AddRange(new[] { new XY(x1, y1), new XY(x2, y1), new XY(x2, y2), new XY(x1, y2) });
            }
            if (ring.Count < 3) return res;

            // Counter-clockwise ring: a positive bulge is an arc to the right of the edge, that is outwards.
            if (GeometryMath2D.ComputePolygonSignedArea(ring) < 0)
                ring.Reverse();

            double arcChord = spec["arc_length"] != null
                ? Math.Max(ProceduralGeometry.PolylineLength(ring, true) / 2000.0, ToDouble(spec["arc_length"]))
                : 8.0 * effScale;

            var cloud = new LwPolyline
            {
                IsClosed = true,
                ConstantWidth = 0.35 * effScale
            };

            int n = ring.Count;
            for (int i = 0; i < n; i++)
            {
                var p1 = ring[i];
                var p2 = ring[(i + 1) % n];
                double dist = GeometryMath2D.Distance(p1, p2);
                int steps = Math.Max(1, (int)Math.Round(dist / arcChord));
                for (int s = 0; s < steps; s++)
                {
                    double t = (double)s / steps;
                    // Vary chord slightly so revision cloud has authentic hand-clouded CAD look
                    double bulge = (s % 2 == 0) ? 0.52 : 0.44;
                    cloud.Vertices.Add(new LwPolyline.Vertex(new XY(
                        p1.X + (p2.X - p1.X) * t,
                        p1.Y + (p2.Y - p1.Y) * t))
                    {
                        Bulge = bulge
                    });
                }
            }
            res.Add(cloud);

            string revNum = spec.Value<string>("rev_number") ?? spec.Value<string>("rev");
            if (!string.IsNullOrWhiteSpace(revNum))
            {
                var triBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_REV_TRIANGLE");
                if (triBlk != null)
                {
                    // Place revision triangle near top-right vertex of cloud
                    var topRight = ring.OrderByDescending(p => p.X + p.Y).First();
                    var layer = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "СПДС_Изменения");
                    var triIns = GostSymbols.CreateBlockInsert(
                        triBlk,
                        new XYZ(topRight.X + 4.0 * effScale, topRight.Y + 4.0 * effScale, 0),
                        layer,
                        effScale,
                        effScale,
                        0.0,
                        new Dictionary<string, string> { ["REV"] = revNum.Trim() });
                    res.Add(triIns);
                }
            }

            return res;
        }

        public static Wipeout BuildWipeout(CadDocument doc, JObject spec)
        {
            var pts = ParsePointList(spec["points"]);
            if (pts.Count < 3 && spec["bbox"] is JArray bb && bb.Count >= 4)
            {
                double x1 = ToDouble(bb[0]), y1 = ToDouble(bb[1]), x2 = ToDouble(bb[2]), y2 = ToDouble(bb[3]);
                pts.AddRange(new[] { new XY(x1, y1), new XY(x2, y1), new XY(x2, y2), new XY(x1, y2) });
            }
            if (pts.Count < 3) return null;

            var box = Box2D.Empty;
            foreach (var p in pts) box.Include(p);
            if (!box.IsValid || box.Width < 1e-4 || box.Height < 1e-4) return null;

            var wo = new Wipeout
            {
                InsertPoint = new XYZ(box.MinX, box.MinY, 0),
                UVector = new XYZ(box.Width, 0, 0),
                VVector = new XYZ(0, box.Height, 0),
                Size = new XY(1, 1),
                ClippingState = true,
                Flags = ImageDisplayFlags.ShowImage | ImageDisplayFlags.UseClippingBoundary
            };

            foreach (var p in pts)
            {
                // AutoCAD Wipeout normalized clip coordinates: X in [-0.5..+0.5] left->right, Y in [-0.5..+0.5] top->bottom
                double nx = (p.X - box.MinX) / box.Width - 0.5;
                double ny = 0.5 - (p.Y - box.MinY) / box.Height;
                wo.ClipBoundaryVertices.Add(new XY(nx, ny));
            }
            if (wo.ClipBoundaryVertices.Count >= 3)
                wo.ClipBoundaryVertices.Add(wo.ClipBoundaryVertices[0]);

            return wo;
        }

        public static void ParseTextAlignment(
            string raw,
            out TextHorizontalAlignment hAlign,
            out TextVerticalAlignmentType vAlign)
        {
            hAlign = TextHorizontalAlignment.Left;
            vAlign = TextVerticalAlignmentType.Baseline;
            if (string.IsNullOrWhiteSpace(raw)) return;

            string s = raw.Trim().ToLowerInvariant().Replace('-', '_').Replace(' ', '_');
            if (s.Contains("center") || s == "middle")
                hAlign = TextHorizontalAlignment.Center;
            else if (s.Contains("right"))
                hAlign = TextHorizontalAlignment.Right;

            if (s.Contains("top"))
                vAlign = TextVerticalAlignmentType.Top;
            else if (s.Contains("middle") || s == "center")
                vAlign = TextVerticalAlignmentType.Middle;
            else if (s.Contains("bottom"))
                vAlign = TextVerticalAlignmentType.Bottom;
        }

        public static AttachmentPointType ParseAttachmentPoint(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return AttachmentPointType.TopLeft;
            string s = raw.Trim().ToLowerInvariant().Replace('-', '_').Replace(' ', '_');
            switch (s)
            {
                case "top_left": case "tl": return AttachmentPointType.TopLeft;
                case "top_center": case "tc": case "top": return AttachmentPointType.TopCenter;
                case "top_right": case "tr": return AttachmentPointType.TopRight;
                case "middle_left": case "ml": case "left": return AttachmentPointType.MiddleLeft;
                case "middle_center": case "mc": case "center": case "middle": return AttachmentPointType.MiddleCenter;
                case "middle_right": case "mr": case "right": return AttachmentPointType.MiddleRight;
                case "bottom_left": case "bl": return AttachmentPointType.BottomLeft;
                case "bottom_center": case "bc": case "bottom": return AttachmentPointType.BottomCenter;
                case "bottom_right": case "br": return AttachmentPointType.BottomRight;
                default: return AttachmentPointType.TopLeft;
            }
        }
    }
}
