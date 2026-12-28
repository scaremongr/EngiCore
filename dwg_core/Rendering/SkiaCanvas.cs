using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using SkiaSharp;

namespace AiDwgCore.Rendering
{
    internal sealed class SkiaCanvas : ICanvas2D
    {
        private readonly SKBitmap _bitmap;
        private readonly SKCanvas _canvas;
        private readonly Box2D _viewBounds;
        private readonly double _scale; // pixels per world unit
        private readonly double _offsetX;
        private readonly double _offsetY;
        private readonly double _cameraOriginX;
        private readonly double _cameraOriginY;
        private readonly double _centerPxX;
        private readonly double _centerPxY;
        private readonly double _unitsPerMm;
        private int _clipDepth;
        private readonly Dictionary<int, SKFont> _fontCache = new Dictionary<int, SKFont>();
        private readonly Dictionary<long, SKPaint> _solidStrokePaintCache = new Dictionary<long, SKPaint>(64);
        private readonly Dictionary<int, SKPaint> _solidFillPaintCache = new Dictionary<int, SKPaint>(32);

        private static readonly ConcurrentDictionary<string, SKTypeface> CustomTypefaceByPath =
            new ConcurrentDictionary<string, SKTypeface>(StringComparer.OrdinalIgnoreCase);

        private static readonly Lazy<SKTypeface> CachedGostTypeface = new Lazy<SKTypeface>(LoadGostTypeface);
        private static readonly Lazy<SKTypeface> CachedUiSansRegular = new Lazy<SKTypeface>(() => LoadUiTypeface(bold: false, mono: false));
        private static readonly Lazy<SKTypeface> CachedUiSansBold = new Lazy<SKTypeface>(() => LoadUiTypeface(bold: true, mono: false));
        private static readonly Lazy<SKTypeface> CachedUiMonoBold = new Lazy<SKTypeface>(() => LoadUiTypeface(bold: true, mono: true));

        private static SKTypeface GetCachedTypefaceFromFile(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return null;
            return CustomTypefaceByPath.GetOrAdd(path, p =>
            {
                try
                {
                    if (!File.Exists(p)) return null;
                    return SKTypeface.FromFile(p);
                }
                catch
                {
                    return null;
                }
            });
        }

        public Box2D ViewBounds => _viewBounds;
        public double UnitsPerMm => _unitsPerMm;
        public double CurveTolerance => 0.1 / Math.Max(1e-300, _scale);
        public int ImageWidth => _bitmap.Width;
        public int ImageHeight => _bitmap.Height;
        public SKBitmap RawBitmap => _bitmap;
        public SKCanvas RawCanvas => _canvas;
        internal bool HasDarkBackground { get; }

        public SkiaCanvas(int imgW, int imgH, Box2D viewBounds, int marginPx = 28, double unitsPerMm = 1.0, RgbColor? bgColor = null)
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
            // Double-precision camera origin shift at the center of viewBounds eliminates
            // float32 quantization & cancellation on geodetic coordinates (> 10^9).
            _cameraOriginX = viewBounds.MinX + worldW * 0.5;
            _cameraOriginY = viewBounds.MinY + worldH * 0.5;
            _centerPxX = _offsetX + worldW * _scale * 0.5;
            _centerPxY = _offsetY + worldH * _scale * 0.5;

            _bitmap = new SKBitmap(new SKImageInfo(imgW, imgH, SKColorType.Rgba8888, SKAlphaType.Premul));
            _canvas = new SKCanvas(_bitmap);
            var background = bgColor ?? RgbColor.White;
            HasDarkBackground = GetBrightness(background) < 0.5f;
            _canvas.Clear(ToSk(background));
        }

        internal static float GetBrightness(RgbColor c)
        {
            float r = c.R / 255f;
            float g = c.G / 255f;
            float b = c.B / 255f;
            float max = Math.Max(r, Math.Max(g, b));
            float min = Math.Min(r, Math.Min(g, b));
            return (max + min) * 0.5f;
        }

        internal static float GetBrightness(SKColor c)
        {
            return GetBrightness(new RgbColor(c.Red, c.Green, c.Blue, c.Alpha));
        }

        internal static SKColor ToSk(RgbColor c) => new SKColor(c.R, c.G, c.B, c.A);

