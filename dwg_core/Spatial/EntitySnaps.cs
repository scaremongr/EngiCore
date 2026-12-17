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
            internal readonly CurvePiece2D Piece;

            internal CurveSource(SpatialItem item, int segment, CurvePiece2D piece)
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
                var pieces = item.VisiblePieces == null ? CurvePiece2D.Extract(item.Entity, item.WorldTransform) : null;
                if (pieces == null && item.VisiblePieces == null)
                {
                    if (item.Entity is Circle || item.Entity is LwPolyline || item.Entity is Polyline2D ||
                        item.Entity is Spline || item.Entity is Ellipse || item.Entity is Polyline3D)
                        result.Unsupported++;
                    continue;
                }
                int count = item.VisiblePieces?.Length ?? pieces.Length;
                if (item.HasEllipticPieces) result.Unsupported++;
                for (int i = 0; i < count; i++)
                {
                    if (remaining-- == 0) { result.Truncated = true; break; }
                    if (item.VisiblePieces != null && item.VisiblePieces[i].Frame.HasValue) continue;
                    var piece = item.VisiblePieces == null ? pieces[i] : item.VisiblePieces[i].Simple;
                    var bounds = piece.Bounds;
                    if (bounds.DistanceSquaredTo(center.X, center.Y) > radius * radius) continue;
                    var current = new CurveSource(item, item.SourceSegments?[i] ?? i, piece);
                    foreach (var prior in previous.Query(bounds, 1e-9))
                    {
                        cancellation.ThrowIfCancellationRequested();
                        if (result.TestedPairs == maxPairs) { result.Truncated = true; break; }
                        result.TestedPairs++;
                        var other = prior.Value;
                        if (ReferenceEquals(item, other.Item)) continue;
                        var contacts = CurveIntersections2D.Find(other.Piece, piece);
                        if (contacts.OverlapsRegion(center, radius)) result.Overlaps.Add((other, current));
                        void Add(XY p)
                        {
                            double d = GeometryMath2D.Distance(center, p);
                            if (d <= radius) result.Points.Add((p, d, other, current, contacts.Tangent));
                        }
                        if (contacts.Count > 0) Add(contacts.First);
                        if (contacts.Count > 1) Add(contacts.Second);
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
