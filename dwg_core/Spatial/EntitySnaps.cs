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
            else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count > 0)
            {
                int vc = lwp.Vertices.Count;
                int stride = vc <= 40 ? 1 : Math.Max(1, vc / 40);
                for (int i = 0; i < vc; i += stride)
                {
                    var v = lwp.Vertices[i];
                    yield return (v.Location.X, v.Location.Y, 'E', 0);
                }
                if (vc <= 20)
                {
                    int segs = lwp.IsClosed ? vc : vc - 1;
                    for (int i = 0; i < segs && i < 12; i++)
                    {
                        var a = lwp.Vertices[i].Location;
                        var b = lwp.Vertices[(i + 1) % vc].Location;
                        // Signed sagitta = bulge times half the chord length, to the right for CCW.
                        double bulge = lwp.Vertices[i].Bulge;
                        double mx = (a.X + b.X + bulge * (b.Y - a.Y)) * 0.5;
                        double my = (a.Y + b.Y - bulge * (b.X - a.X)) * 0.5;
                        yield return (mx, my, 'M', 2);
                    }
                }
            }
            else if (ent is Polyline2D p2 && p2.Vertices != null && p2.Vertices.Count > 0)
            {
                int vc = p2.Vertices.Count;
                int stride = vc <= 40 ? 1 : Math.Max(1, vc / 40);
                for (int i = 0; i < vc; i += stride)
                {
                    var v = p2.Vertices[i];
                    yield return (v.Location.X, v.Location.Y, 'E', 0);
                }
            }
            else if (ent is Arc arc)
            {
                yield return (arc.Center.X, arc.Center.Y, 'C', 0);
                yield return (arc.Center.X + arc.Radius * Math.Cos(arc.StartAngle), arc.Center.Y + arc.Radius * Math.Sin(arc.StartAngle), 'E', 0);
                yield return (arc.Center.X + arc.Radius * Math.Cos(arc.EndAngle), arc.Center.Y + arc.Radius * Math.Sin(arc.EndAngle), 'E', 0);
                double sweep = arc.EndAngle - arc.StartAngle;
                if (sweep < 0) sweep += Math.PI * 2;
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