        public void WorldToScreenDouble(double wx, double wy, out double sx, out double sy)
        {
            sx = _centerPxX + (wx - _cameraOriginX) * _scale;
            sy = _centerPxY - (wy - _cameraOriginY) * _scale;
        }

        public SKPoint WorldToScreen(double wx, double wy)
        {
            WorldToScreenDouble(wx, wy, out double sx, out double sy);
            return new SKPoint((float)sx, (float)sy);
        }

        public SKPoint WorldToScreen(XY pt) => WorldToScreen(pt.X, pt.Y);

        public double PixelsPerWorldUnit => _scale;
        public double OffsetX => _offsetX;
        public double OffsetY => _offsetY;

        public void BeginLayer(string layerName) { }
        public void EndLayer() { }

        public void PushClipRect(Box2D worldClipRect)
        {
            _canvas.Save();
            _clipDepth++;
            if (worldClipRect.IsValid)
            {
                var tl = WorldToScreen(worldClipRect.MinX, worldClipRect.MaxY);
                var br = WorldToScreen(worldClipRect.MaxX, worldClipRect.MinY);
                float x = Math.Min(tl.X, br.X);
                float y = Math.Min(tl.Y, br.Y);
                float w = Math.Max(1f, Math.Abs(br.X - tl.X));
                float h = Math.Max(1f, Math.Abs(br.Y - tl.Y));
                _canvas.ClipRect(SKRect.Create(x, y, w, h), SKClipOperation.Intersect, antialias: true);
            }
        }

        public void PushClipPolygon(IList<XY> worldPolygon)
        {
            _canvas.Save();
            _clipDepth++;
            if (worldPolygon != null && worldPolygon.Count >= 3)
            {
                var pts = new SKPoint[worldPolygon.Count];
                for (int i = 0; i < worldPolygon.Count; i++)
                    pts[i] = WorldToScreen(worldPolygon[i].X, worldPolygon[i].Y);
                using (var path = new SKPath())
                {
                    path.AddPoly(pts, close: true);
                    _canvas.ClipPath(path, SKClipOperation.Intersect, antialias: true);
                }
            }
        }

