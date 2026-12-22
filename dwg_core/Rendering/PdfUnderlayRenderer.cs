using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using UglyToad.PdfPig;
using UglyToad.PdfPig.Content;
using UglyToad.PdfPig.Core;
using UglyToad.PdfPig.Graphics;
using UglyToad.PdfPig.Graphics.Colors;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Renders real embedded PDF underlay content (embedded raster images, vector paths/fills,
    /// and text layer) onto any ICanvas2D (PDF, SVG, Skia) honoring CropBox, /Rotate,
    /// UnderlayDisplayFlags (ShowUnderlay, ClippingOn, Monochrome), Fade, and ClipBoundaryVertices.
    /// Falls back to a clean placeholder frame only when the PDF file is missing or unreadable.
    /// </summary>
    internal static class PdfUnderlayRenderer
    {
        public static void Draw(
            PdfUnderlay pdf,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor col,
            double lwMm,
            double colorFade,
            string currentHostDir,
            bool monochromePlot,
            ref int drawn)
        {
            if (pdf == null || canvas == null) return;

            double sx = Math.Abs(pdf.XScale) > 1e-6 ? pdf.XScale : 1.0;
            double sy = Math.Abs(pdf.YScale) > 1e-6 ? pdf.YScale : 1.0;
            double cos = Math.Cos(pdf.Rotation), sin = Math.Sin(pdf.Rotation);

            XY LocalToWorld(double lx, double ly)
            {
                double rx = lx * sx, ry = ly * sy;
                return xf.Apply(pdf.InsertPoint.X + rx * cos - ry * sin, pdf.InsertPoint.Y + rx * sin + ry * cos);
            }

            string pdfFile = pdf.Definition?.File ?? "";
            string pageStr = string.IsNullOrWhiteSpace(pdf.Definition?.Page) ? "1" : pdf.Definition.Page;
            string resolved = ResolveUnderlayPath(pdfFile, currentHostDir);

            double effFade = Math.Max(0.0, Math.Min(0.85, Math.Max(colorFade, pdf.Fade / 100.0)));
            bool showUnderlay = (pdf.Flags == 0) || pdf.Flags.HasFlag(UnderlayDisplayFlags.ShowUnderlay);
            bool clippingOn = pdf.Flags.HasFlag(UnderlayDisplayFlags.ClippingOn) &&
                              pdf.ClipBoundaryVertices != null &&
                              pdf.ClipBoundaryVertices.Count >= 3;
            bool mono = monochromePlot || pdf.Flags.HasFlag(UnderlayDisplayFlags.Monochrome);

            double wIn = 210.0, hIn = 297.0; // readable fallback for missing PDF placeholder
            bool fileExists = !string.IsNullOrEmpty(resolved) && File.Exists(resolved);
            bool renderedRealContent = false;
            var tempFiles = new List<string>();

            if (fileExists)
            {
                try
                {
                    using (var pdoc = PdfDocument.Open(resolved))
                    {
                        int pIdx = int.TryParse(pageStr, out int pn) ? Math.Max(1, Math.Min(pdoc.NumberOfPages, pn)) : 1;
                        Page page = pdoc.GetPage(pIdx);
                        PdfRectangle crop = page.CropBox.Bounds;
                        if (crop.Width <= 0 || crop.Height <= 0)
                            crop = page.MediaBox.Bounds;

                        int rotDeg = ((page.Rotation.Value % 360) + 360) % 360;
                        bool swapped = (rotDeg == 90 || rotDeg == 270);
                        double visWpt = swapped ? crop.Height : crop.Width;
                        double visHpt = swapped ? crop.Width : crop.Height;
                        if (visWpt <= 0) visWpt = 595.28;
                        if (visHpt <= 0) visHpt = 841.89;

                        wIn = visWpt / 72.0;
                        hIn = visHpt / 72.0;

                        if (showUnderlay)
                        {
                            List<XY> clipPoly = clippingOn
                                ? pdf.ClipBoundaryVertices.Select(v => LocalToWorld(v.X, v.Y)).ToList()
                                : null;

                            if (clipPoly != null)
                                canvas.PushClipPolygon(clipPoly);

                            try
                            {
                                // 1. Embedded raster images inside the underlay PDF
                                try
                                {
                                    var imgs = page.GetImages();
                                    if (imgs != null)
                                    {
                                        foreach (var img in imgs)
                                        {
                                            if (img == null) continue;
                                            byte[] pngBytes;
                                            if (!img.TryGetPng(out pngBytes) || pngBytes == null || pngBytes.Length == 0)
                                                continue;
                                            string tmpPng = Path.Combine(Path.GetTempPath(), "aidwg_pdfu_" + Guid.NewGuid().ToString("N") + ".png");
                                            File.WriteAllBytes(tmpPng, pngBytes);
                                            tempFiles.Add(tmpPng);

                                            var b = img.Bounds;
                                            var pBL = MapPdfPtToWorld(b.Left, b.Bottom, crop, rotDeg, LocalToWorld);
                                            var pTL = MapPdfPtToWorld(b.Left, b.Top, crop, rotDeg, LocalToWorld);
                                            var pTR = MapPdfPtToWorld(b.Right, b.Top, crop, rotDeg, LocalToWorld);
                                            canvas.DrawRasterImage(tmpPng, pBL, pTL, pTR, effFade);
                                            renderedRealContent = true;
                                        }
                                    }
                                }
                                catch { }

                                // 2. Vector paths (filled polygons & stroked polylines/cubic beziers)
                                var paths = page.ExperimentalAccess.Paths;
                                if (paths != null)
                                {
                                    double unitScale = Math.Max(1e-6, xf.ScaleApprox * Math.Sqrt(sx * sy) / 72.0);
                                    foreach (var p in paths)
                                    {
                                        if (p == null || p.IsClipping) continue;
                                        if (!p.IsFilled && !p.IsStroked) continue;

                                        RgbColor fillCol = ResolveUnderlayColor(p.FillColor, col, mono, effFade);
                                        RgbColor strokeCol = ResolveUnderlayColor(p.StrokeColor, col, mono, effFade);
                                        double strokeMm = Math.Max(0.08, Math.Min(1.2, (p.LineWidth * unitScale) / Math.Max(1e-6, canvas.UnitsPerMm)));

                                        foreach (var sub in p)
                                        {
                                            if (sub?.Commands == null || sub.Commands.Count == 0) continue;
                                            var pts = FlattenSubpathToWorld(sub, crop, rotDeg, LocalToWorld, out bool isClosed);
                                            if (pts.Count < 2) continue;

                                            if (p.IsFilled && pts.Count >= 3)
                                            {
                                                // Skip full-page pure white background rectangles
                                                bool isWhiteBg = fillCol.R > 250 && fillCol.G > 250 && fillCol.B > 250;
                                                if (!isWhiteBg)
                                                {
                                                    canvas.FillPolygon(pts, null, fillCol);
                                                    renderedRealContent = true;
                                                }
                                            }
                                            if (p.IsStroked)
                                            {
                                                canvas.DrawPolyline(pts, isClosed, strokeCol, strokeMm);
                                                renderedRealContent = true;
                                            }
                                        }
                                    }
                                }

                                // 3. Text layer (preserving baseline angle, height, color)
                                var words = page.GetWords();
                                if (words != null)
                                {
                                    double linearScale = Math.Sqrt(sx * sy) * xf.ScaleApprox;
                                    foreach (var w in words)
                                    {
                                        if (w == null || string.IsNullOrWhiteSpace(w.Text)) continue;
                                        var letters = w.Letters;
                                        XY anchor;
                                        double rotRad = pdf.Rotation;
                                        double capH;
                                        RgbColor tCol = ResolveUnderlayColor(null, col, mono, effFade);

                                        if (letters != null && letters.Count > 0)
                                        {
                                            var first = letters[0];
                                            var last = letters[letters.Count - 1];
                                            anchor = MapPdfPtToWorld(first.StartBaseLine.X, first.StartBaseLine.Y, crop, rotDeg, LocalToWorld);
                                            var endPt = MapPdfPtToWorld(last.EndBaseLine.X, last.EndBaseLine.Y, crop, rotDeg, LocalToWorld);
                                            double dx = endPt.X - anchor.X;
                                            double dy = endPt.Y - anchor.Y;
                                            if (dx * dx + dy * dy > 1e-8)
                                                rotRad = Math.Atan2(dy, dx);
                                            double psPt = first.PointSize > 0.5 ? first.PointSize : first.FontSize;
                                            if (psPt <= 0.5) psPt = Math.Max(1.0, w.BoundingBox.Height);
                                            capH = (psPt / 72.0) * 0.72 * linearScale;
                                            tCol = ResolveUnderlayColor(first.Color, col, mono, effFade);
                                        }
                                        else
                                        {
                                            anchor = MapPdfPtToWorld(w.BoundingBox.Left, w.BoundingBox.Bottom, crop, rotDeg, LocalToWorld);
                                            capH = (w.BoundingBox.Height / 72.0) * 0.75 * linearScale;
                                        }

                                        if (capH > 1e-4)
                                        {
                                            canvas.DrawText(w.Text.Trim(), anchor, capH, rotRad, tCol, AttachmentPointType.BottomLeft, 0.90, false, null);
                                            renderedRealContent = true;
                                        }
                                    }
                                }
                            }
                            finally
                            {
                                if (clipPoly != null)
                                    canvas.PopClip();
                            }
                        }
                    }
                }
                catch
                {
                    renderedRealContent = false;
                }
                finally
                {
                    foreach (var tf in tempFiles)
                    {
                        try { if (File.Exists(tf)) File.Delete(tf); } catch { }
                    }
                }
            }

            // Outer or clip boundary frame
            RgbColor frameCol = ApplyFade(col, Math.Max(0.25, effFade));
            List<XY> poly = (clippingOn)
                ? pdf.ClipBoundaryVertices.Select(v => LocalToWorld(v.X, v.Y)).ToList()
                : new List<XY>
                {
                    LocalToWorld(0, 0),
                    LocalToWorld(wIn, 0),
                    LocalToWorld(wIn, hIn),
                    LocalToWorld(0, hIn)
                };

            canvas.DrawPolyline(poly, true, frameCol, Math.Max(0.10, lwMm * 0.65));

            // Draw diagnostic placeholder diagonal + label when PDF file could not be loaded/rendered
            if (!renderedRealContent && (!fileExists || showUnderlay))
            {
                if (poly.Count >= 4)
                {
                    canvas.DrawPolyline(new[] { poly[0], poly[2] }, false, ApplyFade(frameCol, 0.55), 0.10);
                    canvas.DrawPolyline(new[] { poly[1], poly[3] }, false, ApplyFade(frameCol, 0.55), 0.10);
                }
                double minX = poly.Min(p => p.X), maxX = poly.Max(p => p.X);
                double minY = poly.Min(p => p.Y), maxY = poly.Max(p => p.Y);
                double labelH = Math.Max(1.2, Math.Min((maxY - minY) * 0.08, 6.0));
                string label = $"[PDF: {(string.IsNullOrWhiteSpace(pdfFile) ? "underlay" : Path.GetFileName(pdfFile))} p.{pageStr}]";
                canvas.DrawText(label, new XY((minX + maxX) * 0.5, (minY + maxY) * 0.5), labelH, xf.ApplyAngle(pdf.Rotation), frameCol, AttachmentPointType.MiddleCenter, 0.85, false, null);
            }
            drawn++;
        }

        private static string ResolveUnderlayPath(string pdfFile, string currentHostDir)
        {
            if (string.IsNullOrWhiteSpace(pdfFile)) return "";
            string normalized = pdfFile.Replace('\\', Path.DirectorySeparatorChar).Replace('/', Path.DirectorySeparatorChar);
            if (Path.IsPathRooted(normalized) && File.Exists(normalized))
                return Path.GetFullPath(normalized);

            var ctx = XrefResolver.ActiveContext;
            string hostDir = !string.IsNullOrEmpty(currentHostDir)
                ? currentHostDir
                : (!string.IsNullOrEmpty(ctx?.HostFilePath) ? Path.GetDirectoryName(ctx.HostFilePath) : "");

            if (!string.IsNullOrEmpty(hostDir))
            {
                try
                {
                    string rel = Path.GetFullPath(Path.Combine(hostDir, normalized));
                    if (File.Exists(rel)) return rel;
                }
                catch { }
                try
                {
                    string sib = Path.Combine(hostDir, Path.GetFileName(normalized));
                    if (File.Exists(sib)) return Path.GetFullPath(sib);
                }
                catch { }
            }

            if (ctx != null)
            {
                string viaCtx = ctx.LocateExternalFile(Path.GetFileNameWithoutExtension(normalized), normalized, hostDir);
                if (!string.IsNullOrEmpty(viaCtx) && File.Exists(viaCtx))
                    return viaCtx;
            }
            return File.Exists(normalized) ? Path.GetFullPath(normalized) : "";
        }

        private static XY MapPdfPtToWorld(double px, double py, PdfRectangle crop, int rotDeg, Func<double, double, XY> localToWorld)
        {
            double lx = px - crop.Left;
            double ly = py - crop.Bottom;
            double cw = crop.Width;
            double ch = crop.Height;
            double vx, vy;
            switch (rotDeg)
            {
                case 90:
                    vx = ly;
                    vy = cw - lx;
                    break;
                case 180:
                    vx = cw - lx;
                    vy = ch - ly;
                    break;
                case 270:
                    vx = ch - ly;
                    vy = lx;
                    break;
                default:
                    vx = lx;
                    vy = ly;
                    break;
            }
            return localToWorld(vx / 72.0, vy / 72.0);
        }

        private static List<XY> FlattenSubpathToWorld(
            PdfSubpath sub,
            PdfRectangle crop,
            int rotDeg,
            Func<double, double, XY> localToWorld,
            out bool isClosed)
        {
            isClosed = false;
            var pts = new List<XY>();

            void Add(XY p)
            {
                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], p) > 1e-6)
                    pts.Add(p);
            }

            foreach (var cmd in sub.Commands)
            {
                if (cmd is PdfSubpath.Move mv)
                {
                    Add(MapPdfPtToWorld(mv.Location.X, mv.Location.Y, crop, rotDeg, localToWorld));
                }
                else if (cmd is PdfSubpath.Line ln)
                {
                    if (pts.Count == 0)
                        Add(MapPdfPtToWorld(ln.From.X, ln.From.Y, crop, rotDeg, localToWorld));
                    Add(MapPdfPtToWorld(ln.To.X, ln.To.Y, crop, rotDeg, localToWorld));
                }
                else if (cmd is PdfSubpath.CubicBezierCurve cb)
                {
                    var p0 = MapPdfPtToWorld(cb.StartPoint.X, cb.StartPoint.Y, crop, rotDeg, localToWorld);
                    var p1 = MapPdfPtToWorld(cb.FirstControlPoint.X, cb.FirstControlPoint.Y, crop, rotDeg, localToWorld);
                    var p2 = MapPdfPtToWorld(cb.SecondControlPoint.X, cb.SecondControlPoint.Y, crop, rotDeg, localToWorld);
                    var p3 = MapPdfPtToWorld(cb.EndPoint.X, cb.EndPoint.Y, crop, rotDeg, localToWorld);
                    if (pts.Count == 0) Add(p0);
                    const int steps = 8;
                    for (int s = 1; s <= steps; s++)
                    {
                        double t = (double)s / steps;
                        double mt = 1.0 - t;
                        double x = mt * mt * mt * p0.X + 3 * mt * mt * t * p1.X + 3 * mt * t * t * p2.X + t * t * t * p3.X;
                        double y = mt * mt * mt * p0.Y + 3 * mt * mt * t * p1.Y + 3 * mt * t * t * p2.Y + t * t * t * p3.Y;
                        Add(new XY(x, y));
                    }
                }
                else if (cmd is PdfSubpath.Close)
                {
                    isClosed = true;
                }
            }
            return pts;
        }

        private static RgbColor ResolveUnderlayColor(IColor col, RgbColor fallback, bool mono, double fade)
        {
            RgbColor baseCol = fallback;
            if (col != null)
            {
                try
                {
                    var rgb = col.ToRGBValues();
                    byte r = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.r * 255.0)));
                    byte g = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.g * 255.0)));
                    byte b = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.b * 255.0)));
                    baseCol = new RgbColor(r, g, b, fallback.A);
                }
                catch { }
            }
            if (mono)
            {
                byte luma = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(0.299 * baseCol.R + 0.587 * baseCol.G + 0.114 * baseCol.B)));
                baseCol = new RgbColor(luma, luma, luma, baseCol.A);
            }
            return ApplyFade(baseCol, fade);
        }

        private static RgbColor ApplyFade(RgbColor c, double fade)
        {
            if (fade <= 1e-4) return c;
            double k = Math.Max(0.0, Math.Min(0.92, fade));
            return new RgbColor(
                (byte)Math.Round(c.R + (255 - c.R) * k),
                (byte)Math.Round(c.G + (255 - c.G) * k),
                (byte)Math.Round(c.B + (255 - c.B) * k),
                c.A);
        }
    }
}
