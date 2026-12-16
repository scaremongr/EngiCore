using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.IO;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using SysColor = System.Drawing.Color;

namespace AiDwgCore.Rendering
{
    internal sealed class GdiPlusCanvas : ICanvas2D
    {
        private readonly Bitmap _bitmap;
        private readonly Graphics _g;
        private readonly Box2D _viewBounds;
        private readonly double _scale; // pixels per world unit
        private readonly double _offsetX;
        private readonly double _offsetY;
        private readonly double _unitsPerMm;
        private readonly Stack<GraphicsState> _clipStack = new Stack<GraphicsState>();
        private readonly Dictionary<int, Font> _fontCache = new Dictionary<int, Font>();
        private readonly Dictionary<long, Pen> _solidPenCache = new Dictionary<long, Pen>(64);
        private readonly Dictionary<int, SolidBrush> _solidBrushCache = new Dictionary<int, SolidBrush>(32);

        public Box2D ViewBounds => _viewBounds;
        public double UnitsPerMm => _unitsPerMm;
        public int ImageWidth => _bitmap.Width;
        public int ImageHeight => _bitmap.Height;
        public Bitmap RawBitmap => _bitmap;
        public Graphics RawGraphics => _g;
        internal bool HasDarkBackground { get; }

        public GdiPlusCanvas(int imgW, int imgH, Box2D viewBounds, int marginPx = 28, double unitsPerMm = 1.0, SysColor? bgColor = null)
        {
            _viewBounds = viewBounds;
            _unitsPerMm = unitsPerMm > 1e-6 ? unitsPerMm : 1.0;

            double worldW = Math.Max(1e-6, viewBounds.Width);
            double worldH = Math.Max(1e-6, viewBounds.Height);
            double scaleX = (imgW - 2.0 * marginPx) / worldW;
            double scaleY = (imgH - 2.0 * marginPx) / worldH;
            _scale = Math.Min(scaleX, scaleY);
            _offsetX = marginPx + ((imgW - 2.0 * marginPx) - worldW * _scale) * 0.5;
            _offsetY = marginPx + ((imgH - 2.0 * marginPx) - worldH * _scale) * 0.5;

            _bitmap = new Bitmap(imgW, imgH, PixelFormat.Format24bppRgb);
            _g = Graphics.FromImage(_bitmap);
            _g.SmoothingMode = SmoothingMode.HighQuality;
            _g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            _g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            var background = bgColor ?? SysColor.White;
            HasDarkBackground = background.GetBrightness() < 0.5f;
            _g.Clear(background);
        }

        public PointF WorldToScreen(double wx, double wy)
        {
            float sx = (float)(_offsetX + (wx - _viewBounds.MinX) * _scale);
            float sy = (float)(_offsetY + (_viewBounds.MaxY - wy) * _scale);
            return new PointF(sx, sy);
        }

        public PointF WorldToScreen(XY pt) => WorldToScreen(pt.X, pt.Y);

        public double PixelsPerWorldUnit => _scale;
        public double OffsetX => _offsetX;
        public double OffsetY => _offsetY;

        public void BeginLayer(string layerName) { }
        public void EndLayer() { }

        public void PushClipRect(Box2D worldClipRect)
        {
            _clipStack.Push(_g.Save());
            if (worldClipRect.IsValid)
            {
                var tl = WorldToScreen(worldClipRect.MinX, worldClipRect.MaxY);
                var br = WorldToScreen(worldClipRect.MaxX, worldClipRect.MinY);
                float x = Math.Min(tl.X, br.X);
                float y = Math.Min(tl.Y, br.Y);
                float w = Math.Max(1f, Math.Abs(br.X - tl.X));
                float h = Math.Max(1f, Math.Abs(br.Y - tl.Y));
                _g.SetClip(new RectangleF(x, y, w, h), CombineMode.Intersect);
            }
        }

