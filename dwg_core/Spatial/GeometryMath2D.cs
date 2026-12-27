using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;

namespace AiDwgCore.Spatial
{
    public struct Box2D
    {
        public double MinX;
        public double MinY;
        public double MaxX;
        public double MaxY;

        public Box2D(double minX, double minY, double maxX, double maxY)
        {
            MinX = minX;
            MinY = minY;
            MaxX = maxX;
            MaxY = maxY;
        }

        public static Box2D Empty => new Box2D(
            double.PositiveInfinity,
            double.PositiveInfinity,
            double.NegativeInfinity,
            double.NegativeInfinity);

        public bool IsValid =>
            !double.IsNaN(MinX) && !double.IsInfinity(MinX) &&
            !double.IsNaN(MaxX) && !double.IsInfinity(MaxX) &&
            MaxX >= MinX && MaxY >= MinY;

        public double Width => IsValid ? MaxX - MinX : 0.0;
        public double Height => IsValid ? MaxY - MinY : 0.0;
        public double Area => IsValid ? (MaxX - MinX) * (MaxY - MinY) : 0.0;
        public XY Center => IsValid ? new XY((MinX + MaxX) * 0.5, (MinY + MaxY) * 0.5) : XY.Zero;

        public void Include(double x, double y)
        {
            if (double.IsNaN(x) || double.IsNaN(y) || double.IsInfinity(x) || double.IsInfinity(y))
                return;
            if (Math.Abs(x) > 1e13 || Math.Abs(y) > 1e13)
                return;
            if (x < MinX) MinX = x;
            if (y < MinY) MinY = y;
            if (x > MaxX) MaxX = x;
            if (y > MaxY) MaxY = y;
        }

        public void Include(XY pt) => Include(pt.X, pt.Y);

        public void Include(Box2D other)
        {
            if (!other.IsValid) return;
            Include(other.MinX, other.MinY);
            Include(other.MaxX, other.MaxY);
        }

        public Box2D Inflate(double margin)
        {
            if (!IsValid) return this;
            return new Box2D(MinX - margin, MinY - margin, MaxX + margin, MaxY + margin);
        }

        public Box2D Inflate(double marginX, double marginY)
        {
            if (!IsValid) return this;
            return new Box2D(MinX - marginX, MinY - marginY, MaxX + marginX, MaxY + marginY);
        }

        public bool Intersects(Box2D other, double eps = 0.0)
        {
            if (!IsValid || !other.IsValid) return false;
            return !(other.MinX > MaxX + eps ||
                     other.MaxX < MinX - eps ||
                     other.MinY > MaxY + eps ||
                     other.MaxY < MinY - eps);
        }

        public bool Contains(double x, double y, double eps = 0.0)
        {
            if (!IsValid) return false;
            return x >= MinX - eps && x <= MaxX + eps && y >= MinY - eps && y <= MaxY + eps;
        }

        public bool Contains(Box2D inner, double eps = 0.0)
        {
            if (!IsValid || !inner.IsValid) return false;
            return inner.MinX >= MinX - eps && inner.MaxX <= MaxX + eps &&
                   inner.MinY >= MinY - eps && inner.MaxY <= MaxY + eps;
        }

        public double OverlapArea(Box2D other)
        {
            if (!Intersects(other)) return 0.0;
            double ox = Math.Min(MaxX, other.MaxX) - Math.Max(MinX, other.MinX);
            double oy = Math.Min(MaxY, other.MaxY) - Math.Max(MinY, other.MinY);
            return ox > 0 && oy > 0 ? ox * oy : 0.0;
        }

        public double DistanceSquaredTo(double x, double y)
        {
            if (!IsValid) return double.PositiveInfinity;
            double dx = x < MinX ? (MinX - x) : (x > MaxX ? (x - MaxX) : 0.0);
            double dy = y < MinY ? (MinY - y) : (y > MaxY ? (y - MaxY) : 0.0);
            return dx * dx + dy * dy;
        }

        public static Box2D Union(Box2D a, Box2D b)
        {
            if (!a.IsValid) return b;
            if (!b.IsValid) return a;
            return new Box2D(
                Math.Min(a.MinX, b.MinX),
                Math.Min(a.MinY, b.MinY),
                Math.Max(a.MaxX, b.MaxX),
                Math.Max(a.MaxY, b.MaxY));
        }
    }

    public struct Obb2D
    {
        public XY Center;
        public double HalfWidth;
        public double HalfHeight;
        public double AngleRad;

        public Obb2D(XY center, double halfWidth, double halfHeight, double angleRad)
        {
            Center = center;
            HalfWidth = Math.Max(0.0, halfWidth);
            HalfHeight = Math.Max(0.0, halfHeight);
            AngleRad = angleRad;
        }

        public XY[] GetCorners()
        {
            double c = Math.Cos(AngleRad);
            double s = Math.Sin(AngleRad);
            var ux = new XY(c * HalfWidth, s * HalfWidth);
            var uy = new XY(-s * HalfHeight, c * HalfHeight);
            return new[]
            {
                new XY(Center.X - ux.X - uy.X, Center.Y - ux.Y - uy.Y),
                new XY(Center.X + ux.X - uy.X, Center.Y + ux.Y - uy.Y),
                new XY(Center.X + ux.X + uy.X, Center.Y + ux.Y + uy.Y),
                new XY(Center.X - ux.X + uy.X, Center.Y - ux.Y + uy.Y)
            };
        }

        public Box2D ToAabb()
        {
            var box = Box2D.Empty;
            foreach (var pt in GetCorners())
                box.Include(pt);
            return box;
        }

        public bool Intersects(Obb2D other, double shrinkEps = 0.0)
        {
            double hwA = Math.Max(0, HalfWidth - shrinkEps);
            double hhA = Math.Max(0, HalfHeight - shrinkEps);
            double hwB = Math.Max(0, other.HalfWidth - shrinkEps);
            double hhB = Math.Max(0, other.HalfHeight - shrinkEps);

            double cA = Math.Cos(AngleRad), sA = Math.Sin(AngleRad);
            double cB = Math.Cos(other.AngleRad), sB = Math.Sin(other.AngleRad);

            var axes = new[]
            {
                new XY(cA, sA),
                new XY(-sA, cA),
                new XY(cB, sB),
                new XY(-sB, cB)
            };

            var cornersA = new Obb2D(Center, hwA, hhA, AngleRad).GetCorners();
            var cornersB = new Obb2D(other.Center, hwB, hhB, other.AngleRad).GetCorners();

            foreach (var axis in axes)
            {
                Project(cornersA, axis, out double minA, out double maxA);
                Project(cornersB, axis, out double minB, out double maxB);
                if (maxA < minB || maxB < minA)
                    return false;
            }
            return true;
        }

        private static void Project(XY[] pts, XY axis, out double min, out double max)
        {
            min = double.PositiveInfinity;
            max = double.NegativeInfinity;
            for (int i = 0; i < pts.Length; i++)
            {
                double d = pts[i].X * axis.X + pts[i].Y * axis.Y;
                if (d < min) min = d;
                if (d > max) max = d;
            }
        }
    }

    // MINSERT spacing is rotated in the parent's coordinates, independent of the cell scale.
    internal readonly struct InsertGrid
    {
        internal readonly int Rows, Columns;
        internal readonly Xform2D First;
        private readonly Xform2D ocs;
        private readonly XY rowStep, columnStep;
        private readonly double localRowStep, localColumnStep;

        internal InsertGrid(Insert insert)
        {
            Rows = Math.Max(1, (int)insert.RowCount);
            Columns = Math.Max(1, (int)insert.ColumnCount);
            First = Xform2D.FromInsert(insert);
            ocs = Xform2D.FromOcs(insert.Normal);
            double cos = Math.Cos(insert.Rotation), sin = Math.Sin(insert.Rotation);
            rowStep = new XY(-insert.RowSpacing * sin, insert.RowSpacing * cos);
            columnStep = new XY(insert.ColumnSpacing * cos, insert.ColumnSpacing * sin);
            localRowStep = insert.RowSpacing / Xform2D.InsertScale(insert.YScale);
            localColumnStep = insert.ColumnSpacing / Xform2D.InsertScale(insert.XScale);
        }

        internal (int firstRow, int endRow, int firstColumn, int endColumn) VisibleRange(
            Xform2D parent, Box2D view, Box2D localBounds, int axisLimit = 200)
        {
            var fallback = (0, Math.Min(Rows, axisLimit), 0, Math.Min(Columns, axisLimit));
            if ((Rows == 1 && Columns == 1) || !view.IsValid || !localBounds.IsValid ||
                !Xform2D.Multiply(parent, First).TryInvert(out var inverse))
                return fallback;

            // In the first cell's coordinates each array axis is independent, even in a twisted viewport.
            var query = inverse.TransformBox(view);
            if (!query.IsValid) return fallback;
            // Apply the rendering budget to the visible interval, never to the cell address.
            var r = AxisRange(Rows, localRowStep, query.MinY - localBounds.MaxY, query.MaxY - localBounds.MinY);
            var c = AxisRange(Columns, localColumnStep, query.MinX - localBounds.MaxX, query.MaxX - localBounds.MinX);
            return (r.first, r.first + Math.Min(r.end - r.first, axisLimit),
                c.first, c.first + Math.Min(c.end - c.first, axisLimit));
        }

        private static (int first, int end) AxisRange(int count, double step, double low, double high)
        {
            if (count == 1 || step == 0 || double.IsNaN(step)) return (0, count);
            double start = (step > 0 ? low : high) / step, last = (step > 0 ? high : low) / step;
            // Round outwards to tolerate small projection errors at the edge of a cell.
            return ((int)Math.Max(0, Math.Min(count, Math.Floor(start))),
                (int)Math.Max(0, Math.Min(count, Math.Ceiling(last) + 1)));
        }

        internal Xform2D CellParent(Xform2D parent, int row, int column)
        {
            if (row == 0 && column == 0) return parent;
            var origin = parent.Apply(ocs.Apply3(row * rowStep.X + column * columnStep.X,
                row * rowStep.Y + column * columnStep.Y, 0.0));
            parent.Dx = origin.X;
            parent.Dy = origin.Y;
            return parent;
        }

        internal Box2D Bounds(Xform2D parent, Box2D firstBounds)
        {
            if (!firstBounds.IsValid || (Rows == 1 && Columns == 1)) return firstBounds;
            // Every coordinate is affine in both indices. Only the grid corners can be extrema.
            var bounds = firstBounds;
            for (int r = 0; r < Rows; r += Math.Max(1, Rows - 1))
            for (int c = 0; c < Columns; c += Math.Max(1, Columns - 1))
            {
                var cell = CellParent(parent, r, c);
                var shift = Xform2D.Translation(cell.Dx - parent.Dx, cell.Dy - parent.Dy);
                bounds.Include(shift.TransformBox(firstBounds));
            }
            return bounds;
        }
    }

