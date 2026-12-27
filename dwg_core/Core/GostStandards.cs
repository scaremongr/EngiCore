using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using CSMath;

namespace AiDwgCore.Core
{
    public struct PaperSizeMm
    {
        public string FormatName;
        public double WidthMm;
        public double HeightMm;
        public bool IsLandscape;
    }

    /// <summary>
    /// Deterministic implementation of Russian engineering drawing standards:
    /// GOST 2.301-68 (formats), GOST 2.302-68 (scales), GOST 2.303-68 (linetypes & weights),
    /// GOST 2.304-81 (type B italic font), GOST 2.306-68 (material hatches),
    /// GOST 2.307-2011 & GOST R 21.101-2020 (SPDS dimensions, axes, layers).
    /// </summary>
    internal static class GostStandards
    {
        // GOST R 21.101-2020 p. 5.2.3: Russian uppercase letters excluding Ё, З, Й, О, Х, Ц, Ч, Щ, Ъ, Ы, Ь
        private static readonly string[] SpdsAlphabet =
        {
            "А", "Б", "В", "Г", "Д", "Е", "Ж", "И", "К", "Л", "М",
            "Н", "П", "Р", "С", "Т", "У", "Ф", "Ш", "Э", "Ю", "Я"
        };

        public static string GetSpdsAxisLetter(int zeroBasedIndex)
        {
            if (zeroBasedIndex < 0) zeroBasedIndex = 0;
            if (zeroBasedIndex < SpdsAlphabet.Length)
                return SpdsAlphabet[zeroBasedIndex];
            // GOST R 21.101: after the letters of the alphabet come АА, ББ, ВВ.
            string letter = SpdsAlphabet[zeroBasedIndex % SpdsAlphabet.Length];
            return string.Concat(Enumerable.Repeat(letter, zeroBasedIndex / SpdsAlphabet.Length + 1));
        }

        public static PaperSizeMm ResolvePaperSize(string formatSpec, bool? landscapeOverride = null, double customW = 0, double customH = 0)
        {
            if (customW > 50 && customH > 50)
            {
                return new PaperSizeMm
                {
                    FormatName = "Custom",
                    WidthMm = customW,
                    HeightMm = customH,
                    IsLandscape = customW >= customH
                };
            }

            string raw = (formatSpec ?? "A3").Trim().ToUpperInvariant().Replace("А", "A").Replace("Х", "X").Replace("*", "X").Replace("×", "X");
            int mult = 1;
            string baseFmt = raw;
            int xIdx = raw.IndexOf('X');
            if (xIdx > 0 && !raw.StartsWith("ANSI", StringComparison.OrdinalIgnoreCase) && !raw.StartsWith("ARCH", StringComparison.OrdinalIgnoreCase))
            {
                baseFmt = raw.Substring(0, xIdx).Trim();
                if (!int.TryParse(raw.Substring(xIdx + 1).Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out mult) || mult < 1)
                    mult = 1;
            }

            string normKey = baseFmt.Replace("-", "_").Replace(" ", "_");
            while (normKey.Contains("__"))
                normKey = normKey.Replace("__", "_");

            double shortSide, longSide;
            bool portraitDefault = false;
            switch (normKey)
            {
                case "A4": shortSide = 210.0; longSide = 297.0; baseFmt = "A4"; portraitDefault = true; break;
                case "A3": shortSide = 297.0; longSide = 420.0; baseFmt = "A3"; break;
                case "A2": shortSide = 420.0; longSide = 594.0; baseFmt = "A2"; break;
                case "A1": shortSide = 594.0; longSide = 841.0; baseFmt = "A1"; break;
                case "A0": shortSide = 841.0; longSide = 1189.0; baseFmt = "A0"; break;

                case "ANSI_A":
                case "ANSIA":
                case "LETTER":
                    shortSide = 215.9; longSide = 279.4; baseFmt = "ANSI_A"; portraitDefault = true; break;
                case "ANSI_B":
                case "ANSIB":
                case "TABLOID":
                case "LEDGER":
                    shortSide = 279.4; longSide = 431.8; baseFmt = "ANSI_B"; break;
                case "ANSI_C":
                case "ANSIC":
                    shortSide = 431.8; longSide = 558.8; baseFmt = "ANSI_C"; break;
                case "ANSI_D":
                case "ANSID":
                    shortSide = 558.8; longSide = 863.6; baseFmt = "ANSI_D"; break;
                case "ANSI_E":
                case "ANSIE":
                    shortSide = 863.6; longSide = 1117.6; baseFmt = "ANSI_E"; break;

                case "ARCH_A":
                case "ARCHA":
                    shortSide = 228.6; longSide = 304.8; baseFmt = "ARCH_A"; portraitDefault = true; break;
                case "ARCH_B":
                case "ARCHB":
                    shortSide = 304.8; longSide = 457.2; baseFmt = "ARCH_B"; break;
                case "ARCH_C":
                case "ARCHC":
                    shortSide = 457.2; longSide = 609.6; baseFmt = "ARCH_C"; break;
                case "ARCH_D":
                case "ARCHD":
                    shortSide = 609.6; longSide = 914.4; baseFmt = "ARCH_D"; break;
                case "ARCH_E":
                case "ARCHE":
                    shortSide = 914.4; longSide = 1219.2; baseFmt = "ARCH_E"; break;

                default:
                    if (normKey.Length > 0) BuildNotes.Warn($"Формат листа «{formatSpec}» неизвестен, взят A3. Для своего размера задайте width_mm и height_mm.");
                    shortSide = 297.0; longSide = 420.0; baseFmt = "A3"; break;
            }

            if (mult > 1)
            {
                double h = longSide;
                double w = shortSide * mult;
                // GOST 2.301-68, table 2: the sizes are not exact multiples of the rounded short side.
                if (baseFmt.Length == 2 && baseFmt[0] == 'A')
                {
                    if (DerivedFormats.TryGetValue($"{baseFmt}x{mult}", out double exact)) w = exact;
                    else BuildNotes.Warn($"Формата «{baseFmt}x{mult}» нет в ГОСТ 2.301-68, лист {w:0}×{h:0} мм нестандартный.");
                }
                bool land = landscapeOverride ?? true;
                return new PaperSizeMm
                {
                    FormatName = $"{baseFmt}x{mult}",
                    WidthMm = land ? Math.Max(w, h) : Math.Min(w, h),
                    HeightMm = land ? Math.Min(w, h) : Math.Max(w, h),
                    IsLandscape = land
                };
            }

            bool isLand = landscapeOverride ?? !portraitDefault;
            return new PaperSizeMm
            {
                FormatName = baseFmt,
                WidthMm = isLand ? longSide : shortSide,
                HeightMm = isLand ? shortSide : longSide,
                IsLandscape = isLand
            };
        }