        public void PushClipPolygon(IList<XY> worldPolygon)
        {
            _clipStack.Push(_g.Save());
            if (worldPolygon != null && worldPolygon.Count >= 3)
            {
                var pts = new PointF[worldPolygon.Count];
                for (int i = 0; i < worldPolygon.Count; i++)
                    pts[i] = WorldToScreen(worldPolygon[i].X, worldPolygon[i].Y);
                using (var gp = new GraphicsPath())
                {
                    gp.AddPolygon(pts);
                    _g.SetClip(gp, CombineMode.Intersect);
                }
            }
        }

        public void PopClip()
        {
            if (_clipStack.Count > 0)
                _g.Restore(_clipStack.Pop());
        }

        public void DrawRasterImage(
            string imagePath,
            XY worldOriginBL,
            XY worldTopLeft,
            XY worldTopRight,
            double fade = 0.0)
        {
            if (string.IsNullOrWhiteSpace(imagePath) || !File.Exists(imagePath)) return;
            try
            {
                using (var img = Image.FromFile(imagePath))
                {
                    var pTL = WorldToScreen(worldTopLeft.X, worldTopLeft.Y);
                    var pTR = WorldToScreen(worldTopRight.X, worldTopRight.Y);
                    var pBL = WorldToScreen(worldOriginBL.X, worldOriginBL.Y);
                    var dest = new[] { pTL, pTR, pBL };

                    float f = (float)Math.Max(0.0, Math.Min(0.9, fade));
                    if (f > 0.01f)
                    {
                        using (var attrs = new ImageAttributes())
                        {
                            float k = 1.0f - f;
                            var cm = new ColorMatrix(new[]
                            {
                                new[] { k, 0, 0, 0, 0 },
                                new[] { 0, k, 0, 0, 0 },
                                new[] { 0, 0, k, 0, 0 },
                                new[] { 0, 0, 0, 1f, 0 },
                                new[] { f, f, f, 0, 1f }
                            });
                            attrs.SetColorMatrix(cm, ColorMatrixFlag.Default, ColorAdjustType.Bitmap);
                            _g.DrawImage(img, dest, new Rectangle(0, 0, img.Width, img.Height), GraphicsUnit.Pixel, attrs);
                        }
                    }
                    else
                    {
                        _g.DrawImage(img, dest);
                    }
                }
            }
            catch { }
        }

        private float ComputeStrokePx(double lineWeightMm)
        {
            // Scale mm lineweight gently with zoom so lines look natural both at full-sheet and zoom-in
            double mmPx = (_scale * _unitsPerMm);
            double naturalPx = lineWeightMm * Math.Max(2.2, Math.Min(7.5, mmPx));
            return (float)Math.Max(0.85, Math.Min(6.0, naturalPx));
        }

        private static SysColor ToSys(RgbColor c) => SysColor.FromArgb(c.A, c.R, c.G, c.B);

        private Pen GetCachedSolidPen(RgbColor color, float strokePx)
        {
            int argb = (color.A << 24) | (color.R << 16) | (color.G << 8) | color.B;
            int wq = Math.Max(1, (int)Math.Round(strokePx * 20.0f));
            long key = ((long)argb << 20) | (uint)wq;
            if (!_solidPenCache.TryGetValue(key, out var pen))
            {
                pen = new Pen(ToSys(color), wq / 20.0f)
                {
                    LineJoin = LineJoin.Round,
                    StartCap = LineCap.Round,
                    EndCap = LineCap.Round
                };
                _solidPenCache[key] = pen;
            }
            return pen;
        }

        private SolidBrush GetCachedSolidBrush(RgbColor color)
        {
            int argb = (color.A << 24) | (color.R << 16) | (color.G << 8) | color.B;
            if (!_solidBrushCache.TryGetValue(argb, out var brush))
            {
                brush = new SolidBrush(ToSys(color));
                _solidBrushCache[argb] = brush;
            }
            return brush;
        }