    public struct Xform2D
    {
        public double M11, M12, M21, M22, Dx, Dy;
        /// <summary>Z terms. M13/M23 are zero in a plan view; the third row carries Z through nested blocks.</summary>
        public double M13, M23, M31, M32, M33, Dz;

        public static Xform2D Identity => new Xform2D { M11 = 1.0, M22 = 1.0, M33 = 1.0 };

        /// <summary>The result depends on Z: a side or isometric viewport, or an object out of the XY plane.</summary>
        internal bool IsTilted => M13 != 0.0 || M23 != 0.0;

        internal XY Apply(XYZ p) =>
            new XY(M11 * p.X + M12 * p.Y + M13 * p.Z + Dx, M21 * p.X + M22 * p.Y + M23 * p.Z + Dy);

        internal XYZ Apply3(double x, double y, double z) =>
            new XYZ(M11 * x + M12 * y + M13 * z + Dx, M21 * x + M22 * y + M23 * z + Dy, M31 * x + M32 * y + M33 * z + Dz);

        internal static bool IsPlanNormal(XYZ n) =>
            n.Z >= 0 && Math.Abs(n.X) < 1e-9 && Math.Abs(n.Y) < 1e-9;

        /// <summary>Object coordinates (DXF arbitrary axis algorithm) to world coordinates.</summary>
        internal static Xform2D FromOcs(XYZ normal)
        {
            if (IsPlanNormal(normal)) return Identity;
            ArbitraryAxes(normal, out var ax, out var ay, out var n);
            return new Xform2D
            {
                M11 = ax.X, M12 = ay.X, M13 = n.X,
                M21 = ax.Y, M22 = ay.Y, M23 = n.Y,
                M31 = ax.Z, M32 = ay.Z, M33 = n.Z
            };
        }

        private static XYZ Unit(XYZ v)
        {
            double l = Math.Sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
            return new XYZ(v.X / l, v.Y / l, v.Z / l);
        }

        internal static XYZ CrossProduct(XYZ a, XYZ b) =>
            new XYZ(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);

        internal static void ArbitraryAxes(XYZ normal, out XYZ ax, out XYZ ay, out XYZ n)
        {
            n = Unit(normal);
            // Exact axes for the mirrored plane keep plan drawings free of rounding noise in Z terms.
            if (Math.Abs(n.X) < 1e-9 && Math.Abs(n.Y) < 1e-9) n = new XYZ(0, 0, Math.Sign(n.Z));
            bool nearZ = Math.Abs(n.X) < 1.0 / 64.0 && Math.Abs(n.Y) < 1.0 / 64.0;
            ax = Unit(CrossProduct(nearZ ? new XYZ(0, 1, 0) : new XYZ(0, 0, 1), n));
            ay = Unit(CrossProduct(n, ax));
        }

        /// <summary>
        /// Transform for the coordinates stored in <paramref name="ent"/>: objects defined in their own
        /// plane (extrusion direction, elevation) are mapped to the world first.
        /// </summary>
        internal static Xform2D ForEntityPlane(Entity ent, Xform2D xf)
        {
            XYZ n;
            double z;
            switch (ent)
            {
                case Circle c: n = c.Normal; z = c.Center.Z; break; // Arc derives from Circle
                case LwPolyline lp: n = lp.Normal; z = lp.Elevation; break;
                case Polyline2D p2: n = p2.Normal; z = p2.Elevation; break;
                case TextEntity te: n = te.Normal; z = te.InsertPoint.Z; break;
                case Solid so: n = so.Normal; z = so.FirstCorner.Z; break;
                case Hatch ha: n = ha.Normal; z = ha.Elevation; break;
                case Shape sh: n = sh.Normal; z = sh.InsertionPoint.Z; break;
                case MText mt: n = new XYZ(0, 0, 1); z = mt.InsertPoint.Z; break;
                default: return xf;
            }
            bool plan = IsPlanNormal(n) || (n.X == 0 && n.Y == 0 && n.Z == 0);
            if (plan && !xf.IsTilted) return xf;
            var m = plan ? xf : Multiply(xf, FromOcs(n));
            m.Dx += m.M13 * z;
            m.Dy += m.M23 * z;
            m.Dz += m.M33 * z;
            return m;
        }

        public XY Apply(double x, double y) =>
            new XY(M11 * x + M12 * y + Dx, M21 * x + M22 * y + Dy);

        public XY Apply(XY pt) => Apply(pt.X, pt.Y);

        public void ApplyD(double x, double y, out double ox, out double oy)
        {
            ox = M11 * x + M12 * y + Dx;
            oy = M21 * x + M22 * y + Dy;
        }

        public double Determinant => M11 * M22 - M12 * M21;
        public double ScaleApprox => IsTilted
            ? Math.Sqrt(Math.Max(M11 * M11 + M12 * M12 + M13 * M13, M21 * M21 + M22 * M22 + M23 * M23))
            : Math.Sqrt(Math.Abs(Determinant));
        internal bool PreservesCircles
        {
            get
            {
                double xx = M11 * M11 + M21 * M21, yy = M12 * M12 + M22 * M22;
                double xy = M11 * M12 + M21 * M22;
                return xx > 0 && Math.Abs(xx - yy) <= 1e-13 * xx && Math.Abs(xy) <= 1e-13 * xx;
            }
        }
        public bool IsMirrored => Determinant < 0;

        public Box2D TransformBox(Box2D b)
        {
            if (!b.IsValid) return Box2D.Empty;
            var res = Box2D.Empty;
            res.Include(Apply(b.MinX, b.MinY));
            res.Include(Apply(b.MaxX, b.MinY));
            res.Include(Apply(b.MaxX, b.MaxY));
            res.Include(Apply(b.MinX, b.MaxY));
            return res;
        }

        public double ApplyAngle(double angleRad)
        {
            double c = Math.Cos(angleRad);
            double s = Math.Sin(angleRad);
            double tx = M11 * c + M12 * s;
            double ty = M21 * c + M22 * s;
            return Math.Atan2(ty, tx);
        }

        public static Xform2D Translation(double dx, double dy) =>
            new Xform2D { M11 = 1.0, M22 = 1.0, M33 = 1.0, Dx = dx, Dy = dy };

        internal static double InsertScale(double scale) => Math.Abs(scale) < 1e-8 ? 1 : scale;

        public static Xform2D FromInsert(Insert ins)
        {
            double cos = Math.Cos(ins.Rotation);
            double sin = Math.Sin(ins.Rotation);
            double sx = InsertScale(ins.XScale);
            double sy = InsertScale(ins.YScale);
            double bx = ins.Block?.BlockEntity?.BasePoint.X ?? 0.0;
            double by = ins.Block?.BlockEntity?.BasePoint.Y ?? 0.0;

            double a = cos * sx;
            double b = -sin * sy;
            double c = sin * sx;
            double d = cos * sy;
            double sz = InsertScale(ins.ZScale);
            var local = new Xform2D
            {
                M11 = a,
                M12 = b,
                M21 = c,
                M22 = d,
                Dx = ins.InsertPoint.X - (a * bx + b * by),
                Dy = ins.InsertPoint.Y - (c * bx + d * by),
                M33 = sz,
                Dz = ins.InsertPoint.Z - sz * (ins.Block?.BlockEntity?.BasePoint.Z ?? 0.0)
            };
            // The insertion point and rotation are stored in object coordinates (mirrored blocks have normal 0,0,-1).
            return IsPlanNormal(ins.Normal) ? local : Multiply(FromOcs(ins.Normal), local);
        }

        /// <summary>
        /// Maps ModelSpace coordinates into PaperSpace coordinates through a PaperSpace Viewport.
        /// </summary>
        public static bool TryFromViewport(Viewport vp, out Xform2D modelToPaper, out Box2D paperClipBox)
        {
            modelToPaper = Identity;
            paperClipBox = Box2D.Empty;
            if (vp == null || vp.RepresentsPaper || vp.Width <= 1e-6 || vp.Height <= 1e-6 || vp.ViewHeight <= 1e-6)
                return false;

            double scale = vp.Height / vp.ViewHeight;
            if (scale <= 1e-9 || scale > 1e6) return false;

            // Display coordinates of a model point: axes perpendicular to the view direction, origin at the
            // view target, turned by the twist angle. The viewport centre shows the point ViewCenter.
            XYZ ax = new XYZ(1, 0, 0), ay = new XYZ(0, 1, 0);
            var dir = vp.ViewDirection;
            bool noDirection = Math.Abs(dir.X) + Math.Abs(dir.Y) + Math.Abs(dir.Z) < 1e-12;
            if (!noDirection && (dir.Z < 0 || Math.Abs(dir.X) + Math.Abs(dir.Y) > 1e-9 * Math.Abs(dir.Z)))
                ArbitraryAxes(dir, out ax, out ay, out _);

            double cos = Math.Cos(vp.TwistAngle), sin = Math.Sin(vp.TwistAngle);
            var m = new Xform2D
            {
                M11 = scale * (cos * ax.X - sin * ay.X),
                M12 = scale * (cos * ax.Y - sin * ay.Y),
                M13 = scale * (cos * ax.Z - sin * ay.Z),
                M21 = scale * (sin * ax.X + cos * ay.X),
                M22 = scale * (sin * ax.Y + cos * ay.Y),
                M23 = scale * (sin * ax.Z + cos * ay.Z),
                M33 = 1.0
            };
            var target = m.Apply(vp.ViewTarget);
            m.Dx = vp.Center.X - target.X - scale * vp.ViewCenter.X;
            m.Dy = vp.Center.Y - target.Y - scale * vp.ViewCenter.Y;
            modelToPaper = m;

            paperClipBox = new Box2D(
                vp.Center.X - vp.Width * 0.5,
                vp.Center.Y - vp.Height * 0.5,
                vp.Center.X + vp.Width * 0.5,
                vp.Center.Y + vp.Height * 0.5);
            return true;
        }

