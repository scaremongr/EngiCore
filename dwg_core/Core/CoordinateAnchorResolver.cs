using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Universal, domain-agnostic coordinate anchor and symbolic expression resolver (W3-08).
    /// Indexes named axes/datums (grid, centerlines, user datums), entity handles, and named blocks/zones.
    /// Compatible with C# 7.3 / .NET Framework 4.8 and .NET 8.
    /// </summary>
    internal sealed class CoordinateAnchorResolver
    {
        private static readonly AsyncLocal<CoordinateAnchorResolver> AmbientCurrent =
            new AsyncLocal<CoordinateAnchorResolver>();

        private readonly Dictionary<string, double> _xAxes =
            new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, double> _yAxes =
            new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, XYZ> _datumPoints =
            new Dictionary<string, XYZ>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, Entity> _entitiesByHandle =
            new Dictionary<string, Entity>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, Box2D> _namedZones =
            new Dictionary<string, Box2D>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, XYZ> _namedPoints =
            new Dictionary<string, XYZ>(StringComparer.OrdinalIgnoreCase);
        private readonly List<string> _unresolvedErrors = new List<string>();

        private static readonly Regex AxisLayerRe = new Regex(
            @"(axis|axes|grid|center|centre|datum|cl_|ось|оси|сетк|база)",
            RegexOptions.IgnoreCase | RegexOptions.Compiled);

        public static CoordinateAnchorResolver Current
        {
            get { return AmbientCurrent.Value; }
        }

        public static IDisposable PushScope(CoordinateAnchorResolver resolver)
        {
            var prev = AmbientCurrent.Value;
            AmbientCurrent.Value = resolver;
            return new ScopeGuard(prev);
        }

        private sealed class ScopeGuard : IDisposable
        {
            private readonly CoordinateAnchorResolver _previous;
            private bool _disposed;

            public ScopeGuard(CoordinateAnchorResolver previous)
            {
                _previous = previous;
            }

            public void Dispose()
            {
                if (_disposed) return;
                _disposed = true;
                AmbientCurrent.Value = _previous;
            }
        }

        public int XAxisCount { get { return _xAxes.Count; } }
        public int YAxisCount { get { return _yAxes.Count; } }
        public int DatumPointCount { get { return _datumPoints.Count; } }
        public int IndexedEntityCount { get { return _entitiesByHandle.Count; } }
        public int NamedZoneCount { get { return _namedZones.Count; } }
        public IList<string> UnresolvedErrors { get { return _unresolvedErrors; } }

        public void ClearErrors()
        {
            _unresolvedErrors.Clear();
        }

        public void RecordUnresolved(string expr, string error)
        {
            string msg = string.IsNullOrWhiteSpace(error)
                ? ("Не удалось разрешить координатную привязку '" + expr + "'.")
                : error;
            if (!_unresolvedErrors.Contains(msg))
                _unresolvedErrors.Add(msg);
        }

        public JObject BuildSummaryJson()
        {
            return new JObject
            {
                ["x_axes"] = _xAxes.Count,
                ["y_axes"] = _yAxes.Count,
                ["datum_points"] = _datumPoints.Count,
                ["indexed_entities"] = _entitiesByHandle.Count,
                ["named_zones"] = _namedZones.Count
            };
        }

        public void RegisterXAxis(string name, double coord)
        {
            if (string.IsNullOrWhiteSpace(name) || double.IsNaN(coord) || double.IsInfinity(coord)) return;
            _xAxes[name.Trim()] = coord;
        }

        public void RegisterYAxis(string name, double coord)
        {
            if (string.IsNullOrWhiteSpace(name) || double.IsNaN(coord) || double.IsInfinity(coord)) return;
            _yAxes[name.Trim()] = coord;
        }

        public void RegisterAxes(IDictionary<string, double> xAxes, IDictionary<string, double> yAxes)
        {
            if (xAxes != null)
            {
                foreach (var kv in xAxes) RegisterXAxis(kv.Key, kv.Value);
            }
            if (yAxes != null)
            {
                foreach (var kv in yAxes) RegisterYAxis(kv.Key, kv.Value);
            }
        }

        public void RegisterDatumPoint(string name, XYZ pt)
        {
            if (string.IsNullOrWhiteSpace(name)) return;
            string k = name.Trim();
            _datumPoints[k] = pt;
            _namedPoints[k] = pt;
        }

        public void RegisterDatumPoint(string name, XY pt)
        {
            RegisterDatumPoint(name, new XYZ(pt.X, pt.Y, 0.0));
        }

        public void RegisterNamedZone(string name, Box2D box)
        {
            if (string.IsNullOrWhiteSpace(name) || !box.IsValid) return;
            string k = name.Trim();
            _namedZones[k] = box;
            _namedPoints[k] = new XYZ(box.Center.X, box.Center.Y, 0.0);
        }

        public bool TryGetXAxis(string name, out double coord)
        {
            coord = 0.0;
            if (string.IsNullOrWhiteSpace(name)) return false;
            return _xAxes.TryGetValue(name.Trim(), out coord);
        }

        public bool TryGetYAxis(string name, out double coord)
        {
            coord = 0.0;
            if (string.IsNullOrWhiteSpace(name)) return false;
            return _yAxes.TryGetValue(name.Trim(), out coord);
        }

        public void RegisterFromDatumsSpec(JToken datumsToken)
        {
            if (datumsToken == null || datumsToken.Type == JTokenType.Null) return;

            if (datumsToken is JObject obj)
            {
                if (obj["x"] is JObject xObj)
                {
                    foreach (var prop in xObj.Properties())
                    {
                        double v;
                        if (TryParseFiniteDouble(prop.Value, out v))
                            RegisterXAxis(prop.Name, v);
                    }
                }
                else if (obj["x"] is JArray xArr)
                {
                    foreach (var item in xArr.OfType<JObject>())
                    {
                        string lbl = (item.Value<string>("label") ?? item.Value<string>("name") ?? item.Value<string>("id") ?? "").Trim();
                        double v;
                        if (!string.IsNullOrEmpty(lbl) && TryParseFiniteDouble(item["pos"] ?? item["position"] ?? item["coord"] ?? item["value"], out v))
                            RegisterXAxis(lbl, v);
                    }
                }

                if (obj["y"] is JObject yObj)
                {
                    foreach (var prop in yObj.Properties())
                    {
                        double v;
                        if (TryParseFiniteDouble(prop.Value, out v))
                            RegisterYAxis(prop.Name, v);
                    }
                }
                else if (obj["y"] is JArray yArr)
                {
                    foreach (var item in yArr.OfType<JObject>())
                    {
                        string lbl = (item.Value<string>("label") ?? item.Value<string>("name") ?? item.Value<string>("id") ?? "").Trim();
                        double v;
                        if (!string.IsNullOrEmpty(lbl) && TryParseFiniteDouble(item["pos"] ?? item["position"] ?? item["coord"] ?? item["value"], out v))
                            RegisterYAxis(lbl, v);
                    }
                }

                if (obj["points"] is JObject ptsObj)
                {
                    foreach (var prop in ptsObj.Properties())
                    {
                        XYZ pt;
                        string err;
                        if (TryResolvePoint(prop.Value, out pt, out err, false))
                            RegisterDatumPoint(prop.Name, pt);
                    }
                }
            }
            else if (datumsToken is JArray arr)
            {
                foreach (var item in arr.OfType<JObject>())
                {
                    string name = (item.Value<string>("name") ?? item.Value<string>("label") ?? item.Value<string>("id") ?? "").Trim();
                    if (string.IsNullOrEmpty(name)) continue;

                    string axisKind = (item.Value<string>("axis") ?? "").Trim().ToLowerInvariant();
                    JToken ptTok = item["point"] ?? item["pt"] ?? item["position"];
                    if (ptTok is JArray || ptTok is JObject)
                    {
                        XYZ pt;
                        string err;
                        if (TryResolvePoint(ptTok, out pt, out err, false))
                            RegisterDatumPoint(name, pt);
                        continue;
                    }

                    double pos;
                    if (!TryParseFiniteDouble(item["pos"] ?? item["coord"] ?? item["value"] ?? item["position"], out pos))
                        continue;

                    if (axisKind == "x" || axisKind == "vertical" || axisKind == "v")
                        RegisterXAxis(name, pos);
                    else if (axisKind == "y" || axisKind == "horizontal" || axisKind == "h")
                        RegisterYAxis(name, pos);
                }
            }
        }

        public void IndexDocument(CadDocument doc, BlockRecord primaryBlock = null)
        {
            if (doc == null) return;
            var block = primaryBlock ?? doc.ModelSpace;
            if (block == null) return;

            var axisLines = new List<Line>();
            var shortLabels = new List<Tuple<XY, string>>();

            foreach (var ent in block.Entities)
            {
                if (ent == null) continue;
                IndexEntity(ent);

                if (ent is Line ln)
                {
                    string lay = ln.Layer != null ? (ln.Layer.Name ?? "") : "";
                    double dx = Math.Abs(ln.EndPoint.X - ln.StartPoint.X);
                    double dy = Math.Abs(ln.EndPoint.Y - ln.StartPoint.Y);
                    double len = Math.Sqrt(dx * dx + dy * dy);
                    bool isAxisLayer = !string.IsNullOrEmpty(lay) && AxisLayerRe.IsMatch(lay);
                    bool isCenterLineType = ln.LineType != null && !string.IsNullOrEmpty(ln.LineType.Name) &&
                        (ln.LineType.Name.IndexOf("CENTER", StringComparison.OrdinalIgnoreCase) >= 0 ||
                         ln.LineType.Name.IndexOf("DASHDOT", StringComparison.OrdinalIgnoreCase) >= 0 ||
                         ln.LineType.Name.IndexOf("ШТРИХПУНКТИР", StringComparison.OrdinalIgnoreCase) >= 0);

                    if ((isAxisLayer || isCenterLineType) && len > 1e-3 && (dx < len * 0.02 || dy < len * 0.02))
                    {
                        axisLines.Add(ln);
                    }
                }
                else if (ent is TextEntity te && !string.IsNullOrWhiteSpace(te.Value))
                {
                    string clean = CleanLabel(te.Value);
                    if (IsAxisLabelCandidate(clean))
                        shortLabels.Add(Tuple.Create(new XY(te.InsertPoint.X, te.InsertPoint.Y), clean));
                }
                else if (ent is MText mt && !string.IsNullOrWhiteSpace(mt.Value))
                {
                    string clean = CleanLabel(DwgHelpers.CleanMText(mt.Value));
                    if (IsAxisLabelCandidate(clean))
                        shortLabels.Add(Tuple.Create(new XY(mt.InsertPoint.X, mt.InsertPoint.Y), clean));
                }
                else if (ent is Insert ins && ins.Attributes != null && ins.Attributes.Count > 0)
                {
                    foreach (var attr in ins.Attributes)
                    {
                        if (attr == null || string.IsNullOrWhiteSpace(attr.Value)) continue;
                        string tag = (attr.Tag ?? "").Trim().ToUpperInvariant();
                        if (tag == "AXIS" || tag == "ОСЬ" || tag == "GRID" || tag == "LABEL" ||
                            tag == "AXIS_LABEL" || tag == "AXIS_NAME")
                        {
                            string clean = CleanLabel(attr.Value);
                            if (IsAxisLabelCandidate(clean))
                            {
                                shortLabels.Add(Tuple.Create(new XY(ins.InsertPoint.X, ins.InsertPoint.Y), clean));
                            }
                        }
                    }
                }
            }

            // Auto-pair vertical/horizontal axis lines with nearest short label at either endpoint
            foreach (var ln in axisLines)
            {
                double dx = Math.Abs(ln.EndPoint.X - ln.StartPoint.X);
                double dy = Math.Abs(ln.EndPoint.Y - ln.StartPoint.Y);
                double len = Math.Sqrt(dx * dx + dy * dy);
                double maxLabelDist = Math.Max(150.0, len * 0.25);
                var p1 = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                var p2 = new XY(ln.EndPoint.X, ln.EndPoint.Y);

                string bestLbl = null;
                double bestDist = double.MaxValue;
                foreach (var item in shortLabels)
                {
                    double d1 = Distance(item.Item1, p1);
                    double d2 = Distance(item.Item1, p2);
                    double d = Math.Min(d1, d2);
                    // Also require label close to the axis line perpendicular offset
                    double perp = (dx < dy)
                        ? Math.Abs(item.Item1.X - (ln.StartPoint.X + ln.EndPoint.X) * 0.5)
                        : Math.Abs(item.Item1.Y - (ln.StartPoint.Y + ln.EndPoint.Y) * 0.5);
                    if (d <= maxLabelDist && perp <= Math.Max(100.0, len * 0.12) && d < bestDist)
                    {
                        bestDist = d;
                        bestLbl = item.Item2;
                    }
                }

                if (string.IsNullOrEmpty(bestLbl)) continue;

                if (dx < dy)
                {
                    double xCoord = (ln.StartPoint.X + ln.EndPoint.X) * 0.5;
                    if (!_xAxes.ContainsKey(bestLbl))
                        RegisterXAxis(bestLbl, xCoord);
                }
                else
                {
                    double yCoord = (ln.StartPoint.Y + ln.EndPoint.Y) * 0.5;
                    if (!_yAxes.ContainsKey(bestLbl))
                        RegisterYAxis(bestLbl, yCoord);
                }
            }
        }

        public void IndexEntity(Entity ent)
        {
            if (ent == null) return;
            if (ent.Handle != 0)
            {
                _entitiesByHandle[ent.Handle.ToString("X")] = ent;
            }

            if (ent is Insert ins)
            {
                Box2D box = GeometryMath2D.ComputeEntityBounds(ins, Xform2D.Identity);
                if (ins.Block != null && !string.IsNullOrWhiteSpace(ins.Block.Name))
                {
                    string bName = ins.Block.Name.Trim();
                    if (box.IsValid && !_namedZones.ContainsKey(bName))
                        _namedZones[bName] = box;
                    if (!_namedPoints.ContainsKey(bName))
                        _namedPoints[bName] = ins.InsertPoint;
                }
                if (ins.Attributes != null)
                {
                    foreach (var attr in ins.Attributes)
                    {
                        if (attr == null || string.IsNullOrWhiteSpace(attr.Tag) || string.IsNullOrWhiteSpace(attr.Value))
                            continue;
                        string tag = attr.Tag.Trim().ToUpperInvariant();
                        if (tag == "MARK" || tag == "TAG" || tag == "NAME" || tag == "POS" ||
                            tag == "МАРКА" || tag == "ПОЗ" || tag == "ОБОЗНАЧЕНИЕ" || tag == "ZONE" || tag == "ROOM")
                        {
                            string key = attr.Value.Trim();
                            if (box.IsValid) _namedZones[key] = box;
                            _namedPoints[key] = ins.InsertPoint;
                        }
                    }
                }
            }
        }

        public static string NormalizeHandle(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return "";
            string h = raw.Trim();
            if (h.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
                h = h.Substring(2);
            return h.Trim().ToUpperInvariant();
        }

        public static bool IsSymbolicString(string s)
        {
            if (string.IsNullOrWhiteSpace(s)) return false;
            string t = s.Trim();
            return t.StartsWith("@axis:", StringComparison.OrdinalIgnoreCase)
                || t.StartsWith("@datum:", StringComparison.OrdinalIgnoreCase)
                || t.StartsWith("@point:", StringComparison.OrdinalIgnoreCase)
                || t.StartsWith("@handle:", StringComparison.OrdinalIgnoreCase)
                || t.StartsWith("@bbox:", StringComparison.OrdinalIgnoreCase);
        }

        public static bool LooksLikePointToken(JToken tok)
        {
            if (tok == null || tok.Type == JTokenType.Null) return false;
            if (tok.Type == JTokenType.String)
                return IsSymbolicString(tok.Value<string>());

            if (tok is JArray arr)
            {
                if (arr.Count < 2) return false;
                int limit = Math.Min(3, arr.Count);
                for (int i = 0; i < limit; i++)
                {
                    if (!LooksLikeScalarToken(arr[i])) return false;
                }
                return true;
            }

            if (tok is JObject obj)
            {
                JToken refTok = obj["ref"] ?? obj["anchor"];
                if (refTok != null && refTok.Type == JTokenType.String && IsSymbolicString(refTok.Value<string>()))
                {
                    JToken dxTok = obj["dx"];
                    JToken dyTok = obj["dy"];
                    JToken dzTok = obj["dz"];
                    JToken distTok = obj["dist"] ?? obj["distance"];
                    JToken angTok = obj["angle_deg"] ?? obj["angle"];
                    if (dxTok != null && !LooksLikeScalarToken(dxTok)) return false;
                    if (dyTok != null && !LooksLikeScalarToken(dyTok)) return false;
                    if (dzTok != null && !LooksLikeScalarToken(dzTok)) return false;
                    if (distTok != null && !LooksLikeScalarToken(distTok)) return false;
                    if (angTok != null && !LooksLikeScalarToken(angTok)) return false;
                    return true;
                }

                JToken xTok = obj["x"] ?? obj["X"];
                JToken yTok = obj["y"] ?? obj["Y"];
                JToken zTok = obj["z"] ?? obj["Z"];
                return LooksLikeScalarToken(xTok)
                    && LooksLikeScalarToken(yTok)
                    && (zTok == null || LooksLikeScalarToken(zTok));
            }

            return false;
        }

        public static bool LooksLikeScalarToken(JToken tok)
        {
            if (tok == null || tok.Type == JTokenType.Null) return false;
            if (tok.Type == JTokenType.Float || tok.Type == JTokenType.Integer)
            {
                double v = tok.Value<double>();
                return !double.IsNaN(v) && !double.IsInfinity(v);
            }
            if (tok.Type == JTokenType.String)
            {
                string s = tok.Value<string>();
                if (string.IsNullOrWhiteSpace(s)) return false;
                if (IsSymbolicString(s)) return true;
                double v;
                return double.TryParse(s.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out v)
                    && !double.IsNaN(v) && !double.IsInfinity(v);
            }
            return false;
        }

        public static bool TokenContainsSymbolicAnchor(JToken tok)
        {
            if (tok == null) return false;
            if (tok.Type == JTokenType.String)
                return IsSymbolicString(tok.Value<string>());
            if (tok is JArray arr)
            {
                foreach (var item in arr)
                {
                    if (TokenContainsSymbolicAnchor(item)) return true;
                }
                return false;
            }
            if (tok is JObject obj)
            {
                if (obj["ref"] != null || obj["anchor"] != null) return true;
                return TokenContainsSymbolicAnchor(obj["x"] ?? obj["X"])
                    || TokenContainsSymbolicAnchor(obj["y"] ?? obj["Y"])
                    || TokenContainsSymbolicAnchor(obj["z"] ?? obj["Z"]);
            }
            return false;
        }

        public bool TryResolveScalar(string rawExpr, char preferredAxis, out double value, out string error)
        {
            value = 0.0;
            error = null;
            if (string.IsNullOrWhiteSpace(rawExpr))
            {
                error = "Пустое координатное выражение.";
                return false;
            }

            string expr = rawExpr.Trim();
            double plain;
            if (double.TryParse(expr.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out plain)
                && !double.IsNaN(plain) && !double.IsInfinity(plain))
            {
                value = plain;
                return true;
            }

            if (!IsSymbolicString(expr))
            {
                error = "Некорректное координатное выражение '" + rawExpr + "'.";
                return false;
            }

            // Split base symbol from chained +/- numeric offsets (e.g. "@axis:2+125-25")
            string baseExpr;
            double offset;
            if (!SplitSymbolicAndOffsets(expr, out baseExpr, out offset, out error))
                return false;

            double baseVal;
            if (baseExpr.StartsWith("@axis:", StringComparison.OrdinalIgnoreCase) ||
                baseExpr.StartsWith("@datum:", StringComparison.OrdinalIgnoreCase))
            {
                bool isDatumPrefix = baseExpr.StartsWith("@datum:", StringComparison.OrdinalIgnoreCase);
                string body = baseExpr.Substring(isDatumPrefix ? 7 : 6).Trim();
                char explicitAxis = '\0';
                if (body.StartsWith("X:", StringComparison.OrdinalIgnoreCase))
                {
                    explicitAxis = 'x';
                    body = body.Substring(2).Trim();
                }
                else if (body.StartsWith("Y:", StringComparison.OrdinalIgnoreCase))
                {
                    explicitAxis = 'y';
                    body = body.Substring(2).Trim();
                }

                if (explicitAxis == 'x')
                {
                    if (!_xAxes.TryGetValue(body, out baseVal))
                    {
                        error = "Ось/база X '" + body + "' не найдена (доступно X: " + string.Join(", ", _xAxes.Keys.Take(12)) + ").";
                        return false;
                    }
                }
                else if (explicitAxis == 'y')
                {
                    if (!_yAxes.TryGetValue(body, out baseVal))
                    {
                        error = "Ось/база Y '" + body + "' не найдена (доступно Y: " + string.Join(", ", _yAxes.Keys.Take(12)) + ").";
                        return false;
                    }
                }
                else if (preferredAxis == 'x')
                {
                    XYZ dp;
                    if (_xAxes.TryGetValue(body, out baseVal)) { }
                    else if (_datumPoints.TryGetValue(body, out dp)) baseVal = dp.X;
                    else if (_yAxes.TryGetValue(body, out baseVal)) { }
                    else
                    {
                        error = "Ось/база '" + body + "' не найдена.";
                        return false;
                    }
                }
                else if (preferredAxis == 'y')
                {
                    XYZ dp;
                    if (_yAxes.TryGetValue(body, out baseVal)) { }
                    else if (_datumPoints.TryGetValue(body, out dp)) baseVal = dp.Y;
                    else if (_xAxes.TryGetValue(body, out baseVal)) { }
                    else
                    {
                        error = "Ось/база '" + body + "' не найдена.";
                        return false;
                    }
                }
                else
                {
                    if (!_xAxes.TryGetValue(body, out baseVal) && !_yAxes.TryGetValue(body, out baseVal))
                    {
                        error = "Ось/база '" + body + "' не найдена.";
                        return false;
                    }
                }

                value = baseVal + offset;
                return true;
            }

            if (baseExpr.StartsWith("@handle:", StringComparison.OrdinalIgnoreCase) ||
                baseExpr.StartsWith("@bbox:", StringComparison.OrdinalIgnoreCase))
            {
                // Expect component suffix .x / .y / .z (e.g. "@handle:1A4.start.x")
                int lastDot = baseExpr.LastIndexOf('.');
                if (lastDot < 0 || lastDot >= baseExpr.Length - 1)
                {
                    error = "Для скалярной координаты укажите компонент .x, .y или .z в '" + baseExpr + "'.";
                    return false;
                }
                string comp = baseExpr.Substring(lastDot + 1).Trim().ToLowerInvariant();
                string ptRef = baseExpr;
                if (comp == "x" || comp == "y" || comp == "z")
                {
                    ptRef = baseExpr.Substring(0, lastDot);
                }
                else
                {
                    comp = preferredAxis == 'y' ? "y" : "x";
                }

                XYZ pt;
                if (!TryResolvePointString(ptRef, out pt, out error))
                    return false;

                if (comp == "y") baseVal = pt.Y;
                else if (comp == "z") baseVal = pt.Z;
                else baseVal = pt.X;

                value = baseVal + offset;
                return true;
            }

            error = "Неподдерживаемое скалярное выражение '" + rawExpr + "'.";
            return false;
        }

        public bool TryResolvePoint(JToken tok, out XYZ pt, out string error, bool recordError = true)
        {
            pt = new XYZ(0, 0, 0);
            error = null;
            if (tok == null || tok.Type == JTokenType.Null)
            {
                error = "Пустой токен координаты.";
                return false;
            }

            bool ok = false;
            if (tok.Type == JTokenType.String)
            {
                ok = TryResolvePointString(tok.Value<string>(), out pt, out error);
            }
            else if (tok is JArray arr && arr.Count >= 2)
            {
                double x = 0.0, y = 0.0, z = 0.0;
                ok = TryResolveScalarToken(arr[0], 'x', out x, out error)
                    && TryResolveScalarToken(arr[1], 'y', out y, out error)
                    && (arr.Count < 3 || TryResolveScalarToken(arr[2], '\0', out z, out error));
                if (ok) pt = new XYZ(x, y, z);
            }
            else if (tok is JObject obj)
            {
                JToken refTok = obj["ref"] ?? obj["anchor"];
                if (refTok != null && refTok.Type == JTokenType.String)
                {
                    XYZ basePt;
                    if (TryResolvePointString(refTok.Value<string>(), out basePt, out error))
                    {
                        double dx = 0.0, dy = 0.0, dz = 0.0;
                        bool offOk = true;
                        if (obj["dx"] != null) offOk = offOk && TryResolveScalarToken(obj["dx"], '\0', out dx, out error);
                        if (obj["dy"] != null) offOk = offOk && TryResolveScalarToken(obj["dy"], '\0', out dy, out error);
                        if (obj["dz"] != null) offOk = offOk && TryResolveScalarToken(obj["dz"], '\0', out dz, out error);
                        if (obj["dist"] != null || obj["distance"] != null)
                        {
                            double dist = 0.0, angDeg = 0.0;
                            offOk = offOk && TryResolveScalarToken(obj["dist"] ?? obj["distance"], '\0', out dist, out error);
                            if (obj["angle_deg"] != null || obj["angle"] != null)
                                offOk = offOk && TryResolveScalarToken(obj["angle_deg"] ?? obj["angle"], '\0', out angDeg, out error);
                            double rad = angDeg * Math.PI / 180.0;
                            dx += dist * Math.Cos(rad);
                            dy += dist * Math.Sin(rad);
                        }
                        if (offOk)
                        {
                            pt = new XYZ(basePt.X + dx, basePt.Y + dy, basePt.Z + dz);
                            ok = true;
                        }
                    }
                }
                else
                {
                    double x = 0.0, y = 0.0, z = 0.0;
                    ok = TryResolveScalarToken(obj["x"] ?? obj["X"], 'x', out x, out error)
                        && TryResolveScalarToken(obj["y"] ?? obj["Y"], 'y', out y, out error)
                        && ((obj["z"] ?? obj["Z"]) == null || TryResolveScalarToken(obj["z"] ?? obj["Z"], '\0', out z, out error));
                    if (ok) pt = new XYZ(x, y, z);
                }
            }
            else
            {
                error = "Неподдерживаемый формат координаты: " + tok.Type;
            }

            if (!ok && recordError && TokenContainsSymbolicAnchor(tok))
            {
                RecordUnresolved(tok.ToString(), error);
            }
            return ok;
        }

        private bool TryResolveScalarToken(JToken tok, char preferredAxis, out double value, out string error)
        {
            value = 0.0;
            error = null;
            if (tok == null || tok.Type == JTokenType.Null)
            {
                error = "Отсутствует числовое значение координаты.";
                return false;
            }
            if (tok.Type == JTokenType.Float || tok.Type == JTokenType.Integer)
            {
                double v = tok.Value<double>();
                if (double.IsNaN(v) || double.IsInfinity(v))
                {
                    error = "Неконечное значение координаты.";
                    return false;
                }
                value = v;
                return true;
            }
            return TryResolveScalar(tok.ToString(), preferredAxis, out value, out error);
        }

        private bool TryResolvePointString(string rawExpr, out XYZ pt, out string error)
        {
            pt = new XYZ(0, 0, 0);
            error = null;
            if (string.IsNullOrWhiteSpace(rawExpr))
            {
                error = "Пустая строка привязки.";
                return false;
            }

            string expr = rawExpr.Trim();

            if (expr.StartsWith("@axis:", StringComparison.OrdinalIgnoreCase))
            {
                string body = expr.Substring(6).Trim();
                int comma = body.IndexOf(',');
                if (comma > 0)
                {
                    string xExpr = body.Substring(0, comma).Trim();
                    string yExpr = body.Substring(comma + 1).Trim();
                    if (!xExpr.StartsWith("@", StringComparison.Ordinal)) xExpr = "@axis:" + xExpr;
                    if (!yExpr.StartsWith("@", StringComparison.Ordinal)) yExpr = "@axis:" + yExpr;
                    double x, y;
                    if (TryResolveScalar(xExpr, 'x', out x, out error) && TryResolveScalar(yExpr, 'y', out y, out error))
                    {
                        pt = new XYZ(x, y, 0.0);
                        return true;
                    }
                    return false;
                }
                error = "Одиночная ось '" + expr + "' не задаёт 2D-точку. Используйте [\"@axis:X\", \"@axis:Y\"] или \"@axis:X,Y\".";
                return false;
            }

            if (expr.StartsWith("@datum:", StringComparison.OrdinalIgnoreCase) ||
                expr.StartsWith("@point:", StringComparison.OrdinalIgnoreCase))
            {
                string name = expr.Substring(7).Trim();
                if (_datumPoints.TryGetValue(name, out pt) || _namedPoints.TryGetValue(name, out pt))
                    return true;
                error = "Именованная точка/база '" + name + "' не найдена.";
                return false;
            }

            if (expr.StartsWith("@handle:", StringComparison.OrdinalIgnoreCase))
            {
                string body = expr.Substring(8).Trim();
                int dot = body.IndexOf('.');
                string hRaw = dot >= 0 ? body.Substring(0, dot) : body;
                string anchor = dot >= 0 ? body.Substring(dot + 1).Trim().ToLowerInvariant() : "center";
                string hKey = NormalizeHandle(hRaw);
                Entity ent;
                if (!_entitiesByHandle.TryGetValue(hKey, out ent))
                {
                    error = "Объект с handle '" + hRaw + "' не найден в документе.";
                    return false;
                }
                if (!TryGetEntityAnchor(ent, anchor, out pt))
                {
                    error = "Неизвестный якорь '" + anchor + "' для объекта handle=" + hKey + ".";
                    return false;
                }
                return true;
            }

            if (expr.StartsWith("@bbox:", StringComparison.OrdinalIgnoreCase))
            {
                string body = expr.Substring(6).Trim();
                int dot = body.IndexOf('.');
                string idRaw = dot >= 0 ? body.Substring(0, dot) : body;
                string anchor = dot >= 0 ? body.Substring(dot + 1).Trim().ToLowerInvariant() : "center";

                Box2D box = Box2D.Empty;
                Entity ent;
                string hKey = NormalizeHandle(idRaw);
                if (_entitiesByHandle.TryGetValue(hKey, out ent))
                {
                    box = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                }
                else if (!_namedZones.TryGetValue(idRaw.Trim(), out box))
                {
                    error = "Объект или зона '" + idRaw + "' не найдены для @bbox.";
                    return false;
                }
                if (!box.IsValid)
                {
                    error = "Не удалось вычислить габарит (bbox) для '" + idRaw + "'.";
                    return false;
                }
                if (!TryGetBoxAnchor(box, anchor, out pt))
                {
                    error = "Неизвестный якорь габарита '" + anchor + "' для '" + idRaw + "'.";
                    return false;
                }
                return true;
            }

            error = "Неизвестный формат привязки '" + rawExpr + "'.";
            return false;
        }

        public static bool TryGetBoxAnchor(Box2D box, string anchorName, out XYZ pt)
        {
            pt = new XYZ(0, 0, 0);
            if (!box.IsValid) return false;
            string a = (anchorName ?? "center").Trim().ToLowerInvariant();
            double mx = (box.MinX + box.MaxX) * 0.5;
            double my = (box.MinY + box.MaxY) * 0.5;
            switch (a)
            {
                case "center":
                case "mid":
                case "c":
                    pt = new XYZ(mx, my, 0.0);
                    return true;
                case "sw":
                case "min":
                case "bottom_left":
                    pt = new XYZ(box.MinX, box.MinY, 0.0);
                    return true;
                case "se":
                case "bottom_right":
                    pt = new XYZ(box.MaxX, box.MinY, 0.0);
                    return true;
                case "nw":
                case "top_left":
                    pt = new XYZ(box.MinX, box.MaxY, 0.0);
                    return true;
                case "ne":
                case "max":
                case "top_right":
                    pt = new XYZ(box.MaxX, box.MaxY, 0.0);
                    return true;
                case "n":
                case "top":
                    pt = new XYZ(mx, box.MaxY, 0.0);
                    return true;
                case "s":
                case "bottom":
                    pt = new XYZ(mx, box.MinY, 0.0);
                    return true;
                case "e":
                case "right":
                    pt = new XYZ(box.MaxX, my, 0.0);
                    return true;
                case "w":
                case "left":
                    pt = new XYZ(box.MinX, my, 0.0);
                    return true;
                default:
                    return false;
            }
        }

        public static bool TryGetEntityAnchor(Entity ent, string anchorName, out XYZ pt)
        {
            pt = new XYZ(0, 0, 0);
            if (ent == null) return false;
            string a = (anchorName ?? "center").Trim().ToLowerInvariant();

            if (ent is Line ln)
            {
                if (a == "start") { pt = ln.StartPoint; return true; }
                if (a == "end") { pt = ln.EndPoint; return true; }
                if (a == "mid" || a == "center" || a == "c")
                {
                    pt = new XYZ(
                        (ln.StartPoint.X + ln.EndPoint.X) * 0.5,
                        (ln.StartPoint.Y + ln.EndPoint.Y) * 0.5,
                        (ln.StartPoint.Z + ln.EndPoint.Z) * 0.5);
                    return true;
                }
            }
            else if (ent is Circle circ)
            {
                if (a == "center" || a == "mid" || a == "c") { pt = circ.Center; return true; }
                if (a == "n" || a == "top") { pt = new XYZ(circ.Center.X, circ.Center.Y + circ.Radius, circ.Center.Z); return true; }
                if (a == "s" || a == "bottom") { pt = new XYZ(circ.Center.X, circ.Center.Y - circ.Radius, circ.Center.Z); return true; }
                if (a == "e" || a == "right" || a == "start" || a == "end") { pt = new XYZ(circ.Center.X + circ.Radius, circ.Center.Y, circ.Center.Z); return true; }
                if (a == "w" || a == "left") { pt = new XYZ(circ.Center.X - circ.Radius, circ.Center.Y, circ.Center.Z); return true; }
            }
            else if (ent is Arc arc)
            {
                if (a == "center" || a == "c") { pt = arc.Center; return true; }
                if (a == "start")
                {
                    pt = new XYZ(arc.Center.X + arc.Radius * Math.Cos(arc.StartAngle),
                                 arc.Center.Y + arc.Radius * Math.Sin(arc.StartAngle),
                                 arc.Center.Z);
                    return true;
                }
                if (a == "end")
                {
                    pt = new XYZ(arc.Center.X + arc.Radius * Math.Cos(arc.EndAngle),
                                 arc.Center.Y + arc.Radius * Math.Sin(arc.EndAngle),
                                 arc.Center.Z);
                    return true;
                }
                if (a == "mid")
                {
                    double sweep = arc.EndAngle - arc.StartAngle;
                    while (sweep < 0) sweep += 2.0 * Math.PI;
                    double midAng = arc.StartAngle + sweep * 0.5;
                    pt = new XYZ(arc.Center.X + arc.Radius * Math.Cos(midAng),
                                 arc.Center.Y + arc.Radius * Math.Sin(midAng),
                                 arc.Center.Z);
                    return true;
                }
            }
            else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count > 0)
            {
                if (a == "start")
                {
                    var v0 = lwp.Vertices[0].Location;
                    pt = new XYZ(v0.X, v0.Y, lwp.Elevation);
                    return true;
                }
                if (a == "end")
                {
                    var vN = lwp.Vertices[lwp.Vertices.Count - 1].Location;
                    pt = new XYZ(vN.X, vN.Y, lwp.Elevation);
                    return true;
                }
                if (a == "mid")
                {
                    if (!lwp.IsClosed && lwp.Vertices.Count >= 2)
                    {
                        double total = 0.0;
                        for (int i = 0; i < lwp.Vertices.Count - 1; i++)
                            total += Distance(lwp.Vertices[i].Location, lwp.Vertices[i + 1].Location);
                        double half = total * 0.5;
                        double acc = 0.0;
                        for (int i = 0; i < lwp.Vertices.Count - 1; i++)
                        {
                            var p0 = lwp.Vertices[i].Location;
                            var p1 = lwp.Vertices[i + 1].Location;
                            double seg = Distance(p0, p1);
                            if (seg > 1e-12 && acc + seg >= half)
                            {
                                double t = (half - acc) / seg;
                                pt = new XYZ(p0.X + (p1.X - p0.X) * t, p0.Y + (p1.Y - p0.Y) * t, lwp.Elevation);
                                return true;
                            }
                            acc += seg;
                        }
                    }
                }
            }
            else if (ent is Polyline2D p2 && p2.Vertices != null && p2.Vertices.Count > 0)
            {
                if (a == "start") { pt = p2.Vertices[0].Location; return true; }
                if (a == "end") { pt = p2.Vertices[p2.Vertices.Count - 1].Location; return true; }
            }
            else if (ent is Polyline3D p3 && p3.Vertices != null && p3.Vertices.Count > 0)
            {
                if (a == "start") { pt = p3.Vertices[0].Location; return true; }
                if (a == "end") { pt = p3.Vertices[p3.Vertices.Count - 1].Location; return true; }
            }
            else if (ent is Insert ins)
            {
                if (a == "ins" || a == "insert" || a == "start" || a == "end" || a == "mid")
                {
                    pt = ins.InsertPoint;
                    return true;
                }
            }
            else if (ent is TextEntity te)
            {
                if (a == "ins" || a == "insert" || a == "start" || a == "end" || a == "mid")
                {
                    pt = te.InsertPoint;
                    return true;
                }
            }
            else if (ent is MText mt)
            {
                if (a == "ins" || a == "insert" || a == "start" || a == "end" || a == "mid")
                {
                    pt = mt.InsertPoint;
                    return true;
                }
            }

            Box2D box = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
            if (box.IsValid && TryGetBoxAnchor(box, a, out pt))
                return true;

            return false;
        }

        private static bool SplitSymbolicAndOffsets(string expr, out string baseExpr, out double totalOffset, out string error)
        {
            baseExpr = expr;
            totalOffset = 0.0;
            error = null;

            int colon = expr.IndexOf(':');
            if (colon < 0)
            {
                error = "Некорректное выражение '" + expr + "'.";
                return false;
            }

            // Scan after the prefix colon for +/- followed by a numeric offset literal
            int idx = colon + 1;
            int splitPos = -1;
            for (int i = idx + 1; i < expr.Length; i++)
            {
                char c = expr[i];
                if (c == '+' || c == '-')
                {
                    // Avoid splitting scientific notation inside already-numeric segment
                    string tail = expr.Substring(i).Trim();
                    if (LooksLikeOffsetChain(tail))
                    {
                        splitPos = i;
                        break;
                    }
                }
            }

            if (splitPos < 0)
            {
                baseExpr = expr.Trim();
                return true;
            }

            baseExpr = expr.Substring(0, splitPos).Trim();
            string offStr = expr.Substring(splitPos).Trim().Replace(',', '.');

            // Parse chained +/- numbers (e.g. "+125-25.5")
            int p = 0;
            while (p < offStr.Length)
            {
                while (p < offStr.Length && char.IsWhiteSpace(offStr[p])) p++;
                if (p >= offStr.Length) break;
                double sign = 1.0;
                if (offStr[p] == '+') { sign = 1.0; p++; }
                else if (offStr[p] == '-') { sign = -1.0; p++; }
                else
                {
                    error = "Некорректное смещение в выражении '" + expr + "'.";
                    return false;
                }
                while (p < offStr.Length && char.IsWhiteSpace(offStr[p])) p++;
                int numStart = p;
                while (p < offStr.Length && (char.IsDigit(offStr[p]) || offStr[p] == '.')) p++;
                if (p == numStart)
                {
                    error = "Ожидалось число после знака смещения в '" + expr + "'.";
                    return false;
                }
                double term;
                if (!double.TryParse(offStr.Substring(numStart, p - numStart), NumberStyles.Float, CultureInfo.InvariantCulture, out term))
                {
                    error = "Не удалось прочитать числовое смещение в '" + expr + "'.";
                    return false;
                }
                totalOffset += sign * term;
            }
            return true;
        }

        private static bool LooksLikeOffsetChain(string s)
        {
            if (string.IsNullOrEmpty(s)) return false;
            if (s[0] != '+' && s[0] != '-') return false;
            bool hasDigit = false;
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (char.IsDigit(c)) hasDigit = true;
                else if (c == '+' || c == '-' || c == '.' || c == ',' || char.IsWhiteSpace(c)) { }
                else return false;
            }
            return hasDigit;
        }

        private static bool TryParseFiniteDouble(JToken tok, out double val)
        {
            val = 0.0;
            if (tok == null || tok.Type == JTokenType.Null) return false;
            if (tok.Type == JTokenType.Float || tok.Type == JTokenType.Integer)
            {
                val = tok.Value<double>();
                return !double.IsNaN(val) && !double.IsInfinity(val);
            }
            string s = tok.ToString().Trim().Replace(',', '.');
            return double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out val)
                && !double.IsNaN(val) && !double.IsInfinity(val);
        }

        private static string CleanLabel(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return "";
            string s = raw.Trim();
            s = Regex.Replace(s, @"\\[A-Za-z][^;]*;", "");
            s = s.Replace("{", "").Replace("}", "").Trim();
            return s;
        }

        private static bool IsAxisLabelCandidate(string lbl)
        {
            if (string.IsNullOrEmpty(lbl) || lbl.Length > 12) return false;
            if (lbl.IndexOf('\n') >= 0 || lbl.IndexOf(' ') >= 0) return false;
            return true;
        }

        private static double Distance(XY a, XY b)
        {
            double dx = b.X - a.X;
            double dy = b.Y - a.Y;
            return Math.Sqrt(dx * dx + dy * dy);
        }
    }
}