        public void DrawPolyline(
            IList<XY> worldPoints,
            bool closed,
            RgbColor color,
            double lineWeightMm,
            double[] dashPatternWorld = null)
        {
            if (worldPoints == null) return;
            int ptCount = worldPoints.Count;
            if (ptCount < 2) return;

            bool hasDash = dashPatternWorld != null && dashPatternWorld.Length >= 2;
            double imgW = _bitmap.Width;
            double imgH = _bitmap.Height;
            double clipPad = Math.Max(400.0, Math.Max(imgW, imgH) * 0.5);
            double cMinX = -clipPad, cMinY = -clipPad, cMaxX = imgW + clipPad, cMaxY = imgH + clipPad;

            // Zero-allocation fast path for 2-point lines (~80% of all CAD geometry & hatches!)
            if (ptCount == 2)
            {
                var p0 = worldPoints[0];
                var p1 = worldPoints[1];
                double x0 = _offsetX + (p0.X - _viewBounds.MinX) * _scale;
                double y0 = _offsetY + (_viewBounds.MaxY - p0.Y) * _scale;
                double x1 = _offsetX + (p1.X - _viewBounds.MinX) * _scale;
                double y1 = _offsetY + (_viewBounds.MaxY - p1.Y) * _scale;
                if (double.IsNaN(x0) || double.IsInfinity(x0) || double.IsNaN(y0) || double.IsInfinity(y0) ||
                    double.IsNaN(x1) || double.IsInfinity(x1) || double.IsNaN(y1) || double.IsInfinity(y1))
                    return;

                // Trivial screen-bounds rejection (skip GDI+ completely for off-screen segments!)
                if ((x0 < -4.0 && x1 < -4.0) || (x0 > imgW + 4.0 && x1 > imgW + 4.0) ||
                    (y0 < -4.0 && y1 < -4.0) || (y0 > imgH + 4.0 && y1 > imgH + 4.0))
                    return;

                if (Math.Abs(x0) > 5e5 || Math.Abs(y0) > 5e5 || Math.Abs(x1) > 5e5 || Math.Abs(y1) > 5e5)
                {
                    if (!ClipSegment2D(ref x0, ref y0, ref x1, ref y1, cMinX, cMinY, cMaxX, cMaxY))
                        return;
                }

                float strokePx2 = ComputeStrokePx(lineWeightMm);
                if (!hasDash)
                {
                    _g.DrawLine(GetCachedSolidPen(color, strokePx2), (float)x0, (float)y0, (float)x1, (float)y1);
                }
                else
                {
                    using (var pen = CreateDashedPen(color, strokePx2, dashPatternWorld))
                    {
                        _g.DrawLine(pen, (float)x0, (float)y0, (float)x1, (float)y1);
                    }
                }
                return;
            }

            // General N-point polyline path with screen-bounds early reject + overflow clipping
            bool anyOverflow = false;
            double minSx = double.PositiveInfinity, maxSx = double.NegativeInfinity;
            double minSy = double.PositiveInfinity, maxSy = double.NegativeInfinity;
            var rawX = new double[ptCount];
            var rawY = new double[ptCount];
            for (int i = 0; i < ptCount; i++)
            {
                double sx = _offsetX + (worldPoints[i].X - _viewBounds.MinX) * _scale;
                double sy = _offsetY + (_viewBounds.MaxY - worldPoints[i].Y) * _scale;
                if (double.IsNaN(sx) || double.IsInfinity(sx) || double.IsNaN(sy) || double.IsInfinity(sy))
                    return;
                rawX[i] = sx;
                rawY[i] = sy;
                if (sx < minSx) minSx = sx;
                if (sx > maxSx) maxSx = sx;
                if (sy < minSy) minSy = sy;
                if (sy > maxSy) maxSy = sy;
                if (Math.Abs(sx) > 5e5 || Math.Abs(sy) > 5e5)
                    anyOverflow = true;
            }

            if (maxSx < -4.0 || minSx > imgW + 4.0 || maxSy < -4.0 || minSy > imgH + 4.0)
                return;

            float strokePx = ComputeStrokePx(lineWeightMm);
            Pen solidPen = !hasDash ? GetCachedSolidPen(color, strokePx) : null;
            Pen tempDashPen = hasDash ? CreateDashedPen(color, strokePx, dashPatternWorld) : null;
            try
            {
                Pen activePen = solidPen ?? tempDashPen;
                if (!anyOverflow)
                {
                    var pts = new PointF[ptCount];
                    for (int i = 0; i < ptCount; i++)
                        pts[i] = new PointF((float)rawX[i], (float)rawY[i]);
                    if (closed && pts.Length >= 3)
                        _g.DrawPolygon(activePen, pts);
                    else
                        _g.DrawLines(activePen, pts);
                }
                else
                {
                    int segCount = closed ? ptCount : ptCount - 1;
                    for (int i = 0; i < segCount; i++)
                    {
                        int j = (i + 1) % ptCount;
                        double x0 = rawX[i], y0 = rawY[i], x1 = rawX[j], y1 = rawY[j];
                        if (ClipSegment2D(ref x0, ref y0, ref x1, ref y1, cMinX, cMinY, cMaxX, cMaxY))
                        {
                            _g.DrawLine(activePen, (float)x0, (float)y0, (float)x1, (float)y1);
                        }
                    }
                }
            }
            finally
            {
                tempDashPen?.Dispose();
            }
        }

