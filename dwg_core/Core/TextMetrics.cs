using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Single source of truth for Cyrillic/Latin CAD text measurement, word wrapping,
    /// CAD TextStyle / MText inline formatting extraction, DXF TextEntity/AttributeEntity
    /// alignment resolution (InsertPoint vs AlignmentPoint, Aligned/Fit modes), and
    /// world-space text bounding boxes — shared identically across GostTableGenerator,
    /// GostSheetGenerator, DwgRenderer, GeometryMath2D, and self-tests.
    /// </summary>
    internal static class TextMetrics
    {
        /// <summary>AutoCAD multiline text: distance between base lines is 5/3 of the text height.</summary>
        public const double DefaultLineSpacing = 5.0 / 3.0;
        public const double DefaultWidthFactor = 0.85;

        private static readonly Regex MTextFontLongRegex = new Regex(
            @"\\f([^|;]+)(?:\|([^;]*))?;",
            RegexOptions.Compiled);

        private static readonly Regex MTextFontShortRegex = new Regex(
            @"\\F([^;]+);",
            RegexOptions.Compiled);

        private static readonly Regex MTextHeightRegex = new Regex(
            @"\\[Hh](\d+(?:[.,]\d+)?|[.,]\d+)([xX])?;",
            RegexOptions.Compiled);

        private static readonly Regex MTextWidthRegex = new Regex(
            @"\\[Ww](\d+(?:[.,]\d+)?|[.,]\d+)([xX])?;",
            RegexOptions.Compiled);

        private static readonly Regex MTextObliqueRegex = new Regex(
            @"\\Q(-?[0-9]+(?:[.,][0-9]+)?);",
            RegexOptions.Compiled);

        private static readonly Lazy<TrueTypeFontData> SharedFont =
            new Lazy<TrueTypeFontData>(TrueTypeFontData.TryLoadSystemFont);

        /// <summary>
        /// Ratio of font Em-size to capital letter height (e.g. ~1.39 for Arial / ISOCPEUR).
        /// </summary>
        public static double CapToEmRatio
        {
            get
            {
                var f = SharedFont.Value;
                return f != null ? f.CapToEmRatio : 1.38;
            }
        }

        /// <summary>
        /// Extracts Windows TrueType font family name and Bold/Italic flags from a CAD TextStyle
        /// (checking ExtendedData["ACAD"] codes 1000/1071, TextStyle.TrueType FontFlags, Filename,
        /// and ObliqueAngle), plus optional MText inline overrides (\f, \F, \Q).
        /// </summary>
        public static TextRenderStyle ResolveCadTextStyle(
            TextStyle ts,
            string rawMText = null,
            double entityObliqueRad = 0.0)
        {
            var res = TextRenderStyle.Default;

            if (ts != null)
            {
                res.FontFilename = (ts.Filename ?? "").Trim();
                res.Bold = ts.TrueType.HasFlag(FontFlags.Bold);
                res.Italic = ts.TrueType.HasFlag(FontFlags.Italic);
                if (Math.Abs(ts.ObliqueAngle) > 1e-4)
                    res.ObliqueAngleRad = ts.ObliqueAngle;

                // Read AutoCAD ExtendedData ("ACAD") TrueType font specification:
                // group 1000 = Windows font family name (e.g. "GOST type A", "Times New Roman")
                // group 1071 = bit flags (0x02000000 = Bold, 0x01000000 = Italic)
                try
                {
                    if (ts.ExtendedData != null && ts.ExtendedData.TryGet("ACAD", out var xdata) && xdata?.Records != null)
                    {
                        foreach (var rec in xdata.Records)
                        {
                            if (rec == null || rec.RawValue == null) continue;
                            int code = (int)rec.Code;
                            if (code == 1000 && string.IsNullOrWhiteSpace(res.FontFamily))
                            {
                                string fam = rec.RawValue.ToString()?.Trim();
                                if (!string.IsNullOrEmpty(fam))
                                    res.FontFamily = fam;
                            }
                            else if (code == 1071)
                            {
                                try
                                {
                                    int flags = Convert.ToInt32(rec.RawValue, CultureInfo.InvariantCulture);
                                    if ((flags & 0x02000000) != 0) res.Bold = true;
                                    if ((flags & 0x01000000) != 0) res.Italic = true;
                                }
                                catch { }
                            }
                        }
                    }
                }
                catch { }

                // If FontFamily wasn't set via XData, infer from Filename when it is a TTF/OTF or bare family name
                if (string.IsNullOrWhiteSpace(res.FontFamily) && !string.IsNullOrWhiteSpace(res.FontFilename))
                {
                    if (!res.FontFilename.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                        res.FontFamily = System.IO.Path.GetFileNameWithoutExtension(res.FontFilename);
                }
            }

            if (Math.Abs(entityObliqueRad) > 1e-4)
                res.ObliqueAngleRad = entityObliqueRad;

            // Parse inline MText overrides (\fFontName|b1|i1|...;, \FFontFile;, \Qangle;)
            if (!string.IsNullOrEmpty(rawMText) && rawMText.IndexOf('\\') >= 0)
            {
                var fm = MTextFontLongRegex.Match(rawMText);
                if (fm.Success)
                {
                    string fam = fm.Groups[1].Value.Trim();
                    if (!string.IsNullOrEmpty(fam))
                    {
                        res.FontFamily = fam;
                        if (!fam.EndsWith(".shx", StringComparison.OrdinalIgnoreCase) &&
                            !fam.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase) &&
                            !fam.EndsWith(".otf", StringComparison.OrdinalIgnoreCase))
                        {
                            res.FontFilename = null;
                        }
                    }
                    string opts = fm.Groups[2].Value;
                    if (!string.IsNullOrEmpty(opts))
                    {
                        foreach (var part in opts.Split('|'))
                        {
                            if (part.Length >= 2)
                            {
                                char k = char.ToLowerInvariant(part[0]);
                                string v = part.Substring(1).Trim();
                                if (k == 'b') res.Bold = (v != "0");
                                else if (k == 'i') res.Italic = (v != "0");
                            }
                        }
                    }
                }
                else
                {
                    var sm = MTextFontShortRegex.Match(rawMText);
                    if (sm.Success)
                    {
                        string fval = sm.Groups[1].Value.Trim();
                        if (!string.IsNullOrEmpty(fval))
                        {
                            res.FontFilename = fval;
                            if (!fval.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                                res.FontFamily = System.IO.Path.GetFileNameWithoutExtension(fval);
                        }
                    }
                }

                var qm = MTextObliqueRegex.Match(rawMText);
                if (qm.Success &&
                    double.TryParse(qm.Groups[1].Value.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double qDeg))
                {
                    res.ObliqueAngleRad = qDeg * Math.PI / 180.0;
                }
            }

            return res;
        }

        /// <summary>
        /// Extracts full effective formatting for an MText entity (including inline \f, \F, \H, \W, \Q,
        /// line spacing, and wrapping width).
        /// </summary>
        public static void ExtractMTextFormatting(
            MText mt,
            out TextRenderStyle style,
            out double effectiveHeight,
            out double effectiveWidthFactor,
            out double effectiveWrapWidth,
            double? fallbackWidthFactor = null)
        {
            string raw = mt?.Value ?? "";
            style = ResolveCadTextStyle(mt?.Style, raw, 0.0);

            double baseH = (mt != null && mt.Height > 1e-4)
                ? mt.Height
                : (mt?.Style != null && mt.Style.Height > 1e-4 ? mt.Style.Height : 2.5);
            effectiveHeight = baseH;

            if (!string.IsNullOrEmpty(raw) && raw.IndexOf('\\') >= 0)
            {
                var hm = MTextHeightRegex.Match(raw);
                if (hm.Success &&
                    double.TryParse(hm.Groups[1].Value.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double hVal) &&
                    hVal > 1e-9)
                {
                    if (hm.Groups[2].Success) // relative multiplier e.g. \H0.8x;
                        effectiveHeight = baseH * hVal;
                    else
                        effectiveHeight = hVal;
                }
            }

            effectiveWidthFactor = ExtractMTextWidthFactor(mt, fallbackWidthFactor);

            if (mt != null && mt.LineSpacing > 0.25 && mt.LineSpacing <= 4.0)
                style.LineSpacingFactor = DefaultLineSpacing * mt.LineSpacing;

            effectiveWrapWidth = 0.0;
            if (mt != null)
            {
                if (mt.RectangleWidth > 1e-4)
                    effectiveWrapWidth = mt.RectangleWidth;
                else if (mt.HasColumns && mt.ColumnData != null && mt.ColumnData.Width > 1e-4)
                    effectiveWrapWidth = mt.ColumnData.Width;
            }
        }

        /// <summary>
        /// Accurate width of a single line in world units (matching TrueType / Skia / PDF metrics
        /// for the given font, with an optional conservative 6% margin for wrapping/collision safety).
        /// </summary>
        public static double MeasureLineWidth(
            string line,
            double capHeight,
            double widthFactor = DefaultWidthFactor,
            TrueTypeFontData fontOverride = null,
            bool includeSafetyMargin = true)
        {
            if (string.IsNullOrEmpty(line) || capHeight <= 1e-9) return 0.0;
            double wf = Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : DefaultWidthFactor));
            var f = fontOverride ?? SharedFont.Value;
            double margin = includeSafetyMargin ? 1.06 : 1.0;

            if (f != null)
            {
                double emSize = capHeight * f.CapToEmRatio;
                double sum1000 = 0.0;
                foreach (char ch in line)
                {
                    ushort gid = f.GetGlyphId(ch);
                    if (gid == 0 && ch != ' ') gid = f.GetGlyphId('?');
                    sum1000 += f.GetPdfWidth1000(gid);
                }
                return (sum1000 / 1000.0) * emSize * wf * margin;
            }

            // Fallback per-character advance table (conservative for Cyrillic + Latin)
            double sum = 0.0;
            foreach (char ch in line)
                sum += EstimateCharFactor(ch);
            return sum * capHeight * wf * margin;
        }

        private static double EstimateCharFactor(char ch)
        {
            if (ch == ' ') return 0.36;
            if (ch == 'i' || ch == 'l' || ch == 'I' || ch == '1' || ch == '.' || ch == ',' ||
                ch == ':' || ch == ';' || ch == '!' || ch == '|' || ch == '\'' || ch == 'і' || ch == 'І')
                return 0.38;
            if (ch == '-' || ch == '(' || ch == ')' || ch == '/' || ch == '\\' || ch == '"')
                return 0.45;
            if (ch == 'Ш' || ch == 'Щ' || ch == 'Ж' || ch == 'Ю' || ch == 'М' || ch == 'Ф' ||
                ch == 'W' || ch == 'M' || ch == 'Д' || ch == 'Ы')
                return 0.98;
            if (ch == 'ш' || ch == 'щ' || ch == 'ж' || ch == 'ю' || ch == 'м' || ch == 'ф' ||
                ch == 'w' || ch == 'm' || ch == 'ы')
                return 0.84;
            if (char.IsUpper(ch))
                return 0.78;
            if (char.IsDigit(ch))
                return 0.68;
            return 0.64;
        }

        /// <summary>
        /// Wraps multi-paragraph text strictly within availWidth using real measured Cyrillic/Latin widths.
        /// Guarantees that every returned line satisfies MeasureLineWidth(line) &lt;= availWidth
        /// (except single characters wider than availWidth).
        /// </summary>
        public static List<string> WrapTextToWidth(
            string text,
            double availWidth,
            double capHeight,
            double widthFactor = DefaultWidthFactor,
            TrueTypeFontData fontOverride = null,
            bool includeSafetyMargin = true)
        {
            var res = new List<string>();
            if (string.IsNullOrWhiteSpace(text)) return res;

            string norm = text.Replace("\r\n", "\n").Replace("\r", "\n");
            if (availWidth <= capHeight * 0.4 || capHeight <= 1e-9)
            {
                foreach (var p in norm.Split('\n'))
                    if (!string.IsNullOrWhiteSpace(p)) res.Add(p.Trim());
                return res;
            }

            foreach (var rawPara in norm.Split('\n'))
            {
                string para = rawPara.Trim();
                if (para.Length == 0) continue;
                if (MeasureLineWidth(para, capHeight, widthFactor, fontOverride, includeSafetyMargin) <= availWidth)
                {
                    res.Add(para);
                    continue;
                }

                var words = para.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                string cur = "";
                foreach (var word in words)
                {
                    if (cur.Length == 0)
                    {
                        if (MeasureLineWidth(word, capHeight, widthFactor, fontOverride, includeSafetyMargin) <= availWidth)
                        {
                            cur = word;
                        }
                        else
                        {
                            AppendBrokenToken(word, availWidth, capHeight, widthFactor, fontOverride, res, out cur, includeSafetyMargin);
                        }
                    }
                    else
                    {
                        string cand = cur + " " + word;
                        if (MeasureLineWidth(cand, capHeight, widthFactor, fontOverride, includeSafetyMargin) <= availWidth)
                        {
                            cur = cand;
                        }
                        else
                        {
                            res.Add(cur);
                            if (MeasureLineWidth(word, capHeight, widthFactor, fontOverride, includeSafetyMargin) <= availWidth)
                                cur = word;
                            else
                                AppendBrokenToken(word, availWidth, capHeight, widthFactor, fontOverride, res, out cur, includeSafetyMargin);
                        }
                    }
                }
                if (cur.Length > 0) res.Add(cur);
            }
            return res;
        }

        /// <summary>
        /// Line breaks of AutoCAD multiline text: only at spaces, a longer word sticks out of the box,
        /// empty lines and spaces at the start of a paragraph are kept.
        /// </summary>
        internal static List<string> WrapAtSpaces(string text, double availWidth, Func<string, double> measure)
        {
            var res = new List<string>();
            foreach (string para in text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n'))
            {
                string cur = "";
                int pos = 0;
                while (pos < para.Length)
                {
                    int word = pos;
                    while (word < para.Length && para[word] == ' ') word++;
                    int end = word;
                    while (end < para.Length && para[end] != ' ') end++;
                    string cand = cur + para.Substring(pos, end - pos);
                    if (cur.Trim().Length == 0 || end == word || measure(cand) <= availWidth)
                        cur = cand;
                    else
                    {
                        res.Add(cur);
                        cur = para.Substring(word, end - word);
                    }
                    pos = end;
                }
                res.Add(cur);
            }
            return res;
        }

        private static void AppendBrokenToken(
            string token, double availWidth, double capHeight, double widthFactor,
            TrueTypeFontData fontOverride,
            List<string> lines, out string remainder,
            bool includeSafetyMargin = true)
        {
            // Try clean split points ('-', '/', '.', '_') before mid-word hard breaks
            remainder = "";
            int pos = 0;
            while (pos < token.Length)
            {
                int bestEnd = pos + 1;
                int softBreak = -1;
                for (int end = pos + 1; end <= token.Length; end++)
                {
                    string sub = token.Substring(pos, end - pos);
                    if (MeasureLineWidth(sub, capHeight, widthFactor, fontOverride, includeSafetyMargin) <= availWidth)
                    {
                        bestEnd = end;
                        char lastCh = token[end - 1];
                        if (end < token.Length && (lastCh == '-' || lastCh == '/' || lastCh == '.' || lastCh == '_'))
                            softBreak = end;
                    }
                    else
                    {
                        break;
                    }
                }

                int takeEnd = (bestEnd < token.Length && softBreak > pos) ? softBreak : bestEnd;
                string chunk = token.Substring(pos, takeEnd - pos);
                pos = takeEnd;
                if (pos < token.Length)
                    lines.Add(chunk);
                else
                    remainder = chunk;
            }
        }

        public static (double width, double height, string[] lines) MeasureTextBlock(
            string text,
            double capHeight,
            double widthFactor = DefaultWidthFactor,
            double lineSpacing = DefaultLineSpacing,
            TrueTypeFontData fontOverride = null)
        {
            if (string.IsNullOrWhiteSpace(text) || capHeight <= 1e-9)
                return (0.0, 0.0, Array.Empty<string>());

            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            double maxW = 0.0;
            foreach (var l in lines)
            {
                double w = MeasureLineWidth(l, capHeight, widthFactor, fontOverride);
                if (w > maxW) maxW = w;
            }
            double totalH = capHeight + Math.Max(0, lines.Length - 1) * capHeight * lineSpacing;
            return (maxW, totalH, lines);
        }

        /// <summary>
        /// Backwards-compatible overload of ResolveTextEntityPlacement.
        /// </summary>
        public static void ResolveTextEntityPlacement(
            TextEntity te,
            Xform2D xf,
            out XY worldAnchor,
            out AttachmentPointType attachment,
            out double worldCapHeight,
            out double worldWidthFactor,
            out double worldRotationRad)
        {
            ResolveTextEntityPlacement(
                te, xf,
                out worldAnchor, out attachment,
                out worldCapHeight, out worldWidthFactor, out worldRotationRad,
                out _);
        }

        /// <summary>
        /// Computes the exact DXF/DWG world anchor, attachment point, height, widthFactor, rotation,
        /// and resolved TextRenderStyle for any TextEntity or AttributeEntity (including Left+Baseline,
        /// Center/Right/Middle, Top/Middle/Bottom, Aligned, and Fit modes).
        /// </summary>
        public static void ResolveTextEntityPlacement(
            TextEntity te,
            Xform2D xf,
            out XY worldAnchor,
            out AttachmentPointType attachment,
            out double worldCapHeight,
            out double worldWidthFactor,
            out double worldRotationRad,
            out TextRenderStyle resolvedStyle)
        {
            double scaleX = Math.Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);
            double scaleY = Math.Sqrt(xf.M12 * xf.M12 + xf.M22 * xf.M22);
            if (scaleX < 1e-9) scaleX = xf.ScaleApprox;
            if (scaleY < 1e-9) scaleY = xf.ScaleApprox;
            double aspectRatio = scaleY > 1e-9 ? (scaleX / scaleY) : 1.0;

            double baseH = te.Height > 1e-4
                ? te.Height
                : (te.Style != null && te.Style.Height > 1e-4 ? te.Style.Height : 2.5);
            double baseWf = te.WidthFactor > 0.05
                ? te.WidthFactor
                : (te.Style != null && te.Style.Width > 0.05 ? te.Style.Width : DefaultWidthFactor);
            string val = DwgHelpers.DecodeAutoCadControlCodes(te.Value ?? "");

            resolvedStyle = ResolveCadTextStyle(te.Style, null, te.ObliqueAngle);
            var resolvedFont = TrueTypeFontData.ResolveFont(
                resolvedStyle.FontFamily, resolvedStyle.FontFilename,
                resolvedStyle.Bold, resolvedStyle.Italic, out _, val);

            bool hasSecondPt = Math.Abs(te.AlignmentPoint.X) > 1e-6 || Math.Abs(te.AlignmentPoint.Y) > 1e-6;
            bool isAligned = te.HorizontalAlignment == TextHorizontalAlignment.Aligned;
            bool isFit = te.HorizontalAlignment == TextHorizontalAlignment.Fit;

            if ((isAligned || isFit) && hasSecondPt)
            {
                var p1 = xf.Apply(te.InsertPoint.X, te.InsertPoint.Y);
                var p2 = xf.Apply(te.AlignmentPoint.X, te.AlignmentPoint.Y);
                double spanWorld = GeometryMath2D.Distance(p1, p2);
                if (spanWorld > 1e-4)
                {
                    var mid = new XY((p1.X + p2.X) * 0.5, (p1.Y + p2.Y) * 0.5);
                    double ang = Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);
                    double worldBaseH = baseH * scaleY;
                    var shxFont = ShxFont.TryResolve(resolvedStyle.FontFilename);
                    double natW = (shxFont != null && shxFont.SupportsText(val))
                        ? Math.Max(1e-4, shxFont.MeasureLineWidth(val, worldBaseH, baseWf))
                        : Math.Max(1e-4, MeasureLineWidth(val, worldBaseH, baseWf, resolvedFont, includeSafetyMargin: false));
                    double ratio = spanWorld / natW;

                    worldAnchor = mid;
                    attachment = AttachmentPointType.BottomCenter;
                    worldRotationRad = ang;
                    if (isAligned)
                    {
                        worldCapHeight = worldBaseH * ratio;
                        worldWidthFactor = baseWf;
                    }
                    else // Fit: keep height, stretch/compress widthFactor precisely to span
                    {
                        worldCapHeight = worldBaseH;
                        worldWidthFactor = Math.Max(0.10, Math.Min(5.0, baseWf * ratio));
                    }
                    return;
                }
            }

            bool isDefaultLeftBase = te.HorizontalAlignment == TextHorizontalAlignment.Left &&
                                     te.VerticalAlignment == TextVerticalAlignmentType.Baseline;
            // Per DXF spec: for non-default alignment, AlignmentPoint (11/21) is the anchor.
            // Fallback to InsertPoint only if AlignmentPoint was left uninitialized at (0,0) while InsertPoint != (0,0).
            bool insertNonZero = Math.Abs(te.InsertPoint.X) > 1e-6 || Math.Abs(te.InsertPoint.Y) > 1e-6;
            bool useAlign = !isDefaultLeftBase && (hasSecondPt || !insertNonZero);

            var rawAnchor = useAlign
                ? new XY(te.AlignmentPoint.X, te.AlignmentPoint.Y)
                : new XY(te.InsertPoint.X, te.InsertPoint.Y);

            worldAnchor = xf.Apply(rawAnchor);
            attachment = GeometryMath2D.MapTextAlignToAttachment(te.HorizontalAlignment, te.VerticalAlignment);
            worldCapHeight = baseH * scaleY;
            worldWidthFactor = Math.Max(0.10, Math.Min(5.0, baseWf * aspectRatio));
            worldRotationRad = xf.ApplyAngle(te.Rotation);
        }

        /// <summary>
        /// Computes exact oriented bounding box of rendered text block in world space.
        /// </summary>
        public static Obb2D ComputeTextObb(
            string text,
            XY worldAnchor,
            double capHeight,
            double widthFactor,
            double rotationRad,
            AttachmentPointType attachment,
            double wrapWidth = 0.0,
            TrueTypeFontData fontOverride = null,
            double lineSpacing = DefaultLineSpacing)
        {
            if (string.IsNullOrWhiteSpace(text) || capHeight <= 1e-9)
                return new Obb2D(worldAnchor, 0.0, 0.0, rotationRad);

            double wf = widthFactor > 0.05 ? widthFactor : DefaultWidthFactor;
            double ls = lineSpacing > 0.25 ? lineSpacing : DefaultLineSpacing;
            string effective = text.Replace("\r\n", "\n").Replace("\r", "\n");
            if (wrapWidth > capHeight * 1.2)
            {
                var wrapped = WrapTextToWidth(effective, wrapWidth, capHeight, wf, fontOverride);
                effective = string.Join("\n", wrapped);
            }

            var (totalW, totalH, _) = MeasureTextBlock(effective, capHeight, wf, ls, fontOverride);
            totalW = Math.Max(capHeight * 0.25, totalW);
            totalH = Math.Max(capHeight, totalH);

            double localCx = totalW * 0.5;
            double localCy = totalH * 0.5;
            switch (attachment)
            {
                case AttachmentPointType.TopLeft: localCx = totalW * 0.5; localCy = -totalH * 0.5; break;
                case AttachmentPointType.TopCenter: localCx = 0.0; localCy = -totalH * 0.5; break;
                case AttachmentPointType.TopRight: localCx = -totalW * 0.5; localCy = -totalH * 0.5; break;
                case AttachmentPointType.MiddleLeft: localCx = totalW * 0.5; localCy = 0.0; break;
                case AttachmentPointType.MiddleCenter: localCx = 0.0; localCy = 0.0; break;
                case AttachmentPointType.MiddleRight: localCx = -totalW * 0.5; localCy = 0.0; break;
                case AttachmentPointType.BottomLeft: localCx = totalW * 0.5; localCy = totalH * 0.5; break;
                case AttachmentPointType.BottomCenter: localCx = 0.0; localCy = totalH * 0.5; break;
                case AttachmentPointType.BottomRight: localCx = -totalW * 0.5; localCy = totalH * 0.5; break;
            }

            double c = Math.Cos(rotationRad);
            double s = Math.Sin(rotationRad);
            var center = new XY(
                worldAnchor.X + localCx * c - localCy * s,
                worldAnchor.Y + localCx * s + localCy * c);

            return new Obb2D(center, totalW * 0.5, totalH * 0.5, rotationRad);
        }

        /// <summary>
        /// Extracts inline \W...; / \w...; width factor override from raw text if present (including leading-dot
        /// values like \W.65; and relative multipliers like \W0.8x;), else returns baseWidthFactor.
        /// </summary>
        public static double ExtractInlineWidthFactor(string rawText, double baseWidthFactor)
        {
            double baseWf = (baseWidthFactor > 0.05 && baseWidthFactor <= 5.0)
                ? baseWidthFactor
                : DefaultWidthFactor;
            if (!string.IsNullOrEmpty(rawText) && rawText.IndexOf('\\') >= 0)
            {
                var wm = MTextWidthRegex.Match(rawText);
                if (wm.Success &&
                    double.TryParse(wm.Groups[1].Value.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double wf) &&
                    wf >= 0.05 && wf <= 5.0)
                {
                    if (wm.Groups[2].Success) // relative multiplier \W0.8x;
                        return Math.Max(0.10, Math.Min(5.0, baseWf * wf));
                    return Math.Max(0.10, Math.Min(5.0, wf));
                }
            }
            return Math.Max(0.10, Math.Min(5.0, baseWf));
        }

        /// <summary>
        /// Extracts inline \W...; width factor override from raw MText if present, else falls back to
        /// optional explicit attribute/entity width factor, then style width, then DefaultWidthFactor.
        /// Supports both absolute (\W0.75;, \W.65;) and relative (\W0.8x;) forms.
        /// </summary>
        public static double ExtractMTextWidthFactor(MText mt, double? fallbackWidthFactor = null)
        {
            double styleWf = (mt?.Style != null && mt.Style.Width > 0.05 && mt.Style.Width <= 5.0)
                ? mt.Style.Width
                : DefaultWidthFactor;
            if (fallbackWidthFactor.HasValue && fallbackWidthFactor.Value > 0.05 && fallbackWidthFactor.Value <= 5.0)
            {
                bool fbExplicit = Math.Abs(fallbackWidthFactor.Value - 1.0) > 1e-3;
                bool styleExplicit = mt?.Style != null && mt.Style.Width > 0.05 && Math.Abs(mt.Style.Width - 1.0) > 1e-3;
                if (fbExplicit || !styleExplicit)
                    styleWf = fallbackWidthFactor.Value;
            }
            return ExtractInlineWidthFactor(mt?.Value, styleWf);
        }
    }
}
