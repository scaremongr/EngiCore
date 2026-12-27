using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Edges of 3D solids, regions and surfaces in world coordinates. The model is stored as an ACIS stream
    /// (text SAT or binary SAB): vertices, edges and their curves are read, faces are not tessellated.
    /// </summary>
    internal sealed class AcisWireframe
    {
        public readonly List<List<XYZ>> Lines = new List<List<XYZ>>();
        /// <summary>Edges whose curve type is not supported.</summary>
        public int SkippedEdges;
        /// <summary>Curved faces: their silhouette depends on the view and is not computed.</summary>
        public bool HasCurvedFaces;
        public bool HasData;

        private static readonly ConditionalWeakTable<ModelerGeometry, ConcurrentDictionary<int, AcisWireframe>> Cache =
            new ConditionalWeakTable<ModelerGeometry, ConcurrentDictionary<int, AcisWireframe>>();

        private double tolerance;
        private bool flattened;

        /// <param name="tolerance">Distance of chords from curved edges in drawing units; zero: 0.0001 of the radius.</param>
        public static AcisWireframe Get(ModelerGeometry geometry, double tolerance = 0)
        {
            var cached = Cache.GetOrCreateValue(geometry);
            // Straight edges are the same at any tolerance: the model is read once for its bounds and the drawing.
            foreach (var any in cached.Values)
                if (!any.flattened) return any;
            return cached.GetOrAdd(CurveFlattening.Level(tolerance),
                level => Build(geometry, tolerance > 0 ? Math.Pow(2, level) : 0));
        }

        private static AcisWireframe Build(ModelerGeometry g, double tolerance)
        {
            var w = new AcisWireframe { tolerance = tolerance };
            byte[] data = g.AcisData;
            if (data != null && data.Length > 16)
            {
                try
                {
                    List<Record> records = null;
                    if (StartsWith(data, "ACIS BinaryFile") || StartsWith(data, "ASM BinaryFile"))
                        records = ReadBinary(data);
                    else
                    {
                        string text = g.GetAcisText();
                        if (!string.IsNullOrEmpty(text)) records = ReadText(text);
                    }
                    if (records != null) w.CollectEdges(records);
                }
                catch (Exception ex) when (ex is FormatException || ex is ArgumentException || ex is IndexOutOfRangeException)
                {
                    w.SkippedEdges++;
                }
            }
            w.AddCachedWires(g);
            w.HasData = w.Lines.Count > 0;
            return w;
        }

        /// <summary>AutoCAD stores the isolines of curved faces next to the model; edges repeated there are skipped.</summary>
        private void AddCachedWires(ModelerGeometry g)
        {
            if (g.Wires == null) return;
            var known = new HashSet<string>(Lines.Select(Ends));
            foreach (var wire in g.Wires)
            {
                if (wire?.Points == null || wire.Points.Count < 2) continue;
                var pts = wire.Points.Select(p => new XYZ(p.X, p.Y, p.Z)).ToList();
                if (wire.ApplyTransformPresent)
                {
                    double s = Math.Abs(wire.Scale) > 1e-12 ? wire.Scale : 1.0;
                    XYZ x = wire.XAxis, y = wire.YAxis, z = wire.ZAxis, t = wire.Translation;
                    pts = pts.Select(p => new XYZ(
                        s * (p.X * x.X + p.Y * y.X + p.Z * z.X) + t.X,
                        s * (p.X * x.Y + p.Y * y.Y + p.Z * z.Y) + t.Y,
                        s * (p.X * x.Z + p.Y * y.Z + p.Z * z.Z) + t.Z)).ToList();
                }
                if (known.Add(Ends(pts))) Lines.Add(pts);
            }
        }

        private static string Ends(List<XYZ> l)
        {
            string a = Key(l[0]), b = Key(l[l.Count - 1]), m = l.Count > 2 ? Key(l[l.Count / 2]) : "";
            return string.CompareOrdinal(a, b) < 0 ? a + b + m : b + a + m;
        }

        private static string Key(XYZ p) => string.Format(CultureInfo.InvariantCulture, "{0:0.###};{1:0.###};{2:0.###}|",
            p.X + 0.0, p.Y + 0.0, p.Z + 0.0);

        private sealed class Record
        {
            public string Name = "";
            /// <summary>Tokens: Pointer to a record, double, bool or string (a word).</summary>
            public readonly List<object> T = new List<object>();
        }

        private struct Pointer { public int Index; }

        private static bool StartsWith(byte[] d, string s)
        {
            for (int i = 0; i < s.Length; i++) if (d[i] != s[i]) return false;
            return true;
        }

        private static List<Record> ReadText(string text)
        {
            var records = new List<Record>();
            // Header: one line in old versions, three lines (with product and units) since 2.0.
            int pos = text.IndexOf('\n') + 1;
            var first = text.Substring(0, pos).Split(new[] { ' ', '\r', '\n', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (first.Length > 0 && int.TryParse(first[0], out int version) && version >= 200)
                for (int i = 0; i < 2; i++) pos = text.IndexOf('\n', pos) + 1;

            var words = text.Substring(pos).Split(new[] { ' ', '\r', '\n', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            Record cur = null;
            foreach (string w in words)
            {
                if (cur == null)
                {
                    if (w.StartsWith("End-of-", StringComparison.Ordinal)) break;
                    if (w[0] == '-' && w.Length > 1 && char.IsDigit(w[1])) continue; // explicit record number
                    cur = new Record { Name = w };
                }
                else if (w == "#")
                {
                    records.Add(cur);
                    cur = null;
                }
                else if (w[0] == '$' && int.TryParse(w.Substring(1), out int idx)) cur.T.Add(new Pointer { Index = idx });
                else if (double.TryParse(w, NumberStyles.Float, CultureInfo.InvariantCulture, out double v)) cur.T.Add(v);
                else if (w == "forward") cur.T.Add(false);
                else if (w == "reversed") cur.T.Add(true);
                else cur.T.Add(w);
            }
            return records;
        }

        private static List<Record> ReadBinary(byte[] d)
        {
            var records = new List<Record>();
            // "ASM BinaryFile8" keeps integers and pointers in 8 bytes, the other formats in 4.
            int isz = d[14] == (byte)'8' ? 8 : 4;
            int p = 15 + 4 * isz;
            long Int() { long v = isz == 8 ? BitConverter.ToInt64(d, p) : BitConverter.ToInt32(d, p); p += isz; return v; }
            double Dbl() { double v = BitConverter.ToDouble(d, p); p += 8; return v; }
            string Str(int n) { string v = Encoding.UTF8.GetString(d, p, n); p += n; return v; }

            // Product, version, date and three tolerances precede the first record.
            var cur = new Record();
            while (p < d.Length)
            {
                byte tag = d[p++];
                switch (tag)
                {
                    case 2: cur.T.Add((double)(sbyte)d[p]); p += 1; break;
                    case 3: cur.T.Add((double)BitConverter.ToInt16(d, p)); p += 2; break;
                    case 4: case 0x15: cur.T.Add((double)Int()); break;
                    case 5: cur.T.Add((double)BitConverter.ToSingle(d, p)); p += 4; break;
                    case 6: cur.T.Add(Dbl()); break;
                    case 7: { int n = d[p]; p += 1; cur.T.Add(Str(n)); break; }
                    case 8: { int n = BitConverter.ToUInt16(d, p); p += 2; cur.T.Add(Str(n)); break; }
                    case 9: case 0x12: { int n = BitConverter.ToInt32(d, p); p += 4; cur.T.Add(Str(n)); break; }
                    case 0x0A: cur.T.Add(true); break;
                    case 0x0B: cur.T.Add(false); break;
                    case 0x0C: cur.T.Add(new Pointer { Index = (int)Int() }); break;
                    case 0x0D:
                    case 0x0E:
                    {
                        int n = d[p]; p += 1;
                        string w = Str(n);
                        if (cur.Name.Length == 0 || cur.Name.EndsWith("-", StringComparison.Ordinal))
                        {
                            if (cur.Name.Length == 0) cur.T.Clear();
                            cur.Name += w + (tag == 0x0E ? "-" : "");
                        }
                        else cur.T.Add(w);
                        break;
                    }
                    case 0x0F: cur.T.Add("{"); break;
                    case 0x10: cur.T.Add("}"); break;
                    case 0x11:
                        if (cur.Name.StartsWith("End-of-", StringComparison.Ordinal)) return records;
                        records.Add(cur);
                        cur = new Record();
                        break;
                    case 0x13: case 0x14: cur.T.Add(Dbl()); cur.T.Add(Dbl()); cur.T.Add(Dbl()); break;
                    case 0x16: cur.T.Add(Dbl()); cur.T.Add(Dbl()); break;
                    case 0x17: cur.T.Add((double)BitConverter.ToInt64(d, p)); p += 8; break;
                    default: throw new FormatException("Unknown SAB tag " + tag);
                }
            }
            return records;
        }

        private void CollectEdges(List<Record> rs)
        {
            Record At(object t) => t is Pointer p && p.Index >= 0 && p.Index < rs.Count ? rs[p.Index] : null;

            var m = BodyTransform(rs);
            foreach (var r in rs)
            {
                if (r.Name == "cone-surface" || r.Name == "sphere-surface" || r.Name == "torus-surface" || r.Name == "spline-surface")
                    HasCurvedFaces = true;
                if (r.Name != "edge" && !r.Name.EndsWith("-edge", StringComparison.Ordinal)) continue;

                var verts = new List<XYZ>(2);
                Record curve = null;
                bool reversed = false;
                foreach (var t in r.T)
                {
                    var q = At(t);
                    if (q != null && verts.Count < 2 && (q.Name == "vertex" || q.Name.EndsWith("-vertex", StringComparison.Ordinal)))
                    {
                        var pt = q.T.Select(At).FirstOrDefault(x => x != null && x.Name == "point");
                        if (pt != null) verts.Add(TailPoint(pt));
                    }
                    else if (q != null && curve == null && q.Name.EndsWith("-curve", StringComparison.Ordinal)) curve = q;
                    else if (curve != null)
                    {
                        // Edge sense: a boolean, or 0/1 in old text files.
                        if (t is bool b) reversed = b;
                        else if (t is double n) reversed = n == 1.0;
                        break;
                    }
                }
                if (verts.Count != 2) continue; // degenerate edge (apex of a cone) without geometry
                if (curve == null) continue;

                var pts = CurvePoints(curve, verts[0], verts[1], reversed);
                if (pts == null) { SkippedEdges++; continue; }
                Lines.Add(pts.Select(m).ToList());
            }
        }

        private static XYZ TailPoint(Record pt)
        {
            var n = pt.T.OfType<double>().ToList();
            if (n.Count < 3) throw new FormatException("ACIS point without coordinates");
            int k = n.Count - 3;
            return new XYZ(n[k], n[k + 1], n[k + 2]);
        }

        private static Func<XYZ, XYZ> BodyTransform(List<Record> rs)
        {
            var tr = rs.FirstOrDefault(r => r.Name == "transform");
            var n = tr?.T.OfType<double>().ToList();
            if (n == null || n.Count < 13) return p => p;
            // Newer versions put a history number first; the matrix, translation and scale are 13 numbers
            // followed by booleans (text files spell them "rotate", "no_reflect", "no_shear").
            int firstBool = tr.T.FindIndex(t => t is bool || (t is string s && (s.EndsWith("rotate", StringComparison.Ordinal) || s.EndsWith("reflect", StringComparison.Ordinal))));
            int count = (firstBool < 0 ? tr.T : tr.T.Take(firstBool)).Count(t => t is double);
            int o = Math.Max(0, count - 13);
            double k = n[o + 12];
            // Row vectors: p' = scale * p * M + translation.
            return p => new XYZ(
                k * (p.X * n[o] + p.Y * n[o + 3] + p.Z * n[o + 6]) + n[o + 9],
                k * (p.X * n[o + 1] + p.Y * n[o + 4] + p.Z * n[o + 7]) + n[o + 10],
                k * (p.X * n[o + 2] + p.Y * n[o + 5] + p.Z * n[o + 8]) + n[o + 11]);
        }

        private List<XYZ> CurvePoints(Record curve, XYZ a, XYZ b, bool reversed)
        {
            bool closed = Dist(a, b) < 1e-9 * (1 + Math.Abs(a.X) + Math.Abs(a.Y) + Math.Abs(a.Z));
            if (curve.Name == "straight-curve") return new List<XYZ> { a, b };
            flattened = true;
            if (curve.Name == "ellipse-curve")
            {
                // centre, unit normal, major axis, ratio (then the parameter range flags)
                int stop = curve.T.FindIndex(t => t is string);
                var n = (stop < 0 ? curve.T : curve.T.Take(stop)).OfType<double>().ToList();
                int o = FindEllipse(n);
                if (o < 0) return null;
                var c = new XYZ(n[o], n[o + 1], n[o + 2]);
                var u = new XYZ(n[o + 6], n[o + 7], n[o + 8]);
                var v = Xform2D.CrossProduct(new XYZ(n[o + 3], n[o + 4], n[o + 5]), u);
                double ratio = n[o + 9], uu = Dot(u, u);
                double Angle(XYZ p)
                {
                    var d = new XYZ(p.X - c.X, p.Y - c.Y, p.Z - c.Z);
                    return Math.Atan2(Dot(d, v) / (uu * ratio), Dot(d, u) / uu);
                }
                double t0 = Angle(a), sweep = 2 * Math.PI;
                if (!closed)
                {
                    sweep = Angle(b) - t0;
                    while (sweep <= 0) sweep += 2 * Math.PI;
                    if (reversed) sweep -= 2 * Math.PI;
                }
                int steps = CurveFlattening.ArcSteps(Math.Sqrt(uu), sweep, tolerance);
                var pts = new List<XYZ>(steps + 1);
                for (int i = 0; i <= steps; i++)
                {
                    double t = t0 + sweep * i / steps, cs = Math.Cos(t), sn = Math.Sin(t) * ratio;
                    pts.Add(new XYZ(c.X + u.X * cs + v.X * sn, c.Y + u.Y * cs + v.Y * sn, c.Z + u.Z * cs + v.Z * sn));
                }
                return pts;
            }
            var spline = SplinePoints(curve);
            if (spline == null) return null;
            if (closed) return spline;
            int ia = Nearest(spline, a), ib = Nearest(spline, b);
            if (ia > ib) { int t = ia; ia = ib; ib = t; var s = a; a = b; b = s; }
            var part = new List<XYZ> { a };
            for (int i = ia + 1; i < ib; i++) part.Add(spline[i]);
            part.Add(b);
            return part;
        }

        /// <summary>A leading history number may precede the 10 values; the normal must be a unit vector.</summary>
        private static int FindEllipse(List<double> n)
        {
            for (int o = 0; o + 10 <= n.Count && o < 3; o++)
            {
                double l = n[o + 3] * n[o + 3] + n[o + 4] * n[o + 4] + n[o + 5] * n[o + 5];
                double dot = n[o + 3] * n[o + 6] + n[o + 4] * n[o + 7] + n[o + 5] * n[o + 8];
                double uu = n[o + 6] * n[o + 6] + n[o + 7] * n[o + 7] + n[o + 8] * n[o + 8];
                if (Math.Abs(l - 1) < 1e-6 && uu > 0 && Math.Abs(dot) < 1e-6 * Math.Sqrt(uu) &&
                    n[o + 9] > 0 && n[o + 9] <= 1 + 1e-9)
                    return o;
            }
            return -1;
        }

        /// <summary>Approximating B-spline stored with every interpolated curve: "nubs|nurbs degree form knots...".</summary>
        private List<XYZ> SplinePoints(Record curve)
        {
            int at = curve.T.FindIndex(t => t is string s && (s == "nubs" || s == "nurbs"));
            if (at < 0) return null;
            bool rational = (string)curve.T[at] == "nurbs";
            int i = at + 1;
            double Num()
            {
                while (i < curve.T.Count && !(curve.T[i] is double)) i++;
                if (i >= curve.T.Count) throw new FormatException("Truncated ACIS spline");
                return (double)curve.T[i++];
            }
            int degree = (int)Num();
            if (degree < 1 || degree > 25) return null;
            // The form is a word in text files and a number in binary ones.
            if (curve.T[i] is double) i++;
            int nk = (int)Num();
            if (nk < 2 || nk > 100000) return null;
            var knots = new List<double>();
            for (int k = 0; k < nk; k++)
            {
                double value = Num();
                int mult = (int)Num();
                // ACIS drops one repetition at both ends.
                if (k == 0 || k == nk - 1) mult = degree + 1;
                for (int j = 0; j < mult; j++) knots.Add(value);
            }
            int nc = knots.Count - degree - 1;
            if (nc < degree + 1) return null;
            var cp = new double[nc][];
            for (int k = 0; k < nc; k++)
            {
                double x = Num(), y = Num(), z = Num(), w = rational ? Num() : 1.0;
                cp[k] = new[] { x * w, y * w, z * w, w };
            }
            var pts = new List<XYZ>();
            int per = nk > 40 ? 4 : 12;
            for (int span = degree; span < nc; span++)
            {
                double u0 = knots[span], u1 = knots[span + 1];
                if (u1 <= u0) continue;
                var part = Points(per);
                // Halving the step divides the distance from the curve by about four.
                for (int k = per; k < 256 && tolerance > 0 && Sag(part) > 4 * tolerance; ) part = Points(k *= 2);
                pts.AddRange(pts.Count == 0 ? part : part.Skip(1));

                List<XYZ> Points(int m) =>
                    Enumerable.Range(0, m + 1).Select(s => DeBoor(cp, knots, degree, span, u0 + (u1 - u0) * s / m)).ToList();
            }
            return pts.Count >= 2 ? pts : null;
        }

        /// <summary>Largest distance of a point from the middle of its neighbours.</summary>
        private static double Sag(List<XYZ> p)
        {
            double max = 0;
            for (int i = 1; i + 1 < p.Count; i++)
                max = Math.Max(max, Dist(p[i], new XYZ((p[i - 1].X + p[i + 1].X) / 2, (p[i - 1].Y + p[i + 1].Y) / 2, (p[i - 1].Z + p[i + 1].Z) / 2)));
            return max;
        }

        private static XYZ DeBoor(double[][] cp, List<double> knots, int p, int span, double u)
        {
            var d = new double[p + 1][];
            for (int j = 0; j <= p; j++) d[j] = (double[])cp[span - p + j].Clone();
            for (int r = 1; r <= p; r++)
                for (int j = p; j >= r; j--)
                {
                    double k0 = knots[span - p + j], k1 = knots[span + 1 + j - r];
                    double t = k1 > k0 ? (u - k0) / (k1 - k0) : 0.0;
                    for (int c = 0; c < 4; c++) d[j][c] = (1 - t) * d[j - 1][c] + t * d[j][c];
                }
            double w = Math.Abs(d[p][3]) > 1e-300 ? d[p][3] : 1.0;
            return new XYZ(d[p][0] / w, d[p][1] / w, d[p][2] / w);
        }

        private static int Nearest(List<XYZ> pts, XYZ q)
        {
            int best = 0;
            double bd = double.MaxValue;
            for (int i = 0; i < pts.Count; i++)
            {
                double d = Dist(pts[i], q);
                if (d < bd) { bd = d; best = i; }
            }
            return best;
        }

        private static double Dot(XYZ a, XYZ b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;

        private static double Dist(XYZ a, XYZ b)
        {
            double x = a.X - b.X, y = a.Y - b.Y, z = a.Z - b.Z;
            return Math.Sqrt(x * x + y * y + z * z);
        }
    }
}