        private Pen CreateDashedPen(RgbColor color, float strokePx, double[] dashPatternWorld)
        {
            var pen = new Pen(ToSys(color), strokePx)
            {
                LineJoin = LineJoin.Round,
                StartCap = LineCap.Round,
                EndCap = LineCap.Round
            };
            var dashUnits = new float[dashPatternWorld.Length];
            float totalPx = 0f;
            for (int i = 0; i < dashPatternWorld.Length; i++)
            {
                float px = (float)(Math.Abs(dashPatternWorld[i]) * _scale);
                totalPx += px;
                dashUnits[i] = Math.Max(0.8f, px / Math.Max(0.8f, strokePx));
            }
            if (totalPx >= 4.0f)
            {
                try { pen.DashPattern = dashUnits; }
                catch { }
            }
            return pen;
        }

        private static int OutCode(double x, double y, double minX, double minY, double maxX, double maxY)
        {
            int c = 0;
            if (x < minX) c |= 1;
            else if (x > maxX) c |= 2;
            if (y < minY) c |= 4;
            else if (y > maxY) c |= 8;
            return c;
        }

        private static bool ClipSegment2D(
            ref double x0, ref double y0, ref double x1, ref double y1,
            double minX, double minY, double maxX, double maxY)
        {
            int c0 = OutCode(x0, y0, minX, minY, maxX, maxY);
            int c1 = OutCode(x1, y1, minX, minY, maxX, maxY);
            for (int iter = 0; iter < 16; iter++)
            {
                if ((c0 | c1) == 0) return true;
                if ((c0 & c1) != 0) return false;
                int cOut = c0 != 0 ? c0 : c1;
                double x = 0, y = 0;
                double dx = x1 - x0, dy = y1 - y0;
                if ((cOut & 8) != 0 && Math.Abs(dy) > 1e-12)
                {
                    x = x0 + dx * (maxY - y0) / dy;
                    y = maxY;
                }
                else if ((cOut & 4) != 0 && Math.Abs(dy) > 1e-12)
                {
                    x = x0 + dx * (minY - y0) / dy;
                    y = minY;
                }
                else if ((cOut & 2) != 0 && Math.Abs(dx) > 1e-12)
                {
                    y = y0 + dy * (maxX - x0) / dx;
                    x = maxX;
                }
                else if ((cOut & 1) != 0 && Math.Abs(dx) > 1e-12)
                {
                    y = y0 + dy * (minX - x0) / dx;
                    x = minX;
                }
                else return false;

                if (cOut == c0) { x0 = x; y0 = y; c0 = OutCode(x0, y0, minX, minY, maxX, maxY); }
                else { x1 = x; y1 = y; c1 = OutCode(x1, y1, minX, minY, maxX, maxY); }
            }
            return false;
        }