        public static Xform2D Multiply(Xform2D parent, Xform2D child)
        {
            return new Xform2D
            {
                M11 = parent.M11 * child.M11 + parent.M12 * child.M21 + parent.M13 * child.M31,
                M12 = parent.M11 * child.M12 + parent.M12 * child.M22 + parent.M13 * child.M32,
                M21 = parent.M21 * child.M11 + parent.M22 * child.M21 + parent.M23 * child.M31,
                M22 = parent.M21 * child.M12 + parent.M22 * child.M22 + parent.M23 * child.M32,
                Dx = parent.M11 * child.Dx + parent.M12 * child.Dy + parent.M13 * child.Dz + parent.Dx,
                Dy = parent.M21 * child.Dx + parent.M22 * child.Dy + parent.M23 * child.Dz + parent.Dy,
                M13 = parent.M11 * child.M13 + parent.M12 * child.M23 + parent.M13 * child.M33,
                M23 = parent.M21 * child.M13 + parent.M22 * child.M23 + parent.M23 * child.M33,
                M31 = parent.M31 * child.M11 + parent.M32 * child.M21 + parent.M33 * child.M31,
                M32 = parent.M31 * child.M12 + parent.M32 * child.M22 + parent.M33 * child.M32,
                M33 = parent.M31 * child.M13 + parent.M32 * child.M23 + parent.M33 * child.M33,
                Dz = parent.M31 * child.Dx + parent.M32 * child.Dy + parent.M33 * child.Dz + parent.Dz
            };
        }

        public bool TryInvert(out Xform2D inverse)
        {
            double det = Determinant;
            if (IsTilted || Math.Abs(det) < 1e-12 || double.IsNaN(det) || double.IsInfinity(det))
            {
                inverse = Identity;
                return false;
            }
            double invDet = 1.0 / det;
            double m11 = M22 * invDet;
            double m12 = -M12 * invDet;
            double m21 = -M21 * invDet;
            double m22 = M11 * invDet;
            inverse = new Xform2D
            {
                M11 = m11,
                M12 = m12,
                M21 = m21,
                M22 = m22,
                Dx = -(m11 * Dx + m12 * Dy),
                Dy = -(m21 * Dx + m22 * Dy)
            };
            return true;
        }
    }

    // The bulge belongs to the outgoing segment, including the closing edge.
    internal readonly struct PolylinePath2D
    {
        private readonly LwPolyline lightweight;
        private readonly Polyline2D classic;

        internal PolylinePath2D(Entity entity)
        {
            lightweight = entity as LwPolyline;
            classic = entity as Polyline2D;
        }

        internal int Count => lightweight?.Vertices?.Count ?? classic?.Vertices?.Count ?? 0;
        internal bool IsClosed => lightweight?.IsClosed ?? classic?.IsClosed ?? false;
        internal int Segments => Count < 2 ? 0 : Count - (IsClosed ? 0 : 1);
        internal XY Point(int i)
        {
            if (lightweight != null) return lightweight.Vertices[i].Location;
            var p = classic.Vertices[i].Location;
            return new XY(p.X, p.Y);
        }
        internal double Bulge(int i) => lightweight != null ? lightweight.Vertices[i].Bulge : classic.Vertices[i].Bulge;
    }

    internal static class GeometryMath2D
    {
        public static double DegToRad(double deg) => deg * Math.PI / 180.0;
        public static double RadToDeg(double rad) => rad * 180.0 / Math.PI;

        public static double Distance(XY a, XY b)
        {
            double dx = b.X - a.X;
            double dy = b.Y - a.Y;
            return Math.Sqrt(dx * dx + dy * dy);
        }

        public static bool TryGetBulgeArcParams(
            XY p1, XY p2, double bulge,
            out XY center, out double radius, out double startAngle, out double sweepAngle)
        {
            center = XY.Zero;
            radius = 0;
            startAngle = 0;
            sweepAngle = 0;

            if (Math.Abs(bulge) < 1e-7) return false;
            double dx = p2.X - p1.X;
            double dy = p2.Y - p1.Y;
            double chord = Math.Sqrt(dx * dx + dy * dy);
            if (chord < 1e-8) return false;

            sweepAngle = 4.0 * Math.Atan(bulge); // signed: >0 CCW, <0 CW
            double halfTheta = Math.Abs(sweepAngle) * 0.5;
            double sinHalf = Math.Sin(halfTheta);
            if (sinHalf < 1e-9) return false;

            radius = chord / (2.0 * sinHalf);
            // Distance from chord midpoint to center along left normal (for bulge > 0 and theta < pi)
            double cotHalf = (1.0 - bulge * bulge) / (2.0 * bulge);
            double mx = (p1.X + p2.X) * 0.5;
            double my = (p1.Y + p2.Y) * 0.5;
            double nx = -dy / chord;
            double ny = dx / chord;
            double offset = (chord * 0.5) * cotHalf;

            center = new XY(mx + nx * offset, my + ny * offset);
            startAngle = Math.Atan2(p1.Y - center.Y, p1.X - center.X);
            return true;
        }

        public static List<XY> SampleBulgeSegment(XY p1, XY p2, double bulge, int arcStepsPerHalfCircle = 16)
        {
            var pts = new List<XY> { p1 };
            if (!TryGetBulgeArcParams(p1, p2, bulge, out XY center, out double radius, out double startAngle, out double sweep))
            {
                pts.Add(p2);
                return pts;
            }

            int steps = Math.Max(4, (int)Math.Ceiling(Math.Abs(sweep) / Math.PI * arcStepsPerHalfCircle));
            for (int i = 1; i < steps; i++)
            {
                double a = startAngle + sweep * i / steps;
                pts.Add(new XY(center.X + radius * Math.Cos(a), center.Y + radius * Math.Sin(a)));
            }
            pts.Add(p2);
            return pts;
        }

        public static List<XY> SampleLwPolyline(LwPolyline pl, int arcStepsPerHalfCircle = 16)
        {
            var res = new List<XY>();
            if (pl?.Vertices == null || pl.Vertices.Count == 0) return res;
            int n = pl.Vertices.Count;
            if (n == 1)
            {
                res.Add(pl.Vertices[0].Location);
                return res;
            }

            int segs = pl.IsClosed ? n : n - 1;
            res.Add(pl.Vertices[0].Location);
            for (int i = 0; i < segs; i++)
            {
                var v1 = pl.Vertices[i];
                var v2 = pl.Vertices[(i + 1) % n];
                if (Math.Abs(v1.Bulge) > 1e-7)
                {
                    var sub = SampleBulgeSegment(v1.Location, v2.Location, v1.Bulge, arcStepsPerHalfCircle);
                    for (int k = 1; k < sub.Count; k++)
                        res.Add(sub[k]);
                }
                else
                {
                    res.Add(v2.Location);
                }
            }
            return res;
        }

        public static double ComputeBulgeSegmentLength(XY a, XY b, double bulge)
        {
            double chord = Distance(a, b);
            if (Math.Abs(bulge) > 1e-7 && chord > 1e-9)
            {
                double theta = 4.0 * Math.Atan(Math.Abs(bulge));
                double r = chord / (2.0 * Math.Sin(theta * 0.5));
                return r * theta;
            }
            return chord;
        }

        public static double ComputeExactLwPolylineLength(LwPolyline pl)
        {
            if (pl?.Vertices == null || pl.Vertices.Count < 2) return 0.0;
            double total = 0.0;
            int n = pl.Vertices.Count;
            int segs = pl.IsClosed ? n : n - 1;
            for (int i = 0; i < segs; i++)
            {
                var a = pl.Vertices[i];
                var b = pl.Vertices[(i + 1) % n];
                total += ComputeBulgeSegmentLength(a.Location, b.Location, a.Bulge);
            }
            return total;
        }

        /// <summary>
        /// Exact area of a closed LwPolyline accounting for circular arc segments defined by vertex Bulge.
        /// </summary>
        public static double ComputeExactLwPolylineArea(LwPolyline pl)
        {
            if (pl?.Vertices == null || pl.Vertices.Count < 2 || !pl.IsClosed)
                return 0.0;

            int n = pl.Vertices.Count;
            if (n == 2 && Math.Abs(pl.Vertices[0].Bulge) < 1e-7 && Math.Abs(pl.Vertices[1].Bulge) < 1e-7)
                return 0.0;

            double signedDoubleArea = 0.0;
            double bulgeSegmentsArea = 0.0;
            XY origin = pl.Vertices[0].Location;

            for (int i = 0; i < n; i++)
            {
                var v1 = pl.Vertices[i];
                var v2 = pl.Vertices[(i + 1) % n];
                var a = v1.Location;
                var b = v2.Location;
                signedDoubleArea += LocalCross(origin, a, b);

                if (Math.Abs(v1.Bulge) > 1e-7)
                {
                    double chord = Distance(a, b);
                    if (chord > 1e-9)
                    {
                        // Signed circular segment area: + for CCW bulge (>0), - for CW bulge (<0)
                        double theta = 4.0 * Math.Atan(v1.Bulge); // signed
                        double absTheta = Math.Abs(theta);
                        double r = chord / (2.0 * Math.Sin(absTheta * 0.5));
                        double segArea = 0.5 * r * r * (absTheta - Math.Sin(absTheta));
                        bulgeSegmentsArea += Math.Sign(v1.Bulge) * segArea;
                    }
                }
            }

            return Math.Abs(0.5 * signedDoubleArea + bulgeSegmentsArea);
        }

