using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Single source of truth for Cyrillic/Latin CAD text measurement, word wrapping,
    /// DXF TextEntity/AttributeEntity alignment resolution (InsertPoint vs AlignmentPoint,
    /// Aligned/Fit modes), and world-space text bounding boxes — shared identically across
    /// GostTableGenerator, GostSheetGenerator, DwgRenderer, GeometryMath2D, and self-tests.
    /// </summary>
    internal static class TextMetrics
    {
        public const double DefaultLineSpacing = 1.45;
        public const double DefaultWidthFactor = 0.85;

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
                if (f != null && f.CapHeight > 100 && f.UnitsPerEm > 100)
                    return Math.Max(1.15, Math.Min(1.65, (double)f.UnitsPerEm / f.CapHeight));
                return 1.38;
            }
        }

        /// <summary>
        /// Accurate width of a single line in world units (matching TrueType / GDI+ / PDF metrics
        /// with a small 5% conservative margin for italic overhang & kerning).
        /// </summary>
        public static double MeasureLineWidth(string line, double capHeight, double widthFactor = DefaultWidthFactor)
        {
            if (string.IsNullOrEmpty(line) || capHeight <= 1e-9) return 0.0;
            double wf = Math.Max(0.45, Math.Min(1.5, widthFactor > 0.05 ? widthFactor : DefaultWidthFactor));
            var f = SharedFont.Value;

            if (f != null)
            {
                double emSize = capHeight * CapToEmRatio;
                double sum1000 = 0.0;
                foreach (char ch in line)
                {
                    ushort gid = f.GetGlyphId(ch);
                    if (gid == 0 && ch != ' ') gid = f.GetGlyphId('?');
                    sum1000 += f.GetPdfWidth1000(gid);
                }
                // Include 6% safety margin for GDI+ ClearType / italic overhang vs TrueType advance width
                return (sum1000 / 1000.0) * emSize * wf * 1.06;
            }

            // Fallback per-character advance table (conservative for Cyrillic + Latin)
            double sum = 0.0;
            foreach (char ch in line)
                sum += EstimateCharFactor(ch);
            return sum * capHeight * wf * 1.06;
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
            double widthFactor = DefaultWidthFactor)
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
                if (MeasureLineWidth(para, capHeight, widthFactor) <= availWidth)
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
                        if (MeasureLineWidth(word, capHeight, widthFactor) <= availWidth)
                        {
                            cur = word;
                        }
                        else
                        {
                            AppendBrokenToken(word, availWidth, capHeight, widthFactor, res, out cur);
                        }
                    }
                    else
                    {
                        string cand = cur + " " + word;
                        if (MeasureLineWidth(cand, capHeight, widthFactor) <= availWidth)
                        {
                            cur = cand;
                        }
                        else
                        {
                            res.Add(cur);
                            if (MeasureLineWidth(word, capHeight, widthFactor) <= availWidth)
                                cur = word;
                            else
                                AppendBrokenToken(word, availWidth, capHeight, widthFactor, res, out cur);
                        }
                    }
                }
                if (cur.Length > 0) res.Add(cur);
            }
            return res;
        }

        private static void AppendBrokenToken(
            string token, double availWidth, double capHeight, double widthFactor,
            List<string> lines, out string remainder)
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
                    if (MeasureLineWidth(sub, capHeight, widthFactor) <= availWidth)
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
            double lineSpacing = DefaultLineSpacing)
        {
            if (string.IsNullOrWhiteSpace(text) || capHeight <= 1e-9)
                return (0.0, 0.0, Array.Empty<string>());

            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            double maxW = 0.0;
            foreach (var l in lines)
            {
                double w = MeasureLineWidth(l, capHeight, widthFactor);
                if (w > maxW) maxW = w;
            }
            double totalH = capHeight + Math.Max(0, lines.Length - 1) * capHeight * lineSpacing;
            return (maxW, totalH, lines);
        }

        /// <summary>
        /// Computes the exact DXF/DWG world anchor, attachment point, height, widthFactor, and rotation
        /// for any TextEntity or AttributeEntity (including Left+Baseline, Center/Right/Middle,
        /// Top/Middle/Bottom, Aligned, and Fit modes).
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
            double scaleApprox = xf.ScaleApprox;
            double baseH = Math.Max(1e-4, te.Height);
            double baseWf = te.WidthFactor > 0.05 ? te.WidthFactor : DefaultWidthFactor;
            string val = te.Value ?? "";

            bool hasSecondPt = Math.Abs(te.AlignmentPoint.X) > 1e-6 || Math.Abs(te.AlignmentPoint.Y) > 1e-6;
            bool isAligned = te.HorizontalAlignment == TextHorizontalAlignment.Aligned;
            bool isFit = te.HorizontalAlignment == TextHorizontalAlignment.Fit;

            if ((isAligned || isFit) && hasSecondPt)
            {
                var p1 = new XY(te.InsertPoint.X, te.InsertPoint.Y);
                var p2 = new XY(te.AlignmentPoint.X, te.AlignmentPoint.Y);
                double span = GeometryMath2D.Distance(p1, p2);
                if (span > 1e-4)
                {
                    var mid = new XY((p1.X + p2.X) * 0.5, (p1.Y + p2.Y) * 0.5);
                    double ang = Math.Atan2(p2.Y - p1.Y, p2.X - p1.X);
                    double natW = Math.Max(1e-4, MeasureLineWidth(val, baseH, baseWf));
                    double ratio = span / natW;

                    worldAnchor = xf.Apply(mid);
                    attachment = AttachmentPointType.BottomCenter;
                    worldRotationRad = xf.ApplyAngle(ang);
                    if (isAligned)
                    {
                        worldCapHeight = baseH * ratio * scaleApprox;
                        worldWidthFactor = baseWf;
                    }
                    else // Fit: keep height, stretch/compress widthFactor
                    {
                        worldCapHeight = baseH * scaleApprox;
                        worldWidthFactor = Math.Max(0.35, Math.Min(2.0, baseWf * ratio));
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
            worldCapHeight = baseH * scaleApprox;
            worldWidthFactor = baseWf;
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
            double wrapWidth = 0.0)
        {
            if (string.IsNullOrWhiteSpace(text) || capHeight <= 1e-9)
                return new Obb2D(worldAnchor, 0.0, 0.0, rotationRad);

            double wf = widthFactor > 0.05 ? widthFactor : DefaultWidthFactor;
            string effective = text.Replace("\r\n", "\n").Replace("\r", "\n");
            if (wrapWidth > capHeight * 1.2)
            {
                var wrapped = WrapTextToWidth(effective, wrapWidth, capHeight, wf);
                effective = string.Join("\n", wrapped);
            }

            var (totalW, totalH, _) = MeasureTextBlock(effective, capHeight, wf, DefaultLineSpacing);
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
        /// Extracts inline \W...; width factor override from raw MText if present, else falls back to style/default.
        /// </summary>
        public static double ExtractMTextWidthFactor(MText mt)
        {
            if (mt != null && !string.IsNullOrEmpty(mt.Value))
            {
                int idx = mt.Value.IndexOf("\\W", StringComparison.Ordinal);
                if (idx >= 0)
                {
                    int semi = mt.Value.IndexOf(';', idx + 2);
                    if (semi > idx + 2 && semi - idx < 12)
                    {
                        string num = mt.Value.Substring(idx + 2, semi - idx - 2).Trim();
                        if (double.TryParse(num, System.Globalization.NumberStyles.Float,
                            System.Globalization.CultureInfo.InvariantCulture, out double wf) &&
                            wf >= 0.35 && wf <= 2.0)
                        {
                            return wf;
                        }
                    }
                }
            }
            if (mt?.Style != null && mt.Style.Width > 0.05 && mt.Style.Width <= 2.0)
                return mt.Style.Width;
            return DefaultWidthFactor;
        }
    }
}