        public void FillPolygon(
            IList<XY> outerWorldRing,
            IList<IList<XY>> innerHolesWorld,
            RgbColor fillColor)
        {
            if (outerWorldRing == null || outerWorldRing.Count < 3) return;

            using (var gp = new GraphicsPath(FillMode.Alternate))
            {
                var outerPts = ToScreenArray(outerWorldRing);
                if (outerPts == null || outerPts.Length < 3) return;
                gp.AddPolygon(outerPts);

                if (innerHolesWorld != null)
                {
                    foreach (var hole in innerHolesWorld)
                    {
                        var hPts = ToScreenArray(hole);
                        if (hPts != null && hPts.Length >= 3)
                            gp.AddPolygon(hPts);
                    }
                }

                _g.FillPath(GetCachedSolidBrush(fillColor), gp);
            }
        }

        private PointF[] ToScreenArray(IList<XY> ring)
        {
            if (ring == null || ring.Count < 3) return null;
            // Convert in double precision first, early-reject off-screen polygons, then clip via Sutherland-Hodgman!
            var poly = new List<(double x, double y)>(ring.Count);
            bool needsClip = false;
            double minBound = -12000.0;
            double maxBoundX = _bitmap.Width + 12000.0;
            double maxBoundY = _bitmap.Height + 12000.0;
            double minSx = double.PositiveInfinity, maxSx = double.NegativeInfinity;
            double minSy = double.PositiveInfinity, maxSy = double.NegativeInfinity;
            for (int i = 0; i < ring.Count; i++)
            {
                double sx = _offsetX + (ring[i].X - _viewBounds.MinX) * _scale;
                double sy = _offsetY + (_viewBounds.MaxY - ring[i].Y) * _scale;
                if (double.IsNaN(sx) || double.IsNaN(sy) || double.IsInfinity(sx) || double.IsInfinity(sy))
                    return null;
                if (sx < minSx) minSx = sx;
                if (sx > maxSx) maxSx = sx;
                if (sy < minSy) minSy = sy;
                if (sy > maxSy) maxSy = sy;
                if (sx < minBound || sx > maxBoundX || sy < minBound || sy > maxBoundY)
                    needsClip = true;
                poly.Add((sx, sy));
            }
            if (maxSx < -4.0 || minSx > _bitmap.Width + 4.0 || maxSy < -4.0 || minSy > _bitmap.Height + 4.0)
                return null;
            if (needsClip)
            {
                poly = ClipPolygonToRect(poly, -2000.0, -2000.0, _bitmap.Width + 2000.0, _bitmap.Height + 2000.0);
                if (poly.Count < 3) return null;
            }
            var arr = new PointF[poly.Count];
            for (int i = 0; i < poly.Count; i++)
                arr[i] = new PointF((float)poly[i].x, (float)poly[i].y);
            return arr;
        }

