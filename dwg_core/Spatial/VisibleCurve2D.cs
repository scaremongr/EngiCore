using System;
using ACadSharp.Entities;
using CSMath;
using static System.Math;

namespace AiDwgCore.Spatial
{
    // Lines and circular arcs use index coordinates. For an ellipse the local curve is a
    // signed arc of the unit circle and Frame maps it into the space of the index.
    internal readonly struct VisibleCurve2D
    {
        private readonly CurvePiece2D local;
        internal readonly Xform2D? Frame;
        internal CurvePiece2D Simple => Frame.HasValue
            ? throw new InvalidOperationException("Эллиптическая дуга требует аффинного преобразования.") : local;
        internal bool IsArc => local.IsArc;
        internal bool Full => local.Full;
        internal double Start => local.Start;
        internal double Sweep => local.Sweep;
        internal XY ArcCenter => Frame.HasValue ? new XY(Frame.Value.Dx, Frame.Value.Dy) : local.Center;
        internal Xform2D ArcFrame => Frame ?? new Xform2D
        {
            M11 = local.Radius, M22 = local.Radius, Dx = local.Center.X, Dy = local.Center.Y
        };
        internal XY A => Frame.HasValue ? AtAngle(Start) : local.A;
        internal XY B => Frame.HasValue ? AtAngle(Full ? Start : Start + Sweep) : local.B;

        private static readonly double[] GaussNodes =
        {
            0.18343464249564980494, 0.52553240991632898582, 0.79666647741362673959, 0.96028985649753623168
        };

        private static readonly double[] GaussWeights =
        {
            0.36268378337836198297, 0.31370664587788728734, 0.22238103445337447054, 0.10122853629037625915
        };

        internal XY Midpoint()
        {
            if (!IsArc) return new XY((A.X + B.X) * 0.5, (A.Y + B.Y) * 0.5);
            if (!Frame.HasValue || Frame.Value.PreservesCircles) return AtAngle(Start + 0.5 * Sweep);
            double absSweep = Abs(Sweep);
            int sign = Sign(Sweep);
            double start = Start;
            var frame = Frame.Value;
            double Speed(double t)
            {
                double c = Cos(t), s = Sin(t);
                double tx = frame.M12 * c - frame.M11 * s;
                double ty = frame.M22 * c - frame.M21 * s;
                return Sqrt(tx * tx + ty * ty);
            }
            double ArcLength(double u0, double u1)
            {
                if (u1 <= u0) return 0.0;
                int panels = Max(2, (int)Ceiling((u1 - u0) / (PI / 8)));
                double h = (u1 - u0) / panels;
                double half = 0.5 * h;
                double sum = 0.0;
                for (int i = 0; i < panels; i++)
                {
                    double mid = u0 + (i + 0.5) * h;
                    for (int k = 0; k < 4; k++)
                    {
                        double offset = half * GaussNodes[k];
                        sum += GaussWeights[k] * (Speed(start + sign * (mid - offset)) + Speed(start + sign * (mid + offset)));
                    }
                }
                return sum * half;
            }
            double total = ArcLength(0.0, absSweep);
            if (!(total > 0)) return AtAngle(Start + 0.5 * Sweep);
            double target = 0.5 * total;
            double lo = 0.0, hi = absSweep, u = 0.5 * absSweep;
            for (int iter = 0; iter < 32; iter++)
            {
                double err = ArcLength(0.0, u) - target;
                if (Abs(err) <= 1e-13 * target || hi - lo <= 1e-15 * Max(1.0, absSweep)) break;
                if (err < 0) lo = u;
                else hi = u;
                double spd = Speed(start + sign * u);
                double next = spd > 0 ? u - err / spd : 0.5 * (lo + hi);
                u = (next > lo && next < hi) ? next : 0.5 * (lo + hi);
            }
            return AtAngle(Start + sign * u);
        }
        internal XY AtAngle(double t)
        {
            if (!Frame.HasValue) return local.AtAngle(t);
            var f = Frame.Value;
            // Exact quadrant hits must survive a zero-radius query (sin(pi) is not zero).
            double q = t % CurvePiece2D.Turn;
            if (q == 0) return f.Apply(1, 0);
            if (Abs(q) == PI) return f.Apply(-1, 0);
            if (Abs(q) == .5 * PI) return f.Apply(0, Sign(q));
            if (Abs(q) == 1.5 * PI) return f.Apply(0, -Sign(q));
            return f.Apply(Cos(t), Sin(t));
        }

        internal VisibleCurve2D(CurvePiece2D piece)
        {
            local = piece;
            Frame = null;
        }

        private VisibleCurve2D(Xform2D frame, double start, double sweep)
        {
            if (frame.Determinant == 0 || double.IsNaN(frame.Determinant) || double.IsInfinity(frame.Determinant))
                throw new ArgumentException("Вырожденное преобразование эллипса.");
            Frame = frame;
            local = new CurvePiece2D(XY.Zero, 1, start, sweep);
        }

        internal static VisibleCurve2D[] Extract(Entity entity, Xform2D transform)
        {
            if (entity is Ellipse ellipse)
                return GeometryMath2D.TryEllipseFrame(ellipse, transform, out var frame, out double start, out double sweep)
                    ? new[] { new VisibleCurve2D(frame, start, sweep) } : null;

            var simple = CurvePiece2D.Extract(entity, transform);
            if (simple != null) return Array.ConvertAll(simple, p => new VisibleCurve2D(p));
            // A nonuniform insert or a shear turns each circular bulge into an ellipse.
            if (!(entity is Circle || entity is LwPolyline || entity is Polyline2D)) return null;
            var source = CurvePiece2D.Extract(entity, Xform2D.Identity);
            if (source == null) return null;
            return Array.ConvertAll(source, p =>
            {
                if (!p.IsArc) return new VisibleCurve2D(new CurvePiece2D(transform.Apply(p.A), transform.Apply(p.B)));
                var circle = new Xform2D { M11 = p.Radius, M22 = p.Radius, Dx = p.Center.X, Dy = p.Center.Y };
                return new VisibleCurve2D(Xform2D.Multiply(transform, circle), p.Start, p.Sweep);
            });
        }

        internal VisibleCurve2D TransformUniform(Xform2D xf, double scale)
        {
            if (Frame.HasValue) return new VisibleCurve2D(Xform2D.Multiply(xf, Frame.Value), Start, Sweep);
            return new VisibleCurve2D(IsArc
                ? new CurvePiece2D(xf.Apply(local.Center), local.Radius * scale, xf.ApplyAngle(Start), xf.IsMirrored ? -Sweep : Sweep)
                : new CurvePiece2D(xf.Apply(A), xf.Apply(B)));
        }

        internal VisibleCurve2D SubArc(double start, double sweep) => Frame.HasValue
            ? new VisibleCurve2D(Frame.Value, start, sweep)
            : new VisibleCurve2D(new CurvePiece2D(local.Center, local.Radius, start, sweep));

        internal double Length
        {
            get
            {
                if (!Frame.HasValue) return local.Length;
                int n = Max(1, (int)Ceiling(Abs(Sweep) * 115));
                double sum = 0;
                XY a = AtAngle(Start);
                for (int i = 1; i <= n; i++)
                {
                    XY b = AtAngle(Start + Sweep * i / n);
                    sum += GeometryMath2D.Distance(a, b);
                    a = b;
                }
                return sum;
            }
        }

        // Upper bound on speed per unit of normalized parameter.
        internal double ParameterScale
        {
            get
            {
                if (!Frame.HasValue) return local.Length;
                var f = Frame.Value;
                return Abs(Sweep) * Sqrt(f.M11 * f.M11 + f.M12 * f.M12 + f.M21 * f.M21 + f.M22 * f.M22);
            }
        }

        internal bool Interior(XY point, double endpointTolerance)
        {
            if (!Frame.HasValue) return local.Interior(point, endpointTolerance);
            if (Full) return true;
            if (GeometryMath2D.Distance(point, A) <= endpointTolerance ||
                GeometryMath2D.Distance(point, B) <= endpointTolerance) return false;
            var f = Frame.Value;
            double dx = point.X - f.Dx, dy = point.Y - f.Dy;
            var unit = new XY((f.M22 * dx - f.M12 * dy) / f.Determinant,
                (f.M11 * dy - f.M21 * dx) / f.Determinant);
            // Apply the relative endpoint exclusion in parameter space, keeping absolute units in WCS.
            return local.Interior(unit, 0);
        }

        internal Box2D Bounds
        {
            get
            {
                if (!Frame.HasValue) return local.Bounds;
                var box = Box2D.Empty;
                box.Include(A);
                box.Include(B);
                GeometryMath2D.IncludeArcExtrema(ref box, Frame.Value, XY.Zero, 1, Start, Sweep);
                return box;
            }
        }

        internal XY TangentAt(double t)
        {
            if (!IsArc) return new XY(B.X - A.X, B.Y - A.Y);
            if (!Frame.HasValue) return new XY(-local.Radius * Sin(t), local.Radius * Cos(t));
            var f = Frame.Value;
            return new XY(f.M12 * Cos(t) - f.M11 * Sin(t), f.M22 * Cos(t) - f.M21 * Sin(t));
        }

        // For a unit edge normal n solve n.(u cos t + v sin t) = n.(a-center).
        // No inverse transform or discretization is needed, even under reflection or shear.
        internal (int count, double first, double second, bool tangent) EdgeAngles(XY a, XY b)
        {
            const double eps = 1e-9;
            var f = Frame.Value;
            double length = GeometryMath2D.Distance(a, b);
            if (length == 0)
            {
                double dx = a.X - f.Dx, dy = a.Y - f.Dy;
                double t = Atan2((dy * f.M11 - dx * f.M21) / f.Determinant,
                    (dx * f.M22 - dy * f.M12) / f.Determinant);
                return local.ContainsAngle(t) && GeometryMath2D.Distance(a, AtAngle(t)) <= eps
                    ? (1, t, 0.0, false) : default;
            }
            double tx = (b.X - a.X) / length, ty = (b.Y - a.Y) / length;
            double u = tx * f.M21 - ty * f.M11, v = tx * f.M22 - ty * f.M12;
            double k = tx * (a.Y - f.Dy) - ty * (a.X - f.Dx);
            double amplitude = Sqrt(u * u + v * v);
            // The boundary and the center were rounded separately in world coordinates.
            // Bound the lost precision along the normal, independently of the snap tolerance.
            const double ulp = 2.2204460492503131e-16;
            double error = 4 * ulp * (Abs(tx) * (Abs(a.Y) + Abs(b.Y) + Abs(f.Dy)) + Abs(ty) * (Abs(a.X) + Abs(b.X) + Abs(f.Dx))) +
                8 * ulp * (amplitude + Abs(tx * (a.Y - f.Dy)) + Abs(ty * (a.X - f.Dx)));
            if (Abs(k) > amplitude + error) return default;
            double phase = Atan2(v, u);
            bool tangent = amplitude - Abs(k) <= error;
            double offset = tangent ? (k < 0 ? PI : 0) : Acos(k / amplitude);
            if (!tangent && GeometryMath2D.Distance(AtAngle(phase - offset), AtAngle(phase + offset)) <= eps)
            {
                tangent = true;
                offset = k < 0 ? PI : 0;
            }
            int count = 0;
            double first = 0, second = 0;
            for (int i = 0; i < (tangent ? 1 : 2); i++)
            {
                double angle = i == 0 ? phase - offset : phase + offset;
                if (!local.ContainsAngle(angle)) continue;
                var p = AtAngle(angle);
                double along = tx * (p.X - a.X) + ty * (p.Y - a.Y);
                if (along < -eps || along > length + eps) continue;
                if (count++ == 0) first = angle;
                else second = angle;
            }
            return (count, first, second, tangent);
        }

        internal static bool TryContacts(VisibleCurve2D a, VisibleCurve2D b, out CurveContacts contacts)
        {
            if (!a.Frame.HasValue && !b.Frame.HasValue)
            {
                contacts = CurveIntersections2D.Find(a.local, b.local);
                return true;
            }
            contacts = default;
            var ellipse = a.Frame.HasValue ? a : b;
            var line = a.Frame.HasValue ? b : a;
            if (line.IsArc) return ConicIntersections2D.TryFind(a, b, out contacts);
            var angles = ellipse.EdgeAngles(line.A, line.B);
            for (int i = 0; i < angles.count; i++)
            {
                var p = ellipse.AtAngle(i == 0 ? angles.first : angles.second);
                // Keep exact coordinates of horizontal and vertical probes at zero radius.
                if (line.A.X == line.B.X) p.X = line.A.X;
                if (line.A.Y == line.B.Y) p.Y = line.A.Y;
                contacts.Add(p, 1e-9, angles.tangent);
            }
            return true;
        }

        internal bool IntersectsRectangle(Box2D box)
        {
            if (!Frame.HasValue) return local.IntersectsRectangle(box);
            if (box.Contains(A.X, A.Y) || box.Contains(B.X, B.Y)) return true;
            var p = new XY(box.MinX, box.MinY);
            var q = new XY(box.MaxX, box.MinY);
            var r = new XY(box.MaxX, box.MaxY);
            var s = new XY(box.MinX, box.MaxY);
            return EdgeAngles(p, q).count > 0 || EdgeAngles(q, r).count > 0 ||
                EdgeAngles(r, s).count > 0 || EdgeAngles(s, p).count > 0;
        }
    }
}