        private static readonly Dictionary<string, double> DerivedFormats = new Dictionary<string, double>
        {
            ["A0x2"] = 1682, ["A0x3"] = 2523,
            ["A1x3"] = 1783, ["A1x4"] = 2378,
            ["A2x3"] = 1261, ["A2x4"] = 1682, ["A2x5"] = 2102,
            ["A3x3"] = 891, ["A3x4"] = 1189, ["A3x5"] = 1486, ["A3x6"] = 1783, ["A3x7"] = 2080,
            ["A4x3"] = 630, ["A4x4"] = 841, ["A4x5"] = 1051, ["A4x6"] = 1261, ["A4x7"] = 1471, ["A4x8"] = 1682, ["A4x9"] = 1892
        };

        /// <summary>Scales of GOST 2.302-68 that the program chooses itself, as denominators (0.5 is 2:1).</summary>
        public static readonly double[] PreferredScales = { 0.1, 0.2, 0.25, 0.4, 0.5, 1, 2, 5, 10, 20, 25, 50, 100, 200, 400, 500, 1000, 2000, 5000, 10000, 20000, 25000, 50000 };

        /// <summary>
        /// Parses drafting scale specification ("1:100", "1/100", "M 1:50", "100", "2:1", "0.01")
        /// into scale denominator M where 1 mm on paper = M units in ModelSpace.
        /// </summary>
        public static double ParseScaleDenominator(string scaleStr, double fallback = 100.0)
        {
            if (string.IsNullOrWhiteSpace(scaleStr)) return fallback;
            var s = scaleStr.Trim().Replace("М", "").Replace("M", "").Replace("м", "").Replace("m", "").Trim();
            int sep = s.IndexOf(':');
            if (sep <= 0) sep = s.IndexOf('/');
            if (sep > 0)
            {
                if (double.TryParse(s.Substring(0, sep).Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double num) &&
                    double.TryParse(s.Substring(sep + 1).Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double den) &&
                    num > 1e-9 && den > 1e-9)
                {
                    return den / num;
                }
            }
            if (double.TryParse(s.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double val) && val > 1e-9)
            {
                // If user passed 0.01 meaning 1:100, invert; if >= 0.2 treat as denominator (supports 2:1 = 0.5, 5:1 = 0.2)
                if (val < 0.2) return 1.0 / val;
                return val;
            }
            return fallback;
        }