        public void PopClip()
        {
            if (_clipDepth > 0)
            {
                _canvas.Restore();
                _clipDepth--;
            }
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
                using (var img = SKImage.FromEncodedData(imagePath))
                {
                    if (img == null || img.Width <= 0 || img.Height <= 0) return;

                    var pTL = WorldToScreen(worldTopLeft.X, worldTopLeft.Y);
                    var pTR = WorldToScreen(worldTopRight.X, worldTopRight.Y);
                    var pBL = WorldToScreen(worldOriginBL.X, worldOriginBL.Y);

                    double w = img.Width;
                    double h = img.Height;
                    double dx1 = pTR.X - pTL.X;
                    double dy1 = pTR.Y - pTL.Y;
                    double dx2 = pBL.X - pTL.X;
                    double dy2 = pBL.Y - pTL.Y;

                    var matrix = new SKMatrix(
                        (float)(dx1 / w), (float)(dx2 / h), pTL.X,
                        (float)(dy1 / w), (float)(dy2 / h), pTL.Y,
                        0f, 0f, 1f);

                    var sampling = new SKSamplingOptions(SKCubicResampler.CatmullRom);
                    float f = (float)Math.Max(0.0, Math.Min(0.9, fade));

                    _canvas.Save();
                    try
                    {
                        _canvas.Concat(matrix);
                        var srcRect = new SKRect(0, 0, img.Width, img.Height);
                        if (f > 0.01f)
                        {
                            float k = 1.0f - f;
                            var cm = new float[]
                            {
                                k, 0, 0, 0, f,
                                0, k, 0, 0, f,
                                0, 0, k, 0, f,
                                0, 0, 0, 1f, 0
                            };
                            using (var cf = SKColorFilter.CreateColorMatrix(cm))
                            using (var paint = new SKPaint { ColorFilter = cf, IsAntialias = true })
                            {
                                _canvas.DrawImage(img, srcRect, srcRect, sampling, paint);
                            }
                        }
                        else
                        {
                            _canvas.DrawImage(img, srcRect, srcRect, sampling);
                        }
                    }
                    finally
                    {
                        _canvas.Restore();
                    }
                }
            }
            catch { }
        }

        private float ComputeStrokePx(double lineWeightMm)
        {
            double mmPx = (_scale * _unitsPerMm);
            double naturalPx = lineWeightMm * Math.Max(2.2, Math.Min(7.5, mmPx));
            return (float)Math.Max(0.85, Math.Min(6.0, naturalPx));
        }

        private SKPaint GetCachedSolidStrokePaint(RgbColor color, float strokePx)
        {
            int argb = (color.A << 24) | (color.R << 16) | (color.G << 8) | color.B;
            int wq = Math.Max(1, (int)Math.Round(strokePx * 20.0f));
            long key = ((long)argb << 20) | (uint)wq;
            if (!_solidStrokePaintCache.TryGetValue(key, out var paint))
            {
                paint = new SKPaint
                {
                    Color = ToSk(color),
                    StrokeWidth = wq / 20.0f,
                    Style = SKPaintStyle.Stroke,
                    StrokeJoin = SKStrokeJoin.Round,
                    StrokeCap = SKStrokeCap.Round,
                    IsAntialias = true
                };
                _solidStrokePaintCache[key] = paint;
            }
            return paint;
        }

        private SKPaint GetCachedSolidFillPaint(RgbColor color)
        {
            int argb = (color.A << 24) | (color.R << 16) | (color.G << 8) | color.B;
            if (!_solidFillPaintCache.TryGetValue(argb, out var paint))
            {
                paint = new SKPaint
                {
                    Color = ToSk(color),
                    Style = SKPaintStyle.Fill,
                    IsAntialias = true
                };
                _solidFillPaintCache[argb] = paint;
            }
            return paint;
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

            // Fast path for 2-point segments
            if (ptCount == 2)
            {
                var p0 = worldPoints[0];
                var p1 = worldPoints[1];
                WorldToScreenDouble(p0.X, p0.Y, out double x0, out double y0);
                WorldToScreenDouble(p1.X, p1.Y, out double x1, out double y1);
                if (double.IsNaN(x0) || double.IsInfinity(x0) || double.IsNaN(y0) || double.IsInfinity(y0) ||
                    double.IsNaN(x1) || double.IsInfinity(x1) || double.IsNaN(y1) || double.IsInfinity(y1))
                    return;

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
                    _canvas.DrawLine((float)x0, (float)y0, (float)x1, (float)y1, GetCachedSolidStrokePaint(color, strokePx2));
                }
                else
                {
                    using (var dashHolder = CreateDashedPaint(color, strokePx2, dashPatternWorld, out var dashEffect))
                    using (dashEffect)
                    using (var dashPath = new SKPath())
                    {
                        // SKCanvas.DrawLine does not honor SKPathEffect on all Skia builds;
                        // draw the 2-point segment as a path so raster dashes match PDF/SVG.
                        dashPath.MoveTo((float)x0, (float)y0);
                        dashPath.LineTo((float)x1, (float)y1);
                        _canvas.DrawPath(dashPath, dashHolder);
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
                WorldToScreenDouble(worldPoints[i].X, worldPoints[i].Y, out double sx, out double sy);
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
            SKPaint solidPaint = !hasDash ? GetCachedSolidStrokePaint(color, strokePx) : null;
            SKPathEffect tempDashEffect = null;
            SKPaint tempDashPaint = hasDash ? CreateDashedPaint(color, strokePx, dashPatternWorld, out tempDashEffect) : null;
            try
            {
                SKPaint activePaint = solidPaint ?? tempDashPaint;
                if (!anyOverflow)
                {
                    using (var path = new SKPath())
                    {
                        path.MoveTo((float)rawX[0], (float)rawY[0]);
                        for (int i = 1; i < ptCount; i++)
                            path.LineTo((float)rawX[i], (float)rawY[i]);
                        if (closed && ptCount >= 3)
                            path.Close();
                        _canvas.DrawPath(path, activePaint);
                    }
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
                            _canvas.DrawLine((float)x0, (float)y0, (float)x1, (float)y1, activePaint);
                        }
                    }
                }
            }
            finally
            {
                tempDashPaint?.Dispose();
                tempDashEffect?.Dispose();
            }
        }

        private SKPaint CreateDashedPaint(RgbColor color, float strokePx, double[] dashPatternWorld, out SKPathEffect dashEffect)
        {
            dashEffect = null;
            var paint = new SKPaint
            {
                Color = ToSk(color),
                StrokeWidth = strokePx,
                Style = SKPaintStyle.Stroke,
                StrokeJoin = SKStrokeJoin.Round,
                // Dashed strokes use butt caps: round caps extend into the gap and can
                // visually close short GOST dash-dot gaps into an apparently solid line.
                StrokeCap = SKStrokeCap.Butt,
                IsAntialias = true
            };

            int evenCount = dashPatternWorld.Length - (dashPatternWorld.Length % 2);
            if (evenCount >= 2)
            {
                var intervals = new float[evenCount];
                float totalPx = 0f;
                for (int i = 0; i < evenCount; i++)
                {
                    float px = (float)Math.Max(Math.Max(0.8f, strokePx * 0.8f), Math.Abs(dashPatternWorld[i]) * _scale);
                    totalPx += px;
                    intervals[i] = px;
                }
                if (totalPx >= 4.0f)
                {
                    dashEffect = SKPathEffect.CreateDash(intervals, 0f);
                    paint.PathEffect = dashEffect;
                }
            }
            return paint;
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

            using (var path = new SKPath { FillType = SKPathFillType.EvenOdd })
            {
                var outerPts = ToScreenArray(outerWorldRing);
                if (outerPts == null || outerPts.Length < 3) return;
                path.AddPoly(outerPts, close: true);

                if (innerHolesWorld != null)
                {
                    foreach (var hole in innerHolesWorld)
                    {
                        var hPts = ToScreenArray(hole);
                        if (hPts != null && hPts.Length >= 3)
                            path.AddPoly(hPts, close: true);
                    }
                }

                _canvas.DrawPath(path, GetCachedSolidFillPaint(fillColor));
            }
        }

        private SKPoint[] ToScreenArray(IList<XY> ring)
        {
            if (ring == null || ring.Count < 3) return null;
            var poly = new List<(double x, double y)>(ring.Count);
            bool needsClip = false;
            double minBound = -12000.0;
            double maxBoundX = _bitmap.Width + 12000.0;
            double maxBoundY = _bitmap.Height + 12000.0;
            double minSx = double.PositiveInfinity, maxSx = double.NegativeInfinity;
            double minSy = double.PositiveInfinity, maxSy = double.NegativeInfinity;
            for (int i = 0; i < ring.Count; i++)
            {
                WorldToScreenDouble(ring[i].X, ring[i].Y, out double sx, out double sy);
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
            var arr = new SKPoint[poly.Count];
            for (int i = 0; i < poly.Count; i++)
                arr[i] = new SKPoint((float)poly[i].x, (float)poly[i].y);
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
                    double t;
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
            bool backgroundMask = false,
            TextRenderStyle? textStyle = null)
        {
            if (string.IsNullOrWhiteSpace(text)) return;
            double pxCap = worldCapHeight * _scale;
            if (pxCap < 0.85) return;

            if (ShxFont.TryDrawText(this, text, worldAnchor, worldCapHeight, rotationRad, color, attachment, widthFactor, backgroundMask, textStyle))
                return;

            TrueTypeFontData resolvedTtf = null;
            SKTypeface customTypeface = null;
            if (textStyle.HasValue && (!string.IsNullOrWhiteSpace(textStyle.Value.FontFamily) ||
                                       !string.IsNullOrWhiteSpace(textStyle.Value.FontFilename) ||
                                       textStyle.Value.Bold || textStyle.Value.Italic))
            {
                resolvedTtf = TrueTypeFontData.ResolveFont(
                    textStyle.Value.FontFamily,
                    textStyle.Value.FontFilename,
                    textStyle.Value.Bold,
                    textStyle.Value.Italic,
                    out _,
                    text);
                if (resolvedTtf != null && !string.IsNullOrEmpty(resolvedTtf.SourcePath))
                    customTypeface = GetCachedTypefaceFromFile(resolvedTtf.SourcePath);
            }

            double capRatio = resolvedTtf != null ? resolvedTtf.CapToEmRatio : TextMetrics.CapToEmRatio;
            float emPx = (float)Math.Max(1.2, Math.Min(4000.0, pxCap * capRatio));
            var anchorScreen = WorldToScreen(worldAnchor);
            if (Math.Abs(anchorScreen.X) > 50000 || Math.Abs(anchorScreen.Y) > 50000) return;

            string display = text.Length > 8000 ? text.Substring(0, 8000) + "…" : text;
            var glyphs = resolvedTtf ?? TrueTypeFontData.TryLoadSystemFont();
            if (glyphs != null) display = glyphs.Displayable(display);
            var lines = display.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            float angleDegScreen = (float)(-rotationRad * 180.0 / Math.PI);

            _canvas.Save();
            try
            {
                _canvas.Translate(anchorScreen.X, anchorScreen.Y);
                if (Math.Abs(angleDegScreen) > 0.1f)
                    _canvas.RotateDegrees(angleDegScreen);

                double trk = (textStyle.HasValue && textStyle.Value.Tracking > 0.05)
                    ? Math.Max(0.5, Math.Min(2.5, textStyle.Value.Tracking))
                    : 1.0;
                float wf = (float)(Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor)));
                if (Math.Abs(wf - 1.0f) > 0.02f)
                    _canvas.Scale(wf, 1.0f);

                // Oblique/italic skew (in Y-down screen coordinates, positive CAD oblique leans right -> negative SkewX)
                float skewX = 0f;
                if (textStyle.HasValue)
                {
                    double obRad = textStyle.Value.ObliqueAngleRad;
                    if (Math.Abs(obRad) > 1e-4)
                    {
                        double clampedOb = Math.Max(-1.05, Math.Min(1.05, obRad));
                        skewX = (float)-Math.Max(-0.85, Math.Min(0.85, Math.Tan(clampedOb)));
                    }
                    else if (textStyle.Value.Italic && (resolvedTtf == null || !resolvedTtf.IsItalic))
                    {
                        skewX = -0.2126f;
                    }
                }

                SKFont tempCustomFont = null;
                var font = customTypeface != null
                    ? (tempCustomFont = new SKFont(customTypeface, emPx) { Subpixel = true, Edging = SKFontEdging.Antialias, SkewX = skewX })
                    : (Math.Abs(skewX) > 1e-4f
                        ? (tempCustomFont = new SKFont(CachedGostTypeface.Value, emPx) { Subpixel = true, Edging = SKFontEdging.Antialias, SkewX = skewX })
                        : GetCachedGostFont(emPx));
                try
                {
                var paint = GetCachedSolidFillPaint(color);

                double lsFactor = (textStyle.HasValue && textStyle.Value.LineSpacingFactor > 0.25)
                    ? textStyle.Value.LineSpacingFactor
                    : TextMetrics.DefaultLineSpacing;
                float lineStepPx = (float)(pxCap * lsFactor);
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
                        float lw = font.MeasureText(lines[li]) * (float)trk;
                        lineWidths[li] = lw;
                        if (lw > maxLineW) maxLineW = lw;
                    }
                }

                if (backgroundMask && maxLineW > 0.5f)
                {
                    float maskX = isCenter ? -maxLineW * 0.5f : (isRight ? -maxLineW : 0f);
                    var maskPaint = GetCachedSolidFillPaint(new RgbColor(255, 255, 255, 235));
                    _canvas.DrawRect(SKRect.Create(maskX - 1.5f, capTop0 - 1.2f, maxLineW + 3.0f, totalBlockCapH + 2.4f), maskPaint);
                }

                for (int li = 0; li < lines.Length; li++)
                {
                    string ln = lines[li];
                    if (string.IsNullOrWhiteSpace(ln)) continue;
                    float lw = lineWidths[li];
                    float dx = isCenter ? -lw * 0.5f : (isRight ? -lw : 0f);
                    float lineCapTop = capTop0 + li * lineStepPx;
                    float baselineY = lineCapTop + (float)pxCap;
                    if (Math.Abs(trk - 1.0) < 1e-3)
                    {
                        _canvas.DrawText(ln, dx, baselineY, SKTextAlign.Left, font, paint);
                        continue;
                    }
                    // Tracking (\T) moves the characters apart, it does not stretch them.
                    foreach (char c in ln)
                    {
                        string cs = c.ToString();
                        _canvas.DrawText(cs, dx, baselineY, SKTextAlign.Left, font, paint);
                        dx += font.MeasureText(cs) * (float)trk;
                    }
                }
                }
                finally
                {
                    tempCustomFont?.Dispose();
                }
            }
            finally
            {
                _canvas.Restore();
            }
        }

        /// <summary>
        /// Computes the exact world-space bounding box that Skia DrawText renders at the given scale
        /// (pxPerWorldUnit) so self-tests verify zero cell-grid overflow in actual raster pixels.
        /// </summary>
        internal static Box2D MeasureTextWorldBox(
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
            float wf = (float)Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');

            using (var font = CreateGostFont(emPx))
            {
                float maxLineW = 0f;
                foreach (var ln in lines)
                {
                    if (string.IsNullOrWhiteSpace(ln)) continue;
                    float w = font.MeasureText(ln) * wf;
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

        private SKFont GetCachedGostFont(float emPx)
        {
            int key = Math.Max(4, (int)Math.Round(emPx * 4.0f));
            if (!_fontCache.TryGetValue(key, out var font))
            {
                font = CreateGostFont(key / 4.0f);
                _fontCache[key] = font;
            }
            return font;
        }

        private static SKFont CreateGostFont(float emPx)
        {
            return new SKFont(CachedGostTypeface.Value, emPx)
            {
                Subpixel = true,
                Edging = SKFontEdging.Antialias
            };
        }

        internal static SKTypeface ResolveGostTypeface() => CachedGostTypeface.Value;

        internal static SKTypeface ResolveUiTypeface(bool bold, bool mono)
        {
            if (mono) return CachedUiMonoBold.Value;
            return bold ? CachedUiSansBold.Value : CachedUiSansRegular.Value;
        }

        internal static void DrawTextTopLeft(SKCanvas canvas, string text, SKFont font, SKPaint paint, float x, float topY)
        {
            if (string.IsNullOrEmpty(text)) return;
            float baselineY = topY - font.Metrics.Ascent;
            canvas.DrawText(text, x, baselineY, SKTextAlign.Left, font, paint);
        }

        internal static float MeasureTextHeight(SKFont font)
        {
            var m = font.Metrics;
            return Math.Max(font.Size, m.Descent - m.Ascent);
        }

        private static SKTypeface TryMatchFamily(string family, SKFontStyle style)
        {
            try
            {
                var tf = SKTypeface.FromFamilyName(family, style);
                if (tf != null &&
                    tf.FamilyName != null &&
                    tf.FamilyName.IndexOf(family, StringComparison.OrdinalIgnoreCase) >= 0 &&
                    tf.ContainsGlyph('A') &&
                    tf.ContainsGlyph('\u0410'))
                {
                    return tf;
                }
                tf?.Dispose();
            }
            catch { }
            return null;
        }

        private static SKTypeface TryLoadFontFile(string path)
        {
            try
            {
                if (!File.Exists(path)) return null;
                var tf = SKTypeface.FromFile(path);
                if (tf != null && tf.ContainsGlyph('A') && tf.ContainsGlyph('\u0410'))
                    return tf;
                tf?.Dispose();
            }
            catch { }
            return null;
        }

        private static SKTypeface LoadGostTypeface()
        {
            return TryMatchFamily("ISOCPEUR", SKFontStyle.Italic)
                ?? TryMatchFamily("GOST Common", SKFontStyle.Italic)
                ?? TryMatchFamily("Arial", SKFontStyle.Normal)
                ?? TryMatchFamily("Liberation Sans", SKFontStyle.Normal)
                ?? TryLoadFontFile("/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf")
                ?? TryMatchFamily("DejaVu Sans", SKFontStyle.Normal)
                ?? TryLoadFontFile("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
                ?? TryLoadFontFile("/usr/share/fonts/truetype/freefont/FreeSans.ttf")
                ?? SKTypeface.Default;
        }

        private static SKTypeface LoadUiTypeface(bool bold, bool mono)
        {
            var style = bold ? SKFontStyle.Bold : SKFontStyle.Normal;
            if (mono)
            {
                return TryMatchFamily("Consolas", style)
                    ?? TryMatchFamily("Liberation Mono", style)
                    ?? TryLoadFontFile(bold
                        ? "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf"
                        : "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf")
                    ?? TryMatchFamily("DejaVu Sans Mono", style)
                    ?? TryLoadFontFile(bold
                        ? "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
                        : "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf")
                    ?? TryLoadFontFile("/usr/share/fonts/truetype/freefont/FreeMono.ttf")
                    ?? SKTypeface.Default;
            }

            return TryMatchFamily("Segoe UI", style)
                ?? TryMatchFamily("Arial", style)
                ?? TryMatchFamily("Liberation Sans", style)
                ?? TryLoadFontFile(bold
                    ? "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"
                    : "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf")
                ?? TryMatchFamily("DejaVu Sans", style)
                ?? TryLoadFontFile(bold
                    ? "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
                    : "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
                ?? TryLoadFontFile("/usr/share/fonts/truetype/freefont/FreeSans.ttf")
                ?? SKTypeface.Default;
        }

        public void SavePng(string outputPath)
        {
            if (string.IsNullOrWhiteSpace(outputPath)) return;
            var dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            using (var img = SKImage.FromBitmap(_bitmap))
            using (var data = img.Encode(SKEncodedImageFormat.Png, 100))
            using (var fs = File.Open(outputPath, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                if (data == null)
                    throw new InvalidOperationException($"Skia failed to encode PNG: {outputPath}");
                data.SaveTo(fs);
            }
        }

        public void SaveImage(string outputPath)
        {
            if (outputPath != null && outputPath.EndsWith(".bmp", StringComparison.OrdinalIgnoreCase))
                SaveBmp(outputPath);
            else
                SavePng(outputPath);
        }

        private void SaveBmp(string outputPath)
        {
            if (string.IsNullOrWhiteSpace(outputPath)) return;
            var dir = Path.GetDirectoryName(Path.GetFullPath(outputPath));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);

            int width = _bitmap.Width;
            int height = _bitmap.Height;
            int rowStride = (width * 3 + 3) & ~3;
            int pixelDataSize = rowStride * height;
            int fileSize = 54 + pixelDataSize;

            var rgbaBytes = new byte[width * height * 4];
            Marshal.Copy(_bitmap.GetPixels(), rgbaBytes, 0, rgbaBytes.Length);

            var bmpData = new byte[fileSize];
            // BITMAPFILEHEADER (14 bytes)
            bmpData[0] = (byte)'B';
            bmpData[1] = (byte)'M';
            WriteInt32LE(bmpData, 2, fileSize);
            WriteInt32LE(bmpData, 10, 54);
            // BITMAPINFOHEADER (40 bytes)
            WriteInt32LE(bmpData, 14, 40);
            WriteInt32LE(bmpData, 18, width);
            WriteInt32LE(bmpData, 22, height);
            bmpData[26] = 1; // planes = 1
            bmpData[28] = 24; // 24 bpp
            WriteInt32LE(bmpData, 34, pixelDataSize);
            WriteInt32LE(bmpData, 38, 3780); // ~96 DPI
            WriteInt32LE(bmpData, 42, 3780);

            // Bottom-up BGR rows
            int srcStride = width * 4;
            for (int y = 0; y < height; y++)
            {
                int srcRow = (height - 1 - y) * srcStride;
                int dstRow = 54 + y * rowStride;
                for (int x = 0; x < width; x++)
                {
                    int s = srcRow + x * 4;
                    int d = dstRow + x * 3;
                    bmpData[d] = rgbaBytes[s + 2];     // B
                    bmpData[d + 1] = rgbaBytes[s + 1]; // G
                    bmpData[d + 2] = rgbaBytes[s];     // R
                }
            }

            File.WriteAllBytes(outputPath, bmpData);
        }

        private static void WriteInt32LE(byte[] buf, int offset, int value)
        {
            buf[offset] = (byte)(value & 0xFF);
            buf[offset + 1] = (byte)((value >> 8) & 0xFF);
            buf[offset + 2] = (byte)((value >> 16) & 0xFF);
            buf[offset + 3] = (byte)((value >> 24) & 0xFF);
        }

        public void Dispose()
        {
            foreach (var f in _fontCache.Values)
                try { f?.Dispose(); } catch { }
            _fontCache.Clear();
            foreach (var p in _solidStrokePaintCache.Values)
                try { p?.Dispose(); } catch { }
            _solidStrokePaintCache.Clear();
            foreach (var p in _solidFillPaintCache.Values)
                try { p?.Dispose(); } catch { }
            _solidFillPaintCache.Clear();
            _canvas?.Dispose();
            _bitmap?.Dispose();
        }
    }
}
