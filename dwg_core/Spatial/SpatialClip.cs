using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Core;
using CSMath;
using static System.Math;

namespace AiDwgCore.Spatial
{
    // A clip is local to one insert occurrence. The source entity remains shared and unmodified.
    internal sealed class SpatialClip
    {
        private const double Epsilon = 1e-9;
        private readonly SpatialClip parent;
        private readonly List<XY> polygon;
        private readonly Box2D bounds;
        private readonly bool viewport;

        internal SpatialClip(Box2D paper)
        {
            viewport = true;
            bounds = paper;
            polygon = new List<XY>
            {
                new XY(paper.MinX, paper.MinY), new XY(paper.MaxX, paper.MinY),
                new XY(paper.MaxX, paper.MaxY), new XY(paper.MinX, paper.MaxY)
            };
        }

        internal SpatialClip(SpatialClip parent, Insert insert, Xform2D cellParent)
        {
            this.parent = parent;
            if (!XrefResolver.TryGetXClipWorldPolygon(insert, cellParent, out polygon, out bounds) ||
                polygon.Any(p => !bounds.Contains(p.X, p.Y)) ||
                !(Abs(GeometryMath2D.ComputePolygonSignedArea(polygon)) > 0))
                throw new InvalidOperationException($"XCLIP: некорректная граница вставки {DwgHelpers.FormatHandle(insert.Handle)}.");
        }

        internal bool Contains(XY p)
        {
            for (var clip = this; clip != null; clip = clip.parent)
            {
                if (!clip.bounds.Contains(p.X, p.Y, Epsilon)) return false;
                var poly = clip.polygon;
                if (GeometryMath2D.PointInPolygon(p, poly)) continue;
                bool onEdge = false;
                for (int i = 0, j = poly.Count - 1; i < poly.Count; j = i++)
                    if (GeometryMath2D.DistancePointToSegment(p, poly[j], poly[i], out _) <= Epsilon)
                    {
                        onEdge = true;
                        break;
                    }
                if (!onEdge) return false;
            }
            return true;
        }

        // Conservative test for inserts and annotations, including edges crossing a narrow box.
        internal bool Intersects(Box2D box)
        {
            for (var clip = this; clip != null; clip = clip.parent)
            {
                if (!clip.bounds.Intersects(box, Epsilon)) return false;
                var poly = clip.polygon;
                if (GeometryMath2D.PointInPolygon(box.Center, poly)) continue;
                bool hit = false;
                for (int i = 0, j = poly.Count - 1; i < poly.Count; j = i++)
                    if (new CurvePiece2D(poly[j], poly[i]).IntersectsRectangle(box))
                    {
                        hit = true;
                        break;
                    }
                if (!hit) return false;
            }
            return true;
        }

        internal bool Apply(SpatialItem item)
        {
            if (viewport)
            {
                if (!bounds.Intersects(item.WorldBounds, Epsilon)) return false;
                // Fully contained affine curves retain their exact projection solver.
                if (bounds.Contains(item.WorldBounds))
                {
                    item.Clip = this;
                    return true;
                }
            }
            var input = VisibleCurve2D.Extract(item.Entity, item.WorldTransform);
            if (input == null)
            {
                var segments = SpatialIndexer.ExtractEntitySegments(item.Entity, item.WorldTransform);
                if (segments.Count == 0) return Intersects(item.WorldBounds);
                input = segments.Select(s => new VisibleCurve2D(new CurvePiece2D(s.A, s.B))).ToArray();
                item.SampledClip = true;
            }
            var visible = new List<VisibleCurve2D>();
            var sources = new List<int>();
            for (int i = 0; i < input.Length; i++)
            {
                Split(input[i], visible, item);
                while (sources.Count < visible.Count) sources.Add(i);
            }
            if (visible.Count == 0) return false;
            item.Clip = this;
            item.VisiblePieces = visible.ToArray();
            item.SourceSegments = sources.ToArray();
            var extent = Box2D.Empty;
            foreach (var piece in visible) extent.Include(piece.Bounds);
            item.WorldBounds = extent;
            return true;
        }