        /// <summary>
        /// Parses a JSON scale token (string like "1:100" / "2:1" / "1/50" or numeric 100 / 0.5 / 0.01).
        /// </summary>
        public static double ParseScaleDenominator(Newtonsoft.Json.Linq.JToken token, double fallback = 100.0)
        {
            if (token == null || token.Type == Newtonsoft.Json.Linq.JTokenType.Null || token.Type == Newtonsoft.Json.Linq.JTokenType.Undefined)
                return fallback;
            if (token.Type == Newtonsoft.Json.Linq.JTokenType.Integer || token.Type == Newtonsoft.Json.Linq.JTokenType.Float)
            {
                double val = (double)token;
                if (double.IsNaN(val) || double.IsInfinity(val) || val <= 1e-9)
                    return fallback;
                return val < 0.2 ? 1.0 / val : val;
            }
            return ParseScaleDenominator(token.ToString(), fallback);
        }

        public static string FormatScaleLabel(double denom)
        {
            // Rows of GOST 2.302 have fractional terms (1:2,5 and 2,5:1); a measured 99.9 is still 100.
            string Term(double v)
            {
                double whole = Math.Round(v);
                return (v >= 100.0 || Math.Abs(v - whole) < 0.005 * v ? whole.ToString("0", CultureInfo.InvariantCulture)
                    : v.ToString("0.##", CultureInfo.InvariantCulture)).Replace('.', ',');
            }
            return denom >= 0.995 ? "1:" + Term(Math.Max(1.0, denom)) : Term(1.0 / Math.Max(1e-6, denom)) + ":1";
        }

        public static void EnsureGostLineTypes(CadDocument doc)
        {
            if (doc == null) return;
            EnsureDashedLineType(doc, "DASHED", "Штриховая ГОСТ 2.303", new[] { 4.0, -1.5 });
            EnsureDashedLineType(doc, "HIDDEN", "Невидимая штриховая", new[] { 3.0, -1.5 });
            EnsureDashedLineType(doc, "CENTER", "Осевая штрихпунктирная ГОСТ 2.303", new[] { 14.0, -2.0, 1.0, -2.0 });
            EnsureDashedLineType(doc, "DASHDOT", "Штрихпунктирная тонкая ГОСТ 2.303", new[] { 12.0, -2.0, 0.8, -2.0 });
            EnsureDashedLineType(doc, "PHANTOM", "Штрихпунктирная с двумя точками ГОСТ 2.303", new[] { 14.0, -2.0, 0.8, -1.5, 0.8, -2.0 });
            EnsureDashedLineType(doc, "DOT", "Пунктирная", new[] { 0.6, -1.4 });
        }

        public static LineType EnsureDashedLineType(CadDocument doc, string name, string desc, double[] segmentsMm)
        {
            var existing = doc.LineTypes.FirstOrDefault(lt => lt.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var ltNew = new LineType(name) { Description = desc };
            foreach (double segLen in segmentsMm)
            {
                ltNew.AddSegment(new LineType.Segment { Length = segLen });
            }
            doc.LineTypes.Add(ltNew);
            return ltNew;
        }

        public static LineType ResolveLineType(CadDocument doc, string name)
        {
            if (doc == null || string.IsNullOrWhiteSpace(name)) return doc?.LineTypes["Continuous"];
            EnsureGostLineTypes(doc);

            string norm = name.Trim().ToUpperInvariant();
            if (norm == "CONTINUOUS" || norm == "BYLAYER" || norm == "СПЛОШНАЯ")
                return doc.LineTypes.FirstOrDefault(l => l.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase));
            if (norm.Contains("AXIS") || norm.Contains("ОСЕВ") || norm == "CENTER" || norm == "DASHDOT" || norm == "ШТРИХПУНКТИРНАЯ")
                return doc.LineTypes.FirstOrDefault(l => l.Name.Equals("CENTER", StringComparison.OrdinalIgnoreCase));
            if (norm.Contains("DASH") || norm.Contains("ШТРИХ") || norm == "HIDDEN")
                return doc.LineTypes.FirstOrDefault(l => l.Name.Equals("DASHED", StringComparison.OrdinalIgnoreCase));
            if (norm.Contains("PHANTOM") || norm.Contains("ДВУМЯ"))
                return doc.LineTypes.FirstOrDefault(l => l.Name.Equals("PHANTOM", StringComparison.OrdinalIgnoreCase));
            if (norm == "DOT" || norm.Contains("ТОЧ"))
                return doc.LineTypes.FirstOrDefault(l => l.Name.Equals("DOT", StringComparison.OrdinalIgnoreCase));

            return doc.LineTypes.FirstOrDefault(l => l.Name.Equals(name.Trim(), StringComparison.OrdinalIgnoreCase))
                   ?? doc.LineTypes.FirstOrDefault(l => l.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase));
        }

        /// <summary>
        /// Resolves effective dash array in drawing units for an entity/layer, or null for solid Continuous line.
        /// </summary>
        public static double[] ResolveDashPatternUnits(Entity ent, LineType lt, double globalLtScale = 1.0)
        {
            if (ent == null) return null;
            if (lt == null || lt.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase))
                return null;

