using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Pure C# SVG 1.1 vector exporter with physical millimeter dimensions (GOST 2.301),
    /// layer &lt;g&gt; grouping, GOST 2.303 stroke-dasharray, viewport &lt;clipPath&gt;, and UTF-8 Cyrillic text.
    /// </summary>
    internal sealed class SvgVectorCanvas : ICanvas2D
    {
        private readonly Box2D _viewBounds;
        private readonly double _widthMm;
        private readonly double _heightMm;
        private readonly double _scaleToMm;
        private readonly double _cameraOriginX;
        private readonly double _cameraOriginY;
        private readonly double _centerMmX;
        private readonly double _centerMmY;
        private readonly double _unitsPerMm;
        private readonly double _pageWidthMm;
        private readonly double _pageHeightMm;
        private readonly int _rotationDeg;

        private readonly StringBuilder _defs = new StringBuilder();
        private readonly StringBuilder _body = new StringBuilder();
        private bool _inLayerGroup;
        private int _clipCounter;
        private readonly Stack<int> _activeClips = new Stack<int>();

        public Box2D ViewBounds => _viewBounds;
        public double UnitsPerMm => _unitsPerMm;
        public double CurveTolerance => 0.01 / Math.Max(1e-300, _scaleToMm);

        public SvgVectorCanvas(Box2D viewBounds, double pageWidthMm, double pageHeightMm, double unitsPerMm = 1.0, int contentRotationDeg = 0)
        {
            _pageWidthMm = Math.Max(10.0, pageWidthMm);
            _pageHeightMm = Math.Max(10.0, pageHeightMm);
            _rotationDeg = ((contentRotationDeg % 360) + 360) % 360;
            // The drawing is laid out on an unrotated sheet and turned as a whole (counterclockwise).
            if (_rotationDeg == 90 || _rotationDeg == 270)
            {
                double t = pageWidthMm;
                pageWidthMm = pageHeightMm;
                pageHeightMm = t;
            }
            _viewBounds = viewBounds;
            _widthMm = Math.Max(10.0, pageWidthMm);
            _heightMm = Math.Max(10.0, pageHeightMm);
            _unitsPerMm = unitsPerMm > 1e-6 ? unitsPerMm : 1.0;

            double worldW = Math.Max(1e-6, viewBounds.Width);
            double worldH = Math.Max(1e-6, viewBounds.Height);
            double sx = _widthMm / worldW;
            double sy = _heightMm / worldH;
            _scaleToMm = Math.Min(sx, sy);
            _cameraOriginX = viewBounds.MinX + worldW * 0.5;
            _cameraOriginY = viewBounds.MinY + worldH * 0.5;
            _centerMmX = _widthMm * 0.5;
            _centerMmY = _heightMm * 0.5;
        }

        private XY ToSvgMm(XY world)
        {
            double x = _centerMmX + (world.X - _cameraOriginX) * _scaleToMm;
            double y = _centerMmY - (world.Y - _cameraOriginY) * _scaleToMm;
            return new XY(x, y);
        }

        private static string F(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);

        private static string XmlEsc(string s)
        {
            if (string.IsNullOrEmpty(s)) return string.Empty;
            return s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;").Replace("\"", "&quot;");
        }

        private static string HexCol(RgbColor c) => $"#{c.R:X2}{c.G:X2}{c.B:X2}";

        public void BeginLayer(string layerName)
        {
            EndLayer();
            string safe = XmlEsc(layerName ?? "0");
            _body.AppendLine($"  <g data-layer=\"{safe}\">");
            _inLayerGroup = true;
        }

        public void EndLayer()
        {
            if (_inLayerGroup)
            {
                _body.AppendLine("  </g>");
                _inLayerGroup = false;
            }
        }

        public void PushClipRect(Box2D worldClipRect)
        {
            EndLayer();
            int id = ++_clipCounter;
            var tl = ToSvgMm(new XY(worldClipRect.MinX, worldClipRect.MaxY));
            var br = ToSvgMm(new XY(worldClipRect.MaxX, worldClipRect.MinY));
            double x = Math.Min(tl.X, br.X);
            double y = Math.Min(tl.Y, br.Y);
            double w = Math.Max(0.1, Math.Abs(br.X - tl.X));
            double h = Math.Max(0.1, Math.Abs(br.Y - tl.Y));

            _defs.AppendLine($"    <clipPath id=\"vp_clip_{id}\"><rect x=\"{F(x)}\" y=\"{F(y)}\" width=\"{F(w)}\" height=\"{F(h)}\" /></clipPath>");
            _body.AppendLine($"  <g clip-path=\"url(#vp_clip_{id})\">");
            _activeClips.Push(id);
        }

        public void PushClipPolygon(IList<XY> worldPolygon)
        {
            EndLayer();
            int id = ++_clipCounter;
            if (worldPolygon != null && worldPolygon.Count >= 3)
            {
                var sb = new StringBuilder();
                for (int i = 0; i < worldPolygon.Count; i++)
                {
                    var p = ToSvgMm(worldPolygon[i]);
                    if (i > 0) sb.Append(' ');
                    sb.Append(F(p.X)).Append(',').Append(F(p.Y));
                }
                _defs.AppendLine($"    <clipPath id=\"vp_clip_{id}\"><polygon points=\"{sb}\" /></clipPath>");
                _body.AppendLine($"  <g clip-path=\"url(#vp_clip_{id})\">");
            }
            else
            {
                _body.AppendLine("  <g>");
            }
            _activeClips.Push(id);
        }

        public void PopClip()
        {
            EndLayer();
            if (_activeClips.Count > 0)
            {
                _activeClips.Pop();
                _body.AppendLine("  </g>");
            }
        }

        public void DrawRasterImage(
            string imagePath,
            XY worldOriginBL,
            XY worldTopLeft,
            XY worldTopRight,
            double fade = 0.0)
        {
            var worldBR = new XY(worldOriginBL.X + (worldTopRight.X - worldTopLeft.X),
                                 worldOriginBL.Y + (worldTopRight.Y - worldTopLeft.Y));
            // Embed raster underlay cleanly as base64 data URI when available and reasonably sized (<= 8 MB)
            if (!string.IsNullOrWhiteSpace(imagePath) && System.IO.File.Exists(imagePath))
            {
                try
                {
                    var fi = new System.IO.FileInfo(imagePath);
                    if (fi.Length > 0 && fi.Length <= 8 * 1024 * 1024)
                    {
                        string ext = (System.IO.Path.GetExtension(imagePath) ?? "").ToLowerInvariant();
                        string mime = ext == ".jpg" || ext == ".jpeg" ? "image/jpeg" :
                                      ext == ".png" ? "image/png" : "";
                        if (!string.IsNullOrEmpty(mime))
                        {
                            var pTL = ToSvgMm(worldTopLeft);
                            var pBR = ToSvgMm(worldBR);
                            double rx = Math.Min(pTL.X, pBR.X);
                            double ry = Math.Min(pTL.Y, pBR.Y);
                            double rw = Math.Abs(pBR.X - pTL.X);
                            double rh = Math.Abs(pBR.Y - pTL.Y);
                            if (rw > 0.1 && rh > 0.1)
                            {
                                string b64 = Convert.ToBase64String(System.IO.File.ReadAllBytes(imagePath));
                                double op = Math.Max(0.15, Math.Min(1.0, 1.0 - fade));
                                _body.AppendLine($"    <image x=\"{F(rx)}\" y=\"{F(ry)}\" width=\"{F(rw)}\" height=\"{F(rh)}\" opacity=\"{F(op)}\" preserveAspectRatio=\"none\" href=\"data:{mime};base64,{b64}\" />");
                                return;
                            }
                        }
                    }
                }
                catch { }
            }
            DrawPolyline(new[] { worldOriginBL, worldBR, worldTopRight, worldTopLeft }, true, new RgbColor(175, 185, 195), 0.13);
        }

        public void DrawPolyline(
            IList<XY> worldPoints,
            bool closed,
            RgbColor color,
            double lineWeightMm,
            double[] dashPatternWorld = null)
        {
            if (worldPoints == null || worldPoints.Count < 2) return;

            var sbPts = new StringBuilder(worldPoints.Count * 14);
            for (int i = 0; i < worldPoints.Count; i++)
            {
                if (i > 0) sbPts.Append(' ');
                var p = ToSvgMm(worldPoints[i]);
                sbPts.Append(F(p.X)).Append(',').Append(F(p.Y));
            }

            double strokeMm = Math.Max(0.08, Math.Min(2.5, lineWeightMm));
            string dashAttr = "";
            if (dashPatternWorld != null && dashPatternWorld.Length >= 2)
            {
                var dParts = new string[dashPatternWorld.Length];
                for (int i = 0; i < dashPatternWorld.Length; i++)
                    dParts[i] = F(Math.Abs(dashPatternWorld[i]) * _scaleToMm);
                if (dashPatternWorld.Sum(q => Math.Abs(q)) * _scaleToMm > 0.05)
                    dashAttr = $" stroke-dasharray=\"{string.Join(",", dParts)}\"";
            }

            string opAttr = color.A < 255 ? $" stroke-opacity=\"{F(color.A / 255.0)}\"" : "";
            string tag = (closed && worldPoints.Count >= 3) ? "polygon" : "polyline";
            _body.AppendLine($"    <{tag} points=\"{sbPts}\" fill=\"none\" stroke=\"{HexCol(color)}\" stroke-width=\"{F(strokeMm)}\" stroke-linecap=\"round\" stroke-linejoin=\"round\"{dashAttr}{opAttr} />");
        }

        public void FillPolygon(
            IList<XY> outerWorldRing,
            IList<IList<XY>> innerHolesWorld,
            RgbColor fillColor)
        {
            if (outerWorldRing == null || outerWorldRing.Count < 3) return;
            var d = new StringBuilder();
            AppendRingPath(d, outerWorldRing);
            if (innerHolesWorld != null)
            {
                foreach (var hole in innerHolesWorld)
                    if (hole != null && hole.Count >= 3)
                        AppendRingPath(d, hole);
            }

            string opAttr = fillColor.A < 255
                ? $" fill-opacity=\"{F(fillColor.A / 255.0)}\""
                : "";
            _body.AppendLine($"    <path d=\"{d}\" fill=\"{HexCol(fillColor)}\" fill-rule=\"evenodd\" stroke=\"none\"{opAttr} />");
        }

        private void AppendRingPath(StringBuilder sb, IList<XY> ring)
        {
            for (int i = 0; i < ring.Count; i++)
            {
                var p = ToSvgMm(ring[i]);
                sb.Append(i == 0 ? 'M' : 'L').Append(F(p.X)).Append(' ').Append(F(p.Y)).Append(' ');
            }
            sb.Append("Z ");
        }

        public void DrawText(
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            RgbColor color,
            AttachmentPointType attachment = AttachmentPointType.BottomLeft,
            double widthFactor = 0.85,
            bool backgroundMask = false,
            TextRenderStyle? textStyle = null)
        {
            if (string.IsNullOrWhiteSpace(text)) return;
            double capMm = worldCapHeight * _scaleToMm;
            if (capMm < 0.01) return;

            if (ShxFont.TryDrawText(this, text, worldAnchor, worldCapHeight, rotationRad, color, attachment, widthFactor, backgroundMask, textStyle))
                return;

            TrueTypeFontData resolvedTtf = null;
            if (textStyle.HasValue && (!string.IsNullOrWhiteSpace(textStyle.Value.FontFamily) ||
                                       !string.IsNullOrWhiteSpace(textStyle.Value.FontFilename)))
            {
                resolvedTtf = TrueTypeFontData.ResolveFont(
                    textStyle.Value.FontFamily,
                    textStyle.Value.FontFilename,
                    textStyle.Value.Bold,
                    textStyle.Value.Italic,
                    out _,
                    text);
            }

            double capRatio = resolvedTtf != null ? resolvedTtf.CapToEmRatio : TextMetrics.CapToEmRatio;
            double fontSizeMm = capMm * capRatio;
            double trk = (textStyle.HasValue && textStyle.Value.Tracking > 0.05)
                ? Math.Max(0.5, Math.Min(2.5, textStyle.Value.Tracking))
                : 1.0;
            double wf = Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            var pos = ToSvgMm(worldAnchor);
            double degSvg = -rotationRad * 180.0 / Math.PI;

            string anchorAttr = "start";
            if (attachment == AttachmentPointType.TopCenter ||
                attachment == AttachmentPointType.MiddleCenter ||
                attachment == AttachmentPointType.BottomCenter)
                anchorAttr = "middle";
            else if (attachment == AttachmentPointType.TopRight ||
                     attachment == AttachmentPointType.MiddleRight ||
                     attachment == AttachmentPointType.BottomRight)
                anchorAttr = "end";

            bool isTop = attachment == AttachmentPointType.TopLeft ||
                         attachment == AttachmentPointType.TopCenter ||
                         attachment == AttachmentPointType.TopRight;
            bool isMid = attachment == AttachmentPointType.MiddleLeft ||
                         attachment == AttachmentPointType.MiddleCenter ||
                         attachment == AttachmentPointType.MiddleRight;

            // Viewers disagree about "hanging" and "central": the baseline is placed from the cap height instead.

            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            double lsFactor = (textStyle.HasValue && textStyle.Value.LineSpacingFactor > 0.25)
                ? textStyle.Value.LineSpacingFactor
                : TextMetrics.DefaultLineSpacing;
            double lineStep = capMm * lsFactor;

            string rotPart = Math.Abs(degSvg) > 0.05 ? $" rotate({F(degSvg)})" : "";
            string scalePart = Math.Abs(wf - 1.0) > 0.02 ? $" scale({F(wf)},1)" : "";
            string skewPart = "";
            if (textStyle.HasValue && Math.Abs(textStyle.Value.ObliqueAngleRad) > 1e-4)
            {
                double obDeg = Math.Max(-45.0, Math.Min(45.0, textStyle.Value.ObliqueAngleRad * 180.0 / Math.PI));
                skewPart = $" skewX({F(-obDeg)})";
            }
            string xform = $" transform=\"translate({F(pos.X)},{F(pos.Y)}){rotPart}{scalePart}{skewPart}\"";

            string famList = "ISOCPEUR, 'GOST Common', Arial, sans-serif";
            if (textStyle.HasValue && !string.IsNullOrWhiteSpace(textStyle.Value.FontFamily))
            {
                string safeFam = XmlEsc(textStyle.Value.FontFamily.Trim().Replace("'", ""));
                famList = $"'{safeFam}', " + famList;
            }
            else if (resolvedTtf != null && !string.IsNullOrWhiteSpace(resolvedTtf.FamilyName))
            {
                string safeFam = XmlEsc(resolvedTtf.FamilyName.Trim().Replace("'", ""));
                famList = $"'{safeFam}', " + famList;
            }
            string weightAttr = (textStyle.HasValue && textStyle.Value.Bold) ? " font-weight=\"bold\"" : "";
            string styleAttr = (textStyle.HasValue && textStyle.Value.Italic) ? " font-style=\"italic\"" : "";
            string textOpAttr = color.A < 255 ? $" fill-opacity=\"{F(color.A / 255.0)}\"" : "";

            for (int i = 0; i < lines.Length; i++)
            {
                if (string.IsNullOrWhiteSpace(lines[i])) continue;
                double ly = isTop
                    ? capMm + i * lineStep
                    : (isMid ? capMm * 0.5 + (i - (lines.Length - 1) * 0.5) * lineStep : (i - (lines.Length - 1)) * lineStep);
                string spacing = Math.Abs(trk - 1.0) > 1e-3
                    ? $" letter-spacing=\"{F((trk - 1.0) * TextMetrics.MeasureLineWidth(lines[i], capMm, 1.0, resolvedTtf, false) / lines[i].Length)}\""
                    : "";
                if (backgroundMask)
                {
                    double lwMm = TextMetrics.MeasureLineWidth(lines[i], capMm, 1.0, resolvedTtf) + 0.8;
                    double rx = anchorAttr == "middle" ? -lwMm * 0.5 : (anchorAttr == "end" ? -lwMm : -0.4);
                    double ry = ly - capMm - 0.25;
                    _body.AppendLine(
                        $"    <rect x=\"{F(rx)}\" y=\"{F(ry)}\" width=\"{F(lwMm)}\" height=\"{F(capMm + 0.6)}\"{xform} fill=\"#FFFFFF\" stroke=\"none\" />");
                }
                _body.AppendLine(
                    $"    <text x=\"0\" y=\"{F(ly)}\"{xform} fill=\"{HexCol(color)}\"{textOpAttr} font-family=\"{famList}\"{weightAttr}{styleAttr} font-size=\"{F(fontSizeMm)}\" text-anchor=\"{anchorAttr}\"{spacing}>{XmlEsc(lines[i])}</text>");
            }
        }

        public string BuildSvgXml()
        {
            EndLayer();
            while (_activeClips.Count > 0) PopClip();

            var sb = new StringBuilder(_defs.Length + _body.Length + 512);
            sb.AppendLine("<?xml version=\"1.0\" encoding=\"UTF-8\"?>");
            sb.AppendLine($"<svg xmlns=\"http://www.w3.org/2000/svg\" version=\"1.1\" width=\"{F(_pageWidthMm)}mm\" height=\"{F(_pageHeightMm)}mm\" viewBox=\"0 0 {F(_pageWidthMm)} {F(_pageHeightMm)}\">");
            if (_defs.Length > 0)
            {
                sb.AppendLine("  <defs>");
                sb.Append(_defs);
                sb.AppendLine("  </defs>");
            }
            sb.AppendLine($"  <rect x=\"0\" y=\"0\" width=\"{F(_pageWidthMm)}\" height=\"{F(_pageHeightMm)}\" fill=\"#FFFFFF\" />");
            string turn = _rotationDeg == 90 ? $"0 -1 1 0 0 {F(_pageHeightMm)}"
                : _rotationDeg == 180 ? $"-1 0 0 -1 {F(_pageWidthMm)} {F(_pageHeightMm)}"
                : _rotationDeg == 270 ? $"0 1 -1 0 {F(_pageWidthMm)} 0" : null;
            if (turn != null) sb.AppendLine($"  <g transform=\"matrix({turn})\">");
            sb.Append(_body);
            if (turn != null) sb.AppendLine("  </g>");
            sb.AppendLine("</svg>");
            return sb.ToString();
        }

        public void SaveToFile(string outputPath)
        {
            var dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            File.WriteAllText(outputPath, BuildSvgXml(), new UTF8Encoding(false));
        }

        public void Dispose() { }
    }
}
