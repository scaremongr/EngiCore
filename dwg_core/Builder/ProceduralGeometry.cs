using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Procedural 2D CAD geometry operators (offset, exact circular fillet, chamfer, Bezier/parabola/catenary,
    /// truss lattice, GOST 21.508 slope hachures, PK stationing, mirror symmetry, linear/grid/polar arrays).
    /// Used both declaratively from JSON entities[] and imperatively from CadScriptEngine and engineering macros.
    /// </summary>
    internal static class ProceduralGeometry
    {
        public static List<XY> CleanPolylinePoints(IList<XY> pts, bool closed, double eps = 1e-6)
        {
            var res = new List<XY>();
            if (pts == null) return res;
            foreach (var p in pts)
            {
                if (res.Count == 0 || GeometryMath2D.Distance(res[res.Count - 1], p) > eps)
                    res.Add(p);
            }
            if (closed && res.Count > 1 && GeometryMath2D.Distance(res[0], res[res.Count - 1]) <= eps)
                res.RemoveAt(res.Count - 1);
            return res;
        }

        /// <summary>
        /// Samples an LwPolyline (including exact circular Bulge arc segments) into a dense 2D point list.
        /// </summary>
        public static List<XY> SampleLwPolyline(LwPolyline pl, double maxArcStepDeg = 5.0)
        {
            var pts = new List<XY>();
            if (pl == null || pl.Vertices == null || pl.Vertices.Count == 0)
                return pts;

            int n = pl.Vertices.Count;
            int segCount = pl.IsClosed ? n : n - 1;
            double stepRad = Math.Max(0.02, GeometryMath2D.DegToRad(Math.Max(1.0, maxArcStepDeg)));

            for (int i = 0; i < segCount; i++)
            {
                var v1 = pl.Vertices[i];
                var v2 = pl.Vertices[(i + 1) % n];
                XY p1 = v1.Location;
                XY p2 = v2.Location;

                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], p1) > 1e-6)
                    pts.Add(p1);

                double bulge = v1.Bulge;
                if (Math.Abs(bulge) < 1e-6)
                    continue;

                double dx = p2.X - p1.X;
                double dy = p2.Y - p1.Y;
                double chord = Math.Sqrt(dx * dx + dy * dy);
                if (chord < 1e-6) continue;

                double sweep = 4.0 * Math.Atan(bulge); // signed (+CCW, -CW)
                double halfSweep = Math.Abs(sweep) * 0.5;
                double sinHalf = Math.Sin(halfSweep);
                if (Math.Abs(sinHalf) < 1e-8) continue;

                double radius = chord / (2.0 * sinHalf);
                double sagittaToCenter = radius * Math.Cos(halfSweep);
                double ux = dx / chord, uy = dy / chord;
                // Left normal for CCW (+bulge), right normal for CW (-bulge)
                double sign = bulge >= 0 ? 1.0 : -1.0;
                double nx = -uy * sign, ny = ux * sign;
                double mx = (p1.X + p2.X) * 0.5;
                double my = (p1.Y + p2.Y) * 0.5;
                double cx = mx + nx * sagittaToCenter;
                double cy = my + ny * sagittaToCenter;

                double a1 = Math.Atan2(p1.Y - cy, p1.X - cx);
                int steps = Math.Max(2, (int)Math.Ceiling(Math.Abs(sweep) / stepRad));
                for (int s = 1; s < steps; s++)
                {
                    double ang = a1 + sweep * ((double)s / steps);
                    pts.Add(new XY(cx + radius * Math.Cos(ang), cy + radius * Math.Sin(ang)));
                }
            }

            if (!pl.IsClosed && n >= 2)
            {
                var last = pl.Vertices[n - 1].Location;
                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], last) > 1e-6)
                    pts.Add(last);
            }
            return pts;
        }

        /// <summary>
        /// Signed parallel offset of a polyline (+distance = left of travel direction, -distance = right).
        /// Uses exact miter intersection with bevel clamp on sharp acute bends so corners never explode.
        /// </summary>
        public static List<XY> OffsetPolyline(IList<XY> rawPts, double distance, bool closed)
        {
            var pts = CleanPolylinePoints(rawPts, closed);
            int n = pts.Count;
            if (n < 2 || Math.Abs(distance) < 1e-9)
                return new List<XY>(pts);

            int segCount = closed ? n : n - 1;
            var segA = new XY[segCount];
            var segB = new XY[segCount];
            var segDir = new XY[segCount];
            var segNorm = new XY[segCount];

            for (int i = 0; i < segCount; i++)
            {
                XY a = pts[i];
                XY b = pts[(i + 1) % n];
                double dx = b.X - a.X;
                double dy = b.Y - a.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-9)
                {
                    segDir[i] = new XY(1, 0);
                    segNorm[i] = new XY(0, 1);
                }
                else
                {
                    segDir[i] = new XY(dx / len, dy / len);
                    segNorm[i] = new XY(-dy / len, dx / len);
                }
                segA[i] = new XY(a.X + segNorm[i].X * distance, a.Y + segNorm[i].Y * distance);
                segB[i] = new XY(b.X + segNorm[i].X * distance, b.Y + segNorm[i].Y * distance);
            }

            var outPts = new List<XY>(n + 4);
            double miterLimit = Math.Abs(distance) * 3.5;

            if (!closed)
                outPts.Add(segA[0]);

            int startIdx = closed ? 0 : 1;
            int endIdx = closed ? n : n - 1;
            for (int i = startIdx; i < endIdx; i++)
            {
                int prevSeg = (i - 1 + segCount) % segCount;
                int nextSeg = i % segCount;

                XY p0 = segB[prevSeg];
                XY d0 = segDir[prevSeg];
                XY p1 = segA[nextSeg];
                XY d1 = segDir[nextSeg];

                double cross = d0.X * d1.Y - d0.Y * d1.X;
                if (Math.Abs(cross) < 1e-6)
                {
                    outPts.Add(new XY((p0.X + p1.X) * 0.5, (p0.Y + p1.Y) * 0.5));
                }
                else
                {
                    double rx = p1.X - p0.X;
                    double ry = p1.Y - p0.Y;
                    double t = (rx * d1.Y - ry * d1.X) / cross;
                    XY miter = new XY(p0.X + d0.X * t, p0.Y + d0.Y * t);
                    double distToOrig = GeometryMath2D.Distance(miter, pts[i]);
                    if (distToOrig <= miterLimit)
                    {
                        outPts.Add(miter);
                    }
                    else
                    {
                        // Bevel extreme acute corner safely
                        outPts.Add(p0);
                        outPts.Add(p1);
                    }
                }
            }

            if (!closed)
                outPts.Add(segB[segCount - 1]);

            return CleanPolylinePoints(outPts, closed, 1e-5);
        }

        /// <summary>
        /// Offsets an LwPolyline (even when containing circular Bulge arcs!) into a new LwPolyline.
        /// Keeps exact tangent arcs when concentric radii stay positive, otherwise smoothly resamples.
        /// </summary>
        public static LwPolyline OffsetLwPolyline(LwPolyline src, double distance)
        {
            if (src == null || src.Vertices == null || src.Vertices.Count < 2)
                return null;

            bool hasBulge = src.Vertices.Any(v => Math.Abs(v.Bulge) > 1e-6);
            if (!hasBulge)
            {
                var raw = src.Vertices.Select(v => v.Location).ToList();
                var off = OffsetPolyline(raw, distance, src.IsClosed);
                return MakeLwPolyline(off, src.IsClosed, src.ConstantWidth);
            }

            // Sample dense smooth curve along arcs & straight legs, then offset cleanly
            var sampled = SampleLwPolyline(src, 4.0);
            var offPts = OffsetPolyline(sampled, distance, src.IsClosed);
            return MakeLwPolyline(offPts, src.IsClosed, src.ConstantWidth);
        }

        /// <summary>
        /// Builds an LwPolyline with exact circular arc fillets (Bulge) at every interior corner.
        /// Radius is automatically clamped to 45% of the shorter adjacent segment so fillets never self-intersect.
        /// </summary>
        public static LwPolyline BuildFilletedPolyline(
            IList<XY> rawPts,
            double radius,
            bool closed,
            IList<double> perVertexRadii = null,
            double constantWidth = 0.0)
        {
            var pts = CleanPolylinePoints(rawPts, closed);
            int n = pts.Count;
            if (n < 2) return null;

            var pl = new LwPolyline { IsClosed = closed, ConstantWidth = constantWidth };
            if (n == 2 || (radius <= 1e-6 && (perVertexRadii == null || perVertexRadii.Count == 0)))
            {
                foreach (var p in pts) pl.Vertices.Add(new LwPolyline.Vertex(p));
                return pl;
            }

            for (int i = 0; i < n; i++)
            {
                bool isCorner = closed || (i > 0 && i < n - 1);
                double r = (perVertexRadii != null && i < perVertexRadii.Count) ? perVertexRadii[i] : radius;

                if (!isCorner || r <= 1e-6)
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(pts[i]));
                    continue;
                }

                XY prev = pts[(i - 1 + n) % n];
                XY curr = pts[i];
                XY next = pts[(i + 1) % n];

                double v1x = prev.X - curr.X, v1y = prev.Y - curr.Y;
                double v2x = next.X - curr.X, v2y = next.Y - curr.Y;
                double len1 = Math.Sqrt(v1x * v1x + v1y * v1y);
                double len2 = Math.Sqrt(v2x * v2x + v2y * v2y);
                if (len1 < 1e-6 || len2 < 1e-6)
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(curr));
                    continue;
                }

                double u1x = v1x / len1, u1y = v1y / len1;
                double u2x = v2x / len2, u2y = v2y / len2;
                double dot = Math.Max(-1.0, Math.Min(1.0, u1x * u2x + u1y * u2y));
                double interiorAngle = Math.Acos(dot); // 0..PI

                // Nearly straight or 180-deg fold -> skip fillet
                if (interiorAngle < 0.03 || interiorAngle > Math.PI - 0.03)
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(curr));
                    continue;
                }

                double halfInt = interiorAngle * 0.5;
                double tanDist = r / Math.Tan(halfInt);
                double maxTan = Math.Min(len1, len2) * 0.45;
                if (tanDist > maxTan)
                {
                    tanDist = maxTan;
                    double fits = tanDist * Math.Tan(halfInt);
                    Core.BuildNotes.Warn($"Скругление R{r:0.###} в точке ({curr.X:0.###}; {curr.Y:0.###}) не помещается на соседних отрезках, взят R{fits:0.###}.");
                    r = fits;
                }
                if (tanDist < 1e-5)
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(curr));
                    continue;
                }

                XY t1 = new XY(curr.X + u1x * tanDist, curr.Y + u1y * tanDist);
                XY t2 = new XY(curr.X + u2x * tanDist, curr.Y + u2y * tanDist);

                // Travel turn direction: cross(dir_in, dir_out) where dir_in = -u1, dir_out = u2
                double crossTurn = (-u1x) * u2y - (-u1y) * u2x;
                double turnSign = crossTurn >= 0 ? 1.0 : -1.0;
                double sweepAngle = Math.PI - interiorAngle; // positive deflection angle
                double bulge = turnSign * Math.Tan(sweepAngle * 0.25);

                pl.Vertices.Add(new LwPolyline.Vertex(t1) { Bulge = bulge });
                pl.Vertices.Add(new LwPolyline.Vertex(t2) { Bulge = 0.0 });
            }

            return pl;
        }

        /// <summary>
        /// Builds a chamfered LwPolyline trimming each corner by chamferDist (clamped to 45% of leg length).
        /// </summary>
        public static LwPolyline BuildChamferedPolyline(IList<XY> rawPts, double chamferDist, bool closed, double constantWidth = 0.0)
        {
            var pts = CleanPolylinePoints(rawPts, closed);
            int n = pts.Count;
            if (n < 2) return null;

            var outPts = new List<XY>(n * 2);
            for (int i = 0; i < n; i++)
            {
                bool isCorner = closed || (i > 0 && i < n - 1);
                if (!isCorner || chamferDist <= 1e-6 || n == 2)
                {
                    outPts.Add(pts[i]);
                    continue;
                }

                XY prev = pts[(i - 1 + n) % n];
                XY curr = pts[i];
                XY next = pts[(i + 1) % n];

                double len1 = GeometryMath2D.Distance(curr, prev);
                double len2 = GeometryMath2D.Distance(curr, next);
                double d = Math.Min(chamferDist, Math.Min(len1, len2) * 0.45);
                if (d < 1e-6)
                {
                    outPts.Add(curr);
                    continue;
                }
                outPts.Add(new XY(curr.X + (prev.X - curr.X) * (d / len1), curr.Y + (prev.Y - curr.Y) * (d / len1)));
                outPts.Add(new XY(curr.X + (next.X - curr.X) * (d / len2), curr.Y + (next.Y - curr.Y) * (d / len2)));
            }
            return MakeLwPolyline(outPts, closed, constantWidth);
        }

        public static LwPolyline MakeLwPolyline(IList<XY> pts, bool closed, double constantWidth = 0.0)
        {
            var pl = new LwPolyline { IsClosed = closed, ConstantWidth = constantWidth };
            if (pts != null)
            {
                foreach (var p in pts)
                    pl.Vertices.Add(new LwPolyline.Vertex(p));
            }
            return pl;
        }

        public static List<XY> SampleCubicBezier(XY p0, XY p1, XY p2, XY p3, int segments = 24)
        {
            int segs = Math.Max(2, Math.Min(256, segments));
            var pts = new List<XY>(segs + 1);
            for (int i = 0; i <= segs; i++)
            {
                double t = (double)i / segs;
                double u = 1.0 - t;
                double b0 = u * u * u;
                double b1 = 3.0 * u * u * t;
                double b2 = 3.0 * u * t * t;
                double b3 = t * t * t;
                pts.Add(new XY(
                    b0 * p0.X + b1 * p1.X + b2 * p2.X + b3 * p3.X,
                    b0 * p0.Y + b1 * p1.Y + b2 * p2.Y + b3 * p3.Y));
            }
            return pts;
        }

        public static List<XY> SampleQuadraticBezier(XY p0, XY p1, XY p2, int segments = 20)
        {
            int segs = Math.Max(2, Math.Min(256, segments));
            var pts = new List<XY>(segs + 1);
            for (int i = 0; i <= segs; i++)
            {
                double t = (double)i / segs;
                double u = 1.0 - t;
                pts.Add(new XY(
                    u * u * p0.X + 2.0 * u * t * p1.X + t * t * p2.X,
                    u * u * p0.Y + 2.0 * u * t * p1.Y + t * t * p2.Y));
            }
            return pts;
        }

        /// <summary>
        /// Samples a parabolic arch or sag curve between p1 and p2 with midpoint perpendicular offset 'sag'.
        /// Positive sag bows to the left of p1->p2 (upward when p1->p2 goes right!).
        /// </summary>
        public static List<XY> SampleParabola(XY p1, XY p2, double sag, int segments = 24)
        {
            int segs = Math.Max(2, Math.Min(256, segments));
            double dx = p2.X - p1.X, dy = p2.Y - p1.Y;
            double len = Math.Max(1e-6, Math.Sqrt(dx * dx + dy * dy));
            double nx = -dy / len, ny = dx / len;

            var pts = new List<XY>(segs + 1);
            for (int i = 0; i <= segs; i++)
            {
                double t = (double)i / segs;
                double h = 4.0 * sag * t * (1.0 - t);
                pts.Add(new XY(p1.X + dx * t + nx * h, p1.Y + dy * t + ny * h));
            }
            return pts;
        }

        public static List<XY> SampleCatenary(XY p1, XY p2, double sag, int segments = 24)
        {
            int segs = Math.Max(2, Math.Min(256, segments));
            double dx = p2.X - p1.X, dy = p2.Y - p1.Y;
            double len = Math.Max(1e-6, Math.Sqrt(dx * dx + dy * dy));
            double nx = -dy / len, ny = dx / len;
            double k = 2.0; // catenary shape parameter
            double coshK = Math.Cosh(k);

            var pts = new List<XY>(segs + 1);
            for (int i = 0; i <= segs; i++)
            {
                double t = (double)i / segs;
                double u = (t - 0.5) * 2.0; // -1..+1
                double factor = (coshK - Math.Cosh(k * u)) / Math.Max(1e-6, coshK - 1.0);
                double h = sag * factor;
                pts.Add(new XY(p1.X + dx * t + nx * h, p1.Y + dy * t + ny * h));
            }
            return pts;
        }

        public static double PolylineLength(IList<XY> pts, bool closed = false)
        {
            if (pts == null || pts.Count < 2) return 0.0;
            double total = 0.0;
            int segs = closed ? pts.Count : pts.Count - 1;
            for (int i = 0; i < segs; i++)
                total += GeometryMath2D.Distance(pts[i], pts[(i + 1) % pts.Count]);
            return total;
        }

        public static bool SamplePointAtDistance(
            IList<XY> pts,
            double dist,
            bool closed,
            out XY point,
            out XY tangent,
            out XY normal)
        {
            point = default(XY);
            tangent = new XY(1, 0);
            normal = new XY(0, 1);
            if (pts == null || pts.Count < 2) return false;

            double total = PolylineLength(pts, closed);
            if (total < 1e-9)
            {
                point = pts[0];
                return true;
            }
            double target = Math.Max(0.0, Math.Min(total, dist));
            double acc = 0.0;
            int segs = closed ? pts.Count : pts.Count - 1;

            for (int i = 0; i < segs; i++)
            {
                XY a = pts[i];
                XY b = pts[(i + 1) % pts.Count];
                double len = GeometryMath2D.Distance(a, b);
                if (len < 1e-9) continue;

                if (acc + len >= target - 1e-7 || i == segs - 1)
                {
                    double t = Math.Max(0.0, Math.Min(1.0, (target - acc) / len));
                    point = new XY(a.X + (b.X - a.X) * t, a.Y + (b.Y - a.Y) * t);
                    tangent = new XY((b.X - a.X) / len, (b.Y - a.Y) / len);
                    normal = new XY(-tangent.Y, tangent.X);
                    return true;
                }
                acc += len;
            }

            point = pts[pts.Count - 1];
            return true;
        }

        public static List<XY> DividePolyline(IList<XY> pts, int count, bool closed = false)
        {
            var res = new List<XY>();
            if (pts == null || pts.Count < 2 || count < 1) return res;
            double len = PolylineLength(pts, closed);
            int limit = closed ? count : count + 1;
            for (int i = 0; i < limit; i++)
            {
                double d = len * ((double)i / count);
                XY pt, tan, norm;
                if (SamplePointAtDistance(pts, d, closed, out pt, out tan, out norm))
                    res.Add(pt);
            }
            return res;
        }

        /// <summary>
        /// Generates a structural truss/lattice between two chord polylines (topPts and botPts).
        /// Supports styles: "warren", "warren_v", "pratt", "howe", "x_brace", "k_brace".
        /// </summary>
        public static List<Entity> BuildTrussLattice(
            IList<XY> topPts,
            IList<XY> botPts,
            int panels,
            string style,
            Layer webLayer,
            Layer chordLayer = null,
            bool drawChords = true,
            bool drawVerticals = true)
        {
            var res = new List<Entity>();
            if (topPts == null || topPts.Count < 2 || botPts == null || botPts.Count < 2)
                return res;

            int nPanels = Math.Max(1, Math.Min(200, panels));
            var topNodes = DividePolyline(topPts, nPanels, false);
            var botNodes = DividePolyline(botPts, nPanels, false);
            if (topNodes.Count < 2 || botNodes.Count < 2) return res;

            Layer cLyr = chordLayer ?? webLayer;
            if (drawChords)
            {
                var topPl = MakeLwPolyline(topPts, false);
                topPl.Layer = cLyr;
                var botPl = MakeLwPolyline(botPts, false);
                botPl.Layer = cLyr;
                res.Add(topPl);
                res.Add(botPl);
            }

            string st = (style ?? "warren").Trim().ToLowerInvariant();
            bool needVerts = drawVerticals && st != "warren";

            if (needVerts)
            {
                for (int i = 0; i <= nPanels; i++)
                {
                    res.Add(new Line(
                        new XYZ(botNodes[i].X, botNodes[i].Y, 0),
                        new XYZ(topNodes[i].X, topNodes[i].Y, 0))
                    { Layer = webLayer });
                }
            }
            else
            {
                // End posts on pure Warren
                res.Add(new Line(new XYZ(botNodes[0].X, botNodes[0].Y, 0), new XYZ(topNodes[0].X, topNodes[0].Y, 0)) { Layer = webLayer });
                res.Add(new Line(new XYZ(botNodes[nPanels].X, botNodes[nPanels].Y, 0), new XYZ(topNodes[nPanels].X, topNodes[nPanels].Y, 0)) { Layer = webLayer });
            }

            double midPanel = nPanels * 0.5;
            for (int i = 0; i < nPanels; i++)
            {
                XY t0 = topNodes[i], t1 = topNodes[i + 1];
                XY b0 = botNodes[i], b1 = botNodes[i + 1];

                if (st == "x_brace" || st == "x" || st == "cross")
                {
                    res.Add(new Line(new XYZ(b0.X, b0.Y, 0), new XYZ(t1.X, t1.Y, 0)) { Layer = webLayer });
                    res.Add(new Line(new XYZ(t0.X, t0.Y, 0), new XYZ(b1.X, b1.Y, 0)) { Layer = webLayer });
                }
                else if (st == "k_brace" || st == "k")
                {
                    XY midV = new XY((b0.X + t0.X) * 0.5, (b0.Y + t0.Y) * 0.5);
                    if (i >= midPanel)
                        midV = new XY((b1.X + t1.X) * 0.5, (b1.Y + t1.Y) * 0.5);

                    if (i < midPanel)
                    {
                        res.Add(new Line(new XYZ(midV.X, midV.Y, 0), new XYZ(t1.X, t1.Y, 0)) { Layer = webLayer });
                        res.Add(new Line(new XYZ(midV.X, midV.Y, 0), new XYZ(b1.X, b1.Y, 0)) { Layer = webLayer });
                    }
                    else
                    {
                        res.Add(new Line(new XYZ(midV.X, midV.Y, 0), new XYZ(t0.X, t0.Y, 0)) { Layer = webLayer });
                        res.Add(new Line(new XYZ(midV.X, midV.Y, 0), new XYZ(b0.X, b0.Y, 0)) { Layer = webLayer });
                    }
                }
                else if (st == "pratt")
                {
                    // Diagonals descend toward midspan
                    if (i < midPanel)
                        res.Add(new Line(new XYZ(t0.X, t0.Y, 0), new XYZ(b1.X, b1.Y, 0)) { Layer = webLayer });
                    else
                        res.Add(new Line(new XYZ(b0.X, b0.Y, 0), new XYZ(t1.X, t1.Y, 0)) { Layer = webLayer });
                }
                else if (st == "howe")
                {
                    // Diagonals rise toward midspan
                    if (i < midPanel)
                        res.Add(new Line(new XYZ(b0.X, b0.Y, 0), new XYZ(t1.X, t1.Y, 0)) { Layer = webLayer });
                    else
                        res.Add(new Line(new XYZ(t0.X, t0.Y, 0), new XYZ(b1.X, b1.Y, 0)) { Layer = webLayer });
                }
                else
                {
                    // Warren / warren_v alternating zigzag
                    if (i % 2 == 0)
                        res.Add(new Line(new XYZ(b0.X, b0.Y, 0), new XYZ(t1.X, t1.Y, 0)) { Layer = webLayer });
                    else
                        res.Add(new Line(new XYZ(t0.X, t0.Y, 0), new XYZ(b1.X, b1.Y, 0)) { Layer = webLayer });
                }
            }

            return res;
        }

        /// <summary>
        /// Draws GOST 21.508 slope hachures ("бергштрихи") between top edge (бровка) and toe edge (подошва):
        /// alternating long (full width) and short (45% width) ticks starting from the top edge.
        /// </summary>
        public static List<Entity> BuildSlopeHachures(
            IList<XY> topEdge,
            IList<XY> botEdge,
            double spacing,
            Layer layer)
        {
            var res = new List<Entity>();
            if (topEdge == null || topEdge.Count < 2 || botEdge == null || botEdge.Count < 2)
                return res;

            double topLen = PolylineLength(topEdge, false);
            double botLen = PolylineLength(botEdge, false);
            if (topLen < 1e-4 || botLen < 1e-4) return res;

            double step = Math.Max(topLen / 300.0, Math.Max(1.0, spacing));
            int count = Math.Max(2, (int)Math.Floor(topLen / step));

            for (int i = 1; i < count; i++)
            {
                double frac = (double)i / count;
                XY pTop, tanT, normT;
                XY pBot, tanB, normB;
                if (!SamplePointAtDistance(topEdge, frac * topLen, false, out pTop, out tanT, out normT))
                    continue;
                if (!SamplePointAtDistance(botEdge, frac * botLen, false, out pBot, out tanB, out normB))
                    continue;

                bool isLong = (i % 2 == 1);
                double ratio = isLong ? 0.96 : 0.45;
                XY pEnd = new XY(pTop.X + (pBot.X - pTop.X) * ratio, pTop.Y + (pBot.Y - pTop.Y) * ratio);
                res.Add(new Line(new XYZ(pTop.X, pTop.Y, 0), new XYZ(pEnd.X, pEnd.Y, 0))
                {
                    Layer = layer,
                    LineWeight = GostStandards.MillimetersToLineWeight(0.18)
                });
            }

            return res;
        }

        /// <summary>
        /// Places road/pipeline PK stationing ticks and labels ("ПК0+00", "ПК0+50", "ПК1+00"...) along a centerline.
        /// </summary>
        public static List<Entity> BuildStationTicks(
            CadDocument doc,
            IList<XY> centerline,
            double stepUnits,
            double startStationM,
            double unitsPerMeter,
            double effScale,
            Layer layer,
            double? customTickHalfLen = null)
        {
            var res = new List<Entity>();
            if (doc == null || centerline == null || centerline.Count < 2) return res;

            double totalLen = PolylineLength(centerline, false);
            if (totalLen < 1e-4) return res;

            double upm = Math.Max(1e-6, unitsPerMeter);
            double step = Math.Max(totalLen / 150.0, Math.Max(1.0, stepUnits));
            double tickHalf = customTickHalfLen ?? (2.8 * effScale);
            double textH = 2.5 * effScale;
            var ts = GostStandards.EnsureGostTextStyle(doc);

            for (double d = 0.0; d <= totalLen + 1e-3; d += step)
            {
                double clampedD = Math.Min(d, totalLen);
                XY pt, tan, norm;
                if (!SamplePointAtDistance(centerline, clampedD, false, out pt, out tan, out norm))
                    continue;

                res.Add(new Line(
                    new XYZ(pt.X - norm.X * tickHalf, pt.Y - norm.Y * tickHalf, 0),
                    new XYZ(pt.X + norm.X * tickHalf, pt.Y + norm.Y * tickHalf, 0))
                {
                    Layer = layer,
                    LineWeight = GostStandards.MillimetersToLineWeight(0.25)
                });

                double meters = startStationM + clampedD / upm;
                int pkWhole = (int)Math.Floor(meters / 100.0 + 1e-6);
                double pkRem = meters - pkWhole * 100.0;
                if (pkRem < 0) pkRem = 0;
                string label = string.Format(CultureInfo.InvariantCulture, "ПК{0}+{1:00}", pkWhole, Math.Round(pkRem));

                // Orient text perpendicular to centerline (aligned with tick) and keep upright!
                double ang = Math.Atan2(norm.Y, norm.X);
                if (ang > Math.PI * 0.5 + 1e-3) ang -= Math.PI;
                else if (ang <= -Math.PI * 0.5 + 1e-3) ang += Math.PI;

                XY lblPos = new XY(pt.X + norm.X * (tickHalf + 1.4 * effScale), pt.Y + norm.Y * (tickHalf + 1.4 * effScale));
                res.Add(new TextEntity(label)
                {
                    InsertPoint = new XYZ(lblPos.X, lblPos.Y, 0),
                    AlignmentPoint = new XYZ(lblPos.X, lblPos.Y, 0),
                    Height = textH,
                    Rotation = ang,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = layer
                });

                if (d < totalLen && d + step > totalLen + 1e-3 && (totalLen - d) > step * 0.25)
                {
                    // Emit final endpoint PK mark cleanly
                    d = totalLen - step;
                }
            }

            return res;
        }

        // ===================== 2D ENTITY CLONING & TRANSFORMS =====================

        public static bool CanMirrorEntity2D(Entity ent)
        {
            return ent is Line || ent is LwPolyline || ent is Circle || ent is Arc ||
                   ent is Ellipse || ent is Spline || ent is Solid || ent is Hatch ||
                   ent is Insert || ent is TextEntity || ent is MText ||
                   (ent is Dimension && !(ent is DimensionOrdinate));
        }

        public static Entity CloneEntitySafe(Entity ent)
        {
            if (ent == null) return null;
            try
            {
                return ent.Clone() as Entity;
            }
            catch
            {
                return null;
            }
        }

        public static void TranslateEntity2D(Entity ent, double dx, double dy)
        {
            TranslateEntity(ent, new XYZ(dx, dy, 0));
        }

        public static void TranslateEntity(Entity ent, XYZ delta)
        {
            if (ent == null || (Math.Abs(delta.X) < 1e-12 && Math.Abs(delta.Y) < 1e-12 && Math.Abs(delta.Z) < 1e-12)) return;
            if (ent is Insert ins && IsWorldPlusZ(ins.Normal))
            {
                ins.InsertPoint = new XYZ(ins.InsertPoint.X + delta.X, ins.InsertPoint.Y + delta.Y, ins.InsertPoint.Z + delta.Z);
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att == null) continue;
                        att.InsertPoint = new XYZ(att.InsertPoint.X + delta.X, att.InsertPoint.Y + delta.Y, att.InsertPoint.Z + delta.Z);
                        att.AlignmentPoint = new XYZ(att.AlignmentPoint.X + delta.X, att.AlignmentPoint.Y + delta.Y, att.AlignmentPoint.Z + delta.Z);
                    }
                }
                return;
            }
            if (ent is Dimension dim)
            {
                PlanarTransform.TransformDimension(dim, p => Add3(p, delta), r => r, true, part => TranslateEntity(part, delta));
                return;
            }
            if (PlanarTransform.IsTilted(ent) || PlanarTransform.IsUpsideDown(ent))
            {
                GetArbitraryAxisBasis(PlanarTransform.NormalOf(ent), out var ax, out var ay, out var az);
                var own = new XYZ(Dot3(delta, ax), Dot3(delta, ay), Dot3(delta, az));
                PlanarTransform.InOwnPlane(ent, () => TranslateEntity(ent, own));
                return;
            }
            if (ent is Hatch hatch)
            {
                PlanarTransform.TransformHatch(hatch, p => new XY(p.X + delta.X, p.Y + delta.Y), delta.Z);
                return;
            }
            ent.ApplyTransform(Transform.CreateTranslation(delta));
        }

        private static bool IsFinite(double v) => !double.IsNaN(v) && !double.IsInfinity(v);
        private static double Dot3(XYZ a, XYZ b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        private static double Len3(XYZ v) => Math.Sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
        private static XYZ Scale3(XYZ v, double s) => new XYZ(v.X * s, v.Y * s, v.Z * s);
        private static XYZ Add3(XYZ a, XYZ b) => new XYZ(a.X + b.X, a.Y + b.Y, a.Z + b.Z);

        private static XYZ Unit3(XYZ v)
        {
            double l = Len3(v);
            if (!IsFinite(l) || l < 1e-12)
                throw new ArgumentException("Нулевой или неконечный вектор направления/нормали.");
            return new XYZ(v.X / l, v.Y / l, v.Z / l);
        }

        private static bool IsWorldPlusZ(XYZ n) =>
            Math.Abs(n.X) < 1e-12 && Math.Abs(n.Y) < 1e-12 && n.Z > 1e-12;

        private static bool IsWorldMinusZ(XYZ n) =>
            Math.Abs(n.X) < 1e-12 && Math.Abs(n.Y) < 1e-12 && n.Z < -1e-12;

        private static XYZ SnapCanonicalZ(XYZ n)
        {
            if (Math.Abs(n.X) < 1e-12 && Math.Abs(n.Y) < 1e-12)
                return n.Z >= 0 ? XYZ.AxisZ : new XYZ(0, 0, -1);
            return Unit3(n);
        }

        private static double NormalizeAngle2Pi(double rad)
        {
            const double twoPi = 2.0 * Math.PI;
            double a = rad % twoPi;
            if (a < 0) a += twoPi;
            return a;
        }

        /// <summary>
        /// AutoCAD Arbitrary Axis Algorithm (DXF/DWG OCS basis for Arc, Circle, LwPolyline).
        /// </summary>
        internal static void GetArbitraryAxisBasis(XYZ normal, out XYZ xAxis, out XYZ yAxis, out XYZ zAxis)
        {
            zAxis = Unit3(normal);
            const double thresh = 1.0 / 64.0;
            XYZ rawX = (Math.Abs(zAxis.X) < thresh && Math.Abs(zAxis.Y) < thresh)
                ? XYZ.Cross(XYZ.AxisY, zAxis)
                : XYZ.Cross(XYZ.AxisZ, zAxis);
            xAxis = Unit3(rawX);
            yAxis = Unit3(XYZ.Cross(zAxis, xAxis));
        }

        internal static void ValidateCanRotateEntity2D(Entity ent)
        {
            if (ent == null) return;
            if (!DwgHelpers.TryValidateEntityGeometry(ent, out string reason))
                throw new ArgumentException($"Некорректная геометрия объекта {ent.GetType().Name} (#{DwgHelpers.FormatHandle(ent.Handle)}) до поворота: {reason}");

            if (ent is Insert ins && !IsWorldPlusZ(ins.Normal))
                throw new ArgumentException($"Поворот Insert (#{DwgHelpers.FormatHandle(ent.Handle)}) с нестандартной нормалью {ins.Normal} не поддерживается.");
            if (ent is TextEntity te && !IsWorldPlusZ(te.Normal))
                throw new ArgumentException($"Поворот TextEntity (#{DwgHelpers.FormatHandle(ent.Handle)}) с нестандартной нормалью {te.Normal} не поддерживается.");
            if (ent is DimensionOrdinate)
                throw new ArgumentException($"Поворот ординатного размера (#{DwgHelpers.FormatHandle(ent.Handle)}) изменил бы его смысл. Удалите его и постройте заново.");
            if (ent is Hatch h && !IsWorldPlusZ(h.Normal))
                throw new ArgumentException($"Поворот Hatch (#{DwgHelpers.FormatHandle(ent.Handle)}) с нестандартной нормалью {h.Normal} не поддерживается.");
            if (ent is Solid s && !IsWorldPlusZ(s.Normal))
                throw new ArgumentException($"Поворот Solid (#{DwgHelpers.FormatHandle(ent.Handle)}) с нестандартной нормалью {s.Normal} не поддерживается.");
        }

        public static void RotateEntity2D(Entity ent, double cx, double cy, double angleDeg)
        {
            if (ent == null || Math.Abs(angleDeg) < 1e-12) return;
            if (!IsFinite(cx) || !IsFinite(cy) || !IsFinite(angleDeg))
                throw new ArgumentException("Неконечные параметры поворота (base_point / angle_deg).");
            ValidateCanRotateEntity2D(ent);

            double rad = GeometryMath2D.DegToRad(angleDeg);
            double cos = Math.Cos(rad), sin = Math.Sin(rad);

            XYZ RotPt(XYZ p)
            {
                double ox = p.X - cx, oy = p.Y - cy;
                return new XYZ(cx + ox * cos - oy * sin, cy + ox * sin + oy * cos, p.Z);
            }
            XYZ RotVec(XYZ v) => new XYZ(v.X * cos - v.Y * sin, v.X * sin + v.Y * cos, v.Z);

            if (ent is Hatch hatch)
            {
                PlanarTransform.TransformHatch(hatch, p => { var q = RotPt(new XYZ(p.X, p.Y, 0)); return new XY(q.X, q.Y); }, 0);
                return;
            }
            if (ent is Dimension dim)
            {
                PlanarTransform.TransformDimension(dim, RotPt, r => r + rad, true, part => RotateEntity2D(part, cx, cy, angleDeg));
                return;
            }

            // ACadSharp's ApplyTransform(rotation) corrupts several entity types:
            // - Insert: corrupts XScale/YScale at non-90° angles
            // - TextEntity: negates Rotation sign
            // - MText: leaves AlignmentPoint direction vector unrotated
            // - Ellipse: fails to rotate MajorAxisEndPoint and yields NaN Normal at +-90/270°
            // - Arc: subtracts angle instead of adding it and mishandles OCS
            // - Circle: corrupts Radius for tilted normals and rotates OCS center in WCS
            // - LwPolyline: corrupts vertices for tilted normals
            if (ent is Insert ins)
            {
                ins.InsertPoint = RotPt(ins.InsertPoint);
                ins.Rotation += rad;
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att == null) continue;
                        att.InsertPoint = RotPt(att.InsertPoint);
                        att.AlignmentPoint = RotPt(att.AlignmentPoint);
                        att.Rotation += rad;
                    }
                }
                return;
            }
            if (ent is TextEntity te)
            {
                te.InsertPoint = RotPt(te.InsertPoint);
                te.AlignmentPoint = RotPt(te.AlignmentPoint);
                te.Rotation += rad;
                return;
            }
            if (ent is MText mt)
            {
                mt.InsertPoint = RotPt(mt.InsertPoint);
                XYZ dir = Len3(mt.AlignmentPoint) > 1e-12 ? Unit3(mt.AlignmentPoint) : XYZ.AxisX;
                mt.AlignmentPoint = Unit3(RotVec(dir));
                mt.Normal = SnapCanonicalZ(RotVec(mt.Normal));
                return;
            }
            if (ent is Ellipse el)
            {
                // Ellipse Center, MajorAxisEndPoint and Normal are all in WCS.
                XYZ newCenter = RotPt(el.Center);
                XYZ newNormal = SnapCanonicalZ(RotVec(el.Normal));
                XYZ newMajor = RotVec(el.MajorAxisEndPoint);
                // Guard against tiny floating-point drift from repeated rotations.
                double majLen = Len3(newMajor);
                double drift = Dot3(newMajor, newNormal);
                if (Math.Abs(drift) > 0 && Math.Abs(drift) < 1e-6 * majLen)
                {
                    newMajor = Add3(newMajor, Scale3(newNormal, -drift));
                    double corrLen = Len3(newMajor);
                    if (corrLen > 1e-12) newMajor = Scale3(newMajor, majLen / corrLen);
                }
                el.Center = newCenter;
                el.Normal = newNormal;
                el.MajorAxisEndPoint = newMajor;
                return;
            }
            if (ent is Arc arc)
            {
                if (IsWorldPlusZ(arc.Normal))
                {
                    arc.Center = RotPt(arc.Center);
                    arc.Normal = XYZ.AxisZ;
                    arc.StartAngle = NormalizeAngle2Pi(arc.StartAngle + rad);
                    arc.EndAngle = NormalizeAngle2Pi(arc.EndAngle + rad);
                    return;
                }
                if (IsWorldMinusZ(arc.Normal))
                {
                    GetArbitraryAxisBasis(arc.Normal, out var axM, out var ayM, out var azM);
                    XYZ cWcsM = Add3(Add3(Scale3(axM, arc.Center.X), Scale3(ayM, arc.Center.Y)), Scale3(azM, arc.Center.Z));
                    XYZ cWcsNewM = RotPt(cWcsM);
                    arc.Center = new XYZ(Dot3(cWcsNewM, axM), Dot3(cWcsNewM, ayM), Dot3(cWcsNewM, azM));
                    arc.Normal = new XYZ(0, 0, -1);
                    arc.StartAngle = NormalizeAngle2Pi(arc.StartAngle - rad);
                    arc.EndAngle = NormalizeAngle2Pi(arc.EndAngle - rad);
                    return;
                }

                // General tilted OCS normal: rotate center, start radial vector and normal in WCS,
                // then re-project onto the new Arbitrary Axis Algorithm basis.
                GetArbitraryAxisBasis(arc.Normal, out var ax, out var ay, out var az);
                double sweep = GeometryMath2D.ArcSweep(arc);
                XYZ cWcs = Add3(Add3(Scale3(ax, arc.Center.X), Scale3(ay, arc.Center.Y)), Scale3(az, arc.Center.Z));
                XYZ sWcs = Add3(Scale3(ax, Math.Cos(arc.StartAngle)), Scale3(ay, Math.Sin(arc.StartAngle)));
                XYZ cWcsNew = RotPt(cWcs);
                XYZ sWcsNew = RotVec(sWcs);
                XYZ nNew = SnapCanonicalZ(RotVec(az));
                GetArbitraryAxisBasis(nNew, out var axNew, out var ayNew, out var azNew);
                arc.Center = new XYZ(Dot3(cWcsNew, axNew), Dot3(cWcsNew, ayNew), Dot3(cWcsNew, azNew));
                arc.Normal = azNew;
                double newStart = NormalizeAngle2Pi(Math.Atan2(Dot3(sWcsNew, ayNew), Dot3(sWcsNew, axNew)));
                arc.StartAngle = newStart;
                arc.EndAngle = NormalizeAngle2Pi(newStart + sweep);
                return;
            }
            if (ent is Circle cir)
            {
                if (IsWorldPlusZ(cir.Normal))
                {
                    cir.Center = RotPt(cir.Center);
                    cir.Normal = XYZ.AxisZ;
                    return;
                }
                GetArbitraryAxisBasis(cir.Normal, out var ax, out var ay, out var az);
                XYZ cWcs = Add3(Add3(Scale3(ax, cir.Center.X), Scale3(ay, cir.Center.Y)), Scale3(az, cir.Center.Z));
                XYZ cWcsNew = RotPt(cWcs);
                XYZ nNew = SnapCanonicalZ(RotVec(az));
                GetArbitraryAxisBasis(nNew, out var axNew, out var ayNew, out var azNew);
                cir.Center = new XYZ(Dot3(cWcsNew, axNew), Dot3(cWcsNew, ayNew), Dot3(cWcsNew, azNew));
                cir.Normal = azNew;
                return;
            }
            if (ent is LwPolyline lwp && lwp.Vertices != null)
            {
                if (IsWorldPlusZ(lwp.Normal))
                {
                    for (int i = 0; i < lwp.Vertices.Count; i++)
                    {
                        var v = lwp.Vertices[i];
                        if (v == null) continue;
                        double ox = v.Location.X - cx, oy = v.Location.Y - cy;
                        v.Location = new XY(cx + ox * cos - oy * sin, cy + ox * sin + oy * cos);
                    }
                    lwp.Normal = XYZ.AxisZ;
                    return;
                }
                GetArbitraryAxisBasis(lwp.Normal, out var ax, out var ay, out var az);
                XYZ nNew = SnapCanonicalZ(RotVec(az));
                GetArbitraryAxisBasis(nNew, out var axNew, out var ayNew, out var azNew);
                bool elevSet = false;
                for (int i = 0; i < lwp.Vertices.Count; i++)
                {
                    var v = lwp.Vertices[i];
                    if (v == null) continue;
                    XYZ pWcs = Add3(Add3(Scale3(ax, v.Location.X), Scale3(ay, v.Location.Y)), Scale3(az, lwp.Elevation));
                    XYZ pNew = RotPt(pWcs);
                    v.Location = new XY(Dot3(pNew, axNew), Dot3(pNew, ayNew));
                    if (!elevSet)
                    {
                        lwp.Elevation = Dot3(pNew, azNew);
                        elevSet = true;
                    }
                }
                lwp.Normal = azNew;
                return;
            }

            var toOrigin = Transform.CreateTranslation(new XYZ(-cx, -cy, 0));
            var rot = Transform.CreateRotation(new XYZ(0, 0, 1), rad);
            var back = Transform.CreateTranslation(new XYZ(cx, cy, 0));
            ent.ApplyTransform(toOrigin);
            ent.ApplyTransform(rot);
            ent.ApplyTransform(back);
        }

        public static void ScaleEntity2D(Entity ent, double cx, double cy, double factor)
        {
            ScaleEntity2D(ent, cx, cy, factor, factor);
        }

        public static void ScaleEntity2D(Entity ent, double cx, double cy, double factorX, double factorY)
        {
            if (ent == null || (Math.Abs(factorX - 1.0) < 1e-12 && Math.Abs(factorY - 1.0) < 1e-12) ||
                factorX <= 1e-6 || factorY <= 1e-6) return;
            double uniform = Math.Sqrt(factorX * factorY);
            if (Math.Abs(factorX - factorY) > 1e-12 && PlanarTransform.WhyNotUnequal(ent) is string why)
                throw new ArgumentException($"Разный масштаб по X и Y для {ent.GetType().Name} (#{DwgHelpers.FormatHandle(ent.Handle)}) не поддерживается: {why}.");
            if (PlanarTransform.IsTilted(ent))
                throw new ArgumentException($"Масштаб {ent.GetType().Name} (#{DwgHelpers.FormatHandle(ent.Handle)}) в наклонной плоскости не поддерживается.");
            if (PlanarTransform.IsUpsideDown(ent))
            {
                PlanarTransform.InOwnPlane(ent, () => ScaleEntity2D(ent, -cx, cy, factorX, factorY));
                return;
            }
            if (ent is Hatch hatch)
            {
                PlanarTransform.TransformHatch(hatch, p => new XY(cx + (p.X - cx) * factorX, cy + (p.Y - cy) * factorY), 0);
                return;
            }
            if (ent is Dimension dim)
            {
                PlanarTransform.TransformDimension(dim, p => new XYZ(cx + (p.X - cx) * factorX, cy + (p.Y - cy) * factorY, p.Z), r => r, false, null);
                return;
            }
            if (ent is Insert ins)
            {
                ins.InsertPoint = new XYZ(cx + (ins.InsertPoint.X - cx) * factorX, cy + (ins.InsertPoint.Y - cy) * factorY, ins.InsertPoint.Z);
                ins.XScale *= factorX;
                ins.YScale *= factorY;
                ins.ZScale *= uniform;
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att == null) continue;
                        att.InsertPoint = new XYZ(cx + (att.InsertPoint.X - cx) * factorX, cy + (att.InsertPoint.Y - cy) * factorY, att.InsertPoint.Z);
                        att.AlignmentPoint = new XYZ(cx + (att.AlignmentPoint.X - cx) * factorX, cy + (att.AlignmentPoint.Y - cy) * factorY, att.AlignmentPoint.Z);
                        if (att.Height > 1e-9) att.Height *= uniform;
                    }
                }
                return;
            }
            var xf = Transform.CreateScaling(new XYZ(factorX, factorY, 1.0), new XYZ(cx, cy, 0));
            ent.ApplyTransform(xf);
        }

        /// <summary>
        /// Exact 2D mirror across line axisA -> axisB supporting Line, LwPolyline (negating Bulge!),
        /// Circle, Arc (swapping reflected angles!), Ellipse, Spline, Solid, Hatch, Insert, TextEntity, MText.
        /// </summary>
        public static void MirrorEntity2D(Entity ent, XY axisA, XY axisB)
        {
            if (ent == null) return;
            double dx = axisB.X - axisA.X;
            double dy = axisB.Y - axisA.Y;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len < 1e-8) return;
            if (PlanarTransform.IsTilted(ent))
                throw new ArgumentException($"Зеркало {ent.GetType().Name} (#{DwgHelpers.FormatHandle(ent.Handle)}) в наклонной плоскости не поддерживается.");
            if (PlanarTransform.IsUpsideDown(ent))
            {
                PlanarTransform.InOwnPlane(ent, () => MirrorEntity2D(ent, new XY(-axisA.X, axisA.Y), new XY(-axisB.X, axisB.Y)));
                return;
            }
            double ux = dx / len, uy = dy / len;
            double axisAngle = Math.Atan2(uy, ux);

            XY Reflect(double x, double y)
            {
                double vx = x - axisA.X;
                double vy = y - axisA.Y;
                double proj = vx * ux + vy * uy;
                double px = axisA.X + proj * ux;
                double py = axisA.Y + proj * uy;
                return new XY(2.0 * px - x, 2.0 * py - y);
            }

            XY ReflectVec(double x, double y)
            {
                double proj = x * ux + y * uy;
                return new XY(2.0 * proj * ux - x, 2.0 * proj * uy - y);
            }

            XYZ Reflect3(XYZ p)
            {
                var r = Reflect(p.X, p.Y);
                return new XYZ(r.X, r.Y, p.Z);
            }

            if (ent is Line ln)
            {
                ln.StartPoint = Reflect3(ln.StartPoint);
                ln.EndPoint = Reflect3(ln.EndPoint);
            }
            else if (ent is LwPolyline lwp && lwp.Vertices != null)
            {
                for (int i = 0; i < lwp.Vertices.Count; i++)
                {
                    lwp.Vertices[i].Location = Reflect(lwp.Vertices[i].Location.X, lwp.Vertices[i].Location.Y);
                    lwp.Vertices[i].Bulge = -lwp.Vertices[i].Bulge;
                }
            }
            else if (ent is Arc arc)
            {
                arc.Center = Reflect3(arc.Center);
                double newStart = 2.0 * axisAngle - arc.EndAngle;
                double newEnd = 2.0 * axisAngle - arc.StartAngle;
                arc.StartAngle = newStart;
                arc.EndAngle = newEnd;
            }
            else if (ent is Circle cir)
            {
                cir.Center = Reflect3(cir.Center);
            }
            else if (ent is Ellipse ell)
            {
                ell.Center = Reflect3(ell.Center);
                var rv = ReflectVec(ell.MajorAxisEndPoint.X, ell.MajorAxisEndPoint.Y);
                ell.MajorAxisEndPoint = new XYZ(rv.X, rv.Y, ell.MajorAxisEndPoint.Z);
                if (Math.Abs(ell.StartParameter) > 1e-6 || Math.Abs(ell.EndParameter - 2.0 * Math.PI) > 1e-6)
                {
                    double ns = 2.0 * Math.PI - ell.EndParameter;
                    double ne = 2.0 * Math.PI - ell.StartParameter;
                    ell.StartParameter = ns;
                    ell.EndParameter = ne;
                }
            }
            else if (ent is Spline spl)
            {
                for (int i = 0; i < spl.ControlPoints.Count; i++)
                    spl.ControlPoints[i] = Reflect3(spl.ControlPoints[i]);
                for (int i = 0; i < spl.FitPoints.Count; i++)
                    spl.FitPoints[i] = Reflect3(spl.FitPoints[i]);
            }
            else if (ent is Solid sol)
            {
                sol.FirstCorner = Reflect3(sol.FirstCorner);
                sol.SecondCorner = Reflect3(sol.SecondCorner);
                sol.ThirdCorner = Reflect3(sol.ThirdCorner);
                sol.FourthCorner = Reflect3(sol.FourthCorner);
            }
            else if (ent is Hatch hatch)
            {
                PlanarTransform.TransformHatch(hatch, p => Reflect(p.X, p.Y), 0);
            }
            else if (ent is Dimension dim)
            {
                PlanarTransform.TransformDimension(dim, Reflect3, r => 2.0 * axisAngle - r, false, null);
            }
            else if (ent is Insert ins)
            {
                ins.InsertPoint = Reflect3(ins.InsertPoint);
                ins.YScale = -ins.YScale;
                ins.Rotation = 2.0 * axisAngle - ins.Rotation;
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att == null) continue;
                        att.InsertPoint = Reflect3(att.InsertPoint);
                        att.AlignmentPoint = Reflect3(att.AlignmentPoint);
                    }
                }
            }
            else if (ent is TextEntity te)
            {
                PlanarTransform.MirrorTextFrame(te.Rotation, axisAngle, out double angle, out bool sides, out bool upDown);
                bool byInsert = te.HorizontalAlignment == TextHorizontalAlignment.Left && te.VerticalAlignment == TextVerticalAlignmentType.Baseline;
                te.InsertPoint = Reflect3(te.InsertPoint);
                te.AlignmentPoint = byInsert ? te.InsertPoint : Reflect3(te.AlignmentPoint);
                te.Rotation = angle;
                if (sides && te.HorizontalAlignment == TextHorizontalAlignment.Left) te.HorizontalAlignment = TextHorizontalAlignment.Right;
                else if (sides && te.HorizontalAlignment == TextHorizontalAlignment.Right) te.HorizontalAlignment = TextHorizontalAlignment.Left;
                if (upDown && te.VerticalAlignment == TextVerticalAlignmentType.Top) te.VerticalAlignment = TextVerticalAlignmentType.Bottom;
                else if (upDown && te.VerticalAlignment != TextVerticalAlignmentType.Middle) te.VerticalAlignment = TextVerticalAlignmentType.Top;
            }
            else if (ent is MText mt)
            {
                var dir = mt.AlignmentPoint;
                PlanarTransform.MirrorTextFrame(Len3(dir) > 1e-12 ? Math.Atan2(dir.Y, dir.X) : 0.0, axisAngle, out double angle, out bool sides, out bool upDown);
                mt.InsertPoint = Reflect3(mt.InsertPoint);
                mt.AlignmentPoint = new XYZ(Math.Cos(angle), Math.Sin(angle), 0);
                int at = (int)mt.AttachmentPoint - 1; // rows top, middle, bottom of left, centre, right
                if (at >= 0 && at < 9)
                    mt.AttachmentPoint = (AttachmentPointType)(1 + (upDown ? 2 - at / 3 : at / 3) * 3 + (sides ? 2 - at % 3 : at % 3));
            }
        }

        // ===================== DECLARATIVE JSON OPERATOR DISPATCHER =====================

        /// <summary>
        /// Handles procedural primitive types inside PrimitiveBuilder.BuildAndAddPrimitive.
        /// Returns true if 'type' was a procedural operator (even if it emitted warnings).
        /// </summary>
        /// <summary>Chords of the given circles become arcs again after a boolean operation on chords.</summary>
        private static LwPolyline RestoreArcs(List<XY> ring, List<(XY center, double radius)> circles)
        {
            var pl = MakeLwPolyline(ring, true);
            int n = ring.Count;
            if (circles.Count == 0 || n < 3) return pl;

            int CircleOf(XY a, XY b)
            {
                for (int k = 0; k < circles.Count; k++)
                {
                    var (c, r) = circles[k];
                    // Chords are 0.0001 of the radius away from the circle, a cut point can lie on a chord.
                    if (GeometryMath2D.Distance(a, b) <= r * 0.0285 && Math.Abs(GeometryMath2D.Distance(a, c) - r) <= r * 2e-4 &&
                        Math.Abs(GeometryMath2D.Distance(b, c) - r) <= r * 2e-4) return k;
                }
                return -1;
            }
            var on = new int[n];
            for (int i = 0; i < n; i++) on[i] = CircleOf(ring[i], ring[(i + 1) % n]);
            if (on.All(k => k < 0)) return pl;

            int first = 0;
            while (first < n && on[first] == on[(first + n - 1) % n]) first++;
            if (first == n) first = 0; // the whole ring is one circle
            var res = new LwPolyline { IsClosed = true };
            for (int step = 0; step < n;)
            {
                int i = (first + step) % n, len = 1;
                if (on[i] >= 0)
                {
                    var (c, r) = circles[on[i]];
                    double Ang(int at) => Math.Atan2(ring[at % n].Y - c.Y, ring[at % n].X - c.X);
                    double sweep = Math.IEEERemainder(Ang(i + 1) - Ang(i), 2 * Math.PI);
                    double sign = Math.Sign(sweep);
                    // Not more than half a turn in one segment.
                    while (step + len < n && on[(i + len) % n] == on[i])
                    {
                        double next = Math.IEEERemainder(Ang(i + len + 1) - Ang(i + len), 2 * Math.PI);
                        if (Math.Sign(next) != sign || Math.Abs(sweep + next) > Math.PI + 1e-9) break;
                        sweep += next;
                        len++;
                    }
                    res.Vertices.Add(new LwPolyline.Vertex(ring[i]) { Bulge = len > 1 ? Math.Tan(sweep / 4) : 0 });
                }
                else res.Vertices.Add(new LwPolyline.Vertex(ring[i]));
                step += len;
            }
            return res;
        }

        public static bool TryBuildProceduralEntity(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            string type,
            double effScale,
            double modelScale,
            List<string> warnings,
            List<Entity> created)
        {
            List<Entity> AddCopies(List<Entity> source, Action<Entity> place)
            {
                // A copy is transformed inside the drawing: a dimension draws its block again there.
                var res = new List<Entity>();
                foreach (var e in source)
                {
                    var copy = CloneEntitySafe(e);
                    if (copy == null) { warnings?.Add($"{type}: объект {e.GetType().Name} не копируется и пропущен."); continue; }
                    targetBlock.Entities.Add(copy);
                    created.Add(copy);
                    place(copy);
                    res.Add(copy);
                }
                return res;
            }
            int Count(string name, int fallback, int max)
            {
                int n = spec.Value<int?>(name) ?? fallback;
                if (n > max) warnings?.Add($"{type}: {name}={n} больше предела {max}, построено {max}.");
                return Math.Max(1, Math.Min(max, n));
            }

            void Emit(Entity e, string defaultLayer = "0")
            {
                if (e == null) return;
                if (e.Layer == null || e.Layer.Name == "0")
                    PrimitiveBuilder.ApplyCommonTraits(doc, e, spec, defaultLayer);
                else
                    PrimitiveBuilder.ApplyCommonTraits(doc, e, spec, e.Layer.Name);
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            switch (type)
            {
                case "offset_polyline":
                case "offset":
                {
                    var pts = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["vertices"]);
                    bool closed = spec.Value<bool?>("closed") ?? false;
                    double dist = PrimitiveBuilder.ToDouble(spec["distance"] ?? spec["offset"], 0.0);
                    double width = PrimitiveBuilder.ToDouble(spec["width"] ?? spec["constant_width"], 0.0);
                    if (pts.Count < 2)
                    {
                        warnings?.Add("offset_polyline: укажите минимум 2 точки в points.");
                        return true;
                    }
                    double filletR = PrimitiveBuilder.ToDouble(spec["fillet_radius"] ?? spec["radius"], 0.0);
                    LwPolyline basePl = filletR > 1e-6
                        ? BuildFilletedPolyline(pts, filletR, closed, null, width)
                        : MakeLwPolyline(pts, closed, width);

                    bool keepOrig = spec.Value<bool?>("keep_original") ?? false;
                    if (keepOrig) Emit(basePl);

                    if (spec["distances"] is JArray dists)
                    {
                        foreach (var dt in dists)
                        {
                            double d = PrimitiveBuilder.ToDouble(dt);
                            var off = OffsetLwPolyline(basePl, d);
                            if (off != null) Emit(off);
                        }
                    }
                    else
                    {
                        var off = OffsetLwPolyline(basePl, dist);
                        if (off != null) Emit(off);
                        else warnings?.Add($"offset_polyline: смещение {dist:0.###} не построено, контур на таком расстоянии вырождается.");
                    }
                    return true;
                }

                case "fillet_polyline":
                case "fillet":
                {
                    var pts = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["vertices"]);
                    bool closed = spec.Value<bool?>("closed") ?? false;
                    double r = PrimitiveBuilder.ToDouble(spec["radius"] ?? spec["r"], 0.0);
                    double width = PrimitiveBuilder.ToDouble(spec["width"] ?? spec["constant_width"], 0.0);
                    List<double> radii = null;
                    if (spec["radii"] is JArray rArr)
                        radii = rArr.Select(t => PrimitiveBuilder.ToDouble(t)).ToList();
                    if (pts.Count < 2)
                    {
                        warnings?.Add("fillet_polyline: укажите минимум 2 точки в points.");
                        return true;
                    }
                    var pl = BuildFilletedPolyline(pts, r, closed, radii, width);
                    if (pl != null)
                    {
                        Emit(pl);
                        string hatchMat = spec.Value<string>("hatch");
                        if (!string.IsNullOrWhiteSpace(hatchMat) && pl.IsClosed)
                        {
                            var h = PrimitiveBuilder.BuildHatchFromPolyline(pl, hatchMat, spec.Value<double?>("hatch_scale") ?? effScale);
                            if (h != null) Emit(h, "АР_Штриховка");
                        }
                    }
                    return true;
                }

                case "chamfer_polyline":
                case "chamfer":
                {
                    var pts = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["vertices"]);
                    bool closed = spec.Value<bool?>("closed") ?? false;
                    double d = PrimitiveBuilder.ToDouble(spec["distance"] ?? spec["chamfer"] ?? spec["d"], 0.0);
                    double width = PrimitiveBuilder.ToDouble(spec["width"] ?? spec["constant_width"], 0.0);
                    if (pts.Count < 2)
                    {
                        warnings?.Add("chamfer_polyline: укажите минимум 2 точки в points.");
                        return true;
                    }
                    var pl = BuildChamferedPolyline(pts, d, closed, width);
                    if (pl != null) Emit(pl);
                    return true;
                }

                case "bezier":
                case "cubic_bezier":
                case "quadratic_bezier":
                {
                    int segs = Math.Max(4, Math.Min(256, spec.Value<int?>("segments") ?? 24));
                    var pts = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["control_points"]);
                    List<XY> sampled = null;
                    if (pts.Count >= 4)
                        sampled = SampleCubicBezier(pts[0], pts[1], pts[2], pts[3], segs);
                    else if (pts.Count == 3)
                        sampled = SampleQuadraticBezier(pts[0], pts[1], pts[2], segs);
                    else if (spec["p0"] != null && spec["p1"] != null && spec["p2"] != null)
                    {
                        XY p0 = PrimitiveBuilder.ParseXY(spec["p0"]);
                        XY p1 = PrimitiveBuilder.ParseXY(spec["p1"]);
                        XY p2 = PrimitiveBuilder.ParseXY(spec["p2"]);
                        if (spec["p3"] != null)
                            sampled = SampleCubicBezier(p0, p1, p2, PrimitiveBuilder.ParseXY(spec["p3"]), segs);
                        else
                            sampled = SampleQuadraticBezier(p0, p1, p2, segs);
                    }
                    if (sampled != null && sampled.Count >= 2)
                        Emit(MakeLwPolyline(sampled, spec.Value<bool?>("closed") ?? false, PrimitiveBuilder.ToDouble(spec["width"], 0.0)));
                    else
                        warnings?.Add($"{type}: укажите 3 или 4 контрольные точки (points или p0..p3).");
                    return true;
                }

                case "parabola":
                case "catenary":
                case "arch":
                {
                    XY p1 = PrimitiveBuilder.ParseXY(spec["p1"] ?? spec["start"] ?? spec["from"]);
                    XY p2 = PrimitiveBuilder.ParseXY(spec["p2"] ?? spec["end"] ?? spec["to"]);
                    double sag = PrimitiveBuilder.ToDouble(spec["sag"] ?? spec["rise"] ?? spec["height"], 0.0);
                    int segs = Math.Max(4, Math.Min(256, spec.Value<int?>("segments") ?? 24));
                    var sampled = (type == "catenary")
                        ? SampleCatenary(p1, p2, sag, segs)
                        : SampleParabola(p1, p2, sag, segs);
                    if (sampled.Count >= 2)
                        Emit(MakeLwPolyline(sampled, false, PrimitiveBuilder.ToDouble(spec["width"], 0.0)));
                    return true;
                }

                case "truss_lattice":
                case "lattice":
                {
                    var topPts = PrimitiveBuilder.ParsePointList(spec["top_points"] ?? spec["top"]);
                    var botPts = PrimitiveBuilder.ParsePointList(spec["bottom_points"] ?? spec["bot_points"] ?? spec["bottom"]);
                    int panels = Math.Max(1, spec.Value<int?>("panels") ?? 8);
                    string style = spec.Value<string>("style") ?? spec.Value<string>("bracing") ?? "warren";
                    bool drawChords = spec.Value<bool?>("draw_chords") ?? true;
                    bool drawVerts = spec.Value<bool?>("draw_verticals") ?? true;
                    var lyr = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "КМ_Стержни");
                    var ents = BuildTrussLattice(topPts, botPts, panels, style, lyr, lyr, drawChords, drawVerts);
                    foreach (var e in ents) Emit(e, lyr.Name);
                    return true;
                }

                case "slope_hachures":
                case "slope_ticks":
                {
                    var topEdge = PrimitiveBuilder.ParsePointList(spec["top_points"] ?? spec["top"]);
                    var botEdge = PrimitiveBuilder.ParsePointList(spec["bottom_points"] ?? spec["bot_points"] ?? spec["bottom"]);
                    double spacing = PrimitiveBuilder.ToDouble(spec["spacing"], 2.5 * effScale);
                    var lyr = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "ГП_Рельеф");
                    var ents = BuildSlopeHachures(topEdge, botEdge, spacing, lyr);
                    foreach (var e in ents) Emit(e, lyr.Name);
                    return true;
                }

                case "station_ticks":
                case "pk_ticks":
                {
                    var cl = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["centerline"]);
                    double step = PrimitiveBuilder.ToDouble(spec["step"], 50000.0);
                    double startM = PrimitiveBuilder.ToDouble(spec["start_m"] ?? spec["start_pk"], 0.0);
                    double upm = PrimitiveBuilder.ToDouble(spec["units_per_meter"], 1000.0);
                    var lyr = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "СПДС_Оси");
                    var ents = BuildStationTicks(doc, cl, step, startM, upm, effScale, lyr);
                    foreach (var e in ents) Emit(e, lyr.Name);
                    return true;
                }

                case "double_line":
                case "wall_path":
                {
                    var pts = PrimitiveBuilder.ParsePointList(spec["points"] ?? spec["vertices"]);
                    double thick = Math.Abs(PrimitiveBuilder.ToDouble(spec["thickness"] ?? spec["width"], 200.0));
                    bool closed = spec.Value<bool?>("closed") ?? false;
                    if (pts.Count < 2 || thick < 1e-5) return true;
                    var leftPts = OffsetPolyline(pts, +thick * 0.5, closed);
                    var rightPts = OffsetPolyline(pts, -thick * 0.5, closed);
                    string hatchMat = spec.Value<string>("hatch");
                    double hsc = spec.Value<double?>("hatch_scale") ?? effScale;
                    if (!closed)
                    {
                        var ring = new List<XY>(leftPts);
                        for (int i = rightPts.Count - 1; i >= 0; i--) ring.Add(rightPts[i]);
                        var pl = MakeLwPolyline(ring, true);
                        Emit(pl);
                        if (!string.IsNullOrWhiteSpace(hatchMat))
                        {
                            var h = PrimitiveBuilder.BuildHatchFromPolyline(pl, hatchMat, hsc);
                            if (h != null) Emit(h, "АР_Штриховка");
                        }
                    }
                    else
                    {
                        Emit(MakeLwPolyline(leftPts, true));
                        Emit(MakeLwPolyline(rightPts, true));
                        if (!string.IsNullOrWhiteSpace(hatchMat))
                        {
                            bool lOut = Math.Abs(PolygonBoolean2D.SignedArea(leftPts)) >= Math.Abs(PolygonBoolean2D.SignedArea(rightPts));
                            var h = PrimitiveBuilder.BuildHatchFromRings(lOut ? leftPts : rightPts, new List<List<XY>> { lOut ? rightPts : leftPts }, hatchMat, hsc);
                            if (h != null) Emit(h, "АР_Штриховка");
                        }
                    }
                    return true;
                }

                case "boolean_union":
                case "boolean_subtract":
                case "boolean_intersect":
                case "boolean_xor":
                {
                    var op = type == "boolean_union" ? PolyBoolOp.Union
                           : type == "boolean_subtract" ? PolyBoolOp.Subtract
                           : type == "boolean_intersect" ? PolyBoolOp.Intersect
                           : PolyBoolOp.Xor;

                    var arcs = new List<(XY center, double radius)>();
                    List<XY> ParseRing(JToken tok)
                    {
                        if (tok is JObject o && o["points"] == null && o["vertices"] == null)
                        {
                            var c = PrimitiveBuilder.ParseXY(o["center"] ?? o["pos"]);
                            double r = o["diameter"] != null ? PrimitiveBuilder.ToDouble(o["diameter"]) / 2 : PrimitiveBuilder.ToDouble(o["radius"] ?? o["r"]);
                            if (r <= 0) { Core.BuildNotes.Missing("у контура нет points и нет center с radius"); return new List<XY>(); }
                            arcs.Add((c, r));
                            var circle = CurveFlattening.Sweep(c, r, 0, 2 * Math.PI, 0);
                            circle.RemoveAt(circle.Count - 1);
                            return circle;
                        }
                        var ringSpec = tok is JObject ro ? (JObject)ro.DeepClone() : new JObject { ["points"] = tok?.DeepClone() };
                        ringSpec["closed"] = true;
                        var pl = PrimitiveBuilder.BuildLwPolyline(ringSpec);
                        var ring = new List<XY>();
                        for (int i = 0; pl != null && i < pl.Vertices.Count; i++)
                        {
                            var v = pl.Vertices[i];
                            XY next = pl.Vertices[(i + 1) % pl.Vertices.Count].Location;
                            if (GeometryMath2D.TryGetBulgeArcParams(v.Location, next, v.Bulge, out var c, out double r, out _, out _)) arcs.Add((c, r));
                            var chain = CurveFlattening.Bulge(v.Location, next, v.Bulge, 0);
                            chain.RemoveAt(chain.Count - 1);
                            ring.AddRange(chain);
                        }
                        if (ring.Count < 3) Core.BuildNotes.Missing("в контуре меньше трёх точек");
                        return ring;
                    }
                    List<List<XY>> ParsePolys(JToken tok)
                    {
                        var res = new List<List<XY>>();
                        bool IsPoint(JToken t) => t is JArray a && a.Count >= 2 && !(a[0] is JContainer);
                        if (tok is JObject || (tok is JArray one && one.Count > 0 && IsPoint(one[0])))
                            res.Add(ParseRing(tok));
                        else if (tok is JArray arr)
                            foreach (var item in arr) res.Add(ParseRing(item));
                        return res.Where(r => r.Count >= 3).ToList();
                    }

                    var setA = ParsePolys(spec["a"] ?? spec["subject"] ?? spec["polygons"]);
                    var setB = ParsePolys(spec["b"] ?? spec["clip"] ?? spec["cutouts"]);
                    if (op == PolyBoolOp.Union && setB.Count == 0 && setA.Count >= 2)
                    {
                        setB = setA.Skip(1).ToList();
                        setA = new List<List<XY>> { setA[0] };
                    }
                    var br = PolygonBoolean2D.Execute(setA, setB, op);
                    string hatchMat = spec.Value<string>("hatch");
                    double hsc = spec.Value<double?>("hatch_scale") ?? effScale;
                    LwPolyline Outline(List<XY> ring) => RestoreArcs(ring, arcs);
                    List<XYZ> Ring(List<XY> ring) => Outline(ring).Vertices.Select(v => new XYZ(v.Location.X, v.Location.Y, v.Bulge)).ToList();
                    foreach (var o in br.Outers) Emit(Outline(o));
                    foreach (var h in br.Holes) Emit(Outline(h));
                    if (br.Outers.Count == 0) warnings?.Add($"{type}: результат пустой, контуры не дают общей фигуры.");
                    if (!string.IsNullOrWhiteSpace(hatchMat))
                    {
                        foreach (var o in br.Outers)
                        {
                            var myHoles = br.Holes.Where(hl => hl.Count > 0 && PolygonBoolean2D.PointInRing(hl[0], o)).ToList();
                            var hh = PrimitiveBuilder.BuildHatchFromRings(Ring(o), myHoles.Select(Ring).ToList(), hatchMat, hsc);
                            if (hh != null) Emit(hh, "АР_Штриховка");
                        }
                    }
                    return true;
                }

                case "linear_array":
                case "grid_array":
                case "polar_array":
                case "mirror_group":
                case "symmetry":
                {
                    var childSpecs = spec["entities"] as JArray;
                    if (childSpecs == null || childSpecs.Count == 0)
                    {
                        warnings?.Add($"{type}: укажите непустой массив entities:[...].");
                        return true;
                    }

                    // Build base entities into a temporary list first (they also get added to targetBlock)
                    var baseEnts = new List<Entity>();
                    foreach (var cs in childSpecs.OfType<JObject>())
                    {
                        var built = PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlock, cs, modelScale, warnings);
                        baseEnts.AddRange(built);
                        created.AddRange(built);
                    }

                    if (type == "linear_array")
                    {
                        int count = Count("count", 2, 5000);
                        double dx = spec["delta"] != null ? PrimitiveBuilder.ParseXY(spec["delta"]).X : PrimitiveBuilder.ToDouble(spec["dx"], 0.0);
                        double dy = spec["delta"] != null ? PrimitiveBuilder.ParseXY(spec["delta"]).Y : PrimitiveBuilder.ToDouble(spec["dy"], 0.0);
                        for (int i = 1; i < count; i++)
                            AddCopies(baseEnts, e => TranslateEntity2D(e, dx * i, dy * i));
                    }
                    else if (type == "grid_array")
                    {
                        int cols = Count(spec["cols"] != null ? "cols" : "columns", 1, 1000);
                        int rows = Count("rows", 1, 1000);
                        double dx = PrimitiveBuilder.ToDouble(spec["dx"] ?? spec["col_spacing"], 0.0);
                        double dy = PrimitiveBuilder.ToDouble(spec["dy"] ?? spec["row_spacing"], 0.0);
                        for (int r = 0; r < rows; r++)
                        {
                            for (int c = 0; c < cols; c++)
                            {
                                if (r == 0 && c == 0) continue;
                                AddCopies(baseEnts, e => TranslateEntity2D(e, c * dx, r * dy));
                            }
                        }
                    }
                    else if (type == "polar_array")
                    {
                        int count = Count("count", 4, 5000);
                        XY center = PrimitiveBuilder.ParseXY(spec["center"]);
                        double totalDeg = PrimitiveBuilder.ToDouble(spec["total_angle_deg"] ?? spec["angle_deg"], 360.0);
                        bool rotItems = spec.Value<bool?>("rotate_items") ?? true;
                        double stepDeg = (Math.Abs(totalDeg - 360.0) < 1e-3) ? (360.0 / count) : (count > 1 ? totalDeg / (count - 1) : 0.0);

                        for (int i = 1; i < count; i++)
                        {
                            double angDeg = stepDeg * i;
                            AddCopies(baseEnts, cl =>
                            {
                                if (rotItems)
                                {
                                    RotateEntity2D(cl, center.X, center.Y, angDeg);
                                }
                                else
                                {
                                    var b = GeometryMath2D.ComputeEntityBounds(cl, Xform2D.Identity);
                                    if (b.IsValid)
                                    {
                                        double ox = b.Center.X - center.X;
                                        double oy = b.Center.Y - center.Y;
                                        double rad = GeometryMath2D.DegToRad(angDeg);
                                        double nx = ox * Math.Cos(rad) - oy * Math.Sin(rad);
                                        double ny = ox * Math.Sin(rad) + oy * Math.Cos(rad);
                                        TranslateEntity2D(cl, nx - ox, ny - oy);
                                    }
                                }
                            });
                        }
                    }
                    else // mirror_group / symmetry
                    {
                        XY p1, p2;
                        if (spec["axis_x"] != null)
                        {
                            double x0 = PrimitiveBuilder.ToDouble(spec["axis_x"]);
                            p1 = new XY(x0, 0);
                            p2 = new XY(x0, 1000);
                        }
                        else if (spec["axis_y"] != null)
                        {
                            double y0 = PrimitiveBuilder.ToDouble(spec["axis_y"]);
                            p1 = new XY(0, y0);
                            p2 = new XY(1000, y0);
                        }
                        else
                        {
                            p1 = PrimitiveBuilder.ParseXY(spec["p1"] ?? spec["axis_start"]);
                            p2 = PrimitiveBuilder.ParseXY(spec["p2"] ?? spec["axis_end"], new XY(p1.X, p1.Y + 1000));
                        }

                        bool keepOrig = spec.Value<bool?>("keep_original") ?? true;
                        foreach (var be in baseEnts)
                        {
                            if (!CanMirrorEntity2D(be))
                            {
                                warnings?.Add($"{type}: объект {be.GetType().Name} не отражается и во второй половине пропущен.");
                                continue;
                            }
                            if (keepOrig)
                                AddCopies(new List<Entity> { be }, e => MirrorEntity2D(e, p1, p2));
                            else
                            {
                                MirrorEntity2D(be, p1, p2);
                            }
                        }
                    }
                    return true;
                }

                default:
                    return false;
            }
        }
    }
}