        public static List<XY> SampleArc(XY center, double radius, double startRad, double endRad, bool ccw = true, int stepsPerCircle = 48)
        {
            var pts = new List<XY>();
            if (radius <= 1e-9) return pts;
            double sweep = PositiveSweep(ccw ? endRad - startRad : startRad - endRad);
            if (double.IsNaN(sweep)) return pts;
            if (!ccw) sweep = -sweep;

            int steps = Math.Max(6, (int)Math.Ceiling(Math.Abs(sweep) / (2.0 * Math.PI) * stepsPerCircle));
            for (int i = 0; i <= steps; i++)
            {
                double a = startRad + sweep * i / steps;
                pts.Add(new XY(center.X + radius * Math.Cos(a), center.Y + radius * Math.Sin(a)));
            }
            return pts;
        }

        internal static bool TryEllipseFrame(Ellipse el, Xform2D xf, out Xform2D frame,
            out double start, out double sweep)
        {
            var u = el.MajorAxisEndPoint;
            double ratio = el.RadiusRatio * (el.Normal.Z < 0 ? -1 : 1);
            frame = Xform2D.Multiply(xf, new Xform2D
            {
                M11 = u.X, M21 = u.Y, M12 = -u.Y * ratio, M22 = u.X * ratio,
                Dx = el.Center.X, Dy = el.Center.Y
            });
            start = el.IsFullEllipse ? 0 : el.StartParameter;
            sweep = el.IsFullEllipse ? 2 * Math.PI : PositiveSweep(el.EndParameter - start);
            return el.Normal.X == 0 && el.Normal.Y == 0 && u.Z == 0 &&
                frame.Determinant != 0 && !double.IsNaN(frame.Determinant) && !double.IsInfinity(frame.Determinant);
        }

        /// <summary>Ellipse points mapped by <paramref name="xf"/>, for any orientation of its plane.</summary>
        internal static List<XY> ProjectEllipse(Ellipse el, Xform2D xf, int fullTurnSteps)
        {
            var c = el.Center;
            var u = el.MajorAxisEndPoint;
            Xform2D.ArbitraryAxes(el.Normal, out _, out _, out var n);
            var v = Xform2D.CrossProduct(n, u);
            double t0 = el.IsFullEllipse ? 0.0 : el.StartParameter;
            double sweep = el.IsFullEllipse ? 2 * Math.PI : PositiveSweep(el.EndParameter - t0);
            int steps = Math.Max(4, (int)Math.Ceiling(fullTurnSteps * sweep / (2 * Math.PI)));
            var pts = new List<XY>(steps + 1);
            for (int i = 0; i <= steps; i++)
            {
                double t = t0 + sweep * i / steps, cos = Math.Cos(t), sin = Math.Sin(t) * el.RadiusRatio;
                pts.Add(xf.Apply(new XYZ(c.X + u.X * cos + v.X * sin, c.Y + u.Y * cos + v.Y * sin, c.Z + u.Z * cos + v.Z * sin)));
            }
            return pts;
        }

        public static List<XY> SampleEllipse(Ellipse el, int steps = 64)
        {
            var pts = new List<XY>();
            if (el == null) return pts;
            try
            {
                var verts = el.PolygonalVertexes(Math.Max(16, steps));
                if (verts != null && verts.Count >= 2)
                {
                    foreach (var v in verts)
                        pts.Add(new XY(v.X, v.Y));
                    if (el.IsFullEllipse && Distance(pts[0], pts[pts.Count - 1]) > 1e-6)
                        pts.Add(pts[0]);
                    return pts;
                }
            }
            catch { }

            double ux = el.MajorAxisEndPoint.X;
            double uy = el.MajorAxisEndPoint.Y;
            double major = Math.Sqrt(ux * ux + uy * uy);
            if (major < 1e-9) return pts;
            double minor = major * Math.Max(1e-4, el.RadiusRatio);
            double rot = Math.Atan2(uy, ux);
            double cosR = Math.Cos(rot), sinR = Math.Sin(rot);

            double t0 = el.IsFullEllipse ? 0.0 : el.StartParameter;
            double t1 = el.IsFullEllipse ? 2.0 * Math.PI : el.EndParameter;
            if (t1 <= t0) t1 += 2.0 * Math.PI;

            int n = Math.Max(16, steps);
            for (int i = 0; i <= n; i++)
            {
                double t = t0 + (t1 - t0) * i / n;
                double lx = major * Math.Cos(t);
                double ly = minor * Math.Sin(t);
                pts.Add(new XY(
                    el.Center.X + lx * cosR - ly * sinR,
                    el.Center.Y + lx * sinR + ly * cosR));
            }
            return pts;
        }

        public static List<XY> SampleSpline(Spline spl, int precision = 64)
        {
            var pts = new List<XY>();
            if (spl == null) return pts;

            // Compute convex-hull bounding envelope from ControlPoints (or FitPoints).
            // ACadSharp's TryPolygonalVertexes() has a known bug on knots with ~1e-14 floating-point noise
            // where vertex #0 evaluates outside [knots[degree], knots[nCtrl]] and emits a bogus (0,0) spike!
            var hullBox = Box2D.Empty;
            if (spl.ControlPoints != null && spl.ControlPoints.Count > 0)
            {
                foreach (var cp in spl.ControlPoints)
                    if (!double.IsNaN(cp.X) && !double.IsInfinity(cp.X) && !double.IsNaN(cp.Y) && !double.IsInfinity(cp.Y))
                        hullBox.Include(cp.X, cp.Y);
            }
            else if (spl.FitPoints != null && spl.FitPoints.Count > 0)
            {
                foreach (var fp in spl.FitPoints)
                    if (!double.IsNaN(fp.X) && !double.IsInfinity(fp.X) && !double.IsNaN(fp.Y) && !double.IsInfinity(fp.Y))
                        hullBox.Include(fp.X, fp.Y);
            }
            Box2D safeHull = Box2D.Empty;
            if (hullBox.IsValid)
            {
                double margin = Math.Max(2.0, Math.Max(hullBox.Width, hullBox.Height) * 0.5);
                safeHull = hullBox.Inflate(margin, margin);
            }

            try
            {
                if (spl.TryPolygonalVertexes(Math.Max(16, precision), out var poly) && poly != null && poly.Count >= 2)
                {
                    bool allValid = true;
                    foreach (var p in poly)
                    {
                        if (double.IsNaN(p.X) || double.IsInfinity(p.X) || double.IsNaN(p.Y) || double.IsInfinity(p.Y) ||
                            (safeHull.IsValid && !safeHull.Contains(p.X, p.Y)))
                        {
                            allValid = false;
                            break;
                        }
                    }
                    if (allValid)
                    {
                        foreach (var p in poly)
                            pts.Add(new XY(p.X, p.Y));
                        return pts;
                    }
                }
            }
            catch { }

            // Pure C# De Boor B-spline / NURBS evaluation when ACadSharp polygonal helper skips or emits bogus spikes
            if (spl.ControlPoints != null && spl.ControlPoints.Count >= 2)
            {
                int nCtrl = spl.ControlPoints.Count;
                int degree = Math.Max(1, Math.Min(spl.Degree > 0 ? spl.Degree : 3, nCtrl - 1));
                IList<double> knots = (spl.Knots != null && spl.Knots.Count == nCtrl + degree + 1)
                    ? spl.Knots
                    : BuildClampedUniformKnots(nCtrl, degree);

                double uMin = knots[degree];
                double uMax = knots[nCtrl];
                if (uMax > uMin + 1e-9)
                {
                    bool hasWeights = spl.Weights != null && spl.Weights.Count == nCtrl;
                    int samples = Math.Max(16, precision);
                    for (int s = 0; s <= samples; s++)
                    {
                        double u = (s == samples) ? (uMax - 1e-11) : (uMin + (uMax - uMin) * s / samples);
                        var ev = EvaluateDeBoor2D(u, degree, knots, spl.ControlPoints, hasWeights ? spl.Weights : null);
                        if (!double.IsNaN(ev.X) && !double.IsInfinity(ev.X) && !double.IsNaN(ev.Y) && !double.IsInfinity(ev.Y) &&
                            (!safeHull.IsValid || safeHull.Contains(ev.X, ev.Y)))
                        {
                            pts.Add(ev);
                        }
                    }
                    if (pts.Count >= 2)
                    {
                        pts[pts.Count - 1] = new XY(spl.ControlPoints[nCtrl - 1].X, spl.ControlPoints[nCtrl - 1].Y);
                        return pts;
                    }
                    pts.Clear();
                }

                foreach (var cp in spl.ControlPoints)
                    pts.Add(new XY(cp.X, cp.Y));
                return pts;
            }

            if (spl.FitPoints != null && spl.FitPoints.Count >= 2)
            {
                // Catmull-Rom smooth interpolation through FitPoints
                var fp = spl.FitPoints;
                int segSteps = Math.Max(4, precision / Math.Max(1, fp.Count - 1));
                for (int i = 0; i < fp.Count - 1; i++)
                {
                    var p0 = fp[Math.Max(0, i - 1)];
                    var p1 = fp[i];
                    var p2 = fp[i + 1];
                    var p3 = fp[Math.Min(fp.Count - 1, i + 2)];
                    for (int k = 0; k < segSteps; k++)
                    {
                        double t = (double)k / segSteps;
                        double t2 = t * t, t3 = t2 * t;
                        double x = 0.5 * ((2 * p1.X) + (-p0.X + p2.X) * t +
                                          (2 * p0.X - 5 * p1.X + 4 * p2.X - p3.X) * t2 +
                                          (-p0.X + 3 * p1.X - 3 * p2.X + p3.X) * t3);
                        double y = 0.5 * ((2 * p1.Y) + (-p0.Y + p2.Y) * t +
                                          (2 * p0.Y - 5 * p1.Y + 4 * p2.Y - p3.Y) * t2 +
                                          (-p0.Y + 3 * p1.Y - 3 * p2.Y + p3.Y) * t3);
                        pts.Add(new XY(x, y));
                    }
                }
                pts.Add(new XY(fp[fp.Count - 1].X, fp[fp.Count - 1].Y));
            }
            return pts;
        }

