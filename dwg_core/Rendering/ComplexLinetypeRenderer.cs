using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// W2-01: Complex AutoCAD linetype (.lin) renderer supporting embedded text runs
    /// (e.g. ----Г----, ----В1----, ----К1----) and SHX shape symbols (--×--, boxes, arrows)
    /// placed along lines, polylines, arcs, circles, ellipses, and splines.
    /// </summary>
    internal static class ComplexLinetypeRenderer
    {
        private const int MaxCyclesPerEntity = 4000;

        public static bool IsComplex(LineType lt)
        {
            if (lt == null || lt.Segments == null) return false;
            foreach (var s in lt.Segments)
            {
                if (s != null && (s.IsText || s.IsShape))
                    return true;
            }
            return false;
        }

        internal static string NormalizeSegmentText(string raw)
        {
            if (string.IsNullOrEmpty(raw)) return string.Empty;
            // ACadSharp 3.8.x DWG reader reads UTF-16LE bytes of non-ASCII LineType.Segment.Text
            // (e.g. Cyrillic "Г" -> [0x13, 0x04], "В1" -> [0x12, 0x04, 0x31, 0x00]) as raw 1-byte chars.
            if (raw.Length >= 2 && (raw.Length % 2) == 0)
            {
                bool allBytes = true;
                bool hasHighCtlByte = false;
                for (int i = 0; i < raw.Length; i++)
                {
                    if (raw[i] > 0xFF) { allBytes = false; break; }
                    if ((i & 1) == 1 && raw[i] < 0x20)
                        hasHighCtlByte = true;
                }
                if (allBytes && hasHighCtlByte)
                {
                    var bytes = new byte[raw.Length];
                    for (int i = 0; i < raw.Length; i++) bytes[i] = (byte)raw[i];
                    string decoded = System.Text.Encoding.Unicode.GetString(bytes).TrimEnd('\0');
                    if (!string.IsNullOrEmpty(decoded)) return decoded;
                }
            }
            return raw;
        }

        private readonly struct PathSeg
        {
            public readonly XY A;
            public readonly XY B;
            public readonly double StartDist;
            public readonly double Length;
            public readonly double Dx;
            public readonly double Dy;

            public PathSeg(XY a, XY b, double startDist, double len)
            {
                A = a;
                B = b;
                StartDist = startDist;
                Length = len;
                if (len > 1e-12)
                {
                    Dx = (b.X - a.X) / len;
                    Dy = (b.Y - a.Y) / len;
                }
                else
                {
                    Dx = 1.0;
                    Dy = 0.0;
                }
            }
        }

        public static void DrawComplexPolyline(
            IList<XY> worldPts,
            bool closed,
            LineType lt,
            double entityLtScale,
            double globalLtScale,
            double xfScale,
            ICanvas2D canvas,
            RgbColor color,
            double lwMm,
            double[] fallbackDashWorld = null)
        {
            if (worldPts == null || worldPts.Count < 2 || canvas == null)
                return;

            var ltSegs = lt?.Segments?.Where(sg => sg != null).ToList();
            if (ltSegs == null || ltSegs.Count == 0)
            {
                canvas.DrawPolyline(worldPts, closed, color, lwMm, fallbackDashWorld);
                return;
            }

            // Build cumulative arc-length segments
            var path = new List<PathSeg>(worldPts.Count);
            double totalLen = 0.0;
            int n = worldPts.Count;
            int count = closed ? n : n - 1;
            for (int i = 0; i < count; i++)
            {
                var a = worldPts[i];
                var b = worldPts[(i + 1) % n];
                double dx = b.X - a.X;
                double dy = b.Y - a.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-9) continue;
                path.Add(new PathSeg(a, b, totalLen, len));
                totalLen += len;
            }
            if (path.Count == 0 || totalLen < 1e-6)
                return;

            double scale = Math.Max(0.05, (entityLtScale > 1e-6 ? entityLtScale : 1.0) * Math.Max(0.05, globalLtScale)) * Math.Max(1e-6, xfScale);
            double cycleLen = 0.0;
            foreach (var s in ltSegs)
            {
                double absL = Math.Abs(s.Length) * scale;
                if (absL > 1e-9) cycleLen += absL;
            }
            if (cycleLen < 1e-6 || (totalLen / cycleLen) > MaxCyclesPerEntity)
            {
                // Guard against pathological micro-patterns causing millions of symbols
                canvas.DrawPolyline(worldPts, closed, color, lwMm, fallbackDashWorld);
                return;
            }

            double dotLen = Math.Max(0.15 * Math.Max(1e-6, canvas.UnitsPerMm), lwMm * Math.Max(1e-6, canvas.UnitsPerMm) * 0.65);

            // Helper to sample position and unit tangent at distance d along path
            int searchIdx = 0;
            void SampleAt(double dist, out XY pos, out double tx, out double ty)
            {
                double d = Math.Max(0.0, Math.Min(totalLen, dist));
                while (searchIdx + 1 < path.Count && path[searchIdx].StartDist + path[searchIdx].Length < d)
                    searchIdx++;
                while (searchIdx > 0 && path[searchIdx].StartDist > d)
                    searchIdx--;
                var seg = path[searchIdx];
                double t = seg.Length > 1e-12 ? Math.Max(0.0, Math.Min(1.0, (d - seg.StartDist) / seg.Length)) : 0.0;
                pos = new XY(seg.A.X + (seg.B.X - seg.A.X) * t, seg.A.Y + (seg.B.Y - seg.A.Y) * t);
                tx = seg.Dx;
                ty = seg.Dy;
            }

            // Helper to emit polyline sub-range [dStart, dEnd] across path vertices
            void DrawSubRange(double dStart, double dEnd)
            {
                double a = Math.Max(0.0, dStart);
                double b = Math.Min(totalLen, dEnd);
                if (b - a < 1e-9) return;
                var pts = new List<XY>(4);
                SampleAt(a, out var pStart, out _, out _);
                pts.Add(pStart);
                int idx = searchIdx;
                while (idx < path.Count)
                {
                    double segEnd = path[idx].StartDist + path[idx].Length;
                    if (segEnd < b - 1e-9)
                    {
                        pts.Add(path[idx].B);
                        idx++;
                    }
                    else break;
                }
                SampleAt(b, out var pEnd, out _, out _);
                pts.Add(pEnd);
                if (pts.Count >= 2)
                    canvas.DrawPolyline(pts, false, color, lwMm);
            }

            double curDist = 0.0;
            int segCursor = 0;
            int guard = 0;
            int maxOps = MaxCyclesPerEntity * Math.Max(1, ltSegs.Count);

            while (curDist < totalLen - 1e-9 && guard++ < maxOps)
            {
                var ls = ltSegs[segCursor];
                segCursor = (segCursor + 1) % ltSegs.Count;

                bool hasSymbol = ls.IsText || ls.IsShape;
                if (hasSymbol && curDist >= 0.0 && curDist <= totalLen)
                {
                    SampleAt(curDist, out var anchor, out double tx, out double ty);
                    double tanAng = Math.Atan2(ty, tx);
                    double offX = ls.Offset.X * scale;
                    double offY = ls.Offset.Y * scale;
                    double symX = anchor.X + offX * tx - offY * ty;
                    double symY = anchor.Y + offX * ty + offY * tx;
                    var symPos = new XY(symX, symY);
                    bool absRot = ls.Flags.HasFlag(LineTypeShapeFlags.RotationIsAbsolute);
                    double symRot = absRot ? ls.Rotation : (tanAng + ls.Rotation);
                    double symScale = Math.Max(0.2, (ls.Scale > 1e-6 ? ls.Scale : 1.0) * scale);

                    if (ls.IsText && !string.IsNullOrEmpty(ls.Text))
                    {
                        string segText = NormalizeSegmentText(ls.Text);
                        // Keep non-absolute rotated text upright when pointing right-to-left
                        if (!absRot && Math.Cos(symRot) < -0.15)
                        {
                            symRot += Math.PI;
                        }
                        var tStyle = TextMetrics.ResolveCadTextStyle(ls.Style, null, 0.0);
                        double wf = (ls.Style?.Width > 0.05) ? ls.Style.Width : TextMetrics.DefaultWidthFactor;
                        canvas.DrawText(
                            segText,
                            symPos,
                            symScale,
                            symRot,
                            color,
                            AttachmentPointType.BottomLeft,
                            wf,
                            false,
                            tStyle);
                    }
                    else if (ls.IsShape && ls.ShapeNumber > 0)
                    {
                        var shx = ShxFont.TryResolve(ls.Style?.Filename);
                        bool drew = shx != null && shx.TryDrawShape(
                            canvas, ls.ShapeNumber, symPos, symScale, symRot, 1.0, 0.0, color, lwMm);
                        if (!drew)
                        {
                            // Visible fallback diamond/cross marker when referenced .shx shape file is missing
                            double r = symScale * 0.35;
                            double cos = Math.Cos(symRot), sin = Math.Sin(symRot);
                            XY P(double lx, double ly) => new XY(symPos.X + lx * cos - ly * sin, symPos.Y + lx * sin + ly * cos);
                            canvas.DrawPolyline(new[] { P(-r, -r), P(r, r) }, false, color, lwMm);
                            canvas.DrawPolyline(new[] { P(-r, r), P(r, -r) }, false, color, lwMm);
                        }
                    }
                }

                double rawLen = ls.Length;
                if (rawLen > 1e-9)
                {
                    double step = rawLen * scale;
                    DrawSubRange(curDist, curDist + step);
                    curDist += step;
                }
                else if (rawLen < -1e-9)
                {
                    curDist += Math.Abs(rawLen) * scale;
                }
                else if (!hasSymbol)
                {
                    DrawSubRange(curDist, curDist + dotLen);
                    curDist += dotLen * 0.5;
                }
            }
        }
    }
}
