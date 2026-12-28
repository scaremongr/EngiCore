using System;
using System.Collections.Generic;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Strokes of a hatch pattern inside its boundary. Every line family is laid out from its own base point with
    /// the full offset vector, so dashes of neighbouring rows keep their stagger. The pattern lines stored with a
    /// hatch already carry its scale and angle.
    /// </summary>
    internal static class HatchPatternGenerator
    {
        internal struct Stroke
        {
            /// <summary>A dot has equal ends.</summary>
            public XY A, B;
        }

        private struct Hit
        {
            public long Row;
            public double T;
            public int Ring;
        }

        /// <summary>Upper estimate of the stroke count in the box; infinity for a pattern that cannot be laid out.</summary>
        internal static double Estimate(IEnumerable<HatchPattern.Line> lines, Box2D box)
        {
            double total = 0;
            foreach (var pl in lines)
            {
                if (pl == null) continue;
                double nx = -Math.Sin(pl.Angle), ny = Math.Cos(pl.Angle);
                double pitch = Math.Abs(pl.Offset.X * nx + pl.Offset.Y * ny);
                double spanN = Math.Abs(nx) * box.Width + Math.Abs(ny) * box.Height;
                double spanD = Math.Abs(ny) * box.Width + Math.Abs(nx) * box.Height;
                double rows = pitch < 1e-12 ? 1 : spanN / pitch + 1;
                double cycle = Cycle(pl, out int strokes);
                total += rows * (strokes == 0 ? 1 : 1 + spanD / cycle * strokes);
            }
            return total;
        }

        /// <summary>Share of the area covered by strokes of the given width (may exceed 1).</summary>
        internal static double Coverage(IEnumerable<HatchPattern.Line> lines, double strokeWidth)
        {
            double sum = 0;
            foreach (var pl in lines)
            {
                if (pl == null) continue;
                double pitch = Math.Abs(pl.Offset.Y * Math.Cos(pl.Angle) - pl.Offset.X * Math.Sin(pl.Angle));
                if (pitch < 1e-12) continue;
                double cycle = Cycle(pl, out int strokes), ink = 1;
                if (strokes > 0)
                {
                    double len = 0;
                    foreach (double d in pl.DashLengths) if (d >= 0) len += d + strokeWidth;
                    ink = Math.Min(1, len / cycle);
                }
                sum += strokeWidth / pitch * ink;
            }
            return sum;
        }

        private static double Cycle(HatchPattern.Line pl, out int strokes)
        {
            double cycle = 0;
            strokes = 0;
            if (pl.DashLengths == null) return 0;
            foreach (double d in pl.DashLengths)
            {
                cycle += Math.Abs(d);
                if (d >= 0) strokes++;
            }
            if (cycle < 1e-12) strokes = 0;
            return cycle;
        }

        internal static List<Stroke> Generate(IEnumerable<HatchPattern.Line> lines, HatchStyleType style, List<List<XY>> rings, Box2D clip)
        {
            var res = new List<Stroke>();
            var hits = new List<Hit>();
            var inside = new bool[rings.Count];
            foreach (var pl in lines)
            {
                if (pl == null) continue;
                double dx = Math.Cos(pl.Angle), dy = Math.Sin(pl.Angle);
                double nx = -dy, ny = dx;
                double pitch = pl.Offset.X * nx + pl.Offset.Y * ny;
                double shift = pl.Offset.X * dx + pl.Offset.Y * dy;
                double baseN = pl.BasePoint.X * nx + pl.BasePoint.Y * ny;
                double baseD = pl.BasePoint.X * dx + pl.BasePoint.Y * dy;
                bool single = Math.Abs(pitch) < 1e-12;
                double cycle = Cycle(pl, out int strokes);

                double cx = (clip.MinX + clip.MaxX) / 2, cy = (clip.MinY + clip.MaxY) / 2;
                double halfN = (Math.Abs(nx) * clip.Width + Math.Abs(ny) * clip.Height) / 2;
                double halfD = (Math.Abs(dx) * clip.Width + Math.Abs(dy) * clip.Height) / 2;
                double clipN = cx * nx + cy * ny, clipD = cx * dx + cy * dy;

                hits.Clear();
                for (int r = 0; r < rings.Count; r++)
                {
                    var ring = rings[r];
                    for (int i = 0; i < ring.Count; i++)
                    {
                        XY p = ring[i], q = ring[i + 1 == ring.Count ? 0 : i + 1];
                        double n0 = p.X * nx + p.Y * ny, n1 = q.X * nx + q.Y * ny;
                        if (n0 == n1) continue;
                        double d0 = p.X * dx + p.Y * dy, d1 = q.X * dx + q.Y * dy;
                        double lo = Math.Max(Math.Min(n0, n1), clipN - halfN), hi = Math.Min(Math.Max(n0, n1), clipN + halfN);
                        if (lo > hi) continue;
                        long k0 = 0, k1 = 0;
                        if (!single)
                        {
                            double a = (lo - baseN) / pitch, b = (hi - baseN) / pitch;
                            k0 = (long)Math.Floor(Math.Min(a, b));
                            k1 = (long)Math.Ceiling(Math.Max(a, b));
                        }
                        for (long k = k0; k <= k1; k++)
                        {
                            double n = baseN + k * pitch;
                            // Half-open edges: a shared vertex counts once.
                            if ((n0 <= n) == (n1 <= n)) continue;
                            hits.Add(new Hit { Row = k, T = d0 + (n - n0) / (n1 - n0) * (d1 - d0), Ring = r });
                        }
                    }
                }
                hits.Sort((a, b) => a.Row != b.Row ? a.Row.CompareTo(b.Row) : a.T.CompareTo(b.T));

                for (int i = 0; i < hits.Count;)
                {
                    long row = hits[i].Row;
                    Array.Clear(inside, 0, inside.Length);
                    int depth = 0;
                    double n = baseN + row * pitch, origin = baseD + row * shift, start = 0;
                    bool on = false;
                    for (; i < hits.Count && hits[i].Row == row; i++)
                    {
                        int r = hits[i].Ring;
                        inside[r] = !inside[r];
                        depth += inside[r] ? 1 : -1;
                        bool now = style == HatchStyleType.Ignore ? depth > 0
                            : style == HatchStyleType.Outer ? depth == 1
                            : (depth & 1) == 1;
                        if (now == on) continue;
                        if (now) start = hits[i].T;
                        else Emit(Math.Max(start, clipD - halfD), Math.Min(hits[i].T, clipD + halfD));
                        on = now;
                    }

                    void Emit(double from, double to)
                    {
                        if (to - from < 1e-9) return;
                        if (strokes == 0) { Put(from, to); return; }
                        for (double c = origin + Math.Floor((from - origin) / cycle) * cycle; c < to; c += cycle)
                        {
                            double t = c;
                            foreach (double d in pl.DashLengths)
                            {
                                double e = t + Math.Abs(d);
                                if (d == 0) { if (t >= from && t <= to) Put(t, t); }
                                else if (d > 0 && e > from && t < to) Put(Math.Max(t, from), Math.Min(e, to));
                                t = e;
                            }
                        }
                    }

                    void Put(double a, double b) => res.Add(new Stroke
                    {
                        A = new XY(nx * n + dx * a, ny * n + dy * a),
                        B = new XY(nx * n + dx * b, ny * n + dy * b)
                    });
                }
            }
            return res;
        }
    }
}
