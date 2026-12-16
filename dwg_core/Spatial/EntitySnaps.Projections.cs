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
        internal enum ProjectionKind { Nearest = 1, Perpendicular = 2 }

        internal readonly struct ProjectionCandidate
        {
            internal readonly SpatialItem Item;
            internal readonly ProjectionKind Kind;
            internal readonly CurveProjection2D.Foot Foot;
            internal ulong? ViewportHandle => Item.View?.Handle;
            internal XY? SourcePoint => Item.View != null && Foot.Point.HasValue
                ? Item.View.PaperToModel.Apply(Foot.Point.Value) : Foot.Point;

            internal ProjectionCandidate(SpatialItem item, ProjectionKind kind, CurveProjection2D.Foot foot)
            {
                Item = item;
                Kind = kind;
                Foot = foot;
            }
        }

        internal sealed class ProjectionResult
        {
            internal readonly List<ProjectionCandidate> Candidates = new List<ProjectionCandidate>();
            internal int TestedPieces;
            internal int Unsupported;
            internal bool Truncated;
            // Leading candidates tied with the minimum among the examined geometry.
            internal int ClosestCount;
            internal bool Complete => !Truncated && Unsupported == 0;
        }

        // All coordinates, the radius and the distance tie tolerance are in the space of the index.
        // The radius limits returned points, the tolerance never enlarges the search area.
        internal static ProjectionResult Projections(RTree2D<SpatialItem> index, XY center, double radius,
            ProjectionKind kinds = ProjectionKind.Nearest, double tolerance = 1e-9, int maxPieces = 20000,
            CancellationToken cancellation = default)
        {
            const ProjectionKind both = ProjectionKind.Nearest | ProjectionKind.Perpendicular;
            if (index == null) throw new ArgumentNullException(nameof(index));
            if (!(radius >= 0) || double.IsInfinity(radius) || !(tolerance >= 0) || double.IsInfinity(tolerance) ||
                double.IsNaN(center.X) || double.IsInfinity(center.X) || double.IsNaN(center.Y) || double.IsInfinity(center.Y) ||
                maxPieces < 1 || kinds == 0 || (kinds & ~both) != 0)
                throw new ArgumentException("Некорректная область, допуск, вид или лимит поиска проекций.");
            cancellation.ThrowIfCancellationRequested();
            var result = new ProjectionResult();
            var feet = new List<CurveProjection2D.Foot>();
            foreach (var hit in index.InDistanceOrder(center.X, center.Y))
            {
                cancellation.ThrowIfCancellationRequested();
                if (hit.Bounds.DistanceSquaredTo(center.X, center.Y) > radius * radius) break;
                var item = hit.Value;
                var entity = item.Entity;
                if (item.SampledClip || entity is Spline || entity is Polyline3D)
                {
                    result.Unsupported++;
                    continue;
                }
                bool path = entity is LwPolyline || entity is Polyline2D;
                if (!path && !(entity is Line || entity is Circle || entity is Ellipse)) continue;
                int count = item.VisiblePieces?.Length ?? (path ? new PolylinePath2D(entity).Segments : 1);
                if (count == 0) { result.Unsupported++; continue; }
                // A prefix of a polyline cannot establish the nearest foot on the whole occurrence.
                if (count > maxPieces - result.TestedPieces)
                {
                    result.Truncated = true;
                    break;
                }
                result.TestedPieces += count;
                int first = result.Candidates.Count;
                bool Collect(ProjectionKind kind)
                {
                    if ((kinds & kind) == 0) return true;
                    if (!CurveProjection2D.TryProject(item, center, kind == ProjectionKind.Perpendicular,
                        tolerance, feet, cancellation)) return false;
                    foreach (var foot in feet)
                        if (foot.Distance <= radius)
                            result.Candidates.Add(new ProjectionCandidate(item, kind, foot));
                    return true;
                }
                if (!Collect(ProjectionKind.Nearest) || !Collect(ProjectionKind.Perpendicular))
                {
                    result.Candidates.RemoveRange(first, result.Candidates.Count - first);
                    result.Unsupported++;
                }
            }
            cancellation.ThrowIfCancellationRequested();
            result.Candidates.Sort(CompareProjections);
            foreach (var candidate in result.Candidates)
            {
                if (candidate.Foot.Distance > result.Candidates[0].Foot.Distance + tolerance) break;
                result.ClosestCount++;
            }
            cancellation.ThrowIfCancellationRequested();
            return result;
        }

        private static int CompareProjections(ProjectionCandidate a, ProjectionCandidate b)
        {
            int cmp = a.Foot.Distance.CompareTo(b.Foot.Distance);
            if (cmp == 0) cmp = Nullable.Compare(a.Foot.Point?.X, b.Foot.Point?.X);
            if (cmp == 0) cmp = Nullable.Compare(a.Foot.Point?.Y, b.Foot.Point?.Y);
            if (cmp == 0) cmp = CompareOccurrence(a.Item, b.Item);
            if (cmp == 0) cmp = a.Foot.Segment.CompareTo(b.Foot.Segment);
            if (cmp == 0) cmp = a.Foot.Piece.CompareTo(b.Foot.Piece);
            return cmp == 0 ? a.Kind.CompareTo(b.Kind) : cmp;
        }
    }
}