            double scale = (ent.LineTypeScale > 1e-9 ? ent.LineTypeScale : 1.0) * (globalLtScale > 1e-9 ? globalLtScale : 1.0);
            if (lt.Segments != null)
            {
                var list = new List<double>();
                foreach (var s in lt.Segments)
                {
                    // A zero length is a dot: its size on paper comes from the line weight.
                    list.Add(Math.Abs(s.Length) * scale);
                }
                if (list.Count >= 2 && list.Sum() > 0)
                {
                    if (list.Count % 2 != 0) list.Add(list[list.Count - 1]);
                    return list.ToArray();
                }
            }

            // Named fallback if ACadSharp imported linetype name without explicit segment array
            string n = lt.Name.ToUpperInvariant();
            if (n.Contains("CENTER") || n.Contains("DASHDOT") || n.Contains("ОСЕВ"))
                return new[] { 14.0 * scale, 2.0 * scale, 1.0 * scale, 2.0 * scale };
            if (n.Contains("PHANTOM"))
                return new[] { 14.0 * scale, 2.0 * scale, 0.8 * scale, 1.5 * scale, 0.8 * scale, 2.0 * scale };
            if (n.Contains("DASH") || n.Contains("HIDDEN") || n.Contains("ACAD_ISO02"))
                return new[] { 4.0 * scale, 1.5 * scale };
            if (n.Contains("DOT"))
                return new[] { 0.6 * scale, 1.4 * scale };