        private void Split(VisibleCurve2D piece, List<VisibleCurve2D> output, SpatialItem item)
        {
            var box = piece.Bounds;
            for (var clip = this; clip != null; clip = clip.parent)
                if (!clip.bounds.Intersects(box, Epsilon)) return;
            double length = piece.ParameterScale;
            if (length == 0)
            {
                if (Contains(piece.A)) output.Add(piece);
                return;
            }

            var cuts = new List<double> { 0, 1 };
            void Cut(double t)
            {
                if (t * length > Epsilon && (1 - t) * length > Epsilon) cuts.Add(t);
            }
            void CutAngle(double angle)
            {
                double delta = ((angle - piece.Start) * Sign(piece.Sweep)) % CurvePiece2D.Turn;
                if (delta < 0) delta += CurvePiece2D.Turn;
                Cut(delta / Abs(piece.Sweep));
            }
            void CutPoint(XY point)
            {
                if (!piece.IsArc) Cut(GeometryMath2D.SegmentParameter(point, piece.A, piece.B));
                else
                {
                    var center = piece.Simple.Center;
                    CutAngle(Atan2(point.Y - center.Y, point.X - center.X));
                }
            }
            for (var clip = this; clip != null; clip = clip.parent)
            {
                var poly = clip.polygon;
                for (int i = 0, j = poly.Count - 1; i < poly.Count; j = i++)
                {
                    var edge = new CurvePiece2D(poly[j], poly[i]);
                    if (!edge.Bounds.Intersects(box, Epsilon)) continue;
                    if (piece.Frame.HasValue)
                    {
                        var angles = piece.EdgeAngles(edge.A, edge.B);
                        if (angles.count > 0) CutAngle(angles.first);
                        if (angles.count > 1) CutAngle(angles.second);
                        continue;
                    }
                    var contacts = CurveIntersections2D.Find(piece.Simple, edge);
                    if (contacts.Count > 0) CutPoint(contacts.First);
                    if (contacts.Count > 1) CutPoint(contacts.Second);
                    if (contacts.Overlap) { CutPoint(edge.A); CutPoint(edge.B); }
                }
            }
            cuts.Sort();
            XY At(double t) => t == 0 ? piece.A : t == 1 ? piece.B :
                piece.IsArc ? piece.AtAngle(piece.Start + t * piece.Sweep) :
                new XY(piece.A.X + t * (piece.B.X - piece.A.X), piece.A.Y + t * (piece.B.Y - piece.A.Y));

            // Visibility is constant between consecutive boundary hits. Keep isolated tangencies.
            var spans = new List<(double from, double to)>();
            double previous = 0;
            for (int i = 1; i < cuts.Count; i++)
            {
                double next = cuts[i];
                if (next < 1 && (next - previous) * length <= Epsilon) continue;
                bool left = spans.Count > 0 && spans[spans.Count - 1].to == previous;
                if (Contains(At((previous + next) * .5)))
                {
                    if (left) spans[spans.Count - 1] = (spans[spans.Count - 1].from, next);
                    else spans.Add((previous, next));
                }
                else if (!left && Contains(At(previous))) spans.Add((previous, previous));
                previous = next;
            }
            int last = spans.Count - 1;
            if ((last < 0 || spans[last].to < 1) && Contains(piece.B)) spans.Add((1, 1));
            last = spans.Count - 1;
            if (piece.Full && last > 0 && spans[0].from == 0 && spans[last].to == 1)
            {
                // The parameter seam of a circle must not generate two snap points.
                spans[0] = (spans[last].from - 1, spans[0].to);
                spans.RemoveAt(last);
            }
            foreach (var span in spans)
            {
                if (span.from == 0 && span.to == 1) output.Add(piece);
                else if (!piece.IsArc || span.from == span.to)
                {
                    if (!item.SampledClip && span.from == span.to)
                    {
                        if (item.ContactTangents == null) item.ContactTangents = new Dictionary<int, XY>();
                        item.ContactTangents.Add(output.Count, piece.TangentAt(piece.Start + span.from * piece.Sweep));
                    }
                    output.Add(new VisibleCurve2D(new CurvePiece2D(At(span.from), At(span.to))));
                }
                else output.Add(piece.SubArc(piece.Start + span.from * piece.Sweep,
                    (span.to - span.from) * piece.Sweep));
            }
        }

        internal static List<SpatialSegment2D> ToSegments(VisibleCurve2D[] pieces)
        {
            var segments = new List<SpatialSegment2D>();
            foreach (var piece in pieces)
            {
                int steps = piece.IsArc ? Max(6, (int)Ceiling(24 * Abs(piece.Sweep) / CurvePiece2D.Turn)) : 1;
                XY a = piece.A;
                for (int i = 1; i <= steps; i++)
                {
                    var b = i == steps ? piece.B : piece.AtAngle(piece.Start + piece.Sweep * i / steps);
                    segments.Add(new SpatialSegment2D { A = a, B = b });
                    a = b;
                }
            }
            return segments;
        }
    }
}
