using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Audit
{
    /// <summary>
    /// Deep Normocontrol Auditor v2 (op: "audit_deep").
    /// Runs every standard DwgAuditor rule AND adds geometric/visual QA checks:
    /// 1. Text / MText / MultiLeader / Attribute OBB collision detection (text_overlap) with zoom_bbox.
    /// 2. Paper Space Viewport-scaled Model Space text height validation against GOST 2.304 (1.8..14 mm).
    /// 3. Duplicate & collinear overlapping line detection (OVERKILL audit).
    /// 4. Zero-length & degenerate entity detection.
    /// 5. Non-zero Z coordinates / tilted normals in 2D drawings (FLATTEN audit).
    /// 6. Micro-gaps / near-miss dangling endpoints that break hatches and room topology.
    /// 7. Far spatial outliers (stray entities far from the main drawing cluster).
    /// </summary>
    internal static class DwgDeepAuditor
    {
        private sealed class TextBoxEntry
        {
            public string Handle;
            public string Layer;
            public string Text;
            public double Height;
            public Obb2D Obb;
            public Box2D Aabb;
            public bool IsStampOrTable;
        }

        private sealed class LineSegEntry
        {
            public string Handle;
            public string Layer;
            public XY A;
            public XY B;
            public double Angle;
            public double Length;
            public Box2D Bounds;
        }

        public static JObject AuditDeep(JObject req)
        {
            // 1. Run baseline GOST normocontrol audit first (100% backward compatible schema)
            JObject baseResult = DwgAuditor.Audit(req);

            string path = (req.Value<string>("file_path") ?? "").Trim();
            double gapTolerance = Math.Max(0.5, req.Value<double?>("gap_tolerance") ?? 20.0);
            double overkillTolerance = Math.Max(0.05, req.Value<double?>("overkill_tolerance") ?? 0.5);
            double minPaperTextMm = Math.Max(0.5, req.Value<double?>("min_paper_text_mm") ?? 1.8);
            double maxPaperTextMm = Math.Max(5.0, req.Value<double?>("max_paper_text_mm") ?? 14.0);
            int maxIssuesPerRule = Math.Max(5, Math.Min(100, req.Value<int?>("max_issues_per_rule") ?? 30));

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var layouts = DwgHelpers.GetLayouts(doc);

            var issues = baseResult["issues"] as JArray ?? new JArray();
            int errorCount = baseResult.Value<int>("error_count");
            int warningCount = baseResult.Value<int>("warning_count");
            int infoCount = baseResult.Value<int>("info_count");

            var perRuleEmitted = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var deepTopIssues = new List<(int rank, JObject issueObj)>();

            void AddDeepIssue(string severity, string rule, string layout, string layer, string handle, string detail, Box2D? zoomBox = null, IEnumerable<string> extraHandles = null)
            {
                if (severity == "error") errorCount++;
                else if (severity == "warning") warningCount++;
                else infoCount++;

                perRuleEmitted.TryGetValue(rule, out int cnt);
                if (cnt >= maxIssuesPerRule || issues.Count >= 320) return;
                perRuleEmitted[rule] = cnt + 1;

                var obj = new JObject
                {
                    ["severity"] = severity,
                    ["rule"] = rule,
                    ["layout"] = layout ?? "",
                    ["layer"] = layer ?? "",
                    ["handle"] = handle ?? "",
                    ["detail"] = detail
                };
                if (zoomBox.HasValue && zoomBox.Value.IsValid)
                {
                    var zb = zoomBox.Value;
                    obj["zoom_bbox"] = new JArray(
                        Math.Round(zb.MinX, 2), Math.Round(zb.MinY, 2),
                        Math.Round(zb.MaxX, 2), Math.Round(zb.MaxY, 2));

                    if (deepTopIssues.Count < 16 &&
                        (rule == "text_overlap" || rule == "dangling_endpoints" || rule == "duplicate_overlapping_lines"))
                    {
                        var hList = new List<string>();
                        if (!string.IsNullOrWhiteSpace(handle) && handle != "0") hList.Add(handle);
                        if (extraHandles != null)
                        {
                            foreach (var eh in extraHandles)
                            {
                                if (!string.IsNullOrWhiteSpace(eh) && eh != "0" &&
                                    !hList.Contains(eh, StringComparer.OrdinalIgnoreCase))
                                    hList.Add(eh);
                            }
                        }
                        string effLay = string.IsNullOrWhiteSpace(layout) ? "Model" : layout.Trim();
                        string effSpace = effLay.Equals("Model", StringComparison.OrdinalIgnoreCase) ? "model" : "paper";
                        string mappedSev = severity == "error" ? "high" : (severity == "warning" ? "medium" : "low");
                        int rank = mappedSev == "high" ? 1 : (mappedSev == "medium" ? 2 : 3);
                        deepTopIssues.Add((rank, new JObject
                        {
                            ["kind"] = rule,
                            ["severity"] = mappedSev,
                            ["layout"] = effLay,
                            ["space"] = effSpace,
                            ["handles"] = new JArray(hList.Take(4)),
                            ["bbox"] = new JArray(
                                Math.Round(zb.MinX, 2), Math.Round(zb.MinY, 2),
                                Math.Round(zb.MaxX, 2), Math.Round(zb.MaxY, 2)),
                            ["summary"] = detail,
                            ["fix_hint"] = rule == "dangling_endpoints"
                                ? "Замкните микро-разрыв контура (join / extend / pedit_join)."
                                : (rule == "duplicate_overlapping_lines"
                                    ? "Удалите дублирующиеся отрезки через cleanup_geometry(overkill)."
                                    : "Сместите одну из пересекающихся подписей через modify_dwg_geometry(move).")
                        }));
                    }
                }
                issues.Add(obj);
            }

            int textOverlapsCount = 0;
            int viewportBadTextHeightCount = 0;
            int duplicateLinesCount = 0;
            int zeroLengthCount = 0;
            int nonZeroZCount = 0;
            int microGapsCount = 0;
            int farOutliersCount = 0;

            var modelLayout = layouts.FirstOrDefault(l => !l.IsPaperSpace);

            // 2. Per-layout geometric & visual checks
            foreach (var lay in layouts)
            {
                if (lay?.Block?.Entities == null) continue;

                var textBoxes = new List<TextBoxEntry>();
                var lineSegs = new List<LineSegEntry>();
                var endpoints = new List<(XY pt, string layer, string handle)>();
                var centersX = new List<double>();
                var centersY = new List<double>();
                var entityCenters = new List<(Entity ent, XY center, Box2D box)>();

                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null || ent.IsInvisible) continue;
                    string layerName = ent.Layer?.Name ?? "0";
                    string h = DwgHelpers.FormatHandle(ent.Handle);
                    bool isStampOrTable = DrawingStandardProfile.IsStampOrFrameLayer(layerName);

                    // 2a. Non-zero Z check (for 2D engineering drawings)
                    if (HasNonZeroZ(ent, out double maxAbsZ))
                    {
                        nonZeroZCount++;
                        var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                        AddDeepIssue("warning", "non_zero_z", lay.Name, layerName, h,
                            $"Объект {ent.ObjectType} имеет ненулевую координату Z ({Math.Round(maxAbsZ, 2)} мм) — в 2D-чертеже это ломает привязки, размеры и площади (требуется FLATTEN).",
                            b.IsValid ? b.Inflate(Math.Max(200, b.Width * 0.2)) : (Box2D?)null);
                    }

                    // 2b. Zero-length / degenerate entities
                    if (IsDegenerateEntity(ent, out string degReason))
                    {
                        zeroLengthCount++;
                        AddDeepIssue("warning", "zero_length_entity", lay.Name, layerName, h,
                            $"Вырожденный объект {ent.ObjectType} на слое «{layerName}»: {degReason}.");
                        continue;
                    }

                    // Collect bounds for outlier analysis
                    if (!(ent is Viewport))
                    {
                        var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                        if (eb.IsValid)
                        {
                            var c = eb.Center;
                            centersX.Add(c.X);
                            centersY.Add(c.Y);
                            entityCenters.Add((ent, c, eb));
                        }
                    }

                    // 2c. Collect text OBBs for overlap detection
                    if (TryBuildTextBox(ent, layerName, h, isStampOrTable, out var tb))
                        textBoxes.Add(tb);

                    // 2d. Collect segments for duplicate/overkill & micro-gap analysis
                    if (ent is Line ln)
                    {
                        var a = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                        var b = new XY(ln.EndPoint.X, ln.EndPoint.Y);
                        double len = GeometryMath2D.Distance(a, b);
                        if (len >= 1e-3)
                        {
                            var box = Box2D.Empty;
                            box.Include(a);
                            box.Include(b);
                            double ang = Math.Atan2(b.Y - a.Y, b.X - a.X);
                            if (ang < 0) ang += Math.PI;
                            if (ang >= Math.PI - 1e-6) ang = 0;

                            lineSegs.Add(new LineSegEntry
                            {
                                Handle = h,
                                Layer = layerName,
                                A = a,
                                B = b,
                                Angle = ang,
                                Length = len,
                                Bounds = box
                            });
                            if (!isStampOrTable)
                            {
                                endpoints.Add((a, layerName, h));
                                endpoints.Add((b, layerName, h));
                            }
                        }
                    }
                    else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                    {
                        var pts = GeometryMath2D.SampleLwPolyline(lwp);
                        if (!lwp.IsClosed && pts.Count >= 2 && !isStampOrTable)
                        {
                            endpoints.Add((pts[0], layerName, h));
                            endpoints.Add((pts[pts.Count - 1], layerName, h));
                        }
                        for (int i = 0; i < pts.Count - 1; i++)
                        {
                            double len = GeometryMath2D.Distance(pts[i], pts[i + 1]);
                            if (len < 1e-3) continue;
                            var box = Box2D.Empty;
                            box.Include(pts[i]);
                            box.Include(pts[i + 1]);
                            double ang = Math.Atan2(pts[i + 1].Y - pts[i].Y, pts[i + 1].X - pts[i].X);
                            if (ang < 0) ang += Math.PI;
                            if (ang >= Math.PI - 1e-6) ang = 0;
                            lineSegs.Add(new LineSegEntry
                            {
                                Handle = h,
                                Layer = layerName,
                                A = pts[i],
                                B = pts[i + 1],
                                Angle = ang,
                                Length = len,
                                Bounds = box
                            });
                        }
                    }
                }

                // --- Check 1: Text OBB collisions via R-tree ---
                if (textBoxes.Count >= 2)
                {
                    var textTree = RTree2D<TextBoxEntry>.BuildFrom(
                        textBoxes.Select(t => new RTreeEntry<TextBoxEntry>(t.Aabb, t)).ToList());
                    var seenTextPairs = new HashSet<string>();

                    for (int i = 0; i < textBoxes.Count; i++)
                    {
                        var a = textBoxes[i];
                        // Shrink slightly by 8% of cap height to avoid false positives on tightly spaced table cells
                        double shrink = Math.Min(a.Height * 0.08, 0.35);
                        var obbA = new Obb2D(a.Obb.Center,
                            Math.Max(0.1, a.Obb.HalfWidth - shrink),
                            Math.Max(0.1, a.Obb.HalfHeight - shrink),
                            a.Obb.AngleRad);

                        foreach (var hit in textTree.Query(a.Aabb))
                        {
                            var b = hit.Value;
                            if (ReferenceEquals(a, b)) continue;
                            if (a.IsStampOrTable && b.IsStampOrTable) continue; // stamp cell packing is intentional

                            string pairKey = string.CompareOrdinal(a.Handle, b.Handle) <= 0
                                ? a.Handle + "|" + b.Handle
                                : b.Handle + "|" + a.Handle;
                            if (!seenTextPairs.Add(pairKey)) continue;

                            double shrinkB = Math.Min(b.Height * 0.08, 0.35);
                            var obbB = new Obb2D(b.Obb.Center,
                                Math.Max(0.1, b.Obb.HalfWidth - shrinkB),
                                Math.Max(0.1, b.Obb.HalfHeight - shrinkB),
                                b.Obb.AngleRad);

                            if (obbA.Intersects(obbB))
                            {
                                textOverlapsCount++;
                                var zb = Box2D.Union(a.Aabb, b.Aabb);
                                zb = zb.Inflate(Math.Max(a.Height, b.Height) * 2.5);
                                AddDeepIssue("error", "text_overlap", lay.Name, a.Layer, a.Handle,
                                    $"Наложение текстов: «{Trunc(a.Text, 32)}» (#{a.Handle}) перекрывается с «{Trunc(b.Text, 32)}» (#{b.Handle}).",
                                    zb, new[] { b.Handle });
                            }
                        }
                    }
                }

                // --- Check 2: Duplicate & collinear overlapping segments (OVERKILL) ---
                if (lineSegs.Count >= 2)
                {
                    var segTree = RTree2D<LineSegEntry>.BuildFrom(
                        lineSegs.Select(s => new RTreeEntry<LineSegEntry>(s.Bounds.Inflate(overkillTolerance), s)).ToList());
                    var seenSegPairs = new HashSet<string>();

                    for (int i = 0; i < lineSegs.Count; i++)
                    {
                        var s1 = lineSegs[i];
                        foreach (var hit in segTree.Query(s1.Bounds.Inflate(overkillTolerance)))
                        {
                            var s2 = hit.Value;
                            if (ReferenceEquals(s1, s2)) continue;
                            if (s1.Handle == s2.Handle) continue; // segments of the same polyline
                            if (!s1.Layer.Equals(s2.Layer, StringComparison.OrdinalIgnoreCase)) continue;

                            string pairKey = string.CompareOrdinal(s1.Handle, s2.Handle) <= 0
                                ? s1.Handle + "|" + s2.Handle
                                : s2.Handle + "|" + s1.Handle;
                            if (!seenSegPairs.Add(pairKey)) continue;

                            if (AreCollinearOverlapping(s1, s2, overkillTolerance, out double overlapLen))
                            {
                                duplicateLinesCount++;
                                var zb = Box2D.Union(s1.Bounds, s2.Bounds).Inflate(Math.Max(100, overlapLen * 0.25));
                                AddDeepIssue("warning", "duplicate_overlapping_lines", lay.Name, s1.Layer, s1.Handle,
                                    $"Дублирование/наложение отрезков на слое «{s1.Layer}»: #{s1.Handle} и #{s2.Handle} перекрываются на {Math.Round(overlapLen, 1)} мм (требуется OVERKILL).",
                                    zb, new[] { s2.Handle });
                            }
                        }
                    }
                }

                // --- Check 3: Micro-gaps / near-miss dangling endpoints ---
                if (endpoints.Count >= 2 && !lay.IsPaperSpace)
                {
                    var epTree = RTree2D<int>.BuildFrom(
                        endpoints.Select((ep, idx) =>
                        {
                            var b = new Box2D(ep.pt.X, ep.pt.Y, ep.pt.X, ep.pt.Y);
                            return new RTreeEntry<int>(b, idx);
                        }).ToList());
                    var seenEpPairs = new HashSet<long>();

                    for (int i = 0; i < endpoints.Count; i++)
                    {
                        var ep1 = endpoints[i];
                        var searchBox = new Box2D(ep1.pt.X - gapTolerance, ep1.pt.Y - gapTolerance,
                                                  ep1.pt.X + gapTolerance, ep1.pt.Y + gapTolerance);
                        foreach (var hit in epTree.Query(searchBox))
                        {
                            int j = hit.Value;
                            if (j <= i) continue;
                            var ep2 = endpoints[j];
                            if (ep1.handle == ep2.handle) continue;
                            if (!ep1.layer.Equals(ep2.layer, StringComparison.OrdinalIgnoreCase)) continue;

                            double d = GeometryMath2D.Distance(ep1.pt, ep2.pt);
                            if (d > 0.15 && d <= gapTolerance)
                            {
                                long pk = ((long)i << 32) | (uint)j;
                                if (!seenEpPairs.Add(pk)) continue;

                                microGapsCount++;
                                var zb = new Box2D(
                                    Math.Min(ep1.pt.X, ep2.pt.X) - gapTolerance * 5,
                                    Math.Min(ep1.pt.Y, ep2.pt.Y) - gapTolerance * 5,
                                    Math.Max(ep1.pt.X, ep2.pt.X) + gapTolerance * 5,
                                    Math.Max(ep1.pt.Y, ep2.pt.Y) + gapTolerance * 5);
                                AddDeepIssue("info", "dangling_endpoints", lay.Name, ep1.layer, ep1.handle,
                                    $"Микро-разрыв (незамкнутый стык) {Math.Round(d, 2)} мм между #{ep1.handle} и #{ep2.handle} на слое «{ep1.layer}» в точке ({Math.Round(ep1.pt.X, 1)}, {Math.Round(ep1.pt.Y, 1)}).",
                                    zb, new[] { ep2.handle });
                            }
                        }
                    }
                }

                // --- Check 4: Far spatial outliers via IQR ---
                if (centersX.Count >= 12)
                {
                    centersX.Sort();
                    centersY.Sort();
                    double q1x = centersX[centersX.Count / 4], q3x = centersX[(centersX.Count * 3) / 4];
                    double q1y = centersY[centersY.Count / 4], q3y = centersY[(centersY.Count * 3) / 4];
                    double iqrX = Math.Max(1000.0, q3x - q1x);
                    double iqrY = Math.Max(1000.0, q3y - q1y);
                    double minX = q1x - iqrX * 15.0, maxX = q3x + iqrX * 15.0;
                    double minY = q1y - iqrY * 15.0, maxY = q3y + iqrY * 15.0;

                    foreach (var (ent, c, eb) in entityCenters)
                    {
                        if (c.X < minX || c.X > maxX || c.Y < minY || c.Y > maxY)
                        {
                            farOutliersCount++;
                            AddDeepIssue("warning", "far_outlier_entities", lay.Name, ent.Layer?.Name ?? "0",
                                DwgHelpers.FormatHandle(ent.Handle),
                                $"Объект {ent.ObjectType} улетел далеко от основного чертежа: ({Math.Round(c.X, 1)}, {Math.Round(c.Y, 1)}) — ломает Zoom Extents.",
                                eb.Inflate(500));
                        }
                    }
                }

                // --- Check 5: Paper Space Viewport-scaled text height check ---
                if (lay.IsPaperSpace && modelLayout != null)
                {
                    foreach (var vp in lay.Block.Entities.OfType<Viewport>())
                    {
                        if (vp == null || vp.Width <= 1e-3 || vp.Height <= 1e-3 || vp.ViewHeight <= 1e-3)
                            continue;
                        if (vp.Id <= 1) continue; // ID 1 is the paper space overall viewport

                        double scale = vp.Height / vp.ViewHeight;
                        if (scale <= 1e-6 || scale > 100.0) continue;

                        double modelHalfH = vp.ViewHeight * 0.5;
                        double modelHalfW = modelHalfH * (vp.Width / vp.Height);
                        var vpModelBox = new Box2D(
                            vp.ViewCenter.X - modelHalfW,
                            vp.ViewCenter.Y - modelHalfH,
                            vp.ViewCenter.X + modelHalfW,
                            vp.ViewCenter.Y + modelHalfH);

                        double invScale = Math.Round(1.0 / scale, 2);

                        foreach (var ment in modelLayout.Block.Entities)
                        {
                            double hModel = 0;
                            string txt = "";
                            if (ment is TextEntity mte)
                            {
                                hModel = mte.Height;
                                txt = (mte.Value ?? "").Trim();
                            }
                            else if (ment is MText mmt)
                            {
                                hModel = mmt.Height;
                                txt = DwgHelpers.GetMTextPlain(mmt);
                            }
                            else continue;

                            if (hModel <= 1e-4 || string.IsNullOrWhiteSpace(txt)) continue;
                            var mb = GeometryMath2D.ComputeEntityBounds(ment, Xform2D.Identity);
                            if (!mb.IsValid || !vpModelBox.Intersects(mb)) continue;

                            double paperH = hModel * scale;
                            if (paperH < minPaperTextMm)
                            {
                                viewportBadTextHeightCount++;
                                AddDeepIssue("warning", "viewport_scaled_text_height", lay.Name, ment.Layer?.Name ?? "0",
                                    DwgHelpers.FormatHandle(ment.Handle),
                                    $"Текст «{Trunc(txt, 28)}» в ВЭ масштаба 1:{invScale} (лист «{lay.Name}») выйдет на печать высотой {Math.Round(paperH, 2)} мм (< {minPaperTextMm} мм ГОСТ 2.304)!",
                                    mb.Inflate(hModel * 3.0));
                            }
                            else if (paperH > maxPaperTextMm && txt.Length > 3)
                            {
                                viewportBadTextHeightCount++;
                                AddDeepIssue("info", "viewport_scaled_text_height", lay.Name, ment.Layer?.Name ?? "0",
                                    DwgHelpers.FormatHandle(ment.Handle),
                                    $"Текст «{Trunc(txt, 28)}» в ВЭ масштаба 1:{invScale} (лист «{lay.Name}») выйдет на печать высотой {Math.Round(paperH, 2)} мм (> {maxPaperTextMm} мм).",
                                    mb.Inflate(hModel * 2.0));
                            }
                        }
                    }
                }
            }

            DrawingStandardProfile profile = null;
            if (req["standard_profile"] != null && req["standard_profile"].Type != JTokenType.Null)
                profile = DrawingStandardProfile.ResolveFromToken(req["standard_profile"], strictString: true);
            var qualityReport = DrawingQualityScorer.EvaluateDocument(doc, profile);

            var mergedTopIssues = new JArray();
            var seenTopKeys = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (qualityReport["top_issues"] is JArray qrTop)
            {
                foreach (var tok in qrTop)
                {
                    if (tok is JObject jo)
                    {
                        string k = (jo.Value<string>("kind") ?? "") + "|" + (jo.Value<string>("layout") ?? "") + "|" +
                                   string.Join(",", (jo["handles"] as JArray ?? new JArray()).Select(h => h?.ToString() ?? ""));
                        if (seenTopKeys.Add(k))
                            mergedTopIssues.Add(jo.DeepClone());
                    }
                }
            }
            foreach (var item in deepTopIssues.OrderBy(d => d.rank))
            {
                if (mergedTopIssues.Count >= 10) break;
                var jo = item.issueObj;
                string k = (jo.Value<string>("kind") ?? "") + "|" + (jo.Value<string>("layout") ?? "") + "|" +
                           string.Join(",", (jo["handles"] as JArray ?? new JArray()).Select(h => h?.ToString() ?? ""));
                if (seenTopKeys.Add(k))
                    mergedTopIssues.Add(jo);
            }

            baseResult["deep_audit"] = true;
            baseResult["error_count"] = errorCount;
            baseResult["warning_count"] = warningCount;
            baseResult["info_count"] = infoCount;
            baseResult["issues"] = issues;
            baseResult["quality_report"] = qualityReport;
            baseResult["top_issues"] = mergedTopIssues;
            baseResult["deep_metrics"] = new JObject
            {
                ["text_overlaps"] = textOverlapsCount,
                ["viewport_bad_text_heights"] = viewportBadTextHeightCount,
                ["duplicate_overlapping_lines"] = duplicateLinesCount,
                ["zero_length_entities"] = zeroLengthCount,
                ["non_zero_z_entities"] = nonZeroZCount,
                ["dangling_micro_gaps"] = microGapsCount,
                ["far_outlier_entities"] = farOutliersCount
            };
            return baseResult;
        }

        private static bool TryBuildTextBox(Entity ent, string layerName, string handle, bool isStampOrTable, out TextBoxEntry entry)
        {
            entry = null;
            if (ent is TextEntity te)
            {
                string txt = (te.Value ?? "").Trim();
                if (string.IsNullOrEmpty(txt) || te.Height <= 1e-4) return false;
                bool useAlign = (te.HorizontalAlignment != TextHorizontalAlignment.Left ||
                                 te.VerticalAlignment != TextVerticalAlignmentType.Baseline) &&
                                (Math.Abs(te.AlignmentPoint.X) > 1e-6 || Math.Abs(te.AlignmentPoint.Y) > 1e-6);
                XY anchor = useAlign
                    ? new XY(te.AlignmentPoint.X, te.AlignmentPoint.Y)
                    : new XY(te.InsertPoint.X, te.InsertPoint.Y);
                var att = GeometryMath2D.MapTextAlignToAttachment(te.HorizontalAlignment, te.VerticalAlignment);
                double wf = te.WidthFactor > 0.05 ? te.WidthFactor : 0.85;
                var obb = GeometryMath2D.EstimateTextObb(txt, anchor, te.Height, wf, te.Rotation, att);
                entry = new TextBoxEntry
                {
                    Handle = handle,
                    Layer = layerName,
                    Text = txt,
                    Height = te.Height,
                    Obb = obb,
                    Aabb = obb.ToAabb(),
                    IsStampOrTable = isStampOrTable
                };
                return true;
            }
            if (ent is MText mt)
            {
                string txt = DwgHelpers.GetMTextPlain(mt);
                if (string.IsNullOrEmpty(txt) || mt.Height <= 1e-4) return false;
                XY anchor = new XY(mt.InsertPoint.X, mt.InsertPoint.Y);
                var obb = GeometryMath2D.EstimateTextObb(txt, anchor, mt.Height, 0.85, mt.Rotation, mt.AttachmentPoint, mt.RectangleWidth);
                entry = new TextBoxEntry
                {
                    Handle = handle,
                    Layer = layerName,
                    Text = txt,
                    Height = mt.Height,
                    Obb = obb,
                    Aabb = obb.ToAabb(),
                    IsStampOrTable = isStampOrTable
                };
                return true;
            }
            if (ent is MultiLeader ml && ml.ContextData != null)
            {
                string txt = DwgHelpers.CleanMText(ml.ContextData.TextLabel ?? "");
                if (string.IsNullOrEmpty(txt)) return false;
                double th = ml.ContextData.TextHeight > 0 ? ml.ContextData.TextHeight : 2.5;
                XY anchor = new XY(ml.ContextData.TextLocation.X, ml.ContextData.TextLocation.Y);
                var obb = GeometryMath2D.EstimateTextObb(txt, anchor, th, 0.85, ml.ContextData.TextRotation, AttachmentPointType.BottomLeft);
                entry = new TextBoxEntry
                {
                    Handle = handle,
                    Layer = layerName,
                    Text = txt,
                    Height = th,
                    Obb = obb,
                    Aabb = obb.ToAabb(),
                    IsStampOrTable = isStampOrTable
                };
                return true;
            }
            return false;
        }

        internal static bool HasNonZeroZ(Entity ent, out double maxAbsZ)
        {
            maxAbsZ = 0.0;
            const double eps = 1e-3;
            switch (ent)
            {
                case Line ln:
                    maxAbsZ = Math.Max(Math.Abs(ln.StartPoint.Z), Math.Abs(ln.EndPoint.Z));
                    return maxAbsZ > eps;
                case LwPolyline lwp:
                    maxAbsZ = Math.Abs(lwp.Elevation);
                    return maxAbsZ > eps;
                case Circle c:
                    maxAbsZ = Math.Abs(c.Center.Z);
                    return maxAbsZ > eps;
                case Ellipse el:
                    maxAbsZ = Math.Abs(el.Center.Z);
                    return maxAbsZ > eps;
                case TextEntity te:
                    maxAbsZ = Math.Max(Math.Abs(te.InsertPoint.Z), Math.Abs(te.AlignmentPoint.Z));
                    return maxAbsZ > eps;
                case MText mt:
                    maxAbsZ = Math.Abs(mt.InsertPoint.Z);
                    return maxAbsZ > eps;
                case Insert ins:
                    maxAbsZ = Math.Abs(ins.InsertPoint.Z);
                    return maxAbsZ > eps;
                case Spline sp:
                    if (sp.ControlPoints != null && sp.ControlPoints.Count > 0)
                        maxAbsZ = sp.ControlPoints.Max(p => Math.Abs(p.Z));
                    return maxAbsZ > eps;
                case Hatch h:
                    maxAbsZ = Math.Abs(h.Elevation);
                    return maxAbsZ > eps;
                default:
                    return false;
            }
        }

        internal static bool IsDegenerateEntity(Entity ent, out string reason)
        {
            reason = "";
            switch (ent)
            {
                case Line ln:
                {
                    double len = Math.Sqrt(
                        Math.Pow(ln.EndPoint.X - ln.StartPoint.X, 2) +
                        Math.Pow(ln.EndPoint.Y - ln.StartPoint.Y, 2) +
                        Math.Pow(ln.EndPoint.Z - ln.StartPoint.Z, 2));
                    if (len < 1e-3) { reason = "нулевая длина отрезка"; return true; }
                    return false;
                }
                case LwPolyline lwp:
                {
                    if (lwp.Vertices == null || lwp.Vertices.Count < 2)
                    {
                        reason = "полилиния содержит менее 2 вершин";
                        return true;
                    }
                    double total = 0;
                    for (int i = 0; i < lwp.Vertices.Count - 1; i++)
                        total += GeometryMath2D.Distance(lwp.Vertices[i].Location, lwp.Vertices[i + 1].Location);
                    if (total < 1e-3) { reason = "нулевая суммарная длина полилинии"; return true; }
                    return false;
                }
                case Circle c:
                    if (c.Radius < 1e-3) { reason = "нулевой радиус окружности/дуги"; return true; }
                    return false;
                case TextEntity te:
                    if (string.IsNullOrWhiteSpace(te.Value)) { reason = "пустой текстовый примитив"; return true; }
                    return false;
                case MText mt:
                    if (string.IsNullOrWhiteSpace(DwgHelpers.GetMTextPlain(mt))) { reason = "пустой MText"; return true; }
                    return false;
                default:
                    return false;
            }
        }

        private static bool AreCollinearOverlapping(LineSegEntry s1, LineSegEntry s2, double tol, out double overlapLen)
        {
            overlapLen = 0;
            // Angle tolerance ~0.6 deg
            double dAng = Math.Abs(s1.Angle - s2.Angle);
            if (dAng > Math.PI * 0.5) dAng = Math.PI - dAng;
            if (dAng > 0.012) return false;

            // Direction unit vector along s1
            double ux = (s1.B.X - s1.A.X) / s1.Length;
            double uy = (s1.B.Y - s1.A.Y) / s1.Length;
            double nx = -uy, ny = ux;

            // Perpendicular distance of s2 endpoints to s1 line
            double d2a = Math.Abs((s2.A.X - s1.A.X) * nx + (s2.A.Y - s1.A.Y) * ny);
            double d2b = Math.Abs((s2.B.X - s1.A.X) * nx + (s2.B.Y - s1.A.Y) * ny);
            if (d2a > tol || d2b > tol) return false;

            // Project onto s1 axis
            double p2a = (s2.A.X - s1.A.X) * ux + (s2.A.Y - s1.A.Y) * uy;
            double p2b = (s2.B.X - s1.A.X) * ux + (s2.B.Y - s1.A.Y) * uy;
            double min2 = Math.Min(p2a, p2b);
            double max2 = Math.Max(p2a, p2b);

            double ovMin = Math.Max(0.0, min2);
            double ovMax = Math.Min(s1.Length, max2);
            overlapLen = ovMax - ovMin;
            return overlapLen > Math.Max(tol * 2.0, 1.0);
        }

        private static string Trunc(string s, int max)
        {
            if (string.IsNullOrEmpty(s)) return "";
            s = s.Replace("\r", " ").Replace("\n", " ").Trim();
            return s.Length <= max ? s : s.Substring(0, max - 1) + "…";
        }
    }
}