        private static List<(double x, double y)> ClipPolygonToRect(
            List<(double x, double y)> input, double minX, double minY, double maxX, double maxY)
        {
            List<(double x, double y)> ClipEdge(List<(double x, double y)> pts, int edge)
            {
                if (pts.Count == 0) return pts;
                var outPts = new List<(double x, double y)>(pts.Count + 2);
                bool Inside((double x, double y) p)
                {
                    switch (edge)
                    {
                        case 0: return p.x >= minX;
                        case 1: return p.x <= maxX;
                        case 2: return p.y >= minY;
                        default: return p.y <= maxY;
                    }
                }
                (double x, double y) Intersect((double x, double y) a, (double x, double y) b)
                {
                    double dx = b.x - a.x, dy = b.y - a.y;
                    double t = 0.0;
                    switch (edge)
                    {
                        case 0: t = Math.Abs(dx) > 1e-12 ? (minX - a.x) / dx : 0.0; return (minX, a.y + t * dy);
                        case 1: t = Math.Abs(dx) > 1e-12 ? (maxX - a.x) / dx : 0.0; return (maxX, a.y + t * dy);
                        case 2: t = Math.Abs(dy) > 1e-12 ? (minY - a.y) / dy : 0.0; return (a.x + t * dx, minY);
                        default: t = Math.Abs(dy) > 1e-12 ? (maxY - a.y) / dy : 0.0; return (a.x + t * dx, maxY);
                    }
                }
                var prev = pts[pts.Count - 1];
                bool prevIn = Inside(prev);
                for (int i = 0; i < pts.Count; i++)
                {
                    var cur = pts[i];
                    bool curIn = Inside(cur);
                    if (curIn)
                    {
                        if (!prevIn) outPts.Add(Intersect(prev, cur));
                        outPts.Add(cur);
                    }
                    else if (prevIn)
                    {
                        outPts.Add(Intersect(prev, cur));
                    }
                    prev = cur;
                    prevIn = curIn;
                }
                return outPts;
            }
            var res = ClipEdge(input, 0);
            res = ClipEdge(res, 1);
            res = ClipEdge(res, 2);
            return ClipEdge(res, 3);
        }

