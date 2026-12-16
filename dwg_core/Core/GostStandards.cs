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
            int prefix = (zeroBasedIndex / SpdsAlphabet.Length) - 1;
            int rem = zeroBasedIndex % SpdsAlphabet.Length;
            return SpdsAlphabet[prefix % SpdsAlphabet.Length] + SpdsAlphabet[rem];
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

            string raw = (formatSpec ?? "A3").Trim().ToUpperInvariant().Replace("А", "A").Replace("Х", "X").Replace("*", "X");
            int mult = 1;
            string baseFmt = raw;
            int xIdx = raw.IndexOf('X');
            if (xIdx > 0)
            {
                baseFmt = raw.Substring(0, xIdx).Trim();
                if (!int.TryParse(raw.Substring(xIdx + 1).Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out mult) || mult < 1)
                    mult = 1;
            }

            double shortSide, longSide;
            switch (baseFmt)
            {
                case "A4": shortSide = 210; longSide = 297; break;
                case "A3": shortSide = 297; longSide = 420; break;
                case "A2": shortSide = 420; longSide = 594; break;
                case "A1": shortSide = 594; longSide = 841; break;
                case "A0": shortSide = 841; longSide = 1189; break;
                default: shortSide = 297; longSide = 420; baseFmt = "A3"; break;
            }

            if (mult > 1)
            {
                // GOST 2.301-68 derived formats: short side multiplied by N (e.g., A4x3 = 297 x 630, A3x3 = 420 x 891)
                double h = longSide;
                double w = shortSide * mult;
                bool land = landscapeOverride ?? true;
                return new PaperSizeMm
                {
                    FormatName = $"{baseFmt}x{mult}",
                    WidthMm = land ? Math.Max(w, h) : Math.Min(w, h),
                    HeightMm = land ? Math.Min(w, h) : Math.Max(w, h),
                    IsLandscape = land
                };
            }

            // Standard A4 defaults to portrait per GOST R 21.101; A3..A0 default to landscape
            bool defaultLandscape = baseFmt != "A4";
            bool isLand = landscapeOverride ?? defaultLandscape;
            return new PaperSizeMm
            {
                FormatName = baseFmt,
                WidthMm = isLand ? longSide : shortSide,
                HeightMm = isLand ? shortSide : longSide,
                IsLandscape = isLand
            };
        }

        /// <summary>
        /// Parses GOST 2.302 scale specification ("1:100", "100", "1:50", "2:1", "0.01")
        /// into scale denominator M where 1 mm on paper = M units in ModelSpace.
        /// </summary>
        public static double ParseScaleDenominator(string scaleStr, double fallback = 100.0)
        {
            if (string.IsNullOrWhiteSpace(scaleStr)) return fallback;
            var s = scaleStr.Trim().Replace("М", "").Replace("M", "").Trim();
            int colon = s.IndexOf(':');
            if (colon > 0)
            {
                if (double.TryParse(s.Substring(0, colon).Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double num) &&
                    double.TryParse(s.Substring(colon + 1).Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double den) &&
                    num > 1e-9 && den > 1e-9)
                {
                    return den / num;
                }
            }
            if (double.TryParse(s.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double val) && val > 1e-9)
            {
                // If user passed 0.01 meaning 1:100, invert; if >= 0.5 treat as denominator
                if (val < 0.2) return 1.0 / val;
                return val;
            }
            return fallback;
        }

        public static string FormatScaleLabel(double denom)
        {
            if (denom >= 1.0)
                return $"1:{Math.Round(denom):0}";
            double inv = Math.Round(1.0 / Math.Max(1e-6, denom));
            return $"{inv:0}:1";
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
        public static double[] ResolveDashPatternUnits(Entity ent, Layer parentLayer, double globalLtScale = 1.0)
        {
            if (ent == null) return null;
            LineType lt = ent.LineType;
            if (lt == null || lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                lt = ent.Layer?.LineType ?? parentLayer?.LineType;
            if (lt == null || lt.Name.Equals("ByBlock", StringComparison.OrdinalIgnoreCase))
                lt = parentLayer?.LineType;
            if (lt == null || lt.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase))
                return null;

            double scale = Math.Max(0.05, (ent.LineTypeScale > 1e-6 ? ent.LineTypeScale : 1.0) * Math.Max(0.05, globalLtScale));
            if (lt.Segments != null)
            {
                var list = new List<double>();
                foreach (var s in lt.Segments)
                {
                    double len = Math.Abs(s.Length) * scale;
                    if (len < 1e-4) len = 0.4 * scale; // point dot
                    list.Add(len);
                }
                if (list.Count >= 2)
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

        public static double ResolveLineWeightMm(Entity ent, Layer parentLayer)
        {
            LineWeightType lw = ent?.LineWeight ?? LineWeightType.ByLayer;
            if (lw == LineWeightType.ByLayer)
                lw = ent?.Layer?.LineWeight ?? parentLayer?.LineWeight ?? LineWeightType.Default;
            else if (lw == LineWeightType.ByBlock && parentLayer != null)
                lw = parentLayer.LineWeight;

            int val = (int)lw;
            if (val > 0 && val <= 211)
                return val / 100.0; // ACadSharp LineWeightType enum values are hundredths of mm (e.g. W50 = 50 -> 0.50 mm)

            // Heuristic default by layer role per GOST 2.303
            string lyr = (ent?.Layer?.Name ?? parentLayer?.Name ?? "").ToUpperInvariant();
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
                ? $"GOST_SPDS_{(int)Math.Round(scaleDenom)}"
                : styleName.Trim();

            var existing = doc.DimensionStyles.FirstOrDefault(ds => ds.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var textStyle = EnsureGostTextStyle(doc);
            var tickBlk = EnsureArchTickBlock(doc);

            var dsNew = new DimensionStyle(name)
            {
                Style = textStyle,
                ScaleFactor = Math.Max(0.1, scaleDenom),
                TextHeight = 2.5,
                ArrowSize = 2.0,
                TickSize = 1.8,
                ArrowBlock = tickBlk,
                ExtensionLineOffset = 1.5,
                ExtensionLineExtension = 2.0,
                DimensionLineExtension = 1.5,
                DimensionLineGap = 1.0,
                DecimalPlaces = 0,
                DecimalSeparator = ',',
                ZeroHandling = ZeroHandling.SuppressDecimalTrailingZeroes,
                TextVerticalAlignment = DimensionTextVerticalAlignment.Above,
                TextInsideHorizontal = false,
                TextOutsideHorizontal = false
            };
            doc.DimensionStyles.Add(dsNew);
            return dsNew;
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