        private static List<double> BuildClampedUniformKnots(int nCtrl, int degree)
        {
            int m = nCtrl + degree + 1;
            var knots = new List<double>(m);
            int internalCount = nCtrl - degree;
            for (int i = 0; i < m; i++)
            {
                if (i <= degree) knots.Add(0.0);
                else if (i >= nCtrl) knots.Add(1.0);
                else knots.Add((double)(i - degree) / internalCount);
            }
            return knots;
        }

        private static XY EvaluateDeBoor2D(double u, int p, IList<double> knots, IList<XYZ> ctrl, IList<double> weights)
        {
            int n = ctrl.Count - 1;
            int k = p;
            for (int i = p; i <= n; i++)
            {
                if (u >= knots[i] && u < knots[i + 1])
                {
                    k = i;
                    break;
                }
            }

            var dx = new double[p + 1];
            var dy = new double[p + 1];
            var dw = new double[p + 1];
            for (int j = 0; j <= p; j++)
            {
                int idx = Math.Max(0, Math.Min(n, j + k - p));
                double w = (weights != null && weights[idx] > 1e-9) ? weights[idx] : 1.0;
                dx[j] = ctrl[idx].X * w;
                dy[j] = ctrl[idx].Y * w;
                dw[j] = w;
            }

            for (int r = 1; r <= p; r++)
            {
                for (int j = p; j >= r; j--)
                {
                    int left = j + k - p;
                    int right = j + 1 + k - r;
                    double denom = knots[right] - knots[left];
                    double alpha = Math.Abs(denom) < 1e-12 ? 0.0 : (u - knots[left]) / denom;
                    dx[j] = (1.0 - alpha) * dx[j - 1] + alpha * dx[j];
                    dy[j] = (1.0 - alpha) * dy[j - 1] + alpha * dy[j];
                    dw[j] = (1.0 - alpha) * dw[j - 1] + alpha * dw[j];
                }
            }

            if (Math.Abs(dw[p]) < 1e-12)
            {
                int safeIdx = Math.Max(0, Math.Min(n, k));
                return new XY(ctrl[safeIdx].X, ctrl[safeIdx].Y);
            }
            double invW = 1.0 / dw[p];
            return new XY(dx[p] * invW, dy[p] * invW);
        }

        /// <summary>
        /// Estimates oriented 2D bounding box of single-line or multi-line CAD text in world coordinates.
        /// </summary>
        public static Obb2D EstimateTextObb(
            string plainText,
            XY anchor,
            double capHeight,
            double widthFactor,
            double rotationRad,
            AttachmentPointType attachment = AttachmentPointType.BottomLeft,
            double wrapWidth = 0.0)
        {
            return AiDwgCore.Core.TextMetrics.ComputeTextObb(
                plainText, anchor, capHeight, widthFactor, rotationRad, attachment, wrapWidth);
        }

        public static AttachmentPointType MapTextAlignToAttachment(
            TextHorizontalAlignment hAlign,
            TextVerticalAlignmentType vAlign)
        {
            int col = 0; // 0=Left, 1=Center, 2=Right
            if (hAlign == TextHorizontalAlignment.Center || hAlign == TextHorizontalAlignment.Middle) col = 1;
            else if (hAlign == TextHorizontalAlignment.Right) col = 2;

            int row = 2; // 0=Top, 1=Middle, 2=Bottom
            if (vAlign == TextVerticalAlignmentType.Top) row = 0;
            else if (vAlign == TextVerticalAlignmentType.Middle || hAlign == TextHorizontalAlignment.Middle) row = 1;

            if (row == 0) return col == 0 ? AttachmentPointType.TopLeft : (col == 1 ? AttachmentPointType.TopCenter : AttachmentPointType.TopRight);
            if (row == 1) return col == 0 ? AttachmentPointType.MiddleLeft : (col == 1 ? AttachmentPointType.MiddleCenter : AttachmentPointType.MiddleRight);
            return col == 0 ? AttachmentPointType.BottomLeft : (col == 1 ? AttachmentPointType.BottomCenter : AttachmentPointType.BottomRight);
        }

        internal static void IncludeArcExtrema(ref Box2D box, Xform2D xf, XY center, double radius,
            double start, double sweep)
        {
            // An affine image has coordinates A cos(t) + B sin(t) + C. Each derivative
            // vanishes at atan2(B,A) and its antipode. Keep only angles on the signed arc.
            double xAngle = Math.Atan2(xf.M12, xf.M11), yAngle = Math.Atan2(xf.M22, xf.M21);
            for (int i = 0; i < 4; i++)
            {
                double t = (i < 2 ? xAngle : yAngle) + (i % 2) * Math.PI;
                if (OnSweep(t, start, sweep))
                    box.Include(xf.Apply(center.X + radius * Math.Cos(t), center.Y + radius * Math.Sin(t)));
            }
        }

        internal static bool OnSweep(double angle, double start, double sweep)
        {
            double distance = (sweep < 0 ? start - angle : angle - start) % (2 * Math.PI);
            if (distance < 0) distance += 2 * Math.PI;
            return distance <= Math.Abs(sweep) + 1e-12 || distance >= 2 * Math.PI - 1e-12;
        }

        internal static double ArcSweep(Arc arc) => PositiveSweep(arc.EndAngle - arc.StartAngle);

        private static double PositiveSweep(double radians)
        {
            double sweep = radians % (2 * Math.PI);
            return sweep <= 0 ? sweep + 2 * Math.PI : sweep;
        }