        public void DrawText(
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            RgbColor color,
            AttachmentPointType attachment = AttachmentPointType.BottomLeft,
            double widthFactor = 0.85,
            bool backgroundMask = false)
        {
            if (string.IsNullOrWhiteSpace(text)) return;
            double pxCap = worldCapHeight * _scale;
            if (pxCap < 0.85) return; // skip truly sub-pixel text only

            // Use exact geometric TrueType em-size (NEVER artificially blow up small table/stamp text!)
            float emPx = (float)Math.Max(1.2, Math.Min(160.0, pxCap * TextMetrics.CapToEmRatio));
            var anchorScreen = WorldToScreen(worldAnchor);
            if (Math.Abs(anchorScreen.X) > 50000 || Math.Abs(anchorScreen.Y) > 50000) return;

            string display = text.Length > 8000 ? text.Substring(0, 8000) + "…" : text;
            var lines = display.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            float angleDegScreen = (float)(-rotationRad * 180.0 / Math.PI); // screen Y is inverted

            var state = _g.Save();
            try
            {
                _g.TranslateTransform(anchorScreen.X, anchorScreen.Y);
                if (Math.Abs(angleDegScreen) > 0.1f)
                    _g.RotateTransform(angleDegScreen);

                float wf = (float)Math.Max(0.45, Math.Min(1.5, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
                if (Math.Abs(wf - 1.0f) > 0.02f)
                    _g.ScaleTransform(wf, 1.0f);

                var font = GetCachedGostFont(emPx);
                using (var sf = new StringFormat(StringFormat.GenericTypographic))
                using (var brush = new SolidBrush(ToSys(color)))
                {
                    sf.FormatFlags |= StringFormatFlags.NoClip | StringFormatFlags.MeasureTrailingSpaces;

                    // Compute exact distance from DrawString top (y=0) to cap-height top using FontFamily metrics
                    int emDesign = Math.Max(1, font.FontFamily.GetEmHeight(font.Style));
                    int ascentDesign = font.FontFamily.GetCellAscent(font.Style);
                    float baselineOffsetPx = emPx * (ascentDesign / (float)emDesign);
                    float capTopOffsetPx = baselineOffsetPx - (float)pxCap;

                    float lineStepPx = (float)(pxCap * TextMetrics.DefaultLineSpacing);
                    float totalBlockCapH = (float)(pxCap + Math.Max(0, lines.Length - 1) * lineStepPx);

                    float capTop0;
                    if (attachment == AttachmentPointType.TopLeft ||
                        attachment == AttachmentPointType.TopCenter ||
                        attachment == AttachmentPointType.TopRight)
                        capTop0 = 0f;
                    else if (attachment == AttachmentPointType.MiddleLeft ||
                             attachment == AttachmentPointType.MiddleCenter ||
                             attachment == AttachmentPointType.MiddleRight)
                        capTop0 = -totalBlockCapH * 0.5f;
                    else
                        capTop0 = -totalBlockCapH;

                    bool isCenter = attachment == AttachmentPointType.TopCenter ||
                                    attachment == AttachmentPointType.MiddleCenter ||
                                    attachment == AttachmentPointType.BottomCenter;
                    bool isRight = attachment == AttachmentPointType.TopRight ||
                                   attachment == AttachmentPointType.MiddleRight ||
                                   attachment == AttachmentPointType.BottomRight;

                    var lineWidths = new float[lines.Length];
                    float maxLineW = 0f;
                    for (int li = 0; li < lines.Length; li++)
                    {
                        if (!string.IsNullOrEmpty(lines[li]))
                        {
                            SizeF lsz = _g.MeasureString(lines[li], font, 100000, sf);
                            lineWidths[li] = lsz.Width;
                            if (lsz.Width > maxLineW) maxLineW = lsz.Width;
                        }
                    }

                    if (backgroundMask && maxLineW > 0.5f)
                    {
                        float maskX = isCenter ? -maxLineW * 0.5f : (isRight ? -maxLineW : 0f);
                        using (var maskBrush = new SolidBrush(SysColor.FromArgb(235, 255, 255, 255)))
                        {
                            _g.FillRectangle(maskBrush, maskX - 1.5f, capTop0 - 1.2f, maxLineW + 3.0f, totalBlockCapH + 2.4f);
                        }
                    }

                    for (int li = 0; li < lines.Length; li++)
                    {
                        string ln = lines[li];
                        if (string.IsNullOrWhiteSpace(ln)) continue;
                        float lw = lineWidths[li];
                        float dx = isCenter ? -lw * 0.5f : (isRight ? -lw : 0f);
                        float lineCapTop = capTop0 + li * lineStepPx;
                        float drawY = lineCapTop - capTopOffsetPx;
                        _g.DrawString(ln, font, brush, dx, drawY, sf);
                    }
                }
            }
            finally
            {
                _g.Restore(state);
            }
        }

        /// <summary>
        /// Computes the exact world-space bounding box that GDI+ DrawText renders at the given scale
        /// (pxPerWorldUnit) so self-tests can verify zero cell-grid overflow in actual GDI+ pixels!
        /// </summary>
        internal static Box2D MeasureGdiTextWorldBox(
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            AttachmentPointType attachment,
            double widthFactor,
            double pxPerWorldUnit = 3.8)
        {
            if (string.IsNullOrWhiteSpace(text) || worldCapHeight <= 1e-6)
                return Box2D.Empty;

            double pxCap = worldCapHeight * pxPerWorldUnit;
            float emPx = (float)Math.Max(1.2, Math.Min(160.0, pxCap * TextMetrics.CapToEmRatio));
            float wf = (float)Math.Max(0.45, Math.Min(1.5, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');

            using (var bmp = new Bitmap(8, 8, PixelFormat.Format24bppRgb))
            using (var g = Graphics.FromImage(bmp))
            using (var font = CreateGostFont(emPx))
            using (var sf = new StringFormat(StringFormat.GenericTypographic))
            {
                g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
                sf.FormatFlags |= StringFormatFlags.NoClip | StringFormatFlags.MeasureTrailingSpaces;

                float maxLineW = 0f;
                foreach (var ln in lines)
                {
                    if (string.IsNullOrWhiteSpace(ln)) continue;
                    float w = g.MeasureString(ln, font, 100000, sf).Width * wf;
                    if (w > maxLineW) maxLineW = w;
                }

                double worldW = maxLineW / pxPerWorldUnit;
                double worldH = worldCapHeight + Math.Max(0, lines.Length - 1) * worldCapHeight * TextMetrics.DefaultLineSpacing;

                double localCx = worldW * 0.5;
                double localCy = worldH * 0.5;
                switch (attachment)
                {
                    case AttachmentPointType.TopLeft: localCx = worldW * 0.5; localCy = -worldH * 0.5; break;
                    case AttachmentPointType.TopCenter: localCx = 0.0; localCy = -worldH * 0.5; break;
                    case AttachmentPointType.TopRight: localCx = -worldW * 0.5; localCy = -worldH * 0.5; break;
                    case AttachmentPointType.MiddleLeft: localCx = worldW * 0.5; localCy = 0.0; break;
                    case AttachmentPointType.MiddleCenter: localCx = 0.0; localCy = 0.0; break;
                    case AttachmentPointType.MiddleRight: localCx = -worldW * 0.5; localCy = 0.0; break;
                    case AttachmentPointType.BottomLeft: localCx = worldW * 0.5; localCy = worldH * 0.5; break;
                    case AttachmentPointType.BottomCenter: localCx = 0.0; localCy = worldH * 0.5; break;
                    case AttachmentPointType.BottomRight: localCx = -worldW * 0.5; localCy = worldH * 0.5; break;
                }

                double cos = Math.Cos(rotationRad);
                double sin = Math.Sin(rotationRad);
                var center = new XY(
                    worldAnchor.X + localCx * cos - localCy * sin,
                    worldAnchor.Y + localCx * sin + localCy * cos);

                return new Obb2D(center, worldW * 0.5, worldH * 0.5, rotationRad).ToAabb();
            }
        }

        private Font GetCachedGostFont(float emPx)
        {
            int key = Math.Max(4, (int)Math.Round(emPx * 4.0f));
            if (!_fontCache.TryGetValue(key, out var font))
            {
                font = CreateGostFont(key / 4.0f);
                _fontCache[key] = font;
            }
            return font;
        }

        private static Font CreateGostFont(float emPx)
        {
            try
            {
                var f = new Font("ISOCPEUR", emPx, FontStyle.Italic, GraphicsUnit.Pixel);
                if (f.Name.IndexOf("ISOCPEUR", StringComparison.OrdinalIgnoreCase) >= 0)
                    return f;
                f.Dispose();
            }
            catch { }

            try
            {
                var f = new Font("GOST Common", emPx, FontStyle.Italic, GraphicsUnit.Pixel);
                if (f.Name.IndexOf("GOST", StringComparison.OrdinalIgnoreCase) >= 0)
                    return f;
                f.Dispose();
            }
            catch { }

            return new Font("Arial", emPx, FontStyle.Regular, GraphicsUnit.Pixel);
        }

        public void SavePng(string outputPath)
        {
            _bitmap.Save(outputPath, ImageFormat.Png);
        }

        public void SaveImage(string outputPath)
        {
            if (outputPath != null && outputPath.EndsWith(".bmp", StringComparison.OrdinalIgnoreCase))
                _bitmap.Save(outputPath, ImageFormat.Bmp);
            else
                _bitmap.Save(outputPath, ImageFormat.Png);
        }

        public void Dispose()
        {
            foreach (var f in _fontCache.Values)
                try { f?.Dispose(); } catch { }
            _fontCache.Clear();
            foreach (var pen in _solidPenCache.Values)
                try { pen?.Dispose(); } catch { }
            _solidPenCache.Clear();
            foreach (var b in _solidBrushCache.Values)
                try { b?.Dispose(); } catch { }
            _solidBrushCache.Clear();
            _g?.Dispose();
            _bitmap?.Dispose();
        }
    }
}
