using System;
using System.Collections.Generic;
using System.Threading;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Spatial
{
    internal static partial class EntitySnaps
    {
        internal readonly struct CurveSource
        {
            internal readonly SpatialItem Item;
            internal readonly int Segment;
            internal readonly VisibleCurve2D Piece;

            internal CurveSource(SpatialItem item, int segment, VisibleCurve2D piece)
            {
                Item = item;
                Segment = segment;
                Piece = piece;
            }
        }

        internal sealed class IntersectionResult
        {
            internal readonly List<(XY Point, double Distance, CurveSource A, CurveSource B, bool Tangent)> Points =
                new List<(XY, double, CurveSource, CurveSource, bool)>();
            internal readonly List<(CurveSource A, CurveSource B)> Overlaps = new List<(CurveSource, CurveSource)>();
            internal int TestedPairs;
            internal int Unsupported;
            internal bool Truncated;
            internal bool Complete => !Truncated && Unsupported == 0;
        }

        private readonly struct PolylineTopology
        {
            private readonly PolylinePath2D path;
            private readonly int[] run;
            private readonly int count;
            private readonly int segments;

            internal PolylineTopology(Entity entity)
            {
                if (!(entity is LwPolyline || entity is Polyline2D))
                {
                    path = default;
                    run = null;
                    count = 0;
                    segments = 0;
                    return;
                }
                path = new PolylinePath2D(entity);
                count = path.Count;
                segments = path.Segments;
                if (segments < 2)
                {
                    run = null;
                    return;
                }
                run = new int[count];
                var prev = path.Point(0);
                int id = 0;
                for (int i = 1; i < count; i++)
                {
                    var cur = path.Point(i);
                    if (cur.X != prev.X || cur.Y != prev.Y)
                    {
                        id++;
                        prev = cur;
                    }
                    run[i] = id;
                }
                if (path.IsClosed && id > 0)
                {
                    var first = path.Point(0);
                    for (int i = count - 1; i >= 1; i--)
                    {
                        var cur = path.Point(i);
                        if (cur.X != first.X || cur.Y != first.Y) break;
                        run[i] = 0;
                    }
                }
            }

            internal bool IsZeroLength(int segment) =>
                segments > 0 && run[segment] == run[(segment + 1) % count];

            internal int SharedVertices(int segA, int segB, Xform2D xf, out XY v1, out XY v2)
            {
                v1 = default;
                v2 = default;
                if (segments < 2) return 0;
                int n = 0;
                if (run[(segA + 1) % count] == run[segB])
                {
                    v1 = xf.Apply(path.Point(segB));
                    n = 1;
                }
                if (run[(segB + 1) % count] == run[segA])
                {
                    var p = xf.Apply(path.Point(segA));
                    if (n == 0)
                    {
                        v1 = p;
                        n = 1;
                    }
                    else if (p.X != v1.X || p.Y != v1.Y)
                    {
                        v2 = p;
                        n = 2;
                    }
                }
                return n;
            }
        }

        private static bool IsSharedVertex(XY point, XY vertex)
        {
            double scale = Math.Max(1.0, Math.Max(Math.Abs(vertex.X), Math.Abs(vertex.Y)));
            double tol = Math.Max(1e-9, 512 * 2.2204460492503131e-16 * scale);
            return GeometryMath2D.Distance(point, vertex) <= tol;
        }

        // Index and query must refer to a single space. Keep distinct source pairs even at identical coordinates.
        internal static IntersectionResult Intersections(RTree2D<SpatialItem> index, XY center, double radius,
            int maxPairs = 20000, int maxPieces = 20000, CancellationToken cancellation = default)
        {
            if (index == null) throw new ArgumentNullException(nameof(index));
            if (!(radius >= 0) || double.IsInfinity(radius) || double.IsNaN(center.X) || double.IsInfinity(center.X) ||
                double.IsNaN(center.Y) || double.IsInfinity(center.Y) || maxPairs < 1 || maxPieces < 1)
                throw new ArgumentException("Некорректная область или лимит поиска пересечений.");
            cancellation.ThrowIfCancellationRequested();
            var result = new IntersectionResult();
            var previous = new RTree2D<CurveSource>();
            int remaining = maxPieces;
            foreach (var hit in index.QueryRadius(center.X, center.Y, radius))
            {
                cancellation.ThrowIfCancellationRequested();
                var item = hit.Value;
                if (item.SampledClip) { result.Unsupported++; continue; }
                if (item.VisiblePieces == null && (item.Entity is LwPolyline || item.Entity is Polyline2D))
                {
                    if (new PolylinePath2D(item.Entity).Segments > remaining)
                    {
                        result.Truncated = true;
                        break;
                    }
                }
                var pieces = item.VisiblePieces ?? VisibleCurve2D.Extract(item.Entity, item.WorldTransform);
                if (pieces == null)
                {
                    if (item.Entity is Circle || item.Entity is LwPolyline || item.Entity is Polyline2D ||
                        item.Entity is Spline || item.Entity is Ellipse || item.Entity is Polyline3D)
                        result.Unsupported++;
                    continue;
                }
                PolylineTopology topology = default;
                bool hasTopology = false;
                for (int i = 0; i < pieces.Length; i++)
                {
                    cancellation.ThrowIfCancellationRequested();
                    if (remaining-- == 0) { result.Truncated = true; break; }
                    var piece = pieces[i];
                    var bounds = piece.Bounds;
                    if (bounds.DistanceSquaredTo(center.X, center.Y) > radius * radius) continue;
                    var current = new CurveSource(item, item.SourceSegments?[i] ?? i, piece);
                    foreach (var prior in previous.Query(bounds, 1e-9))
                    {
                        cancellation.ThrowIfCancellationRequested();
                        var other = prior.Value;
                        bool sameItem = ReferenceEquals(item, other.Item);
                        if (sameItem)
                        {
                            if (other.Segment == current.Segment) continue;
                            if (!hasTopology)
                            {
                                topology = new PolylineTopology(item.Entity);
                                hasTopology = true;
                            }
                            if (topology.IsZeroLength(other.Segment) || topology.IsZeroLength(current.Segment)) continue;
                        }
                        if (result.TestedPairs == maxPairs) { result.Truncated = true; break; }
                        result.TestedPairs++;
                        if (!VisibleCurve2D.TryContacts(other.Piece, piece, out var contacts))
                        {
                            result.Unsupported++;
                            continue;
                        }
                        if (contacts.OverlapsRegion(center, radius)) result.Overlaps.Add((other, current));
                        XY shared1 = default, shared2 = default;
                        int sharedCount = sameItem && contacts.Count > 0
                            ? topology.SharedVertices(other.Segment, current.Segment, item.WorldTransform, out shared1, out shared2)
                            : 0;
                        for (int k = 0; k < contacts.Count; k++)
                        {
                            var p = contacts.PointAt(k);
                            if (sharedCount > 0 && (IsSharedVertex(p, shared1) || (sharedCount > 1 && IsSharedVertex(p, shared2))))
                                continue;
                            double d = GeometryMath2D.Distance(center, p);
                            if (d <= radius) result.Points.Add((p, d, other, current, contacts.IsTangent(k)));
                        }
                    }
                    if (result.Truncated) break;
                    previous.Insert(bounds, current);
                }
                if (result.Truncated) break;
            }
            result.Points.Sort((a, b) =>
            {
                int cmp = a.Distance.CompareTo(b.Distance);
                if (cmp == 0) cmp = a.Point.X.CompareTo(b.Point.X);
                if (cmp == 0) cmp = a.Point.Y.CompareTo(b.Point.Y);
                if (cmp == 0) cmp = Compare(a.A, b.A);
                return cmp == 0 ? Compare(a.B, b.B) : cmp;
            });
            return result;
        }

        private static int Compare(CurveSource a, CurveSource b)
        {
            int cmp = CompareOccurrence(a.Item, b.Item);
            return cmp == 0 ? a.Segment.CompareTo(b.Segment) : cmp;
        }

        private static int CompareOccurrence(SpatialItem a, SpatialItem b)
        {
            int cmp = a.RootHandle.CompareTo(b.RootHandle);
            if (cmp == 0) cmp = a.EntityHandle.CompareTo(b.EntityHandle);
            return cmp == 0 ? string.CompareOrdinal(a.InsertPath, b.InsertPath) : cmp;
        }

        // Local geometry only. The interactive preview samples long polylines.
        internal static IEnumerable<(double X, double Y, char Kind, int Priority)> Preview(Entity ent)
        {
            if (ent is Line ln)
            {
                yield return (ln.StartPoint.X, ln.StartPoint.Y, 'E', 0);
                yield return (ln.EndPoint.X, ln.EndPoint.Y, 'E', 0);
                yield return ((ln.StartPoint.X + ln.EndPoint.X) * 0.5, (ln.StartPoint.Y + ln.EndPoint.Y) * 0.5, 'M', 2);
            }
            else if (ent is LwPolyline || ent is Polyline2D)
            {
                var path = new PolylinePath2D(ent);
                int vc = path.Count;
                int stride = vc <= 40 ? 1 : Math.Max(1, vc / 40);
                for (int i = 0; i < vc; i += stride)
                {
                    var v = path.Point(i);
                    yield return (v.X, v.Y, 'E', 0);
                }
                if (vc <= 20)
                {
                    int segs = path.Segments;
                    for (int i = 0; i < segs && i < 12; i++)
                    {
                        var a = path.Point(i);
                        var b = path.Point((i + 1) % vc);
                        // Signed sagitta = bulge times half the chord length, to the right for CCW.
                        double bulge = path.Bulge(i);
                        double mx = (a.X + b.X + bulge * (b.Y - a.Y)) * 0.5;
                        double my = (a.Y + b.Y - bulge * (b.X - a.X)) * 0.5;
                        yield return (mx, my, 'M', 2);
                    }
                }
            }
            else if (ent is Arc arc)
            {
                yield return (arc.Center.X, arc.Center.Y, 'C', 0);
                yield return (arc.Center.X + arc.Radius * Math.Cos(arc.StartAngle), arc.Center.Y + arc.Radius * Math.Sin(arc.StartAngle), 'E', 0);
                yield return (arc.Center.X + arc.Radius * Math.Cos(arc.EndAngle), arc.Center.Y + arc.Radius * Math.Sin(arc.EndAngle), 'E', 0);
                double sweep = GeometryMath2D.ArcSweep(arc);
                double mid = arc.StartAngle + sweep * 0.5;
                yield return (arc.Center.X + arc.Radius * Math.Cos(mid), arc.Center.Y + arc.Radius * Math.Sin(mid),
                    'M', 2);
            }
            else if (ent is Circle cir)
            {
                yield return (cir.Center.X, cir.Center.Y, 'C', 0);
            }
            else if (ent is Ellipse ell)
            {
                yield return (ell.Center.X, ell.Center.Y, 'C', 0);
            }
            else if (ent is Insert ins && !(ent is TableEntity))
            {
                yield return (ins.InsertPoint.X, ins.InsertPoint.Y, 'I', 1);
            }
        }
    }
}
