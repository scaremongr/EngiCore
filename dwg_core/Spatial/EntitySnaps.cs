using System;
using System.Collections.Generic;
using ACadSharp.Entities;

namespace AiDwgCore.Spatial
{
    internal static class EntitySnaps
    {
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
