using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Plan transforms of the objects ACadSharp's ApplyTransform gets wrong: hatches with curved edges, dimensions and
    /// objects whose own coordinate system looks from below (extrusion 0,0,-1).
    /// </summary>
    internal static class PlanarTransform
    {
        internal static XYZ NormalOf(Entity ent)
        {
            switch (ent)
            {
                case Circle c: return c.Normal; // Arc too
                case LwPolyline l: return l.Normal;
                case Hatch h: return h.Normal;
                case Solid s: return s.Normal;
                case TextEntity t: return t.Normal;
                case Insert i: return i.Normal;
                default: return XYZ.AxisZ;
            }
        }

        private static void SetNormal(Entity ent, XYZ n)
        {
            switch (ent)
            {
                case Circle c: c.Normal = n; break;
                case LwPolyline l: l.Normal = n; break;
                case Hatch h: h.Normal = n; break;
                case Solid s: s.Normal = n; break;
                case TextEntity t: t.Normal = n; break;
                case Insert i: i.Normal = n; break;
            }
        }

        internal static bool IsUpsideDown(Entity ent)
        {
            var n = NormalOf(ent);
            return Math.Abs(n.X) < 1e-9 && Math.Abs(n.Y) < 1e-9 && n.Z < 0;
        }

        internal static bool IsTilted(Entity ent)
        {
            var n = NormalOf(ent);
            return Math.Abs(n.X) >= 1e-9 || Math.Abs(n.Y) >= 1e-9;
        }

        /// <summary>
        /// The own X axis of an upside-down object is the world -X, so the same transform is applied with X reversed.
        /// </summary>
        internal static void InOwnPlane(Entity ent, Action transform)
        {
            var n = NormalOf(ent);
            SetNormal(ent, XYZ.AxisZ);
            try { transform(); }
            finally { SetNormal(ent, n); }
        }

        internal static bool HasArcs(Entity ent)
        {
            if (ent is LwPolyline pl) return pl.Vertices.Any(v => Math.Abs(v.Bulge) > 1e-9);
            if (ent is Hatch h)
                return h.Paths.Any(p => p.Edges.Any(e => e is Hatch.BoundaryPath.Arc || e is Hatch.BoundaryPath.Ellipse ||
                                                         (e is Hatch.BoundaryPath.Polyline hp && hp.Vertices.Any(v => Math.Abs(v.Z) > 1e-9))));
            return ent is Circle || ent is Ellipse;
        }

        /// <summary>Why the object cannot get different factors along X and Y, or null.</summary>
        internal static string WhyNotUnequal(Entity ent)
        {
            if (IsTilted(ent) || IsUpsideDown(ent)) return "лежит в другой плоскости";
            if (ent is Circle || !HasArcs(ent))
            {
                if (ent is DimensionRadius || ent is DimensionDiameter || ent is DimensionAngular3Pt || ent is DimensionAngular2Line)
                    return "размер дуги или угла";
                if (ent is DimensionLinear dl && Math.Abs(Math.Sin(2 * dl.Rotation)) > 1e-9) return "размер под углом";
                return null; // a circle becomes an ellipse
            }
            return "содержит дуги";
        }

        /// <summary>The mapping must keep shapes (move, turn, mirror, equal scale) if the hatch has curved edges.</summary>
        internal static void TransformHatch(Hatch h, Func<XY, XY> map, double dz)
        {
            XY o = map(new XY(0, 0)), ex = map(new XY(1, 0)), ey = map(new XY(0, 1));
            double a = ex.X - o.X, c = ex.Y - o.Y, b = ey.X - o.X, d = ey.Y - o.Y;
            bool mirrored = a * d - b * c < 0;
            double scale = Math.Sqrt(Math.Abs(a * d - b * c)), turn = Math.Atan2(c, a);
            XY Vec(XY v) => new XY(a * v.X + b * v.Y, c * v.X + d * v.Y);

            // Edge angles are counted against the direction of a clockwise edge.
            double Angle(double stored, bool ccw, bool newCcw)
            {
                double real = ccw ? stored : -stored;
                real = mirrored ? turn - real : turn + real;
                return newCcw ? real : -real;
            }

            foreach (var path in h.Paths)
            {
                foreach (var edge in path.Edges)
                {
                    switch (edge)
                    {
                        case Hatch.BoundaryPath.Polyline pl:
                            for (int i = 0; i < pl.Vertices.Count; i++)
                            {
                                var v = pl.Vertices[i];
                                var p = map(new XY(v.X, v.Y));
                                pl.Vertices[i] = new XYZ(p.X, p.Y, mirrored ? -v.Z : v.Z);
                            }
                            break;
                        case Hatch.BoundaryPath.Line ln:
                            ln.Start = map(ln.Start);
                            ln.End = map(ln.End);
                            break;
                        case Hatch.BoundaryPath.Arc arc:
                        {
                            bool ccw = mirrored ? !arc.CounterClockWise : arc.CounterClockWise;
                            double s = Angle(arc.StartAngle, arc.CounterClockWise, ccw), sweep = arc.EndAngle - arc.StartAngle;
                            arc.Center = map(arc.Center);
                            arc.Radius *= scale;
                            arc.StartAngle = GeometryMath2D.PositiveSweep(s) % (2 * Math.PI);
                            arc.EndAngle = arc.StartAngle + sweep;
                            arc.CounterClockWise = ccw;
                            break;
                        }
                        case Hatch.BoundaryPath.Ellipse el:
                            // Angles are counted from the major axis, which turns with the edge.
                            el.Center = map(el.Center);
                            el.MajorAxisEndPoint = Vec(el.MajorAxisEndPoint);
                            if (mirrored) el.CounterClockWise = !el.CounterClockWise;
                            break;
                        case Hatch.BoundaryPath.Spline sp:
                            for (int i = 0; i < sp.ControlPoints.Count; i++)
                            {
                                var v = sp.ControlPoints[i];
                                var p = map(new XY(v.X, v.Y));
                                sp.ControlPoints[i] = new XYZ(p.X, p.Y, v.Z);
                            }
                            for (int i = 0; i < sp.FitPoints.Count; i++) sp.FitPoints[i] = map(sp.FitPoints[i]);
                            sp.StartTangent = Vec(sp.StartTangent);
                            sp.EndTangent = Vec(sp.EndTangent);
                            break;
                    }
                }
            }
            for (int i = 0; i < h.SeedPoints.Count; i++) h.SeedPoints[i] = map(h.SeedPoints[i]);
            h.Elevation += dz;
            // A mirrored hatch keeps its pattern, as with MIRRHATCH = 0.
            if (!h.IsSolid && !mirrored)
            {
                if (Math.Abs(scale - 1) > 1e-12) h.PatternScale *= scale;
                if (Math.Abs(turn) > 1e-12) h.PatternAngle += turn;
            }
        }

        /// <summary>Moves the measured points; <paramref name="rotation"/> maps the angle of the dimension line.</summary>
        internal static void TransformDimension(Dimension dim, Func<XYZ, XYZ> map, Func<double, double> rotation, bool keepsShape, Action<Entity> transformPart)
        {
            dim.DefinitionPoint = map(dim.DefinitionPoint);
            dim.TextMiddlePoint = map(dim.TextMiddlePoint);
            if (dim is DimensionAligned da)
            {
                da.FirstPoint = map(da.FirstPoint);
                da.SecondPoint = map(da.SecondPoint);
            }
            if (dim is DimensionLinear dl) dl.Rotation = rotation(dl.Rotation);
            if (dim is DimensionRadius dr) dr.AngleVertex = map(dr.AngleVertex);
            if (dim is DimensionDiameter dd) dd.AngleVertex = map(dd.AngleVertex);
            if (dim is DimensionAngular3Pt a3)
            {
                a3.AngleVertex = map(a3.AngleVertex);
                a3.FirstPoint = map(a3.FirstPoint);
                a3.SecondPoint = map(a3.SecondPoint);
            }
            if (dim is DimensionAngular2Line a2)
            {
                a2.AngleVertex = map(a2.AngleVertex);
                a2.FirstPoint = map(a2.FirstPoint);
                a2.SecondPoint = map(a2.SecondPoint);
                a2.DimensionArc = map(a2.DimensionArc);
            }
            if (dim is DimensionOrdinate od)
            {
                od.FeatureLocation = map(od.FeatureLocation);
                od.LeaderEndpoint = map(od.LeaderEndpoint);
            }

            var doc = dim.Document;
            var old = dim.Block;
            if (keepsShape && doc != null && old != null)
            {
                // The picture of the dimension moves as it is, so arrows and text of other programs stay the same.
                var blk = new BlockRecord(FreeBlockName(doc));
                foreach (var part in old.Entities)
                {
                    var copy = part.Clone() as Entity;
                    if (copy == null) continue;
                    blk.Entities.Add(copy);
                    transformPart(copy);
                }
                doc.BlockRecords.Add(blk);
                dim.Block = blk;
                DropUnused(doc, old, dim);
                return;
            }
            Redraw(dim);
        }

        /// <summary>Draws the block of the dimension again: its value has changed.</summary>
        internal static void Redraw(Dimension dim)
        {
            var doc = dim.Document;
            var old = dim.Block;
            dim.Block = null;
            if (doc == null) return;
            bool userText = dim.IsTextUserDefinedLocation;
            var layer = dim.Layer;
            var text = dim.TextMiddlePoint;
            PrimitiveBuilder.FinalizeDimension(doc, dim, dim.Style != null && dim.Style.ScaleFactor > 0 ? dim.Style.ScaleFactor : 1.0, layer);
            if (userText) dim.TextMiddlePoint = text;
            if (old != null) DropUnused(doc, old, dim);
        }

        private static string FreeBlockName(CadDocument doc)
        {
            var used = new HashSet<string>(doc.BlockRecords.Select(b => b.Name), StringComparer.OrdinalIgnoreCase);
            int n = 1;
            while (used.Contains("*D" + n)) n++;
            return "*D" + n;
        }

        private static void DropUnused(CadDocument doc, BlockRecord blk, Dimension changed)
        {
            if (blk == null || !blk.Name.StartsWith("*D", StringComparison.OrdinalIgnoreCase)) return;
            if (doc.BlockRecords.Any(b => b.Entities.OfType<Dimension>().Any(d => d != changed && d.Block == blk))) return;
            try { doc.BlockRecords.Remove(blk.Name); } catch (InvalidOperationException) { }
        }

        /// <summary>A circle or an arc with different factors along X and Y.</summary>
        internal static Ellipse ToEllipse(Circle c, double cx, double cy, double fx, double fy)
        {
            var arc = c as Arc;
            double t0 = arc?.StartAngle ?? 0, t1 = arc != null ? t0 + GeometryMath2D.PositiveSweep(arc.EndAngle - arc.StartAngle) : 2 * Math.PI;
            bool tall = fy > fx;
            double shift = tall && arc != null ? -Math.PI / 2 : 0;
            return new Ellipse
            {
                Center = new XYZ(cx + (c.Center.X - cx) * fx, cy + (c.Center.Y - cy) * fy, c.Center.Z),
                MajorAxisEndPoint = tall ? new XYZ(0, c.Radius * fy, 0) : new XYZ(c.Radius * fx, 0, 0),
                RadiusRatio = Math.Min(fx, fy) / Math.Max(fx, fy),
                StartParameter = t0 + shift,
                EndParameter = t1 + shift,
                Layer = c.Layer, Color = c.Color, LineType = c.LineType, LineTypeScale = c.LineTypeScale, LineWeight = c.LineWeight
            };
        }

        /// <summary>Mirrored text stays readable (MIRRTEXT = 0) and keeps the side it stands on.</summary>
        internal static void MirrorTextFrame(double angle, double axisAngle, out double newAngle, out bool swapSides, out bool swapTopBottom)
        {
            newAngle = 2 * axisAngle - angle;
            swapSides = Math.Cos(newAngle) < -1e-9 || (Math.Abs(Math.Cos(newAngle)) <= 1e-9 && Math.Sin(newAngle) < 0);
            if (swapSides) newAngle += Math.PI;
            newAngle = Math.IEEERemainder(newAngle, 2 * Math.PI);
            swapTopBottom = !swapSides;
        }
    }
}
