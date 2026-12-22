using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using ACadSharp.Entities.ProxyGraphics;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// W3-01: Full state-machine renderer and bounds calculator for AutoCAD PROXYGRAPHICS streams
    /// (SPDS GraphiCS, nanoCAD SPDS, Civil 3D, MagiCAD, AEC Architecture objects stored as
    /// ProxyEntity / UnknownEntity with Entity.ProxyGeometries).
    /// </summary>
    internal static class ProxyGraphicsRenderer
    {
        private static Xform2D Mat4ToXform2D(Matrix4 m)
        {
            // AutoCAD GeMatrix3d may store translation in column 3 (M03, M13) or row 3 (M30, M31)
            double dx = m.M03;
            double dy = m.M13;
            bool rowMajor = Math.Abs(dx) < 1e-9 && Math.Abs(dy) < 1e-9 &&
                            (Math.Abs(m.M30) > 1e-9 || Math.Abs(m.M31) > 1e-9);
            if (rowMajor)
            {
                return new Xform2D
                {
                    M11 = m.M00,
                    M12 = m.M10,
                    M21 = m.M01,
                    M22 = m.M11,
                    Dx = m.M30,
                    Dy = m.M31
                };
            }
            return new Xform2D
            {
                M11 = m.M00,
                M12 = m.M01,
                M21 = m.M10,
                M22 = m.M11,
                Dx = dx,
                Dy = dy
            };
        }

        private static bool TryComputeCircleFrom3Points(
            XY p1, XY p2, XY p3,
            out XY center, out double radius)
        {
            center = XY.Zero;
            radius = 0.0;
            double ax = p1.X, ay = p1.Y;
            double bx = p2.X, by = p2.Y;
            double cx = p3.X, cy = p3.Y;
            double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
            if (Math.Abs(d) < 1e-9) return false;
            double a2 = ax * ax + ay * ay;
            double b2 = bx * bx + by * by;
            double c2 = cx * cx + cy * cy;
            double ux = (a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d;
            double uy = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d;
            center = new XY(ux, uy);
            radius = Math.Sqrt((ax - ux) * (ax - ux) + (ay - uy) * (ay - uy));
            return radius > 1e-7 && !double.IsNaN(radius) && !double.IsInfinity(radius);
        }

        private static List<XY> SampleArc3Pt(XY p1, XY p2, XY p3, out XY center, out bool isCircle)
        {
            isCircle = false;
            if (!TryComputeCircleFrom3Points(p1, p2, p3, out center, out double r))
                return new List<XY> { p1, p2, p3 };

            double a1 = Math.Atan2(p1.Y - center.Y, p1.X - center.X);
            double a2 = Math.Atan2(p2.Y - center.Y, p2.X - center.X);
            double a3 = Math.Atan2(p3.Y - center.Y, p3.X - center.X);

            double Norm(double a)
            {
                while (a < 0) a += 2.0 * Math.PI;
                while (a >= 2.0 * Math.PI) a -= 2.0 * Math.PI;
                return a;
            }

            double d12Ccw = Norm(a2 - a1);
            double d13Ccw = Norm(a3 - a1);
            bool ccw = d12Ccw < d13Ccw;
            double sweep = ccw ? d13Ccw : Norm(a1 - a3);
            if (sweep < 1e-5) { isCircle = true; sweep = 2.0 * Math.PI; }

            int segs = Math.Max(12, (int)Math.Ceiling(36.0 * sweep / (2.0 * Math.PI)));
            var pts = new List<XY>(segs + 1);
            for (int i = 0; i <= segs; i++)
            {
                double t = (double)i / segs;
                double ang = ccw ? (a1 + sweep * t) : (a1 - sweep * t);
                pts.Add(new XY(center.X + r * Math.Cos(ang), center.Y + r * Math.Sin(ang)));
            }
            return pts;
        }

        private static bool ClipInfiniteLine(
            XY p0, XY dir, bool isRay, Box2D box,
            out XY outA, out XY outB)
        {
            outA = XY.Zero;
            outB = XY.Zero;
            double len = Math.Sqrt(dir.X * dir.X + dir.Y * dir.Y);
            if (len < 1e-9) return false;
            double dx = dir.X / len, dy = dir.Y / len;
            double tMin = isRay ? 0.0 : -1e12;
            double tMax = 1e12;

            bool Test(double p, double q)
            {
                if (Math.Abs(p) < 1e-12) return q >= 0.0;
                double t = q / p;
                if (p < 0.0) { if (t > tMax) return false; if (t > tMin) tMin = t; }
                else { if (t < tMin) return false; if (t < tMax) tMax = t; }
                return true;
            }

            if (Test(-dx, p0.X - box.MinX) &&
                Test(dx, box.MaxX - p0.X) &&
                Test(-dy, p0.Y - box.MinY) &&
                Test(dy, box.MaxY - p0.Y) &&
                tMax >= tMin)
            {
                outA = new XY(p0.X + dx * tMin, p0.Y + dy * tMin);
                outB = new XY(p0.X + dx * tMax, p0.Y + dy * tMax);
                return true;
            }
            return false;
        }

        private static RgbColor ResolveAci(int aci, RgbColor baseColor, bool monochrome, bool darkBg)
        {
            if (monochrome || aci <= 0 || aci >= 256) return baseColor;
            if (aci == 7)
                return darkBg ? new RgbColor(255, 255, 255, baseColor.A) : new RgbColor(24, 27, 33, baseColor.A);
            if (aci >= 10 && aci <= 255)
            {
                var rgb = ACadSharp.Color.GetIndexRGB((byte)aci);
                if (!darkBg && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                    return new RgbColor(28, 30, 36, baseColor.A);
                return new RgbColor(rgb[0], rgb[1], rgb[2], baseColor.A);
            }
            switch (aci)
            {
                case 1: return new RgbColor(195, 28, 28, baseColor.A);
                case 2: return new RgbColor(165, 112, 0, baseColor.A);
                case 3: return new RgbColor(18, 130, 48, baseColor.A);
                case 4: return new RgbColor(0, 128, 152, baseColor.A);
                case 5: return new RgbColor(24, 68, 185, baseColor.A);
                case 6: return new RgbColor(152, 32, 142, baseColor.A);
                case 8: return new RgbColor(108, 114, 124, baseColor.A);
                case 9: return new RgbColor(148, 154, 164, baseColor.A);
                default: return baseColor;
            }
        }

        public static Box2D ComputeBounds(Entity ent, Xform2D xf)
        {
            var box = Box2D.Empty;
            if (ent?.ProxyGeometries == null || ent.ProxyGeometries.Count == 0)
                return box;

            var xfStack = new Stack<Xform2D>();
            xfStack.Push(xf);

            void Add(XYZ p) => box.Include(xfStack.Peek().Apply(p.X, p.Y));
            void AddXY(XY p) => box.Include(xfStack.Peek().Apply(p.X, p.Y));

            foreach (var pg in ent.ProxyGeometries)
            {
                if (pg == null) continue;
                switch (pg)
                {
                    case ProxyPushModelTransform pmt:
                        xfStack.Push(Xform2D.Multiply(xfStack.Peek(), Mat4ToXform2D(pmt.TransformationMatrix)));
                        break;
                    case ProxyPushModelTransform2 pmt2:
                        xfStack.Push(Xform2D.Multiply(xfStack.Peek(), Mat4ToXform2D(pmt2.TransformationMatrix)));
                        break;
                    case ProxyPopModelTransform _:
                        if (xfStack.Count > 1) xfStack.Pop();
                        break;
                    case ProxyExtents ext:
                        Add(ext.Min);
                        Add(ext.Max);
                        break;
                    case ProxyPolyline pl when pl.Points != null:
                        foreach (var p in pl.Points) Add(p);
                        break;
                    case ProxyPolygon poly when poly.Points != null:
                        foreach (var p in poly.Points) Add(p);
                        break;
                    case ProxyLwPolyine lwp when lwp.Entity != null:
                        box.Include(GeometryMath2D.ComputeEntityBounds(lwp.Entity, xfStack.Peek()));
                        break;
                    case ProxyCircle cir:
                        Add(new XYZ(cir.Center.X - cir.Radius, cir.Center.Y - cir.Radius, 0));
                        Add(new XYZ(cir.Center.X + cir.Radius, cir.Center.Y + cir.Radius, 0));
                        break;
                    case ProxyCirclePt3 c3:
                        if (TryComputeCircleFrom3Points(new XY(c3.Point1.X, c3.Point1.Y), new XY(c3.Point2.X, c3.Point2.Y), new XY(c3.Point3.X, c3.Point3.Y), out var cc, out double cr))
                        {
                            AddXY(new XY(cc.X - cr, cc.Y - cr));
                            AddXY(new XY(cc.X + cr, cc.Y + cr));
                        }
                        else { Add(c3.Point1); Add(c3.Point2); Add(c3.Point3); }
                        break;
                    case ProxyCircularArc arc:
                        Add(new XYZ(arc.Center.X - arc.Radius, arc.Center.Y - arc.Radius, 0));
                        Add(new XYZ(arc.Center.X + arc.Radius, arc.Center.Y + arc.Radius, 0));
                        break;
                    case ProxyCircularArc3Pt a3:
                        Add(a3.Point1); Add(a3.Point2); Add(a3.Point3);
                        break;
                    case ProxyMeshBase mb when mb.Vertices != null:
                        foreach (var v in mb.Vertices) Add(v);
                        break;
                    case ProxyUnicodeText2 ut2 when !string.IsNullOrEmpty(ut2.Text):
                        {
                            double h = Math.Max(0.5, ut2.Height);
                            double w = ut2.Text.Length * h * Math.Max(0.4, ut2.WidthFactor > 0.05 ? ut2.WidthFactor : 0.85) * 0.75;
                            Add(ut2.StartPoint);
                            Add(new XYZ(ut2.StartPoint.X + w, ut2.StartPoint.Y + h, 0));
                            break;
                        }
                    case ProxyUnicodeText ut when !string.IsNullOrEmpty(ut.Text):
                        {
                            double h = Math.Max(0.5, ut.Height);
                            double w = ut.Text.Length * h * Math.Max(0.4, ut.WidthFactor > 0.05 ? ut.WidthFactor : 0.85) * 0.75;
                            Add(ut.StartPoint);
                            Add(new XYZ(ut.StartPoint.X + w, ut.StartPoint.Y + h, 0));
                            break;
                        }
                    case ProxyText2 t2 when !string.IsNullOrEmpty(t2.Text):
                        {
                            double h = Math.Max(0.5, t2.Height);
                            double w = t2.Text.Length * h * Math.Max(0.4, t2.WidthFactor > 0.05 ? t2.WidthFactor : 0.85) * 0.75;
                            Add(t2.StartPoint);
                            Add(new XYZ(t2.StartPoint.X + w, t2.StartPoint.Y + h, 0));
                            break;
                        }
                    case ProxyText t when !string.IsNullOrEmpty(t.Text):
                        {
                            double h = Math.Max(0.5, t.Height);
                            double w = t.Text.Length * h * Math.Max(0.4, t.WidthFactor > 0.05 ? t.WidthFactor : 0.85) * 0.75;
                            Add(t.StartPoint);
                            Add(new XYZ(t.StartPoint.X + w, t.StartPoint.Y + h, 0));
                            break;
                        }
                }
            }

            return box;
        }

        public static void Draw(
            Entity ent,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor baseColor,
            double baseLwMm,
            Box2D viewFilter,
            bool monochrome,
            ref int drawn)
        {
            if (ent?.ProxyGeometries == null || ent.ProxyGeometries.Count == 0 || canvas == null)
                return;

            bool darkBg = canvas is SkiaCanvas sk && sk.HasDarkBackground;
            RgbColor curColor = baseColor;
            double curLwMm = Math.Max(0.10, baseLwMm);
            bool fillOn = false;

            var xfStack = new Stack<Xform2D>();
            xfStack.Push(xf);
            int clipDepth = 0;
            int localDrawn = 0;

            void DrawTextItem(
                string text,
                XYZ startPt,
                XYZ textDir,
                double height,
                double widthFactor,
                double obliqueRad,
                string fontFilename,
                TrueTypeFontDescriptor ttDesc)
            {
                if (string.IsNullOrWhiteSpace(text)) return;
                var curXf = xfStack.Peek();
                double s = curXf.ScaleApprox;
                double h = Math.Max(0.3, (height > 1e-4 ? height : 2.5) * s);
                double wf = (widthFactor > 0.05 && widthFactor <= 5.0) ? widthFactor : TextMetrics.DefaultWidthFactor;
                double localRot = (Math.Abs(textDir.X) > 1e-6 || Math.Abs(textDir.Y) > 1e-6)
                    ? Math.Atan2(textDir.Y, textDir.X)
                    : 0.0;
                double rot = curXf.ApplyAngle(localRot);

                var style = new TextRenderStyle
                {
                    FontFamily = ttDesc?.Typeface ?? "",
                    FontFilename = !string.IsNullOrWhiteSpace(ttDesc?.FontFilename) ? ttDesc.FontFilename : (fontFilename ?? ""),
                    Bold = ttDesc?.IsBold ?? false,
                    Italic = ttDesc?.IsItalic ?? false,
                    ObliqueAngleRad = obliqueRad,
                    LineSpacingFactor = TextMetrics.DefaultLineSpacing
                };

                string decoded = DwgHelpers.DecodeAutoCadControlCodes(text);
                canvas.DrawText(decoded, curXf.Apply(startPt.X, startPt.Y), h, rot, curColor, AttachmentPointType.BottomLeft, wf, false, style);
                localDrawn++;
            }

            try
            {
                foreach (var pg in ent.ProxyGeometries)
                {
                    if (pg == null) continue;
                    var curXf = xfStack.Peek();

                    switch (pg)
                    {
                        case ProxySubentColor sc:
                            curColor = ResolveAci(sc.ColorIndex, baseColor, monochrome, darkBg);
                            break;

                        case ProxySubentTrueColor stc:
                            if (!monochrome)
                            {
                                if (stc.ColorMethod == ProxyColorMethod.ByLayer || stc.ColorMethod == ProxyColorMethod.ByBlock)
                                {
                                    curColor = baseColor;
                                }
                                else if (stc.Color.IsTrueColor)
                                {
                                    var c = stc.Color;
                                    if (!darkBg && c.R > 240 && c.G > 240 && c.B > 240)
                                        curColor = new RgbColor(28, 30, 36, baseColor.A);
                                    else
                                        curColor = new RgbColor(c.R, c.G, c.B, baseColor.A);
                                }
                                else if (stc.Color.Index >= 1 && stc.Color.Index <= 255)
                                {
                                    curColor = ResolveAci(stc.Color.Index, baseColor, false, darkBg);
                                }
                            }
                            break;

                        case ProxySubentFillon sf:
                            fillOn = sf.IsOn;
                            break;

                        case ProxySubentLineWeight slw:
                            {
                                int lwVal = (int)slw.LineWeight;
                                curLwMm = (lwVal > 0 && lwVal <= 211) ? (lwVal / 100.0) : baseLwMm;
                                break;
                            }

                        case ProxyPushModelTransform pmt:
                            xfStack.Push(Xform2D.Multiply(curXf, Mat4ToXform2D(pmt.TransformationMatrix)));
                            break;

                        case ProxyPushModelTransform2 pmt2:
                            xfStack.Push(Xform2D.Multiply(curXf, Mat4ToXform2D(pmt2.TransformationMatrix)));
                            break;

                        case ProxyPopModelTransform _:
                            if (xfStack.Count > 1) xfStack.Pop();
                            break;

                        case ProxyPushClip pc:
                            if (pc.ClipBoundary != null && pc.ClipBoundary.Count >= 3)
                            {
                                var clipPoly = pc.ClipBoundary.Select(pt => curXf.Apply(pt.X, pt.Y)).ToList();
                                canvas.PushClipPolygon(clipPoly);
                                clipDepth++;
                                if (pc.DrawBoundary)
                                    canvas.DrawPolyline(clipPoly, true, curColor, Math.Max(0.10, curLwMm * 0.75));
                            }
                            break;

                        case ProxyPopClip _:
                            if (clipDepth > 0)
                            {
                                canvas.PopClip();
                                clipDepth--;
                            }
                            break;

                        case ProxyPolyline pl when pl.Points != null && pl.Points.Count >= 2:
                            {
                                var pts = pl.Points.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                canvas.DrawPolyline(pts, false, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyPolygon poly when poly.Points != null && poly.Points.Count >= 2:
                            {
                                var pts = poly.Points.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                if (fillOn && pts.Count >= 3)
                                    canvas.FillPolygon(pts, null, curColor);
                                else
                                    canvas.DrawPolyline(pts, true, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyLwPolyine lwp when lwp.Entity != null && lwp.Entity.Vertices != null && lwp.Entity.Vertices.Count >= 2:
                            {
                                var sampled = GeometryMath2D.SampleLwPolyline(lwp.Entity, 16);
                                var pts = sampled.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                if (fillOn && lwp.Entity.IsClosed && pts.Count >= 3)
                                    canvas.FillPolygon(pts, null, curColor);
                                else
                                    canvas.DrawPolyline(pts, false, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyCircle cir when cir.Radius > 1e-6:
                            {
                                var sampled = GeometryMath2D.SampleArc(new XY(cir.Center.X, cir.Center.Y), cir.Radius, 0.0, Math.PI * 2.0, true, 36);
                                var pts = sampled.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                if (fillOn)
                                    canvas.FillPolygon(pts, null, curColor);
                                else
                                    canvas.DrawPolyline(pts, true, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyCirclePt3 c3:
                            {
                                var p1 = new XY(c3.Point1.X, c3.Point1.Y);
                                var p2 = new XY(c3.Point2.X, c3.Point2.Y);
                                var p3 = new XY(c3.Point3.X, c3.Point3.Y);
                                if (TryComputeCircleFrom3Points(p1, p2, p3, out var cc, out double cr))
                                {
                                    var sampled = GeometryMath2D.SampleArc(cc, cr, 0.0, Math.PI * 2.0, true, 36);
                                    var pts = sampled.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                    if (fillOn) canvas.FillPolygon(pts, null, curColor);
                                    else canvas.DrawPolyline(pts, true, curColor, curLwMm);
                                }
                                else
                                {
                                    canvas.DrawPolyline(new[] { curXf.Apply(p1), curXf.Apply(p2), curXf.Apply(p3) }, false, curColor, curLwMm);
                                }
                                drawn++;
                                break;
                            }

                        case ProxyCircularArc arc when arc.Radius > 1e-6:
                            {
                                double a0 = Math.Atan2(arc.StartVectorDirection.Y, arc.StartVectorDirection.X);
                                double sweep = arc.Normal.Z < 0 ? -arc.SweepAngle : arc.SweepAngle;
                                bool ccw = sweep >= 0;
                                var sampled = GeometryMath2D.SampleArc(
                                    new XY(arc.Center.X, arc.Center.Y), arc.Radius, a0, a0 + sweep, ccw, 32);
                                var pts = sampled.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                if (arc.ArcType == 2 && pts.Count >= 2)
                                    pts.Add(curXf.Apply(arc.Center.X, arc.Center.Y));
                                bool closed = arc.ArcType != 0;
                                if (fillOn && closed && pts.Count >= 3)
                                    canvas.FillPolygon(pts, null, curColor);
                                else
                                    canvas.DrawPolyline(pts, closed, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyCircularArc3Pt a3:
                            {
                                var localPts = SampleArc3Pt(
                                    new XY(a3.Point1.X, a3.Point1.Y),
                                    new XY(a3.Point2.X, a3.Point2.Y),
                                    new XY(a3.Point3.X, a3.Point3.Y),
                                    out var cc, out bool isCircle);
                                var pts = localPts.Select(p => curXf.Apply(p.X, p.Y)).ToList();
                                if (a3.ArcType == 2 && !isCircle && pts.Count >= 2)
                                    pts.Add(curXf.Apply(cc.X, cc.Y));
                                bool closed = isCircle || a3.ArcType != 0;
                                if (fillOn && closed && pts.Count >= 3)
                                    canvas.FillPolygon(pts, null, curColor);
                                else
                                    canvas.DrawPolyline(pts, closed, curColor, curLwMm);
                                drawn++;
                                break;
                            }

                        case ProxyShell shell when shell.Vertices != null && shell.Faces != null && shell.Faces.Count > 0:
                            {
                                int vc = shell.Vertices.Count;
                                var outerRings = new List<List<XY>>();
                                var holeRings = new List<IList<XY>>();
                                for (int fi = 0; fi < shell.Faces.Count; fi++)
                                {
                                    var face = shell.Faces[fi];
                                    if (face == null || face.Length < 2) continue;
                                    var ring = new List<XY>(face.Length);
                                    foreach (int idx in face)
                                    {
                                        if (idx >= 0 && idx < vc)
                                            ring.Add(curXf.Apply(shell.Vertices[idx].X, shell.Vertices[idx].Y));
                                    }
                                    if (ring.Count < 2) continue;
                                    if (fillOn && ring.Count >= 3)
                                    {
                                        if (shell.Holes != null && shell.Holes.Contains(fi)) holeRings.Add(ring);
                                        else outerRings.Add(ring);
                                    }
                                    else
                                    {
                                        canvas.DrawPolyline(ring, ring.Count >= 3, curColor, curLwMm);
                                    }
                                }
                                if (fillOn && outerRings.Count > 0)
                                {
                                    for (int oi = 0; oi < outerRings.Count; oi++)
                                    {
                                        canvas.FillPolygon(outerRings[oi], oi == 0 && holeRings.Count > 0 ? holeRings : null, curColor);
                                    }
                                }
                                drawn++;
                                break;
                            }

                        case ProxyMesh pm when pm.Vertices != null && pm.RowCount > 0 && pm.ColumnCount > 0:
                            {
                                int rows = pm.RowCount, cols = pm.ColumnCount;
                                if (pm.Vertices.Count >= rows * cols)
                                {
                                    for (int r = 0; r < rows; r++)
                                    {
                                        var rowPts = new XY[cols];
                                        for (int c = 0; c < cols; c++)
                                            rowPts[c] = curXf.Apply(pm.Vertices[r * cols + c].X, pm.Vertices[r * cols + c].Y);
                                        canvas.DrawPolyline(rowPts, false, curColor, curLwMm);
                                    }
                                    for (int c = 0; c < cols; c++)
                                    {
                                        var colPts = new XY[rows];
                                        for (int r = 0; r < rows; r++)
                                            colPts[r] = curXf.Apply(pm.Vertices[r * cols + c].X, pm.Vertices[r * cols + c].Y);
                                        canvas.DrawPolyline(colPts, false, curColor, curLwMm);
                                    }
                                    drawn++;
                                }
                                break;
                            }

                        case ProxyRay ray:
                            {
                                var p0 = curXf.Apply(ray.ConstructionLinePoint.X, ray.ConstructionLinePoint.Y);
                                var p1 = curXf.Apply(ray.Point2.X, ray.Point2.Y);
                                Box2D box = viewFilter.IsValid ? viewFilter : new Box2D(p0.X - 500, p0.Y - 500, p0.X + 500, p0.Y + 500);
                                if (ClipInfiniteLine(p0, new XY(p1.X - p0.X, p1.Y - p0.Y), true, box, out var a, out var b))
                                {
                                    canvas.DrawPolyline(new[] { a, b }, false, curColor, curLwMm);
                                    drawn++;
                                }
                                break;
                            }

                        case ProxyXLine xl:
                            {
                                var p0 = curXf.Apply(xl.Point1.X, xl.Point1.Y);
                                var p1 = curXf.Apply(xl.Point2.X, xl.Point2.Y);
                                Box2D box = viewFilter.IsValid ? viewFilter : new Box2D(p0.X - 500, p0.Y - 500, p0.X + 500, p0.Y + 500);
                                if (ClipInfiniteLine(p0, new XY(p1.X - p0.X, p1.Y - p0.Y), false, box, out var a, out var b))
                                {
                                    canvas.DrawPolyline(new[] { a, b }, false, curColor, curLwMm);
                                    drawn++;
                                }
                                break;
                            }

                        case ProxyUnicodeText2 ut2:
                            DrawTextItem(ut2.Text, ut2.StartPoint, ut2.TextDirection, ut2.Height, ut2.WidthFactor, ut2.ObliqueAngle, null, ut2.FontDescriptor);
                            break;

                        case ProxyUnicodeText ut:
                            DrawTextItem(ut.Text, ut.StartPoint, ut.TextDirection, ut.Height, ut.WidthFactor, ut.ObliqueAngle, null, null);
                            break;

                        case ProxyText2 t2:
                            DrawTextItem(t2.Text, t2.StartPoint, t2.TextDirection, t2.Height, t2.WidthFactor, t2.ObliqueAngle, t2.FontFilename, null);
                            break;

                        case ProxyText t:
                            DrawTextItem(t.Text, t.StartPoint, t.TextDirection, t.Height, t.WidthFactor, t.ObliqueAngle, null, null);
                            break;
                    }
                }
            }
            finally
            {
                drawn += localDrawn;
                while (clipDepth > 0)
                {
                    canvas.PopClip();
                    clipDepth--;
                }
            }
        }
    }
}