            return null;
        }

        public static double ResolveLineWeightMm(Entity ent, Layer effectiveLayer, double? blockWeight = null)
        {
            LineWeightType lw = ent?.LineWeight ?? LineWeightType.ByLayer;
            if (lw == LineWeightType.ByBlock && blockWeight.HasValue) return blockWeight.Value;
            if (lw == LineWeightType.ByLayer || lw == LineWeightType.ByBlock)
                lw = effectiveLayer?.LineWeight ?? ent?.Layer?.LineWeight ?? LineWeightType.Default;

            int val = (int)lw;
            if (val > 0 && val <= 211)
                return val / 100.0; // ACadSharp LineWeightType enum values are hundredths of mm (e.g. W50 = 50 -> 0.50 mm)

            // Heuristic default by layer role per GOST 2.303
            string lyr = (effectiveLayer?.Name ?? ent?.Layer?.Name ?? "").ToUpperInvariant();
            if (lyr.Contains("РАМК") || lyr.Contains("FRAME") || lyr.Contains("СТЕН") || lyr.Contains("WALL") || lyr.Contains("КОНСТР"))
                return 0.50;
            if (lyr.Contains("ОС") || lyr.Contains("AXIS") || lyr.Contains("РАЗМ") || lyr.Contains("DIM") || lyr.Contains("ШТРИХ") || lyr.Contains("HATCH"))
                return 0.18;
            return 0.25;
        }

        public static LineWeightType MillimetersToLineWeight(double mm)
        {
            int target = (int)Math.Round(mm * 100.0);
            int[] standard = { 0, 5, 9, 13, 15, 18, 20, 25, 30, 35, 40, 50, 53, 60, 70, 80, 90, 100, 106, 120, 140, 158, 200, 211 };
            int best = 25;
            int bestDiff = int.MaxValue;
            foreach (int s in standard)
            {
                int diff = Math.Abs(s - target);
                if (diff < bestDiff) { bestDiff = diff; best = s; }
            }
            return (LineWeightType)best;
        }

        public static TextStyle EnsureGostTextStyle(CadDocument doc, string styleName = "GOST_2304")
        {
            if (doc == null) return null;
            var existing = doc.TextStyles.FirstOrDefault(ts => ts.Name.Equals(styleName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var tsNew = new TextStyle(styleName)
            {
                Filename = "isocpeur.ttf",
                TrueType = FontFlags.Regular,
                Width = 0.85,
                ObliqueAngle = 15.0 * Math.PI / 180.0
            };
            // Attach native AutoCAD TrueType ExtendedData (1001 ACAD / 1000 family / 1071 pitch&family flags)
            // so AutoCAD and nanoCAD never fall back to txt.shx on Cyrillic text.
            try
            {
                var acadApp = doc.AppIds.FirstOrDefault(a => a != null && a.Name.Equals("ACAD", StringComparison.OrdinalIgnoreCase));
                if (acadApp == null)
                {
                    acadApp = new AppId("ACAD");
                    doc.AppIds.Add(acadApp);
                }
                var xdata = new ACadSharp.XData.ExtendedData();
                xdata.Records.Add(new ACadSharp.XData.ExtendedDataString("ISOCPEUR"));
                xdata.Records.Add(new ACadSharp.XData.ExtendedDataInteger32(34)); // Swiss variable-pitch TrueType
                tsNew.ExtendedData.Add(acadApp, xdata);
            }
            catch { }
            doc.TextStyles.Add(tsNew);
            return tsNew;
        }

        public static Layer EnsureLayer(
            CadDocument doc,
            string name,
            short colorIndex = 7,
            double lineWeightMm = 0.25,
            string lineTypeName = "Continuous",
            bool plottable = true)
        {
            if (doc == null) return null;
            if (string.IsNullOrWhiteSpace(name)) name = "0";
            var existing = doc.Layers.FirstOrDefault(l => l.Name.Equals(name.Trim(), StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            EnsureGostLineTypes(doc);
            var lt = ResolveLineType(doc, lineTypeName);
            short safeColor = (colorIndex >= 1 && colorIndex <= 255) ? colorIndex : (short)7;
            var layer = new Layer(name.Trim())
            {
                Color = new Color(safeColor),
                LineWeight = lineWeightMm > 0 ? MillimetersToLineWeight(lineWeightMm) : LineWeightType.Default,
                PlotFlag = plottable
            };
            if (lt != null) layer.LineType = lt;
            doc.Layers.Add(layer);
            return layer;
        }

        /// <summary>
        /// ACadSharp rejects Color.ByLayer (256) and Color.ByBlock (0) on Layer.Color.
        /// Always sanitize parsed colors before assigning to Layer.Color.
        /// </summary>
        public static Color SanitizeLayerColor(Color c, short fallbackIndex = 7)
        {
            short fb = (fallbackIndex >= 1 && fallbackIndex <= 255) ? fallbackIndex : (short)7;
            if (c.IsByLayer || c.IsByBlock)
                return new Color(fb);
            if (!c.IsTrueColor && (c.Index < 1 || c.Index > 255))
                return new Color(fb);
            return c;
        }

        public static void EnsureStandardSpdsLayers(CadDocument doc)
        {
            if (doc == null) return;
            EnsureGostLineTypes(doc);
            EnsureLayer(doc, "СПДС_Оси", 1, 0.18, "CENTER");
            EnsureLayer(doc, "СПДС_Размеры", 8, 0.18, "Continuous");
            EnsureLayer(doc, "СПДС_Текст", 7, 0.25, "Continuous");
            EnsureLayer(doc, "СПДС_Выноски", 8, 0.18, "Continuous");
            EnsureLayer(doc, "СПДС_Таблицы", 7, 0.25, "Continuous");
            EnsureLayer(doc, "СПДС_Штамп", 7, 0.50, "Continuous");
            EnsureLayer(doc, "СПДС_Штамп_Тонкие", 7, 0.20, "Continuous");
            EnsureLayer(doc, "СПДС_ВидовыеЭкраны", 8, 0.09, "Continuous", plottable: false);
            EnsureLayer(doc, "СПДС_Изменения", 1, 0.35, "Continuous");
            EnsureLayer(doc, "АР_Стены", 7, 0.50, "Continuous");
            EnsureLayer(doc, "АР_Перегородки", 3, 0.35, "Continuous");
            EnsureLayer(doc, "АР_Штриховка", 8, 0.15, "Continuous");
            EnsureLayer(doc, "АР_Окна", 4, 0.25, "Continuous");
            EnsureLayer(doc, "АР_Двери", 4, 0.25, "Continuous");
            EnsureLayer(doc, "АР_Помещения", 2, 0.20, "Continuous");
            EnsureLayer(doc, "КР_Колонны", 5, 0.50, "Continuous");
            EnsureLayer(doc, "ЭОМ_Оборудование", 1, 0.35, "Continuous");
            EnsureLayer(doc, "ЭОМ_Сети", 1, 0.40, "Continuous");
            EnsureLayer(doc, "ОВ_Оборудование", 5, 0.35, "Continuous");
            EnsureLayer(doc, "ОВ_Сети", 5, 0.40, "Continuous");
            EnsureLayer(doc, "ВК_Сети", 4, 0.40, "Continuous");
        }

        public static BlockRecord EnsureArchTickBlock(CadDocument doc)
        {
            const string tickName = "_ArchTick";
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(tickName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var blk = new BlockRecord(tickName);
            // Unit 45-degree SPDS tick slash centered at origin (scaled by ArrowSize * ScaleFactor)
            var tick = new LwPolyline { ConstantWidth = 0.15 };
            tick.Vertices.Add(new LwPolyline.Vertex(new XY(-0.5, -0.5)));
            tick.Vertices.Add(new LwPolyline.Vertex(new XY(0.5, 0.5)));
            blk.Entities.Add(tick);
            doc.BlockRecords.Add(blk);
            return blk;
        }

        public static DimensionStyle EnsureGostDimStyle(CadDocument doc, double scaleDenom = 100.0, string styleName = null)
        {
            if (doc == null) return null;
            string name = string.IsNullOrWhiteSpace(styleName)
                ? $"GOST_SPDS_{ScaleSuffix(scaleDenom)}"
                : styleName.Trim();

            var existing = doc.DimensionStyles.FirstOrDefault(ds => ds.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            short decimals = DimensionDecimals(doc, scaleDenom);
            if (existing != null && string.IsNullOrWhiteSpace(styleName) && existing.DecimalPlaces < decimals)
            {
                // A style of an older file rounds 12.5 to 12; its other dimensions must stay as they are.
                name += "_D" + decimals;
                existing = doc.DimensionStyles.FirstOrDefault(ds => ds.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            }
            if (existing != null) return existing;

            var textStyle = EnsureGostTextStyle(doc);
            var tickBlk = EnsureArchTickBlock(doc);
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;

            var dsNew = new DimensionStyle(name)
            {
                Style = textStyle,
                ScaleFactor = Math.Max(1e-6, Math.Max(0.1, scaleDenom) / mmPerUnit),
                TextHeight = 2.5,
                ArrowSize = 2.0,
                TickSize = 1.8,
                ArrowBlock = tickBlk,
                ExtensionLineOffset = 1.5,
                ExtensionLineExtension = 2.0,
                DimensionLineExtension = 1.5,
                DimensionLineGap = 1.0,
                DecimalPlaces = decimals,
                AngularDecimalPlaces = 1,
                DecimalSeparator = ',',
                ZeroHandling = ZeroHandling.SuppressDecimalTrailingZeroes,
                TextVerticalAlignment = DimensionTextVerticalAlignment.Above,
                TextInsideHorizontal = false,
                TextOutsideHorizontal = false
            };
            doc.DimensionStyles.Add(dsNew);
            return dsNew;
        }

        public static string FormatImperialArchitectural(double inches, int denominator = 16)
        {
            if (double.IsNaN(inches) || double.IsInfinity(inches)) return "0\"";
            string sign = inches < -1e-6 ? "-" : "";
            double absIn = Math.Abs(inches);
            int denom = Math.Max(1, denominator);
            long totalUnits = (long)Math.Round(absIn * denom, MidpointRounding.AwayFromZero);
            long feetUnits = 12L * denom;
            long feet = totalUnits / feetUnits;
            long remUnits = totalUnits % feetUnits;
            long wholeIn = remUnits / denom;
            long num = remUnits % denom;
            int g = denom;
            if (num > 0)
            {
                long a = num, b = denom;
                while (b != 0)
                {
                    long t = a % b;
                    a = b;
                    b = t;
                }
                int gcd = (int)a;
                num /= gcd;
                g = denom / gcd;
            }
            string inchPart = (num > 0)
                ? (wholeIn > 0 ? $"{wholeIn} {num}/{g}\"" : $"{num}/{g}\"")
                : $"{wholeIn}\"";
            return feet > 0 ? $"{sign}{feet}'-{inchPart}" : $"{sign}{inchPart}";
        }

        public static string FormatImperialDecimalInches(double inches, int decimals = 3)
        {
            if (double.IsNaN(inches) || double.IsInfinity(inches)) return "0\"";
            int dec = Math.Max(0, Math.Min(6, decimals));
            double rounded = Math.Round(inches, dec, MidpointRounding.AwayFromZero);
            if (Math.Abs(rounded) < 1e-9) rounded = 0.0;
            return rounded.ToString("0." + new string('#', dec), CultureInfo.InvariantCulture) + "\"";
        }

        private static string ScaleSuffix(double denom) =>
            Math.Abs(denom - Math.Round(denom)) < 1e-6
                ? ((long)Math.Round(denom)).ToString(CultureInfo.InvariantCulture)
                : denom.ToString("0.###", CultureInfo.InvariantCulture).Replace('.', '_');

        /// <summary>Digits after the point: 0.01 mm on details up to 1:10, 0.1 mm on smaller scales, 1 mm in metre drawings.</summary>
        private static short DimensionDecimals(CadDocument doc, double scaleDenom)
        {
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            if (mmPerUnit >= 500.0) return 3;
            return (short)(mmPerUnit > 2.0 || scaleDenom <= 10.0 ? 2 : 1);
        }

        public static DimensionStyle EnsureDimStyleForProfile(CadDocument doc, DrawingStandardProfile profile, double scaleDenom = 100.0)
        {
            if (doc == null) return null;
            var p = profile ?? DrawingStandardProfile.CreateGostSpdsDefault();
            string fam = (p.StandardFamily ?? "RU_GOST").Trim().ToUpperInvariant();
            if (fam == "RU_GOST")
                return EnsureGostDimStyle(doc, scaleDenom);

            string unitSys = (p.UnitSystem ?? "metric_mm").Trim().ToLowerInvariant();
            string prefix;
            double textH = 2.5;
            double arrowSz = 2.5;
            int decPlaces = DimensionDecimals(doc, scaleDenom);
            if (fam == "ASME_Y14")
            {
                bool isArch = unitSys == "imperial_arch";
                prefix = isArch ? "ASME_ARCH_DIM" : "ASME_DEC_DIM";
                textH = 3.175;
                arrowSz = 3.175;
                decPlaces = isArch ? 4 : 3;
            }
            else if (fam == "ISO_5457")
            {
                prefix = "ISO_5457_DIM";
            }
            else
            {
                prefix = "UNIV_DIM";
            }

            string name = $"{prefix}_{ScaleSuffix(scaleDenom)}";
            var existing = doc.DimensionStyles.FirstOrDefault(ds => ds.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var textStyle = EnsureGostTextStyle(doc);
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;

            var dsNew = new DimensionStyle(name)
            {
                Style = textStyle,
                ScaleFactor = Math.Max(1e-6, Math.Max(0.1, scaleDenom) / mmPerUnit),
                TextHeight = textH,
                ArrowSize = arrowSz,
                TickSize = 0.0,
                ExtensionLineOffset = 1.5,
                ExtensionLineExtension = 2.0,
                DimensionLineExtension = 0.0,
                DimensionLineGap = 1.0,
                DecimalPlaces = (short)decPlaces,
                DecimalSeparator = '.',
                ZeroHandling = ZeroHandling.SuppressDecimalTrailingZeroes,
                TextVerticalAlignment = DimensionTextVerticalAlignment.Above,
                TextInsideHorizontal = fam == "ASME_Y14",
                TextOutsideHorizontal = fam == "ASME_Y14"
            };
            doc.DimensionStyles.Add(dsNew);
            return dsNew;
        }

        public static DimensionStyle ResolveActiveDimStyle(CadDocument doc, double scaleDenom = 100.0)
        {
            if (doc == null) return null;
            if (doc.DimensionStyles.Any(ds => ds != null && ds.Name.StartsWith("ASME_ARCH_", StringComparison.OrdinalIgnoreCase)))
                return EnsureDimStyleForProfile(doc, DrawingStandardProfile.CreateAsmeY14Default(true), scaleDenom);
            if (doc.DimensionStyles.Any(ds => ds != null && ds.Name.StartsWith("ASME_DEC_", StringComparison.OrdinalIgnoreCase)))
                return EnsureDimStyleForProfile(doc, DrawingStandardProfile.CreateAsmeY14Default(false), scaleDenom);
            if (doc.DimensionStyles.Any(ds => ds != null && ds.Name.StartsWith("ISO_5457_", StringComparison.OrdinalIgnoreCase)))
                return EnsureDimStyleForProfile(doc, DrawingStandardProfile.CreateIso5457Default(), scaleDenom);
            if (doc.DimensionStyles.Any(ds => ds != null && ds.Name.StartsWith("UNIV_", StringComparison.OrdinalIgnoreCase)))
                return EnsureDimStyleForProfile(doc, DrawingStandardProfile.CreateUniversalDefault(), scaleDenom);
            return EnsureGostDimStyle(doc, scaleDenom);
        }

        /// <summary>
        /// Creates a GOST 2.306-68 compliant HatchPattern by material name (Russian or English).
        /// </summary>
        public static HatchPattern CreateGostHatchPattern(string materialOrPattern, double stepMm = 3.0)
        {
            string key = (materialOrPattern ?? "ANSI31").Trim().ToUpperInvariant();
            double step = Math.Max(0.5, stepMm);
            double rad45 = Math.PI / 4.0;
            double rad135 = 3.0 * Math.PI / 4.0;

            if (key == "SOLID" || key == "СПЛОШНАЯ" || key == "ЗАЛИВКА")
                return HatchPattern.Solid;

            if (key == "BRICK" || key == "КИРПИЧ" || key == "ANSI32" || key == "КЛАДКА")
            {
                // GOST 2.306 masonry/brick: pairs of 45° lines (gap 1.5*step, repeat 4*step)
                var pat = new HatchPattern("GOST_BRICK");
                double period = step * 3.2;
                double pairGap = step * 0.85;
                pat.Lines.Add(new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(-period * Math.Sin(rad45), period * Math.Cos(rad45))
                });
                pat.Lines.Add(new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(-pairGap * Math.Sin(rad45), pairGap * Math.Cos(rad45)),
                    Offset = new XY(-period * Math.Sin(rad45), period * Math.Cos(rad45))
                });
                return pat;
            }

            if (key == "REINFORCED_CONCRETE" || key == "ЖБ" || key == "ЖЕЛЕЗОБЕТОН" || key == "ANSI33")
            {
                // GOST 2.306 reinforced concrete: alternating solid & dashed 45° lines
                var pat = new HatchPattern("GOST_RC");
                double period = step * 2.4;
                double half = period * 0.5;
                pat.Lines.Add(new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(-period * Math.Sin(rad45), period * Math.Cos(rad45))
                });
                var dashed = new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(-half * Math.Sin(rad45), half * Math.Cos(rad45)),
                    Offset = new XY(-period * Math.Sin(rad45), period * Math.Cos(rad45))
                };
                dashed.DashLengths.Add(step * 1.4);
                dashed.DashLengths.Add(-step * 0.9);
                pat.Lines.Add(dashed);
                return pat;
            }

            if (key == "CONCRETE" || key == "БЕТОН")
            {
                var pat = new HatchPattern("GOST_CONCRETE");
                var l1 = new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(-step * 2.0 * Math.Sin(rad45), step * 2.0 * Math.Cos(rad45))
                };
                l1.DashLengths.Add(step * 1.1);
                l1.DashLengths.Add(-step * 1.3);
                pat.Lines.Add(l1);

                var l2 = new HatchPattern.Line
                {
                    Angle = rad135,
                    BasePoint = new XY(step * 0.7, step * 0.3),
                    Offset = new XY(-step * 2.5 * Math.Sin(rad135), step * 2.5 * Math.Cos(rad135))
                };
                l2.DashLengths.Add(step * 0.35);
                l2.DashLengths.Add(-step * 2.1);
                pat.Lines.Add(l2);
                return pat;
            }

            if (key == "INSULATION" || key == "УТЕПЛИТЕЛЬ" || key == "ТЕПЛОИЗОЛЯЦИЯ" || key == "ANSI37")
            {
                // GOST 2.306 thermal insulation: 45° + 135° crosshatch grid
                var pat = new HatchPattern("GOST_INSUL");
                double period = step * 1.6;
                pat.Lines.Add(new HatchPattern.Line
                {
                    Angle = rad45,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(-period * Math.Sin(rad45), period * Math.Cos(rad45))
                });
                pat.Lines.Add(new HatchPattern.Line
                {
                    Angle = rad135,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(-period * Math.Sin(rad135), period * Math.Cos(rad135))
                });
                return pat;
            }

            if (key == "SOIL" || key == "ГРУНТ" || key == "ЗЕМЛЯ")
            {
                // GOST 2.306 natural soil: orthogonal triple-stroke bundles at 45° and 135°
                var pat = new HatchPattern("GOST_SOIL");
                double bundlePeriod = step * 5.0;
                double sub = step * 0.7;
                for (int i = -1; i <= 1; i++)
                {
                    var lnA = new HatchPattern.Line
                    {
                        Angle = rad45,
                        BasePoint = new XY(-i * sub * Math.Sin(rad45), i * sub * Math.Cos(rad45)),
                        Offset = new XY(bundlePeriod * 0.5, bundlePeriod * 0.5)
                    };
                    lnA.DashLengths.Add(step * 2.2);
                    lnA.DashLengths.Add(-step * 2.8);
                    pat.Lines.Add(lnA);

                    var lnB = new HatchPattern.Line
                    {
                        Angle = rad135,
                        BasePoint = new XY(step * 2.5 - i * sub * Math.Sin(rad135), i * sub * Math.Cos(rad135)),
                        Offset = new XY(-bundlePeriod * 0.5, bundlePeriod * 0.5)
                    };
                    lnB.DashLengths.Add(step * 2.2);
                    lnB.DashLengths.Add(-step * 2.8);
                    pat.Lines.Add(lnB);
                }
                return pat;
            }

            if (key == "LIQUID" || key == "ВОДА" || key == "ЖИДКОСТЬ")
            {
                var pat = new HatchPattern("GOST_LIQUID");
                var l = new HatchPattern.Line
                {
                    Angle = 0.0,
                    BasePoint = new XY(0, 0),
                    Offset = new XY(step * 1.5, step * 1.2)
                };
                l.DashLengths.Add(step * 1.8);
                l.DashLengths.Add(-step * 1.2);
                pat.Lines.Add(l);
                return pat;
            }

            // Default GOST 2.306 metal / general section 45° hatch (ANSI31)
            var defPat = new HatchPattern("ANSI31");
            defPat.Lines.Add(new HatchPattern.Line
            {
                Angle = rad45,
                BasePoint = new XY(0, 0),
                Offset = new XY(-step * Math.Sin(rad45), step * Math.Cos(rad45))
            });
            return defPat;
        }
    }
}