        public static Box2D ComputeEntityBounds(Entity ent, Xform2D xf, int depth = 0)
        {
            var box = Box2D.Empty;
            if (ent == null || depth > 6) return box;
            if (ent.IsInvisible) return box;
            if (ent is AttributeDefinition && depth > 0) return box;
            // Infinite construction rays/xlines have no finite extent — never let them explode drawing bounds!
            if (ent is XLine || ent is Ray) return box;

            xf = Xform2D.ForEntityPlane(ent, xf);
            void Add(double x, double y) => box.Include(xf.Apply(x, y));

            if (ent is Line ln)
            {
                box.Include(xf.Apply(ln.StartPoint));
                box.Include(xf.Apply(ln.EndPoint));
            }
            else if (ent is LwPolyline || ent is Polyline2D)
            {
                var path = new PolylinePath2D(ent);
                int count = path.Count, segments = path.Segments;
                for (int i = 0; i < count; i++)
                {
                    var vertex = path.Point(i);
                    box.Include(xf.Apply(vertex));
                    if (i >= segments || path.Bulge(i) == 0) continue;
                    if (TryGetBulgeArcParams(vertex, path.Point((i + 1) % count), path.Bulge(i),
                        out var center, out double radius, out double start, out double sweep))
                        IncludeArcExtrema(ref box, xf, center, radius, start, sweep);
                }
            }
            else if (ent is Polyline3D p3 && p3.Vertices != null)
            {
                foreach (var v in p3.Vertices)
                    Add(v.Location.X, v.Location.Y);
            }
            else if (ent is Arc a)
            {
                if (a.Radius > 0 && a.Radius < 1e7 && !double.IsNaN(a.Radius) && !double.IsInfinity(a.Radius))
                {
                    Add(a.Center.X + a.Radius * Math.Cos(a.StartAngle), a.Center.Y + a.Radius * Math.Sin(a.StartAngle));
                    Add(a.Center.X + a.Radius * Math.Cos(a.EndAngle), a.Center.Y + a.Radius * Math.Sin(a.EndAngle));
                    IncludeArcExtrema(ref box, xf, new XY(a.Center.X, a.Center.Y), a.Radius, a.StartAngle, ArcSweep(a));
                }
            }
            else if (ent is Circle c)
            {
                if (c.Radius > 0 && c.Radius < 1e7 && !double.IsNaN(c.Radius) && !double.IsInfinity(c.Radius))
                {
                    IncludeArcExtrema(ref box, xf, new XY(c.Center.X, c.Center.Y), c.Radius, 0, 2 * Math.PI);
                }
            }
            else if (ent is Ellipse el)
            {
                if (TryEllipseFrame(el, xf, out var frame, out double start, out double sweep))
                {
                    box.Include(frame.Apply(Math.Cos(start), Math.Sin(start)));
                    box.Include(frame.Apply(Math.Cos(start + sweep), Math.Sin(start + sweep)));
                    IncludeArcExtrema(ref box, frame, XY.Zero, 1, start, sweep);
                }
                else
                    foreach (var pt in ProjectEllipse(el, xf, 64))
                        box.Include(pt);
            }
            else if (ent is Spline spl)
            {
                foreach (var pt in SampleSpline(spl, 32))
                    Add(pt.X, pt.Y);
            }
            else if (ent is Point ptEnt)
            {
                Add(ptEnt.Location.X, ptEnt.Location.Y);
            }
            else if (ent is Solid sol)
            {
                Add(sol.FirstCorner.X, sol.FirstCorner.Y);
                Add(sol.SecondCorner.X, sol.SecondCorner.Y);
                Add(sol.ThirdCorner.X, sol.ThirdCorner.Y);
                Add(sol.FourthCorner.X, sol.FourthCorner.Y);
            }
            else if (ent is CadWipeoutBase wo && wo.ClipBoundaryVertices != null)
            {
                double ux = wo.UVector.X, uy = wo.UVector.Y;
                double vx = wo.VVector.X, vy = wo.VVector.Y;
                foreach (var cv in wo.ClipBoundaryVertices)
                {
                    double px = wo.InsertPoint.X + (cv.X + 0.5) * ux + (0.5 - cv.Y) * vx;
                    double py = wo.InsertPoint.Y + (cv.X + 0.5) * uy + (0.5 - cv.Y) * vy;
                    Add(px, py);
                }
            }
            else if (ent is Hatch h && h.Paths != null)
            {
                foreach (var bp in h.Paths)
                {
                    if (bp == null) continue;
                    bool gotAny = false;
                    bool hasComplexEdge = bp.Edges != null && bp.Edges.Any(e =>
                        (e is Hatch.BoundaryPath.Arc a && !a.CounterClockWise) ||
                        e is Hatch.BoundaryPath.Ellipse ||
                        e is Hatch.BoundaryPath.Spline);
                    if (!hasComplexEdge)
                    {
                        try
                        {
                            foreach (var p in bp.GetPoints(16))
                            {
                                Add(p.X, p.Y);
                                gotAny = true;
                            }
                        }
                        catch { }
                    }
                    if (bp.Edges != null)
                    {
                        foreach (var edge in bp.Edges)
                        {
                            if (edge is Hatch.BoundaryPath.Line hLnEdge)
                            {
                                Add(hLnEdge.Start.X, hLnEdge.Start.Y);
                                Add(hLnEdge.End.X, hLnEdge.End.Y);
                                gotAny = true;
                            }
                            else if (edge is Hatch.BoundaryPath.Arc hArcEdge)
                            {
                                double a0 = hArcEdge.CounterClockWise ? hArcEdge.StartAngle : (2.0 * Math.PI - hArcEdge.StartAngle);
                                double a1 = hArcEdge.CounterClockWise ? hArcEdge.EndAngle : (2.0 * Math.PI - hArcEdge.EndAngle);
                                foreach (var ap in SampleArc(hArcEdge.Center, hArcEdge.Radius, a0, a1, hArcEdge.CounterClockWise, 16))
                                {
                                    Add(ap.X, ap.Y);
                                    gotAny = true;
                                }
                            }
                            else if (edge is Hatch.BoundaryPath.Polyline hPlEdge && hPlEdge.Vertices != null)
                            {
                                foreach (var v in hPlEdge.Vertices) { Add(v.X, v.Y); gotAny = true; }
                            }
                            else if (edge is Hatch.BoundaryPath.Ellipse hEllEdge)
                            {
                                double rx = Math.Sqrt(hEllEdge.MajorAxisEndPoint.X * hEllEdge.MajorAxisEndPoint.X +
                                                      hEllEdge.MajorAxisEndPoint.Y * hEllEdge.MajorAxisEndPoint.Y);
                                double r = Math.Max(rx, rx * Math.Max(0.01, hEllEdge.RadiusRatio));
                                Add(hEllEdge.Center.X - r, hEllEdge.Center.Y - r);
                                Add(hEllEdge.Center.X + r, hEllEdge.Center.Y + r);
                                gotAny = true;
                            }
                            else if (edge is Hatch.BoundaryPath.Spline hSplEdge)
                            {
                                if (hSplEdge.ControlPoints != null)
                                    foreach (var cp in hSplEdge.ControlPoints) { Add(cp.X, cp.Y); gotAny = true; }
                                if (hSplEdge.FitPoints != null)
                                    foreach (var fp in hSplEdge.FitPoints) { Add(fp.X, fp.Y); gotAny = true; }
                            }
                        }
                    }
                    if (!gotAny)
                    {
                        try
                        {
                            var bb = bp.GetBoundingBox();
                            if (bb.Extent == BoundingBoxExtent.Finite || bb.Extent == BoundingBoxExtent.Point)
                            {
                                Add(bb.Min.X, bb.Min.Y);
                                Add(bb.Max.X, bb.Max.Y);
                            }
                        }
                        catch { }
                    }
                }
            }
            else if (ent is TextEntity te)
            {
                if (!string.IsNullOrWhiteSpace(te.Value))
                {
                    AiDwgCore.Core.TextMetrics.ResolveTextEntityPlacement(
                        te, xf,
                        out XY worldAnchor, out AttachmentPointType att,
                        out double worldCapH, out double worldWf, out double worldRot);
                    var obb = AiDwgCore.Core.TextMetrics.ComputeTextObb(
                        te.Value, worldAnchor, worldCapH, worldWf, worldRot, att);
                    box.Include(obb.ToAabb());
                }
            }
            else if (ent is MText mt)
            {
                string plain = DwgHelpers.GetMTextPlain(mt);
                if (!string.IsNullOrWhiteSpace(plain))
                {
                    var worldAnchor = xf.Apply(mt.InsertPoint.X, mt.InsertPoint.Y);
                    double mtWf = AiDwgCore.Core.TextMetrics.ExtractMTextWidthFactor(mt);
                    double capH = mt.Height * xf.ScaleApprox;
                    // Guard against corrupt giant MText RectangleWidth (e.g. 1e6) stretching bounds over empty space
                    double wrapW = mt.RectangleWidth * xf.ScaleApprox;
                    if (wrapW > Math.Max(capH * 200.0, 50000.0)) wrapW = 0.0;
                    var obb = AiDwgCore.Core.TextMetrics.ComputeTextObb(
                        plain,
                        worldAnchor,
                        capH,
                        mtWf,
                        xf.ApplyAngle(mt.Rotation),
                        mt.AttachmentPoint,
                        wrapW);
                    box.Include(obb.ToAabb());
                }
            }
            else if (ent is Leader ldr && ldr.Vertices != null)
            {
                foreach (var v in ldr.Vertices)
                    Add(v.X, v.Y);
            }
            else if (ent is MultiLeader ml && ml.ContextData != null)
            {
                bool hasText = !string.IsNullOrWhiteSpace(ml.ContextData.TextLabel);
                bool hasLines = false;
                if (ml.ContextData.LeaderRoots != null)
                {
                    foreach (var root in ml.ContextData.LeaderRoots)
                    {
                        if (root == null) continue;
                        if (root.Lines != null)
                        {
                            foreach (var ll in root.Lines)
                            {
                                if (ll?.Points == null) continue;
                                foreach (var p in ll.Points)
                                {
                                    Add(p.X, p.Y);
                                    hasLines = true;
                                }
                            }
                        }
                        if (Math.Abs(root.ConnectionPoint.X) > 1e-6 || Math.Abs(root.ConnectionPoint.Y) > 1e-6)
                            Add(root.ConnectionPoint.X, root.ConnectionPoint.Y);
                    }
                }
                // Only include TextLocation when MLeader actually has text (block/empty MLeaders leave TextLocation=(0,0)!)
                if (hasText && (!hasLines || Math.Abs(ml.ContextData.TextLocation.X) > 1e-6 || Math.Abs(ml.ContextData.TextLocation.Y) > 1e-6))
                {
                    Add(ml.ContextData.TextLocation.X, ml.ContextData.TextLocation.Y);
                }
            }
            else if (ent is Dimension dim)
            {
                if (dim.Block?.Entities != null && dim.Block.Entities.Count > 0)
                {
                    foreach (var sub in dim.Block.Entities)
                    {
                        if (sub == null || sub.IsInvisible) continue;
                        if (sub.Layer != null && (!sub.Layer.IsOn || sub.Layer.Flags.HasFlag(LayerFlags.Frozen))) continue;
                        // Skip AutoCAD internal Defpoints anchor dots inside *D dimension blocks
                        if (sub is Point && sub.Layer != null && sub.Layer.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase)) continue;
                        box.Include(ComputeEntityBounds(sub, xf, depth + 1));
                    }
                }
                else
                {
                    bool addedGeom = false;
                    if (dim is DimensionAligned da)
                    {
                        Add(da.FirstPoint.X, da.FirstPoint.Y);
                        Add(da.SecondPoint.X, da.SecondPoint.Y);
                        addedGeom = true;
                    }
                    else if (dim is DimensionLinear dl)
                    {
                        Add(dl.FirstPoint.X, dl.FirstPoint.Y);
                        Add(dl.SecondPoint.X, dl.SecondPoint.Y);
                        addedGeom = true;
                    }
                    if (!addedGeom || Math.Abs(dim.DefinitionPoint.X) > 1e-6 || Math.Abs(dim.DefinitionPoint.Y) > 1e-6)
                        Add(dim.DefinitionPoint.X, dim.DefinitionPoint.Y);
                    if (!addedGeom || Math.Abs(dim.TextMiddlePoint.X) > 1e-6 || Math.Abs(dim.TextMiddlePoint.Y) > 1e-6)
                        Add(dim.TextMiddlePoint.X, dim.TextMiddlePoint.Y);
                }
            }
            else if (ent is TableEntity tbl)
            {
                if (tbl.Block?.Entities != null && tbl.Block.Entities.Count > 0)
                {
                    var childXf = Xform2D.Multiply(xf, Xform2D.FromInsert(tbl));
                    foreach (var sub in tbl.Block.Entities)
                    {
                        if (sub == null || sub.IsInvisible) continue;
                        if (sub.Layer != null && (!sub.Layer.IsOn || sub.Layer.Flags.HasFlag(LayerFlags.Frozen))) continue;
                        box.Include(ComputeEntityBounds(sub, childXf, depth + 1));
                    }
                }
                else
                {
                    double tblW = tbl.Columns?.Sum(c => c?.Width > 1e-4 ? c.Width : 25.0) ?? 100.0;
                    double tblH = tbl.Rows?.Sum(r => r?.Height > 1e-4 ? r.Height : 8.0) ?? 40.0;
                    bool flowUp = tbl.Style != null && tbl.Style.FlowDirection == ACadSharp.Objects.TableFlowDirectionType.Up;
                    double rot = tbl.Rotation;
                    if (Math.Abs(tbl.HorizontalDirection.X) > 1e-6 || Math.Abs(tbl.HorizontalDirection.Y) > 1e-6)
                        rot = Math.Atan2(tbl.HorizontalDirection.Y, tbl.HorizontalDirection.X);
                    double sx = Math.Abs(tbl.XScale) > 1e-6 ? tbl.XScale : 1.0;
                    double sy = Math.Abs(tbl.YScale) > 1e-6 ? tbl.YScale : 1.0;
                    double cos = Math.Cos(rot), sin = Math.Sin(rot);
                    double yEnd = flowUp ? tblH : -tblH;
                    foreach (var (lx, ly) in new[] { (0.0, 0.0), (tblW, 0.0), (tblW, yEnd), (0.0, yEnd) })
                    {
                        double rx = lx * sx, ry = ly * sy;
                        Add(tbl.InsertPoint.X + rx * cos - ry * sin, tbl.InsertPoint.Y + rx * sin + ry * cos);
                    }
                }
            }
            else if (ent is MLine mline && mline.Vertices != null)
            {
                double pad = Math.Abs(mline.ScaleFactor) > 1e-6 ? Math.Abs(mline.ScaleFactor) : 1.0;
                foreach (var v in mline.Vertices)
                {
                    if (v == null) continue;
                    Add(v.Position.X - pad, v.Position.Y - pad);
                    Add(v.Position.X + pad, v.Position.Y + pad);
                }
            }
            else if (ent is Tolerance tol)
            {
                double th = (tol.Style?.TextHeight > 1e-4 ? tol.Style.TextHeight : 2.5) *
                            (tol.Style?.ScaleFactor > 1e-4 ? tol.Style.ScaleFactor : 1.0);
                double w = Math.Max(th * 6.0, (tol.Text?.Length ?? 4) * th * 0.9);
                double tolH = th * 2.5;
                Add(tol.InsertionPoint.X, tol.InsertionPoint.Y);
                Add(tol.InsertionPoint.X + w, tol.InsertionPoint.Y - tolH);
            }
            else if (ent is Shape shp)
            {
                double sz = Math.Max(0.5, shp.Size > 1e-4 ? shp.Size : 1.0);
                Add(shp.InsertionPoint.X - sz, shp.InsertionPoint.Y - sz);
                Add(shp.InsertionPoint.X + sz, shp.InsertionPoint.Y + sz);
            }
            else if (ent is Face3D f3d)
            {
                Add(f3d.FirstCorner.X, f3d.FirstCorner.Y);
                Add(f3d.SecondCorner.X, f3d.SecondCorner.Y);
                Add(f3d.ThirdCorner.X, f3d.ThirdCorner.Y);
                Add(f3d.FourthCorner.X, f3d.FourthCorner.Y);
            }
            else if (ent is PolyfaceMesh pfm && pfm.Vertices != null)
            {
                foreach (var v in pfm.Vertices)
                    if (v != null) Add(v.Location.X, v.Location.Y);
            }
            else if (ent is PolygonMesh pgm && pgm.Vertices != null)
            {
                foreach (var v in pgm.Vertices)
                    if (v != null) Add(v.Location.X, v.Location.Y);
            }
            else if (ent is Mesh mesh && mesh.Vertices != null)
            {
                foreach (var v in mesh.Vertices)
                    Add(v.X, v.Y);
            }
            else if (ent is ModelerGeometry body)
            {
                foreach (var line in AiDwgCore.Rendering.AcisWireframe.Get(body).Lines)
                    foreach (var p in line)
                        box.Include(xf.Apply(p));
            }
            else if (ent is PdfUnderlay pdfEnt)
            {
                double sx = Math.Abs(pdfEnt.XScale) > 1e-6 ? pdfEnt.XScale : 1.0;
                double sy = Math.Abs(pdfEnt.YScale) > 1e-6 ? pdfEnt.YScale : 1.0;
                double cos = Math.Cos(pdfEnt.Rotation), sin = Math.Sin(pdfEnt.Rotation);
                if (pdfEnt.ClipBoundaryVertices != null && pdfEnt.ClipBoundaryVertices.Count >= 2)
                {
                    foreach (var cv in pdfEnt.ClipBoundaryVertices)
                    {
                        double rx = cv.X * sx, ry = cv.Y * sy;
                        Add(pdfEnt.InsertPoint.X + rx * cos - ry * sin, pdfEnt.InsertPoint.Y + rx * sin + ry * cos);
                    }
                }
                else
                {
                    double w = 210.0 * sx, pdfH = 297.0 * sy;
                    Add(pdfEnt.InsertPoint.X, pdfEnt.InsertPoint.Y);
                    Add(pdfEnt.InsertPoint.X + w * cos - pdfH * sin, pdfEnt.InsertPoint.Y + w * sin + pdfH * cos);
                }
            }
            else if (ent is Insert ins)
            {
                var grid = new InsertGrid(ins);
                if (XrefResolver.IsXrefBlock(ins.Block))
                {
                    // A filter bounds the first occurrence. Translate its extent to the grid corners.
                    if (XrefResolver.TryGetXClipWorldPolygon(ins, xf, out _, out Box2D clipBox))
                    {
                        box.Include(grid.Bounds(xf, clipBox));
                    }
                    else
                    {
                        var ctx = XrefResolver.ActiveContext;
                        string curDir = !string.IsNullOrEmpty(ctx?.HostFilePath) ? Path.GetDirectoryName(ctx.HostFilePath) : "";
                        var rec = ctx?.Resolve(ins.Block, ins.Document, curDir, depth);
                        if (rec != null && rec.Status == "resolved" && rec.Document?.ModelSpace?.Entities != null &&
                            ctx.TryEnterFile(rec.ResolvedPath))
                        {
                            try
                            {
                                var childXf = XrefResolver.ApplyUnitScale(Xform2D.Multiply(xf, grid.First), rec.AppliedUnitScale);
                                var firstCell = Box2D.Empty;
                                foreach (var sub in rec.Document.ModelSpace.Entities)
                                {
                                    if (sub == null || sub.IsInvisible) continue;
                                    if (sub.Layer != null && (!sub.Layer.IsOn || sub.Layer.Flags.HasFlag(LayerFlags.Frozen))) continue;
                                    firstCell.Include(ComputeEntityBounds(sub, childXf, depth + 1));
                                }
                                box.Include(grid.Bounds(xf, firstCell));
                            }
                            finally
                            {
                                ctx.ExitFile(rec.ResolvedPath);
                            }
                        }
                        // NOTE: If XRef is unresolved, do NOT inject ins.InsertPoint (almost always (0,0) in AutoCAD,
                        // which would stretch MSK/offset drawings across a huge empty desert back to origin!).
                    }
                }
                else if (ins.Block?.Entities != null && ins.Block.Entities.Count > 0)
                {
                    if (XrefResolver.TryGetXClipWorldPolygon(ins, xf, out _, out Box2D clipBox))
                    {
                        box.Include(grid.Bounds(xf, clipBox));
                    }
                    else
                    {
                        var childXf = Xform2D.Multiply(xf, grid.First);
                        var localBlkBox = GetCachedBlockLocalBounds(ins.Block, depth + 1);
                        if (localBlkBox.IsValid)
                            box.Include(grid.Bounds(xf, childXf.TransformBox(localBlkBox)));
                    }
                }
                // Include visible non-empty block attributes (never invisible helper attributes at (0,0))
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att != null && !att.IsInvisible && !string.IsNullOrWhiteSpace(att.Value) &&
                            (att.Layer == null || (att.Layer.IsOn && !att.Layer.Flags.HasFlag(LayerFlags.Frozen))))
                            box.Include(ComputeEntityBounds(att, xf, depth + 1));
                    }
                }
            }
            else if (ent is RasterImage ri)
            {
                var p0 = new XY(ri.InsertPoint.X, ri.InsertPoint.Y);
                double rw = Math.Max(1.0, ri.Size.X);
                double rh = Math.Max(1.0, ri.Size.Y);
                var pBR = new XY(p0.X + ri.UVector.X * rw, p0.Y + ri.UVector.Y * rw);
                var pTL = new XY(p0.X + ri.VVector.X * rh, p0.Y + ri.VVector.Y * rh);
                var pTR = new XY(pBR.X + ri.VVector.X * rh, pBR.Y + ri.VVector.Y * rh);
                Add(p0.X, p0.Y); Add(pBR.X, pBR.Y); Add(pTL.X, pTL.Y); Add(pTR.X, pTR.Y);
            }
            else if (ent is Viewport vp && !vp.RepresentsPaper)
            {
                if (vp.Width > 1e-6 && vp.Height > 1e-6)
                {
                    Add(vp.Center.X - vp.Width * 0.5, vp.Center.Y - vp.Height * 0.5);
                    Add(vp.Center.X + vp.Width * 0.5, vp.Center.Y + vp.Height * 0.5);
                }
            }
            else if (ent is Ole2Frame ole)
            {
                double x0 = Math.Min(ole.UpperLeftCorner.X, ole.LowerRightCorner.X);
                double x1 = Math.Max(ole.UpperLeftCorner.X, ole.LowerRightCorner.X);
                double y0 = Math.Min(ole.UpperLeftCorner.Y, ole.LowerRightCorner.Y);
                double y1 = Math.Max(ole.UpperLeftCorner.Y, ole.LowerRightCorner.Y);
                if (x1 - x0 > 1e-6 && y1 - y0 > 1e-6)
                {
                    Add(x0, y0);
                    Add(x1, y1);
                }
            }
            else if (ent.HasProxyGeometries && ent.ProxyGeometries != null && ent.ProxyGeometries.Count > 0)
            {
                box.Include(AiDwgCore.Rendering.ProxyGraphicsRenderer.ComputeBounds(ent, xf));
            }
            else
            {
                try
                {
                    var bb = ent.GetBoundingBox();
                    // CRITICAL: ACadSharp returns BoundingBox.Null (Extent==Null, Min=Max=(0,0,0)) for UnknownEntity,
                    // proxies, Ole2Frame, empty shapes, etc. NEVER inject (0,0) or Infinite into layout extents!
                    if (bb.Extent == BoundingBoxExtent.Finite || bb.Extent == BoundingBoxExtent.Point)
                    {
                        bool isZeroPointUnknown = (ent is UnknownEntity) &&
                                                  Math.Abs(bb.Min.X) < 1e-6 && Math.Abs(bb.Min.Y) < 1e-6 &&
                                                  Math.Abs(bb.Max.X) < 1e-6 && Math.Abs(bb.Max.Y) < 1e-6;
                        if (!isZeroPointUnknown)
                        {
                            Add(bb.Min.X, bb.Min.Y);
                            Add(bb.Max.X, bb.Max.Y);
                        }
                    }
                }
                catch { }
            }

            return box;
        }

        public static bool SegmentsIntersect(
            XY a1, XY a2, XY b1, XY b2,
            out XY intersection,
            double eps = 1e-6)
        {
            intersection = XY.Zero;
            double rX = a2.X - a1.X;
            double rY = a2.Y - a1.Y;
            double sX = b2.X - b1.X;
            double sY = b2.Y - b1.Y;

            double rxs = rX * sY - rY * sX;
            double qpx = b1.X - a1.X;
            double qpy = b1.Y - a1.Y;

            if (Math.Abs(rxs) < 1e-10)
                return false;

            double t = (qpx * sY - qpy * sX) / rxs;
            double u = (qpx * rY - qpy * rX) / rxs;

            if (t >= -eps && t <= 1.0 + eps && u >= -eps && u <= 1.0 + eps)
            {
                intersection = new XY(a1.X + t * rX, a1.Y + t * rY);
                return true;
            }
            return false;
        }

        internal static double SegmentParameter(XY p, XY a, XY b)
        {
            double dx = b.X - a.X;
            double dy = b.Y - a.Y;
            double len2 = dx * dx + dy * dy;
            return len2 == 0 ? double.NaN : ((p.X - a.X) * dx + (p.Y - a.Y) * dy) / len2;
        }

        public static double DistancePointToSegment(XY p, XY a, XY b, out XY closest)
        {
            double t = SegmentParameter(p, a, b);
            closest = double.IsNaN(t) || t <= 0 ? a : t >= 1 ? b :
                new XY(a.X + t * (b.X - a.X), a.Y + t * (b.Y - a.Y));
            return Distance(p, closest);
        }

        public static bool PointInPolygon(XY pt, IList<XY> poly)
        {
            if (poly == null || poly.Count < 3) return false;
            bool inside = false;
            int n = poly.Count;
            for (int i = 0, j = n - 1; i < n; j = i++)
            {
                var pi = poly[i];
                var pj = poly[j];
                bool intersect = ((pi.Y > pt.Y) != (pj.Y > pt.Y)) &&
                                 (pt.X < (pj.X - pi.X) * (pt.Y - pi.Y) / (pj.Y - pi.Y) + pi.X);
                if (intersect) inside = !inside;
            }
            return inside;
        }

        // Work relative to a vertex so large survey coordinates do not cancel small areas.
        private static double LocalCross(XY origin, XY a, XY b) =>
            (a.X - origin.X) * (b.Y - origin.Y) - (b.X - origin.X) * (a.Y - origin.Y);

        public static double ComputePolygonSignedArea(IList<XY> poly)
        {
            if (poly == null || poly.Count < 3) return 0.0;
            double sum = 0.0;
            var origin = poly[0];
            for (int i = 1; i < poly.Count - 1; i++)
                sum += LocalCross(origin, poly[i], poly[i + 1]);
            return 0.5 * sum;
        }

        public static XY ComputePolygonCentroid(IList<XY> poly)
        {
            if (poly == null || poly.Count == 0) return XY.Zero;
            var origin = poly[0];
            double area2 = 0.0, cx = 0.0, cy = 0.0;
            for (int i = 1; i < poly.Count - 1; i++)
            {
                var p0 = poly[i];
                var p1 = poly[i + 1];
                double cross = LocalCross(origin, p0, p1);
                area2 += cross;
                cx += ((p0.X - origin.X) + (p1.X - origin.X)) * cross;
                cy += ((p0.Y - origin.Y) + (p1.Y - origin.Y)) * cross;
            }
            if (Math.Abs(area2) < 1e-9)
            {
                return new XY(poly.Average(p => p.X), poly.Average(p => p.Y));
            }
            return new XY(origin.X + cx / (3.0 * area2), origin.Y + cy / (3.0 * area2));
        }

        // -----------------------------------------------------------------------
        // Per-BlockRecord Cached Local Bounds & R-Tree Spatial Index
        // (Weakly keyed by BlockRecord so DocumentSessionCache eviction auto-Frees RAM)
        // -----------------------------------------------------------------------

        private sealed class CachedBlockBoundsEntry
        {
            public int EntityCount;
            public Box2D LocalBox;
        }

        private static readonly ConditionalWeakTable<BlockRecord, CachedBlockBoundsEntry> _blockBoundsCache =
            new ConditionalWeakTable<BlockRecord, CachedBlockBoundsEntry>();

        public static Box2D GetCachedBlockLocalBounds(BlockRecord br, int depth = 0)
        {
            if (br?.Entities == null || br.Entities.Count == 0 || depth > 7)
                return Box2D.Empty;

            if (_blockBoundsCache.TryGetValue(br, out var cached) && cached.EntityCount == br.Entities.Count)
                return cached.LocalBox;

            var localBox = Box2D.Empty;
            bool hasNestedXref = false;
            foreach (var sub in br.Entities)
            {
                if (sub == null || sub.IsInvisible) continue;
                if (sub is Insert subIns && XrefResolver.IsXrefBlock(subIns.Block))
                    hasNestedXref = true;
                if (sub.Layer != null && (!sub.Layer.IsOn || sub.Layer.Flags.HasFlag(LayerFlags.Frozen))) continue;
                localBox.Include(ComputeEntityBounds(sub, Xform2D.Identity, depth));
            }

            if (!hasNestedXref)
            {
                var entry = new CachedBlockBoundsEntry
                {
                    EntityCount = br.Entities.Count,
                    LocalBox = localBox
                };
                try
                {
                    _blockBoundsCache.Remove(br);
                    _blockBoundsCache.Add(br, entry);
                }
                catch { }
            }

            return localBox;
        }

        public struct IndexedEntity
        {
            public Entity Entity;
            public Box2D LocalBox;
            public int Order;
            public bool IsXref;
        }

        public sealed class BlockSpatialIndex
        {
            public int EntityCount;
            public IndexedEntity[] Entries;
            public RTree2D<int> RTree;
            public List<int> XrefIndices;

            /// <summary>
            /// Returns indices into Entries whose cached LocalBox intersects queryBox (plus any XRefs),
            /// sorted in original CAD entity order so draw order is 100% preserved.
            /// </summary>
            public List<int> QueryOrderedIndices(Box2D queryBox)
            {
                var hits = RTree.Query(queryBox);
                var result = new List<int>(hits.Count + (XrefIndices?.Count ?? 0));
                for (int i = 0; i < hits.Count; i++)
                    result.Add(hits[i].Value);
                if (XrefIndices != null && XrefIndices.Count > 0)
                {
                    for (int i = 0; i < XrefIndices.Count; i++)
                        result.Add(XrefIndices[i]);
                }
                result.Sort();
                return result;
            }
        }

        private static readonly ConditionalWeakTable<BlockRecord, BlockSpatialIndex> _layoutSpatialCache =
            new ConditionalWeakTable<BlockRecord, BlockSpatialIndex>();

        public static BlockSpatialIndex GetOrBuildBlockSpatialIndex(BlockRecord br)
        {
            if (br?.Entities == null) return null;
            int cnt = br.Entities.Count;
            if (_layoutSpatialCache.TryGetValue(br, out var cached) && cached.EntityCount == cnt)
                return cached;

            var entries = new List<IndexedEntity>(cnt);
            var rtreeEntries = new List<RTreeEntry<int>>(cnt);
            List<int> xrefIndices = null;
            int order = 0;

            foreach (var ent in br.Entities)
            {
                if (ent == null || ent.IsInvisible || ent is Viewport || ent is Ray || ent is XLine)
                    continue;

                bool isXref = ent is Insert ins && !(ent is TableEntity) && XrefResolver.IsXrefBlock(ins.Block);
                Box2D b = isXref ? Box2D.Empty : ComputeEntityBounds(ent, Xform2D.Identity, 0);
                // Without known bounds the entity is always returned: it must be drawn or reported, never dropped.
                if (isXref || !b.IsValid)
                {
                    int idx = entries.Count;
                    entries.Add(new IndexedEntity
                    {
                        Entity = ent,
                        LocalBox = Box2D.Empty,
                        Order = order++,
                        IsXref = isXref
                    });
                    if (xrefIndices == null) xrefIndices = new List<int>(8);
                    xrefIndices.Add(idx);
                    continue;
                }

                int entryIdx = entries.Count;
                entries.Add(new IndexedEntity
                {
                    Entity = ent,
                    LocalBox = b,
                    Order = order++,
                    IsXref = false
                });
                rtreeEntries.Add(new RTreeEntry<int>(b, entryIdx));
            }

            var rtree = new RTree2D<int>();
            rtree.BulkLoad(rtreeEntries);

            var index = new BlockSpatialIndex
            {
                EntityCount = cnt,
                Entries = entries.ToArray(),
                RTree = rtree,
                XrefIndices = xrefIndices
            };

            try
            {
                _layoutSpatialCache.Remove(br);
                _layoutSpatialCache.Add(br, index);
            }
            catch { }

            return index;
        }
    }
}
