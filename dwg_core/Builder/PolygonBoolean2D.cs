using System;
using System.Collections.Generic;
using System.Linq;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Builder
{
    internal enum PolyBoolOp
    {
        Union,
        Subtract,
        Intersect,
        Xor
    }

    internal sealed class PolyBoolResult
    {
        public List<List<XY>> Outers = new List<List<XY>>();
        public List<List<XY>> Holes = new List<List<XY>>();
        public double TotalArea;
    }

    /// <summary>
    /// Exact 2D Constructive Solid Geometry (Boolean) engine & parametric profile polygon library.
    /// Uses a Planar Arrangement (exact segment-segment intersection, collinear overlap splitting,
    /// half-edge minimal face extraction, winding-number classification, and internal edge cancellation),
    /// handling collinear touching edges, T-junctions, concave shapes, and multiple holes/islands robustly.
    /// Zero external dependencies (.NET Framework 4.8).
    /// </summary>
    internal static class PolygonBoolean2D
    {
        private const double SnapEps = 1e-5;
        private const double AreaEps = 1e-4;

        // ===================== CORE POLYGON MATH =====================

        public static double SignedArea(IList<XY> ring)
        {
            if (ring == null || ring.Count < 3) return 0.0;
            double sum = 0.0;
            for (int i = 0; i < ring.Count; i++)
            {
                XY a = ring[i];
                XY b = ring[(i + 1) % ring.Count];
                sum += a.X * b.Y - b.X * a.Y;
            }
            return sum * 0.5;
        }

        public static XY Centroid(IList<XY> ring)
        {
            if (ring == null || ring.Count == 0) return new XY(0, 0);
            if (ring.Count < 3)
            {
                double sx = 0, sy = 0;
                foreach (var p in ring) { sx += p.X; sy += p.Y; }
                return new XY(sx / ring.Count, sy / ring.Count);
            }
            double a2 = 0.0, cx = 0.0, cy = 0.0;
            for (int i = 0; i < ring.Count; i++)
            {
                XY p0 = ring[i];
                XY p1 = ring[(i + 1) % ring.Count];
                double cross = p0.X * p1.Y - p1.X * p0.Y;
                a2 += cross;
                cx += (p0.X + p1.X) * cross;
                cy += (p0.Y + p1.Y) * cross;
            }
            if (Math.Abs(a2) < 1e-9)
                return new XY(ring.Average(p => p.X), ring.Average(p => p.Y));
            return new XY(cx / (3.0 * a2), cy / (3.0 * a2));
        }

        /// <summary>
        /// Exact even-odd / non-zero ray-cast point-in-polygon test.
        /// Works cleanly for arbitrary simple polygons (positive or negative winding).
        /// </summary>
        public static bool PointInRing(XY pt, IList<XY> ring)
        {
            if (ring == null || ring.Count < 3) return false;
            bool inside = false;
            int n = ring.Count;
            for (int i = 0, j = n - 1; i < n; j = i++)
            {
                double xi = ring[i].X, yi = ring[i].Y;
                double xj = ring[j].X, yj = ring[j].Y;
                bool intersect = ((yi > pt.Y) != (yj > pt.Y)) &&
                                 (pt.X < (xj - xi) * (pt.Y - yi) / (yj - yi) + xi);
                if (intersect) inside = !inside;
            }
            return inside;
        }

        /// <summary>
        /// Point-in-multipolygon using odd-even parity across all rings of the set
        /// (handles both disjoint shapes and outer-with-holes naturally!).
        /// </summary>
        public static bool PointInPolySet(XY pt, IList<List<XY>> rings)
        {
            if (rings == null || rings.Count == 0) return false;
            bool inside = false;
            foreach (var r in rings)
            {
                if (PointInRing(pt, r)) inside = !inside;
            }
            return inside;
        }

        public static bool SegmentIntersection(
            XY a1, XY a2, XY b1, XY b2,
            out XY pt, out double tA, out double tB)
        {
            pt = default(XY);
            tA = tB = 0.0;
            double rx = a2.X - a1.X, ry = a2.Y - a1.Y;
            double sx = b2.X - b1.X, sy = b2.Y - b1.Y;
            double denom = rx * sy - ry * sx;
            if (Math.Abs(denom) < 1e-10) return false;

            double qpx = b1.X - a1.X, qpy = b1.Y - a1.Y;
            tA = (qpx * sy - qpy * sx) / denom;
            tB = (qpx * ry - qpy * rx) / denom;
            if (tA >= -1e-7 && tA <= 1.0 + 1e-7 && tB >= -1e-7 && tB <= 1.0 + 1e-7)
            {
                tA = Math.Max(0.0, Math.Min(1.0, tA));
                tB = Math.Max(0.0, Math.Min(1.0, tB));
                pt = new XY(a1.X + tA * rx, a1.Y + tA * ry);
                return true;
            }
            return false;
        }

        public static bool LineLineIntersection(XY a1, XY a2, XY b1, XY b2, out XY pt)
        {
            pt = default(XY);
            double rx = a2.X - a1.X, ry = a2.Y - a1.Y;
            double sx = b2.X - b1.X, sy = b2.Y - b1.Y;
            double denom = rx * sy - ry * sx;
            if (Math.Abs(denom) < 1e-10) return false;
            double t = ((b1.X - a1.X) * sy - (b1.Y - a1.Y) * sx) / denom;
            pt = new XY(a1.X + t * rx, a1.Y + t * ry);
            return true;
        }

        // ===================== PLANAR ARRANGEMENT BOOLEAN ENGINE =====================

        private struct Seg2D
        {
            public XY A;
            public XY B;
        }

        private sealed class HalfEdge
        {
            public int Id;
            public int From;
            public int To;
            public int Twin;
            public double Angle;
            public int FaceId = -1;
        }

        /// <summary>
        /// Computes exact 2D Boolean operation (Union / Subtract / Intersect / Xor) on two sets of closed polygons.
        /// </summary>
        public static PolyBoolResult Execute(
            IList<List<XY>> rawSetA,
            IList<List<XY>> rawSetB,
            PolyBoolOp op)
        {
            var result = new PolyBoolResult();
            var setA = NormalizePolySet(rawSetA);
            var setB = NormalizePolySet(rawSetB);

            // Fast trivial exits
            if (setA.Count == 0 && setB.Count == 0) return result;
            if (op == PolyBoolOp.Intersect && (setA.Count == 0 || setB.Count == 0)) return result;
            if (op == PolyBoolOp.Subtract && setA.Count == 0) return result;
            if (op == PolyBoolOp.Subtract && setB.Count == 0)
            {
                BuildSimpleResult(setA, result);
                return result;
            }
            if (op == PolyBoolOp.Union && setB.Count == 0 && setA.Count == 1)
            {
                BuildSimpleResult(setA, result);
                return result;
            }

            // 1. Collect all segments from A and B
            var segs = new List<Seg2D>(128);
            AddRingSegments(setA, segs);
            AddRingSegments(setB, segs);
            if (segs.Count < 3) return result;

            // 2. Find all split parameters t in (0, 1) on every segment (intersections + collinear overlaps + T-junctions)
            var splits = new List<double>[segs.Count];
            for (int i = 0; i < segs.Count; i++)
                splits[i] = new List<double> { 0.0, 1.0 };

            for (int i = 0; i < segs.Count; i++)
            {
                var sa = segs[i];
                double aMinX = Math.Min(sa.A.X, sa.B.X) - SnapEps;
                double aMaxX = Math.Max(sa.A.X, sa.B.X) + SnapEps;
                double aMinY = Math.Min(sa.A.Y, sa.B.Y) - SnapEps;
                double aMaxY = Math.Max(sa.A.Y, sa.B.Y) + SnapEps;

                for (int j = i + 1; j < segs.Count; j++)
                {
                    var sb = segs[j];
                    if (Math.Max(sb.A.X, sb.B.X) < aMinX || Math.Min(sb.A.X, sb.B.X) > aMaxX ||
                        Math.Max(sb.A.Y, sb.B.Y) < aMinY || Math.Min(sb.A.Y, sb.B.Y) > aMaxY)
                        continue;

                    double rx = sa.B.X - sa.A.X, ry = sa.B.Y - sa.A.Y;
                    double sx = sb.B.X - sb.A.X, sy = sb.B.Y - sb.A.Y;
                    double denom = rx * sy - ry * sx;
                    double lenA = Math.Sqrt(rx * rx + ry * ry);
                    double lenB = Math.Sqrt(sx * sx + sy * sy);
                    if (lenA < 1e-9 || lenB < 1e-9) continue;

                    if (Math.Abs(denom) <= 1e-7 * lenA * lenB)
                    {
                        // Parallel / collinear: check if points lie on opposite line and split at projected endpoints
                        double cross1 = Math.Abs((sb.A.X - sa.A.X) * ry - (sb.A.Y - sa.A.Y) * rx) / lenA;
                        if (cross1 <= SnapEps * 4.0)
                        {
                            TryAddProjectedParam(sa.A, sa.B, sb.A, splits[i]);
                            TryAddProjectedParam(sa.A, sa.B, sb.B, splits[i]);
                            TryAddProjectedParam(sb.A, sb.B, sa.A, splits[j]);
                            TryAddProjectedParam(sb.A, sb.B, sa.B, splits[j]);
                        }
                    }
                    else
                    {
                        double qpx = sb.A.X - sa.A.X, qpy = sb.A.Y - sa.A.Y;
                        double tA = (qpx * sy - qpy * sx) / denom;
                        double tB = (qpx * ry - qpy * rx) / denom;
                        double tolA = SnapEps / lenA;
                        double tolB = SnapEps / lenB;
                        if (tA >= -tolA && tA <= 1.0 + tolA && tB >= -tolB && tB <= 1.0 + tolB)
                        {
                            double cA = Math.Max(0.0, Math.Min(1.0, tA));
                            double cB = Math.Max(0.0, Math.Min(1.0, tB));
                            if (cA > tolA && cA < 1.0 - tolA) splits[i].Add(cA);
                            if (cB > tolB && cB < 1.0 - tolB) splits[j].Add(cB);
                        }
                    }
                }
            }

            // 3. Snap unique vertices & deduplicate atomic undirected edges
            var verts = new List<XY>(256);
            var vertBuckets = new Dictionary<long, List<int>>(256);
            double gridCell = 1e-3; // 0.001 mm bucket for fast spatial snap lookup

            int GetOrAddVertex(XY p)
            {
                long gx = (long)Math.Round(p.X / gridCell);
                long gy = (long)Math.Round(p.Y / gridCell);
                for (long dx = -1; dx <= 1; dx++)
                {
                    for (long dy = -1; dy <= 1; dy++)
                    {
                        long key = ((gx + dx) << 32) ^ (uint)(gy + dy);
                        List<int> bucket;
                        if (vertBuckets.TryGetValue(key, out bucket))
                        {
                            foreach (int vi in bucket)
                            {
                                if (GeometryMath2D.Distance(verts[vi], p) <= SnapEps * 5.0)
                                    return vi;
                            }
                        }
                    }
                }
                int id = verts.Count;
                verts.Add(p);
                long homeKey = (gx << 32) ^ (uint)gy;
                List<int> home;
                if (!vertBuckets.TryGetValue(homeKey, out home))
                {
                    home = new List<int>(4);
                    vertBuckets[homeKey] = home;
                }
                home.Add(id);
                return id;
            }

            var uniqueUndirected = new HashSet<long>();
            var halfEdges = new List<HalfEdge>(512);
            var adj = new List<List<int>>(256);

            void EnsureAdj(int vid)
            {
                while (adj.Count <= vid) adj.Add(new List<int>(4));
            }

            for (int i = 0; i < segs.Count; i++)
            {
                var ts = splits[i];
                ts.Sort();
                var sa = segs[i];
                for (int k = 0; k < ts.Count - 1; k++)
                {
                    if (ts[k + 1] - ts[k] < 1e-8) continue;
                    XY p1 = new XY(sa.A.X + (sa.B.X - sa.A.X) * ts[k], sa.A.Y + (sa.B.Y - sa.A.Y) * ts[k]);
                    XY p2 = new XY(sa.A.X + (sa.B.X - sa.A.X) * ts[k + 1], sa.A.Y + (sa.B.Y - sa.A.Y) * ts[k + 1]);
                    if (GeometryMath2D.Distance(p1, p2) <= SnapEps * 5.0) continue;

                    int u = GetOrAddVertex(p1);
                    int v = GetOrAddVertex(p2);
                    if (u == v) continue;

                    int lo = Math.Min(u, v), hi = Math.Max(u, v);
                    long eKey = ((long)lo << 32) | (uint)hi;
                    if (!uniqueUndirected.Add(eKey)) continue;

                    EnsureAdj(Math.Max(u, v));
                    int id1 = halfEdges.Count;
                    int id2 = id1 + 1;
                    XY vu = verts[u], vv = verts[v];
                    halfEdges.Add(new HalfEdge { Id = id1, From = u, To = v, Twin = id2, Angle = Math.Atan2(vv.Y - vu.Y, vv.X - vu.X) });
                    halfEdges.Add(new HalfEdge { Id = id2, From = v, To = u, Twin = id1, Angle = Math.Atan2(vu.Y - vv.Y, vu.X - vv.X) });
                    adj[u].Add(id1);
                    adj[v].Add(id2);
                }
            }

            if (halfEdges.Count < 6) return result;

            // 4. Sort outgoing half-edges around every vertex by CCW angle
            for (int v = 0; v < adj.Count; v++)
            {
                adj[v].Sort((a, b) => halfEdges[a].Angle.CompareTo(halfEdges[b].Angle));
            }

            // Build next-edge pointer for minimal-cycle left-hand face traversal:
            // Arriving at vertex v via e (whose twin leaves v), turning maximally RIGHT around v
            // keeps the minimal interior face on the LEFT of e!
            var nextEdge = new int[halfEdges.Count];
            for (int i = 0; i < halfEdges.Count; i++)
            {
                var e = halfEdges[i];
                var outs = adj[e.To];
                int twinIdx = outs.IndexOf(e.Twin);
                int nextIdx = (twinIdx - 1 + outs.Count) % outs.Count;
                nextEdge[i] = outs[nextIdx];
            }

            // 5. Trace EVERY arrangement face (BOTH bounded CCW faces AND unbounded CW outer cycles of nested components!)
            // Classify each face by probing strictly to the LEFT of its longest edge at < half the distance to any
            // other arrangement segment — mathematically guaranteed to land inside the exact adjacent face,
            // handling disconnected holes-inside-plates and islands-inside-holes cleanly!
            var faceKept = new List<bool>();
            for (int i = 0; i < halfEdges.Count; i++)
            {
                if (halfEdges[i].FaceId >= 0) continue;
                int fId = faceKept.Count;
                var cycle = new List<int>();
                int cur = i;
                int guard = 0;
                while (cur >= 0 && halfEdges[cur].FaceId < 0 && guard++ <= halfEdges.Count)
                {
                    halfEdges[cur].FaceId = fId;
                    cycle.Add(cur);
                    cur = nextEdge[cur];
                    if (cur == i) break;
                }

                bool keep = false;
                if (cycle.Count >= 3)
                {
                    XY sample = PickSafePointLeftOfCycle(cycle, verts, halfEdges, segs);
                    bool inA = PointInPolySet(sample, setA);
                    bool inB = PointInPolySet(sample, setB);
                    switch (op)
                    {
                        case PolyBoolOp.Union: keep = inA || inB; break;
                        case PolyBoolOp.Subtract: keep = inA && !inB; break;
                        case PolyBoolOp.Intersect: keep = inA && inB; break;
                        case PolyBoolOp.Xor: keep = inA ^ inB; break;
                    }
                }
                faceKept.Add(keep);
            }

            // 6. Keep only boundary half-edges where Left face is KEPT and Right (twin) face is NOT KEPT!
            // That cancels every shared interior wall automatically and preserves outer (CCW) & hole (CW) orientation!
            var boundaryAdj = new Dictionary<int, List<int>>();
            var activeEdges = new HashSet<int>();
            for (int i = 0; i < halfEdges.Count; i++)
            {
                var e = halfEdges[i];
                bool leftKept = e.FaceId >= 0 && e.FaceId < faceKept.Count && faceKept[e.FaceId];
                var twin = halfEdges[e.Twin];
                bool rightKept = twin.FaceId >= 0 && twin.FaceId < faceKept.Count && faceKept[twin.FaceId];
                if (leftKept && !rightKept)
                {
                    activeEdges.Add(i);
                    List<int> list;
                    if (!boundaryAdj.TryGetValue(e.From, out list))
                    {
                        list = new List<int>(2);
                        boundaryAdj[e.From] = list;
                    }
                    list.Add(i);
                }
            }

            // 7. Trace closed boundary rings from active half-edges (handles pinch vertices cleanly!)
            var used = new HashSet<int>();
            foreach (int startEdge in activeEdges)
            {
                if (used.Contains(startEdge)) continue;
                var rawRing = new List<XY>();
                int cur = startEdge;
                int guard = 0;
                while (!used.Contains(cur) && guard++ <= activeEdges.Count)
                {
                    used.Add(cur);
                    var he = halfEdges[cur];
                    rawRing.Add(verts[he.From]);

                    List<int> cands;
                    if (!boundaryAdj.TryGetValue(he.To, out cands)) break;
                    var unusedCands = cands.Where(c => !used.Contains(c)).ToList();
                    if (unusedCands.Count == 0) break;
                    if (unusedCands.Count == 1)
                    {
                        cur = unusedCands[0];
                    }
                    else
                    {
                        // At a pinch vertex with >1 outgoing boundary edge, pick the sharpest right-hand turn
                        // (consistent with minimal kept-region boundary tracing)
                        double inRevAngle = halfEdges[he.Twin].Angle;
                        int best = unusedCands[0];
                        double bestDelta = double.MaxValue;
                        foreach (int c in unusedCands)
                        {
                            double delta = NormalizeAnglePos(inRevAngle - halfEdges[c].Angle);
                            if (delta > 1e-9 && delta < bestDelta)
                            {
                                bestDelta = delta;
                                best = c;
                            }
                        }
                        cur = best;
                    }
                }

                var cleanRing = SimplifyCollinearVertices(rawRing);
                if (cleanRing.Count < 3) continue;
                double area = SignedArea(cleanRing);
                if (Math.Abs(area) < AreaEps) continue;
                if (area > 0)
                {
                    result.Outers.Add(cleanRing);
                    result.TotalArea += area;
                }
                else
                {
                    result.Holes.Add(cleanRing);
                    result.TotalArea += area; // subtracts hole area!
                }
            }

            result.TotalArea = Math.Max(0.0, result.TotalArea);
            return result;
        }

        /// <summary>
        /// Clips a 2D line segment [a, b] against a closed polygon (or multipolygon), returning sub-segments
        /// strictly inside (keepInside=true) or strictly outside (keepInside=false).
        /// </summary>
        public static List<Tuple<XY, XY>> ClipSegmentToPolygons(
            XY a, XY b,
            IList<List<XY>> clipPolys,
            bool keepInside = true)
        {
            var res = new List<Tuple<XY, XY>>();
            if (GeometryMath2D.Distance(a, b) < 1e-7) return res;
            var polys = NormalizePolySet(clipPolys);
            if (polys.Count == 0)
            {
                if (!keepInside) res.Add(Tuple.Create(a, b));
                return res;
            }

            var ts = new List<double> { 0.0, 1.0 };
            foreach (var ring in polys)
            {
                int n = ring.Count;
                for (int i = 0; i < n; i++)
                {
                    XY p1 = ring[i], p2 = ring[(i + 1) % n];
                    XY hit; double tA, tB;
                    if (SegmentIntersection(a, b, p1, p2, out hit, out tA, out tB))
                    {
                        if (tA > 1e-6 && tA < 1.0 - 1e-6) ts.Add(tA);
                    }
                }
            }
            ts.Sort();

            for (int i = 0; i < ts.Count - 1; i++)
            {
                double t0 = ts[i], t1 = ts[i + 1];
                if (t1 - t0 < 1e-6) continue;
                double tm = (t0 + t1) * 0.5;
                XY mid = new XY(a.X + (b.X - a.X) * tm, a.Y + (b.Y - a.Y) * tm);
                bool inside = PointInPolySet(mid, polys);
                if (inside == keepInside)
                {
                    XY s0 = new XY(a.X + (b.X - a.X) * t0, a.Y + (b.Y - a.Y) * t0);
                    XY s1 = new XY(a.X + (b.X - a.X) * t1, a.Y + (b.Y - a.Y) * t1);
                    res.Add(Tuple.Create(s0, s1));
                }
            }
            return res;
        }

        // ===================== PARAMETRIC SHAPE & GOST PROFILE POLYGONS =====================

        public static List<XY> RectPoly(double x, double y, double w, double h, double filletR = 0.0)
        {
            var pts = new List<XY> { new XY(x, y), new XY(x + w, y), new XY(x + w, y + h), new XY(x, y + h) };
            if (filletR > 1e-4)
            {
                var pl = ProceduralGeometry.BuildFilletedPolyline(pts, filletR, true);
                return ProceduralGeometry.SampleLwPolyline(pl, 8.0);
            }
            return pts;
        }

        public static List<XY> CirclePoly(double cx, double cy, double r, int segments = 36)
        {
            int n = Math.Max(8, Math.Min(180, segments));
            var pts = new List<XY>(n);
            for (int i = 0; i < n; i++)
            {
                double ang = 2.0 * Math.PI * i / n;
                pts.Add(new XY(cx + r * Math.Cos(ang), cy + r * Math.Sin(ang)));
            }
            return pts;
        }

        public static List<XY> EllipsePoly(double cx, double cy, double rx, double ry, double rotDeg = 0.0, int segments = 36)
        {
            int n = Math.Max(8, Math.Min(180, segments));
            double rr = GeometryMath2D.DegToRad(rotDeg);
            double c = Math.Cos(rr), s = Math.Sin(rr);
            var pts = new List<XY>(n);
            for (int i = 0; i < n; i++)
            {
                double ang = 2.0 * Math.PI * i / n;
                double lx = rx * Math.Cos(ang);
                double ly = ry * Math.Sin(ang);
                pts.Add(new XY(cx + lx * c - ly * s, cy + lx * s + ly * c));
            }
            return pts;
        }

        /// <summary>
        /// Elongated bolt slot / stadium / capsule polygon between (x1,y1) and (x2,y2) of total width 'width'.
        /// </summary>
        public static List<XY> SlotPoly(double x1, double y1, double x2, double y2, double width, int arcSegs = 12)
        {
            double r = Math.Abs(width) * 0.5;
            double dx = x2 - x1, dy = y2 - y1;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len < 1e-6) return CirclePoly(x1, y1, r, arcSegs * 2);

            double baseAng = Math.Atan2(dy, dx);
            int halfN = Math.Max(4, Math.Min(64, arcSegs));
            var pts = new List<XY>(halfN * 2 + 2);

            // Semicircle around end 2: baseAng - PI/2 -> baseAng + PI/2
            for (int i = 0; i <= halfN; i++)
            {
                double a = baseAng - Math.PI * 0.5 + Math.PI * ((double)i / halfN);
                pts.Add(new XY(x2 + r * Math.Cos(a), y2 + r * Math.Sin(a)));
            }
            // Semicircle around end 1: baseAng + PI/2 -> baseAng + 3*PI/2
            for (int i = 0; i <= halfN; i++)
            {
                double a = baseAng + Math.PI * 0.5 + Math.PI * ((double)i / halfN);
                pts.Add(new XY(x1 + r * Math.Cos(a), y1 + r * Math.Sin(a)));
            }
            return ProceduralGeometry.CleanPolylinePoints(pts, true, 1e-5);
        }

        /// <summary>
        /// Standard Russian GOST rolled steel cross-section polygons centered at (cx, cy):
        /// "I" (двутавр), "U" (швеллер), "L" (уголок), "T" (тавр), "box" (профильная труба — returns outer).
        /// </summary>
        public static List<XY> SteelProfilePoly(string kind, double cx, double cy, double h, double w, double tw, double tf)
        {
            string k = (kind ?? "I").Trim().ToUpperInvariant();
            double hh = Math.Max(1.0, h * 0.5);
            double hw = Math.Max(1.0, w * 0.5);
            double htw = Math.Max(0.5, Math.Min(hw * 0.8, tw * 0.5));
            double tfl = Math.Max(0.5, Math.Min(hh * 0.8, tf));

            if (k == "I" || k == "H" || k == "IBEAM" || k == "ДВУТАВР")
            {
                return new List<XY>
                {
                    new XY(cx - hw, cy - hh),
                    new XY(cx + hw, cy - hh),
                    new XY(cx + hw, cy - hh + tfl),
                    new XY(cx + htw, cy - hh + tfl),
                    new XY(cx + htw, cy + hh - tfl),
                    new XY(cx + hw, cy + hh - tfl),
                    new XY(cx + hw, cy + hh),
                    new XY(cx - hw, cy + hh),
                    new XY(cx - hw, cy + hh - tfl),
                    new XY(cx - htw, cy + hh - tfl),
                    new XY(cx - htw, cy - hh + tfl),
                    new XY(cx - hw, cy - hh + tfl)
                };
            }
            if (k == "U" || k == "C" || k == "CHANNEL" || k == "ШВЕЛЛЕР")
            {
                double tWeb = Math.Max(0.5, Math.Min(w * 0.6, tw));
                return new List<XY>
                {
                    new XY(cx - hw, cy - hh),
                    new XY(cx + hw, cy - hh),
                    new XY(cx + hw, cy - hh + tfl),
                    new XY(cx - hw + tWeb, cy - hh + tfl),
                    new XY(cx - hw + tWeb, cy + hh - tfl),
                    new XY(cx + hw, cy + hh - tfl),
                    new XY(cx + hw, cy + hh),
                    new XY(cx - hw, cy + hh)
                };
            }
            if (k == "L" || k == "ANGLE" || k == "УГОЛОК")
            {
                double t = Math.Max(0.5, Math.Min(Math.Min(w, h) * 0.6, tw));
                return new List<XY>
                {
                    new XY(cx - hw, cy - hh),
                    new XY(cx + hw, cy - hh),
                    new XY(cx + hw, cy - hh + t),
                    new XY(cx - hw + t, cy - hh + t),
                    new XY(cx - hw + t, cy + hh),
                    new XY(cx - hw, cy + hh)
                };
            }
            if (k == "T" || k == "TEE" || k == "ТАВР")
            {
                return new List<XY>
                {
                    new XY(cx - htw, cy - hh),
                    new XY(cx + htw, cy - hh),
                    new XY(cx + htw, cy + hh - tfl),
                    new XY(cx + hw, cy + hh - tfl),
                    new XY(cx + hw, cy + hh),
                    new XY(cx - hw, cy + hh),
                    new XY(cx - hw, cy + hh - tfl),
                    new XY(cx - htw, cy + hh - tfl)
                };
            }
            return RectPoly(cx - hw, cy - hh, w, h);
        }

        // ===================== INTERNAL HELPERS =====================

        internal static bool IsUsableRing(IList<XY> ring)
        {
            double area = Math.Abs(SignedArea(ring));
            return area > AreaEps && !double.IsInfinity(area);
        }

        private static List<List<XY>> NormalizePolySet(IList<List<XY>> raw)
        {
            var res = new List<List<XY>>();
            if (raw == null) return res;
            foreach (var r in raw)
            {
                var clean = ProceduralGeometry.CleanPolylinePoints(r, true, 1e-5);
                if (IsUsableRing(clean))
                    res.Add(clean);
            }
            return res;
        }

        private static void BuildSimpleResult(List<List<XY>> rings, PolyBoolResult res)
        {
            foreach (var r in rings)
            {
                var clean = SimplifyCollinearVertices(r);
                double a = SignedArea(clean);
                if (a > AreaEps) { res.Outers.Add(clean); res.TotalArea += a; }
                else if (a < -AreaEps) { res.Holes.Add(clean); res.TotalArea += a; }
            }
            res.TotalArea = Math.Max(0.0, res.TotalArea);
        }

        private static void AddRingSegments(List<List<XY>> rings, List<Seg2D> segs)
        {
            foreach (var r in rings)
            {
                for (int i = 0; i < r.Count; i++)
                {
                    XY a = r[i], b = r[(i + 1) % r.Count];
                    if (GeometryMath2D.Distance(a, b) > SnapEps * 2.0)
                        segs.Add(new Seg2D { A = a, B = b });
                }
            }
        }

        private static void TryAddProjectedParam(XY a, XY b, XY pt, List<double> splits)
        {
            double dx = b.X - a.X, dy = b.Y - a.Y;
            double len2 = dx * dx + dy * dy;
            if (len2 < 1e-12) return;
            double t = ((pt.X - a.X) * dx + (pt.Y - a.Y) * dy) / len2;
            double tol = SnapEps / Math.Sqrt(len2);
            if (t > tol && t < 1.0 - tol)
                splits.Add(t);
        }

        private static double NormalizeAnglePos(double a)
        {
            double r = a % (2.0 * Math.PI);
            if (r <= 0) r += 2.0 * Math.PI;
            return r;
        }

        /// <summary>
        /// Picks a point strictly inside the face immediately to the LEFT of the longest half-edge of 'cycle'.
        /// Ray-casts along the left normal against all arrangement segments so the probe step is strictly less
        /// than half the clearance to the nearest obstacle — works identically for bounded CCW faces AND
        /// outer CW cycles of holes/islands!
        /// </summary>
        private static XY PickSafePointLeftOfCycle(
            List<int> cycle,
            List<XY> verts,
            List<HalfEdge> halfEdges,
            List<Seg2D> allSegs)
        {
            int bestHe = cycle[0];
            double bestLen = -1.0;
            foreach (int heId in cycle)
            {
                var he = halfEdges[heId];
                double d = GeometryMath2D.Distance(verts[he.From], verts[he.To]);
                if (d > bestLen) { bestLen = d; bestHe = heId; }
            }

            var e = halfEdges[bestHe];
            XY a = verts[e.From];
            XY b = verts[e.To];
            double len = Math.Max(1e-9, bestLen);
            XY mid = new XY((a.X + b.X) * 0.5, (a.Y + b.Y) * 0.5);
            double nx = -(b.Y - a.Y) / len;
            double ny = (b.X - a.X) / len;

            // Find minimum positive ray hit distance from mid along (nx, ny) to any segment in allSegs
            double minHit = double.MaxValue;
            foreach (var seg in allSegs)
            {
                double sx = seg.B.X - seg.A.X;
                double sy = seg.B.Y - seg.A.Y;
                double denom = nx * sy - ny * sx;
                if (Math.Abs(denom) < 1e-10) continue;
                double qpx = seg.A.X - mid.X;
                double qpy = seg.A.Y - mid.Y;
                double tRay = (qpx * sy - qpy * sx) / denom;
                double tSeg = (qpx * ny - qpy * nx) / denom;
                if (tRay > SnapEps * 4.0 && tSeg >= -1e-6 && tSeg <= 1.0 + 1e-6)
                {
                    if (tRay < minHit) minHit = tRay;
                }
            }

            double step = (minHit < double.MaxValue)
                ? Math.Min(len * 0.1, minHit * 0.45)
                : Math.Max(1e-2, Math.Min(10.0, len * 0.1));
            if (step < 1e-6) step = 1e-6;
            return new XY(mid.X + nx * step, mid.Y + ny * step);
        }

        private static List<XY> SimplifyCollinearVertices(IList<XY> ring)
        {
            var pts = ProceduralGeometry.CleanPolylinePoints(ring, true, 1e-5);
            bool changed = true;
            while (changed && pts.Count >= 3)
            {
                changed = false;
                var next = new List<XY>(pts.Count);
                int n = pts.Count;
                for (int i = 0; i < n; i++)
                {
                    XY prev = pts[(i - 1 + n) % n];
                    XY curr = pts[i];
                    XY nxt = pts[(i + 1) % n];
                    double dx1 = curr.X - prev.X, dy1 = curr.Y - prev.Y;
                    double dx2 = nxt.X - curr.X, dy2 = nxt.Y - curr.Y;
                    double l1 = Math.Sqrt(dx1 * dx1 + dy1 * dy1);
                    double l2 = Math.Sqrt(dx2 * dx2 + dy2 * dy2);
                    if (l1 < 1e-6 || l2 < 1e-6) { changed = true; continue; }
                    double cross = Math.Abs(dx1 * dy2 - dy1 * dx2) / (l1 * l2);
                    double dot = (dx1 * dx2 + dy1 * dy2) / (l1 * l2);
                    if (cross < 1e-5 && dot > 0.999)
                    {
                        changed = true; // redundant collinear vertex
                        continue;
                    }
                    next.Add(curr);
                }
                pts = next;
            }
            return pts;
        }
    }
}
