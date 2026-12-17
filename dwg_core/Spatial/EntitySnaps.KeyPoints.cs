using System;
using System.Collections.Generic;
using System.Threading;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Spatial
{
    internal static partial class EntitySnaps
    {
        [Flags]
        internal enum KeyPointKind
        {
            Endpoint = 1,
            Midpoint = 2,
            Center = 4,
            Insertion = 8,
            All = Endpoint | Midpoint | Center | Insertion
        }

        internal readonly struct KeyPointCandidate
        {
            internal readonly SpatialItem Item;
            internal readonly KeyPointKind Kind;
            internal readonly XY Point;
            internal readonly double Distance;
            internal readonly int Segment;
            internal ulong? ViewportHandle => Item.View?.Handle;
            internal XY SourcePoint => Item.View != null ? Item.View.PaperToModel.Apply(Point) : Point;

            internal KeyPointCandidate(SpatialItem item, KeyPointKind kind, XY point, double distance, int segment)
            {
                Item = item;
                Kind = kind;
                Point = point;
                Distance = distance;
                Segment = segment;
            }
        }

        internal sealed class KeyPointResult
        {
            internal readonly List<KeyPointCandidate> Candidates = new List<KeyPointCandidate>();
            internal int TestedPieces;
            internal int Unsupported;
            internal bool Truncated;
            internal int ClosestCount;
            internal bool Complete => !Truncated && Unsupported == 0;
        }

        // All coordinates, radius and tie tolerance are in the space of the index.
        // Clip boundaries do not synthesize false curve endpoints or midpoints.
        internal static KeyPointResult KeyPoints(RTree2D<SpatialItem> index, XY center, double radius,
            KeyPointKind kinds = KeyPointKind.All, double tolerance = 1e-9, int maxPieces = 20000,
            CancellationToken cancellation = default)
        {
            if (index == null) throw new ArgumentNullException(nameof(index));
            if (!(radius >= 0) || double.IsInfinity(radius) || !(tolerance >= 0) || double.IsInfinity(tolerance) ||
                double.IsNaN(center.X) || double.IsInfinity(center.X) || double.IsNaN(center.Y) || double.IsInfinity(center.Y) ||
                maxPieces < 1 || kinds == 0 || (kinds & ~KeyPointKind.All) != 0)
                throw new ArgumentException("Некорректная область, допуск, вид или лимит поиска привязок.");
            cancellation.ThrowIfCancellationRequested();
            var result = new KeyPointResult();
            double radius2 = radius * radius;
            bool wantCenter = (kinds & KeyPointKind.Center) != 0;

            bool IsVisible(SpatialItem item, int segment, XY p)
            {
                if (item.Clip != null) return item.Clip.Contains(p);
                if (item.VisiblePieces == null) return true;
                for (int j = 0; j < item.VisiblePieces.Length; j++)
                {
                    int src = item.SourceSegments?[j] ?? j;
                    if (src != segment) continue;
                    var vp = item.VisiblePieces[j];
                    var closest = vp.Frame.HasValue ? CurveProjection2D.ClosestOnEllipse(vp, p) : vp.Simple.Closest(p);
                    if (GeometryMath2D.Distance(closest, p) <= 1e-9) return true;
                }
                return false;
            }

            void TryAdd(SpatialItem item, KeyPointKind kind, XY p, int segment)
            {
                double d = GeometryMath2D.Distance(center, p);
                if (d <= radius)
                    result.Candidates.Add(new KeyPointCandidate(item, kind, p, d, segment));
            }

            foreach (var hit in index.InDistanceOrder(center.X, center.Y))
            {
                cancellation.ThrowIfCancellationRequested();
                bool withinBounds = hit.Bounds.DistanceSquaredTo(center.X, center.Y) <= radius2;
                if (!withinBounds && !wantCenter) break;
                var item = hit.Value;
                var entity = item.Entity;

                if (!withinBounds)
                {
                    // A partial arc's center can lie inside the search radius even when the arc bbox is outside.
                    if (!(entity is Arc || (entity is Ellipse ell && !ell.IsFullEllipse) ||
                        entity is LwPolyline || entity is Polyline2D))
                        continue;
                }

                if (entity is Insert ins && !(entity is TableEntity))
                {
                    if ((kinds & KeyPointKind.Insertion) == 0) continue;
                    if (1 > maxPieces - result.TestedPieces)
                    {
                        result.Truncated = true;
                        break;
                    }
                    result.TestedPieces++;
                    var pt = item.WorldTransform.Apply(ins.InsertPoint.X, ins.InsertPoint.Y);
                    if (item.View != null && !item.View.PaperBounds.Contains(pt.X, pt.Y, 1e-9)) continue;
                    if (item.Clip != null && !item.Clip.Contains(pt)) continue;
                    TryAdd(item, KeyPointKind.Insertion, pt, 0);
                    continue;
                }

                var activeKinds = withinBounds ? kinds : (kinds & KeyPointKind.Center);
                if ((activeKinds & (KeyPointKind.Endpoint | KeyPointKind.Midpoint | KeyPointKind.Center)) == 0) continue;
                if (item.SampledClip || entity is Spline || entity is Polyline3D)
                {
                    if (withinBounds) result.Unsupported++;
                    continue;
                }
                bool isPoly = entity is LwPolyline || entity is Polyline2D;
                if (!isPoly && !(entity is Line || entity is Circle || entity is Ellipse)) continue;

                int count = isPoly ? new PolylinePath2D(entity).Segments : 1;
                if (count == 0)
                {
                    if (withinBounds) result.Unsupported++;
                    continue;
                }
                if (!withinBounds && isPoly)
                {
                    var pathCheck = new PolylinePath2D(entity);
                    bool anyBulge = false;
                    for (int s = 0; s < count; s++)
                    {
                        if (Math.Abs(pathCheck.Bulge(s)) >= 1e-7) { anyBulge = true; break; }
                    }
                    if (!anyBulge) continue;
                }
                if (count > maxPieces - result.TestedPieces)
                {
                    result.Truncated = true;
                    break;
                }
                result.TestedPieces += count;

                var source = VisibleCurve2D.Extract(entity, item.WorldTransform);
                if (source == null) { result.Unsupported++; continue; }

                if (isPoly)
                {
                    var path = new PolylinePath2D(entity);
                    if ((activeKinds & KeyPointKind.Endpoint) != 0)
                    {
                        int vc = path.Count;
                        XY first = vc > 0 ? path.Point(0) : default;
                        XY prev = default;
                        for (int v = 0; v < vc; v++)
                        {
                            cancellation.ThrowIfCancellationRequested();
                            var raw = path.Point(v);
                            if (v > 0 && raw.X == prev.X && raw.Y == prev.Y) continue;
                            if (path.IsClosed && v == vc - 1 && raw.X == first.X && raw.Y == first.Y) continue;
                            prev = raw;
                            var pt = item.WorldTransform.Apply(raw);
                            int segOut = v < count ? v : -1;
                            int segIn = v > 0 ? v - 1 : (path.IsClosed ? count - 1 : -1);
                            bool visOut = segOut >= 0 && IsVisible(item, segOut, pt);
                            bool visIn = segIn >= 0 && IsVisible(item, segIn, pt);
                            if (visOut || visIn)
                                TryAdd(item, KeyPointKind.Endpoint, pt, visOut ? segOut : segIn);
                        }
                    }
                    if ((activeKinds & (KeyPointKind.Midpoint | KeyPointKind.Center)) != 0)
                    {
                        for (int s = 0; s < source.Length; s++)
                        {
                            cancellation.ThrowIfCancellationRequested();
                            var piece = source[s];
                            if ((activeKinds & KeyPointKind.Midpoint) != 0 && !piece.Full && piece.ParameterScale > 0 &&
                                piece.Bounds.DistanceSquaredTo(center.X, center.Y) <= radius2)
                            {
                                var mid = piece.Midpoint();
                                if (IsVisible(item, s, mid)) TryAdd(item, KeyPointKind.Midpoint, mid, s);
                            }
                            if ((activeKinds & KeyPointKind.Center) != 0 && piece.IsArc)
                            {
                                var c = piece.ArcCenter;
                                if (item.View == null || item.View.PaperBounds.Contains(c.X, c.Y, 1e-9))
                                    TryAdd(item, KeyPointKind.Center, c, s);
                            }
                        }
                    }
                }
                else
                {
                    var piece = source[0];
                    if ((activeKinds & KeyPointKind.Endpoint) != 0 && !piece.Full)
                    {
                        if (IsVisible(item, 0, piece.A)) TryAdd(item, KeyPointKind.Endpoint, piece.A, 0);
                        if ((piece.IsArc || piece.ParameterScale > 0) && IsVisible(item, 0, piece.B))
                            TryAdd(item, KeyPointKind.Endpoint, piece.B, 0);
                    }
                    if ((activeKinds & KeyPointKind.Midpoint) != 0 && !piece.Full && piece.ParameterScale > 0)
                    {
                        var mid = piece.Midpoint();
                        if (IsVisible(item, 0, mid)) TryAdd(item, KeyPointKind.Midpoint, mid, 0);
                    }
                    if ((activeKinds & KeyPointKind.Center) != 0 && piece.IsArc)
                    {
                        var c = piece.ArcCenter;
                        if (item.View == null || item.View.PaperBounds.Contains(c.X, c.Y, 1e-9))
                            TryAdd(item, KeyPointKind.Center, c, 0);
                    }
                }
            }

            cancellation.ThrowIfCancellationRequested();
            result.Candidates.Sort(CompareKeyPoints);
            foreach (var candidate in result.Candidates)
            {
                if (candidate.Distance > result.Candidates[0].Distance + tolerance) break;
                result.ClosestCount++;
            }
            return result;
        }

        private static int CompareKeyPoints(KeyPointCandidate a, KeyPointCandidate b)
        {
            int cmp = a.Distance.CompareTo(b.Distance);
            if (cmp == 0) cmp = a.Point.X.CompareTo(b.Point.X);
            if (cmp == 0) cmp = a.Point.Y.CompareTo(b.Point.Y);
            if (cmp == 0) cmp = CompareOccurrence(a.Item, b.Item);
            if (cmp == 0) cmp = a.Segment.CompareTo(b.Segment);
            return cmp == 0 ? a.Kind.CompareTo(b.Kind) : cmp;
        }
    }
}
