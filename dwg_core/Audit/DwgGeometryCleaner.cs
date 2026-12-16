using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Audit
{
    /// <summary>
    /// Autonomous CAD geometry auto-healer (op: "cleanup_geometry").
    /// Deterministic operations:
    /// - flatten_2d: zeroes Z coordinates & resets 2D extrusion normals on all entities.
    /// - remove_zero_length: deletes zero-length lines/polylines, zero-radius circles/arcs, empty texts.
    /// - overkill_duplicates: removes exact duplicate lines/circles/texts and merges collinear overlapping
    ///   lines on the same layer into single clean lines.
    /// - snap_gaps: snaps near-miss endpoints (within snap_tolerance) on the same layer to a shared vertex.
    /// - resolve_text_overlaps: runs AnnotationLayoutSolver to eliminate overlapping labels.
    /// </summary>
    internal static class DwgGeometryCleaner
    {
        public static JObject CleanupGeometry(JObject req)
        {
            string inputPath = (req.Value<string>("file_path") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            string layoutFilter = (req.Value<string>("layout") ?? "").Trim();
            bool force = req.Value<bool?>("force") ?? false;
            double overkillTol = Math.Max(0.05, req.Value<double?>("overkill_tolerance") ?? 0.5);
            double snapTol = Math.Max(0.2, req.Value<double?>("snap_tolerance") ?? 15.0);

            if (string.IsNullOrWhiteSpace(outputPath))
                outputPath = inputPath;

            var opsSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (req["operations"] is JArray opsArr && opsArr.Count > 0)
            {
                foreach (var t in opsArr)
                {
                    var s = t?.ToString()?.Trim();
                    if (!string.IsNullOrEmpty(s)) opsSet.Add(s);
                }
            }
            else
            {
                opsSet.Add("flatten_2d");
                opsSet.Add("remove_zero_length");
                opsSet.Add("overkill_duplicates");
                opsSet.Add("snap_gaps");
                opsSet.Add("resolve_text_overlaps");
            }

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(inputPath, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !force)
            {
                return new JObject
                {
                    ["saved"] = false,
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["message"] = "Чертёж содержит прокси-объекты/спецэлементы. Автолечение остановлено (передайте force=true или выполните через AutoCAD Core Console)."
                };
            }

            var layouts = DwgHelpers.GetLayouts(doc);
            if (!string.IsNullOrEmpty(layoutFilter))
            {
                layouts = layouts
                    .Where(l => l.Name.Equals(layoutFilter, StringComparison.OrdinalIgnoreCase))
                    .ToList();
            }

            int flattenedCount = 0;
            int removedZeroCount = 0;
            int overkillRemovedCount = 0;
            int overkillMergedCount = 0;
            int snappedGapsCount = 0;
            int resolvedTextOverlapsCount = 0;

            foreach (var lay in layouts)
            {
                if (lay?.Block?.Entities == null) continue;
                var block = lay.Block;

                if (opsSet.Contains("flatten_2d"))
                    flattenedCount += FlattenBlock(block);

                if (opsSet.Contains("remove_zero_length"))
                    removedZeroCount += RemoveZeroLength(block);

                if (opsSet.Contains("overkill_duplicates"))
                {
                    var (rem, mrg) = OverkillBlock(block, overkillTol);
                    overkillRemovedCount += rem;
                    overkillMergedCount += mrg;
                }

                if (opsSet.Contains("snap_gaps") && !lay.IsPaperSpace)
                    snappedGapsCount += SnapMicroGaps(block, snapTol);

                if (opsSet.Contains("resolve_text_overlaps"))
                    resolvedTextOverlapsCount += AnnotationLayoutSolver.ResolveOverlaps(block);
            }

            DwgHelpers.SaveDocument(doc, outputPath);

            int totalFixes = flattenedCount + removedZeroCount + overkillRemovedCount +
                             overkillMergedCount + snappedGapsCount + resolvedTextOverlapsCount;

            return new JObject
            {
                ["saved"] = true,
                ["output_path"] = outputPath,
                ["total_fixes"] = totalFixes,
                ["flattened_entities"] = flattenedCount,
                ["removed_zero_length"] = removedZeroCount,
                ["overkill_removed"] = overkillRemovedCount,
                ["overkill_merged_lines"] = overkillMergedCount,
                ["snapped_gaps"] = snappedGapsCount,
                ["resolved_text_overlaps"] = resolvedTextOverlapsCount,
                ["operations_run"] = new JArray(opsSet.OrderBy(x => x)),
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private static int FlattenBlock(BlockRecord block)
        {
            int count = 0;
            foreach (var ent in block.Entities)
            {
                if (ent == null) continue;
                if (!DwgDeepAuditor.HasNonZeroZ(ent, out _)) continue;

                switch (ent)
                {
                    case Line ln:
                        ln.StartPoint = new XYZ(ln.StartPoint.X, ln.StartPoint.Y, 0);
                        ln.EndPoint = new XYZ(ln.EndPoint.X, ln.EndPoint.Y, 0);
                        ln.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case LwPolyline lwp:
                        lwp.Elevation = 0;
                        lwp.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case Circle c:
                        c.Center = new XYZ(c.Center.X, c.Center.Y, 0);
                        c.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case Ellipse el:
                        el.Center = new XYZ(el.Center.X, el.Center.Y, 0);
                        el.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case TextEntity te:
                        te.InsertPoint = new XYZ(te.InsertPoint.X, te.InsertPoint.Y, 0);
                        te.AlignmentPoint = new XYZ(te.AlignmentPoint.X, te.AlignmentPoint.Y, 0);
                        te.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case MText mt:
                        mt.InsertPoint = new XYZ(mt.InsertPoint.X, mt.InsertPoint.Y, 0);
                        mt.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case Insert ins:
                        ins.InsertPoint = new XYZ(ins.InsertPoint.X, ins.InsertPoint.Y, 0);
                        ins.Normal = XYZ.AxisZ;
                        if (ins.Attributes != null)
                        {
                            foreach (var a in ins.Attributes)
                            {
                                a.InsertPoint = new XYZ(a.InsertPoint.X, a.InsertPoint.Y, 0);
                                a.AlignmentPoint = new XYZ(a.AlignmentPoint.X, a.AlignmentPoint.Y, 0);
                            }
                        }
                        count++;
                        break;
                    case Spline sp:
                        for (int i = 0; i < sp.ControlPoints.Count; i++)
                            sp.ControlPoints[i] = new XYZ(sp.ControlPoints[i].X, sp.ControlPoints[i].Y, 0);
                        for (int i = 0; i < sp.FitPoints.Count; i++)
                            sp.FitPoints[i] = new XYZ(sp.FitPoints[i].X, sp.FitPoints[i].Y, 0);
                        sp.Normal = XYZ.AxisZ;
                        count++;
                        break;
                    case Hatch h:
                        h.Elevation = 0;
                        h.Normal = XYZ.AxisZ;
                        count++;
                        break;
                }
            }
            return count;
        }

        private static int RemoveZeroLength(BlockRecord block)
        {
            var toRemove = new List<Entity>();
            foreach (var ent in block.Entities)
            {
                if (ent == null) continue;
                if (DwgDeepAuditor.IsDegenerateEntity(ent, out _))
                    toRemove.Add(ent);
            }
            foreach (var ent in toRemove)
                block.Entities.Remove(ent);
            return toRemove.Count;
        }

        private static (int removed, int merged) OverkillBlock(BlockRecord block, double tol)
        {
            int removed = 0;
            int merged = 0;
            var toRemove = new HashSet<Entity>();

            // 1. Exact duplicate circles & texts on same layer
            var circleKeys = new HashSet<string>();
            var textKeys = new HashSet<string>();
            foreach (var ent in block.Entities)
            {
                string lyr = (ent.Layer?.Name ?? "0").ToUpperInvariant();
                if (ent is Circle c && !(ent is Arc))
                {
                    string key = $"{lyr}|{Math.Round(c.Center.X / tol)}|{Math.Round(c.Center.Y / tol)}|{Math.Round(c.Radius / tol)}";
                    if (!circleKeys.Add(key))
                    {
                        toRemove.Add(ent);
                        removed++;
                    }
                }
                else if (ent is TextEntity te)
                {
                    string key = $"{lyr}|{Math.Round(te.InsertPoint.X / tol)}|{Math.Round(te.InsertPoint.Y / tol)}|{(te.Value ?? "").Trim()}";
                    if (!textKeys.Add(key))
                    {
                        toRemove.Add(ent);
                        removed++;
                    }
                }
            }

            // 2. Collinear overlapping / touching Line entities on the same layer -> merge!
            var linesByLayer = block.Entities
                .OfType<Line>()
                .Where(l => !toRemove.Contains(l))
                .GroupBy(l => (l.Layer?.Name ?? "0").ToUpperInvariant())
                .ToList();

            foreach (var grp in linesByLayer)
            {
                var lines = grp.ToList();
                if (lines.Count < 2) continue;

                // O(N log N) directional + perpendicular-offset bucketed 1D interval sweep:
                // Canonicalizes each line's unit vector into [0, pi) so antiparallel lines share the exact same
                // angle & signed normal distance buckets, then merges overlapping 1D intervals linearly!
                double offsetBinSize = Math.Max(1.0, tol * 4.0);
                const double AngleStepRad = Math.PI / 360.0; // 0.5 degree quantization
                var buckets = new Dictionary<(int angBin, long offBin), List<int>>();
                var lineMeta = new (Line line, XY a, XY b, double ux, double uy, double nx, double ny, double off, double tMin, double tMax)[lines.Count];

                for (int i = 0; i < lines.Count; i++)
                {
                    var ln = lines[i];
                    if (ln == null || toRemove.Contains(ln)) continue;
                    var a = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                    var b = new XY(ln.EndPoint.X, ln.EndPoint.Y);
                    double len = GeometryMath2D.Distance(a, b);
                    if (len < 1e-3) continue;

                    double ux = (b.X - a.X) / len;
                    double uy = (b.Y - a.Y) / len;
                    // Canonicalize direction to upper half-plane (uy > 0, or uy == 0 && ux > 0)
                    if (uy < -1e-9 || (Math.Abs(uy) <= 1e-9 && ux < 0))
                    {
                        ux = -ux;
                        uy = -uy;
                    }
                    double nx = -uy;
                    double ny = ux;
                    double ang = Math.Atan2(uy, ux);
                    if (ang < 0) ang += Math.PI;
                    int angBin = (int)Math.Round(ang / AngleStepRad) % 360;

                    double off = a.X * nx + a.Y * ny;
                    long offBin = (long)Math.Floor(off / offsetBinSize);

                    double pa = a.X * ux + a.Y * uy;
                    double pb = b.X * ux + b.Y * uy;
                    lineMeta[i] = (ln, a, b, ux, uy, nx, ny, off, Math.Min(pa, pb), Math.Max(pa, pb));

                    var key = (angBin, offBin);
                    if (!buckets.TryGetValue(key, out var list))
                    {
                        list = new List<int>();
                        buckets[key] = list;
                    }
                    list.Add(i);
                }

                // Process each bucket (plus adjacent +/-1 angle & offset neighbor keys for boundary safety)
                foreach (var kv in buckets)
                {
                    int ab = kv.Key.angBin;
                    long ob = kv.Key.offBin;
                    var candidateIndices = new List<int>(kv.Value.Count * 2);
                    for (int da = -1; da <= 1; da++)
                    {
                        int nab = (ab + da + 360) % 360;
                        for (long doff = -1; doff <= 1; doff++)
                        {
                            if (buckets.TryGetValue((nab, ob + doff), out var nb))
                            {
                                foreach (int idx in nb)
                                    if (lineMeta[idx].line != null && !toRemove.Contains(lineMeta[idx].line))
                                        candidateIndices.Add(idx);
                            }
                        }
                    }
                    if (candidateIndices.Count < 2) continue;

                    // Sort candidates by 1D projection start tMin so overlapping collinear segments sit right next to each other
                    candidateIndices.Sort((ia, ib) => lineMeta[ia].tMin.CompareTo(lineMeta[ib].tMin));

                    for (int ci = 0; ci < candidateIndices.Count; ci++)
                    {
                        int i1 = candidateIndices[ci];
                        var m1 = lineMeta[i1];
                        if (m1.line == null || toRemove.Contains(m1.line)) continue;

                        double curTMin = m1.tMin;
                        double curTMax = m1.tMax;
                        bool grew = false;

                        for (int cj = ci + 1; cj < candidateIndices.Count; cj++)
                        {
                            int i2 = candidateIndices[cj];
                            if (i2 == i1) continue;
                            var m2 = lineMeta[i2];
                            if (m2.line == null || toRemove.Contains(m2.line)) continue;

                            // Early exit: sorted by tMin, so once m2.tMin > curTMax + tol no further candidate can touch m1!
                            if (m2.tMin > curTMax + tol) break;

                            // Strict parallelism & perpendicular distance verification (identical semantics to pairwise check)
                            if (Math.Abs(m1.ux * m2.ux + m1.uy * m2.uy) < 0.9995) continue;
                            double d2a = Math.Abs((m2.a.X - m1.a.X) * m1.nx + (m2.a.Y - m1.a.Y) * m1.ny);
                            double d2b = Math.Abs((m2.b.X - m1.a.X) * m1.nx + (m2.b.Y - m1.a.Y) * m1.ny);
                            if (d2a > tol || d2b > tol) continue;

                            // Compute m2 projection onto m1's exact direction
                            double p2a = m2.a.X * m1.ux + m2.a.Y * m1.uy;
                            double p2b = m2.b.X * m1.ux + m2.b.Y * m1.uy;
                            double min2 = Math.Min(p2a, p2b);
                            double max2 = Math.Max(p2a, p2b);

                            if (max2 >= curTMin - tol && min2 <= curTMax + tol)
                            {
                                curTMin = Math.Min(curTMin, min2);
                                curTMax = Math.Max(curTMax, max2);
                                toRemove.Add(m2.line);
                                lineMeta[i2].line = null;
                                removed++;
                                merged++;
                                grew = true;
                            }
                        }

                        if (grew)
                        {
                            double baseOff = m1.off;
                            m1.line.StartPoint = new XYZ(m1.ux * curTMin + m1.nx * baseOff, m1.uy * curTMin + m1.ny * baseOff, 0);
                            m1.line.EndPoint = new XYZ(m1.ux * curTMax + m1.nx * baseOff, m1.uy * curTMax + m1.ny * baseOff, 0);
                            lineMeta[i1].a = new XY(m1.line.StartPoint.X, m1.line.StartPoint.Y);
                            lineMeta[i1].b = new XY(m1.line.EndPoint.X, m1.line.EndPoint.Y);
                            lineMeta[i1].tMin = curTMin;
                            lineMeta[i1].tMax = curTMax;
                        }
                    }
                }
            }

            foreach (var ent in toRemove)
                block.Entities.Remove(ent);

            return (removed, merged);
        }

        private static int SnapMicroGaps(BlockRecord block, double snapTol)
        {
            // Collect editable endpoint references on Lines and open LwPolylines
            var refs = new List<(string layer, Func<XY> get, Action<XY> set, Entity owner)>();

            foreach (var ent in block.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                string layer = ent.Layer?.Name ?? "0";
                if (layer.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0 ||
                    layer.IndexOf("Таблиц", StringComparison.OrdinalIgnoreCase) >= 0)
                    continue;

                if (ent is Line ln)
                {
                    refs.Add((layer, () => new XY(ln.StartPoint.X, ln.StartPoint.Y),
                        p => ln.StartPoint = new XYZ(p.X, p.Y, ln.StartPoint.Z), ln));
                    refs.Add((layer, () => new XY(ln.EndPoint.X, ln.EndPoint.Y),
                        p => ln.EndPoint = new XYZ(p.X, p.Y, ln.EndPoint.Z), ln));
                }
                else if (ent is LwPolyline lwp && !lwp.IsClosed && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                {
                    var v0 = lwp.Vertices[0];
                    var vLast = lwp.Vertices[lwp.Vertices.Count - 1];
                    refs.Add((layer, () => v0.Location, p => v0.Location = p, lwp));
                    refs.Add((layer, () => vLast.Location, p => vLast.Location = p, lwp));
                }
            }

            if (refs.Count < 2) return 0;

            var tree = RTree2D<int>.BuildFrom(refs.Select((r, idx) =>
            {
                var p = r.get();
                return new RTreeEntry<int>(new Box2D(p.X, p.Y, p.X, p.Y), idx);
            }).ToList());

            int snapped = 0;
            var snappedIdx = new HashSet<int>();

            for (int i = 0; i < refs.Count; i++)
            {
                if (snappedIdx.Contains(i)) continue;
                var p1 = refs[i].get();
                var searchBox = new Box2D(p1.X - snapTol, p1.Y - snapTol, p1.X + snapTol, p1.Y + snapTol);

                int bestJ = -1;
                double bestD = double.PositiveInfinity;

                foreach (var hit in tree.Query(searchBox))
                {
                    int j = hit.Value;
                    if (j <= i || snappedIdx.Contains(j)) continue;
                    if (ReferenceEquals(refs[i].owner, refs[j].owner)) continue;
                    if (!refs[i].layer.Equals(refs[j].layer, StringComparison.OrdinalIgnoreCase)) continue;

                    double d = GeometryMath2D.Distance(p1, refs[j].get());
                    if (d > 0.05 && d <= snapTol && d < bestD)
                    {
                        bestD = d;
                        bestJ = j;
                    }
                }

                if (bestJ >= 0)
                {
                    var p2 = refs[bestJ].get();
                    var mid = new XY((p1.X + p2.X) * 0.5, (p1.Y + p2.Y) * 0.5);
                    refs[i].set(mid);
                    refs[bestJ].set(mid);
                    snappedIdx.Add(i);
                    snappedIdx.Add(bestJ);
                    snapped++;
                }
            }

            return snapped;
        }
    }
}
