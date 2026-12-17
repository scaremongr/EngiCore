using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Audit
{
    /// <summary>
    /// Built-in deterministic Geometric Quality Gate (op: "evaluate_drawing_quality",
    /// also attached automatically to build_drawing results as "quality_report").
    /// Gives an AI agent instant mathematical self-critique (< 15 ms):
    /// - Viewport fill ratio (detects tiny drawings or clipped viewports);
    /// - Paper Space collisions (Viewport overlapping tables or title blocks);
    /// - Table cell text overflow check (via TextMetrics);
    /// - Overlapping text/annotation OBBs & microscopic paper text (< 1.4 mm);
    /// - Actionable 1-line fix recommendations for the agent.
    /// </summary>
    internal static class DrawingQualityScorer
    {
        public static JObject EvaluateFile(JObject req)
        {
            string filePath = (req.Value<string>("file_path") ?? "").Trim();
            if (string.IsNullOrEmpty(filePath) || !File.Exists(filePath))
                throw new FileNotFoundException("Файл DWG не найден.", filePath);

            var warnings = new List<string>();
            using (XrefResolver.BeginScope(filePath, req))
            {
                var doc = DwgHelpers.LoadDocument(filePath, warnings);
                var rep = EvaluateDocument(doc);
                rep["parser_warnings"] = new JArray(warnings);
                return rep;
            }
        }

        public static JObject EvaluateDocument(CadDocument doc)
        {
            int score = 100;
            var fixes = new List<string>();
            var vpReports = new JArray();

            int tableOverflows = 0;
            int paperCollisions = 0;
            int textOverlaps = 0;
            int tinyPaperTexts = 0;
            int oversizedPaperTexts = 0;
            int scaleMismatches = 0;
            int geometryTextCrossings = 0;
            int overlappingDimensions = 0;
            int orphanRoomTags = 0;
            var crossedLabelSamples = new List<string>();
            var tinyTextSamples = new List<string>();
            var oversizedTextSamples = new List<string>();
            var orphanRoomSamples = new List<string>();
            var dimStyleScales = new List<double>();
            var issues = new List<(int rank, string kind, string severity, string layout, List<string> handles, Box2D bbox, string summary, string fixHint)>();

            void AddIssue(string kind, string severity, string layout, IEnumerable<string> handles, Box2D bbox, string summary, string fixHint)
            {
                int rank = severity == "critical" ? 0 : (severity == "high" ? 1 : (severity == "medium" ? 2 : 3));
                var hList = handles != null
                    ? handles.Where(h => !string.IsNullOrWhiteSpace(h) && h != "0").Distinct(StringComparer.OrdinalIgnoreCase).Take(4).ToList()
                    : new List<string>();
                issues.Add((rank, kind, severity, layout ?? "", hList, bbox, summary ?? "", fixHint ?? ""));
            }

            Box2D UnionBoxes(Box2D a, Box2D b)
            {
                var u = Box2D.Empty;
                if (a.IsValid) u.Include(a);
                if (b.IsValid) u.Include(b);
                return u;
            }

            // 1. ModelSpace bounds, texts, block attributes, walls, dimensions, and structural/schematic line obstacles
            var modelBounds = Box2D.Empty;
            var wallEnvelope = Box2D.Empty;
            var modelTexts = new List<(Obb2D obb, Box2D aabb, double height, string text, string layer, string handle, bool masked)>();
            var modelAttrBoxes = new List<(Box2D box, string ownerBlock, XY insertPt, string label, string handle)>();
            var modelLineSegs = new List<(XY a, XY b, Box2D box)>();
            var modelTables = new List<Box2D>();
            var linearDims = new List<DimensionLinear>();

            foreach (var ent in doc.ModelSpace.Entities)
            {
                if (ent == null || ent.IsInvisible) continue;
                var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                if (b.IsValid) modelBounds.Include(b);

                string lyr = ent.Layer?.Name ?? "0";
                string hStr = DwgHelpers.FormatHandle(ent.Handle);
                if (b.IsValid && (lyr.IndexOf("Стен", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                  lyr.IndexOf("WALL", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                  lyr.IndexOf("Перегород", StringComparison.OrdinalIgnoreCase) >= 0))
                {
                    wallEnvelope.Include(b);
                }

                if (ent is TextEntity te && !string.IsNullOrWhiteSpace(te.Value))
                {
                    TextMetrics.ResolveTextEntityPlacement(te, Xform2D.Identity, out XY a, out var att, out double h, out double wf, out double rot);
                    var obb = TextMetrics.ComputeTextObb(te.Value, a, h, wf, rot, att);
                    modelTexts.Add((obb, obb.ToAabb(), h, te.Value.Trim(), lyr, hStr, false));
                }
                else if (ent is MText mt)
                {
                    string pl = DwgHelpers.GetMTextPlain(mt);
                    if (!string.IsNullOrWhiteSpace(pl))
                    {
                        double wf = TextMetrics.ExtractMTextWidthFactor(mt);
                        var obb = TextMetrics.ComputeTextObb(pl, new XY(mt.InsertPoint.X, mt.InsertPoint.Y), mt.Height, wf, mt.Rotation, mt.AttachmentPoint, mt.RectangleWidth);
                        bool hasBgMask = mt.BackgroundFillFlags != BackgroundFillFlags.None;
                        modelTexts.Add((obb, obb.ToAabb(), mt.Height, pl, lyr, hStr, hasBgMask));
                    }
                }
                else if (ent is TableEntity tbl)
                {
                    tableOverflows += CountTableCellOverflows(tbl);
                    if (b.IsValid) modelTables.Add(b);
                }
                else if (ent is Dimension dAny)
                {
                    if (dAny is DimensionLinear dLin) linearDims.Add(dLin);
                    double ds = dAny.Style?.ScaleFactor ?? 0.0;
                    if (ds > 1e-4) dimStyleScales.Add(ds);
                }
                else if (ent is Insert ins)
                {
                    string bn = ins.Block?.Name ?? "";
                    if (ins.Attributes != null && ins.Attributes.Count > 0 && b.IsValid)
                    {
                        string lbl = string.Join(" ", ins.Attributes.Where(a => !string.IsNullOrWhiteSpace(a?.Value)).Select(a => a.Value.Trim()).Take(2));
                        modelAttrBoxes.Add((b, bn, new XY(ins.InsertPoint.X, ins.InsertPoint.Y), lbl, hStr));
                    }
                }
                else if (ent is Line ln && modelLineSegs.Count <= 8000)
                {
                    if (!IsNonObstacleLayerForTextCrossing(lyr) && b.IsValid)
                    {
                        modelLineSegs.Add((new XY(ln.StartPoint.X, ln.StartPoint.Y), new XY(ln.EndPoint.X, ln.EndPoint.Y), b));
                    }
                }
                else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                {
                    // Include BOTH open AND closed detail contours (rects, polygons, CSG cutouts, doubleLine)!
                    if (!IsNonObstacleLayerForTextCrossing(lyr) &&
                        modelLineSegs.Count < 8000)
                    {
                        int vc = lwp.Vertices.Count;
                        int segCount = lwp.IsClosed ? vc : (vc - 1);
                        for (int vi = 0; vi < segCount && modelLineSegs.Count < 8000; vi++)
                        {
                            var pa = lwp.Vertices[vi].Location;
                            var pb = lwp.Vertices[(vi + 1) % vc].Location;
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            if (sb.IsValid) modelLineSegs.Add((pa, pb, sb));
                        }
                    }
                }
                else if (ent is Circle cir && cir.Radius > 1e-3 && modelLineSegs.Count < 8000)
                {
                    if (!IsNonObstacleLayerForTextCrossing(lyr))
                    {
                        const int steps = 24;
                        for (int ci = 0; ci < steps; ci++)
                        {
                            double a0 = 2.0 * Math.PI * ci / steps;
                            double a1 = 2.0 * Math.PI * ((ci + 1) % steps) / steps;
                            var pa = new XY(cir.Center.X + cir.Radius * Math.Cos(a0), cir.Center.Y + cir.Radius * Math.Sin(a0));
                            var pb = new XY(cir.Center.X + cir.Radius * Math.Cos(a1), cir.Center.Y + cir.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            modelLineSegs.Add((pa, pb, sb));
                        }
                    }
                }
                else if (ent is Arc arc && arc.Radius > 1e-3 && modelLineSegs.Count < 8000)
                {
                    if (!IsNonObstacleLayerForTextCrossing(lyr))
                    {
                        double sweep = arc.EndAngle - arc.StartAngle;
                        while (sweep <= 0) sweep += 2.0 * Math.PI;
                        int steps = Math.Max(4, Math.Min(18, (int)Math.Ceiling(sweep / (Math.PI / 9.0))));
                        for (int ai = 0; ai < steps; ai++)
                        {
                            double a0 = arc.StartAngle + sweep * ((double)ai / steps);
                            double a1 = arc.StartAngle + sweep * ((double)(ai + 1) / steps);
                            var pa = new XY(arc.Center.X + arc.Radius * Math.Cos(a0), arc.Center.Y + arc.Radius * Math.Sin(a0));
                            var pb = new XY(arc.Center.X + arc.Radius * Math.Cos(a1), arc.Center.Y + arc.Radius * Math.Sin(a1));
                            var sb = Box2D.Empty; sb.Include(pa); sb.Include(pb);
                            modelLineSegs.Add((pa, pb, sb));
                        }
                    }
                }
            }

            // R-Tree pairwise text overlap check in ModelSpace (scales cleanly up to 1500 texts, not capped at 120!)
            int textCheckCap = Math.Min(modelTexts.Count, 1500);
            if (textCheckCap >= 2)
            {
                var txtEntries = new List<RTreeEntry<int>>(textCheckCap);
                for (int i = 0; i < textCheckCap; i++)
                    txtEntries.Add(new RTreeEntry<int>(modelTexts[i].aabb, i));
                var txtTree = RTree2D<int>.BuildFrom(txtEntries);
                for (int i = 0; i < textCheckCap; i++)
                {
                    foreach (var hit in txtTree.Query(modelTexts[i].aabb))
                    {
                        int j = hit.Value;
                        if (j <= i) continue;
                        if (modelTexts[i].obb.Intersects(modelTexts[j].obb, Math.Min(modelTexts[i].height, modelTexts[j].height) * 0.05))
                        {
                            textOverlaps++;
                            if (textOverlaps <= 12)
                            {
                                string s1 = modelTexts[i].text.Length > 20 ? modelTexts[i].text.Substring(0, 19) + "…" : modelTexts[i].text;
                                string s2 = modelTexts[j].text.Length > 20 ? modelTexts[j].text.Substring(0, 19) + "…" : modelTexts[j].text;
                                AddIssue("text_overlap", "medium", "Model",
                                    new[] { modelTexts[i].handle, modelTexts[j].handle },
                                    UnionBoxes(modelTexts[i].aabb, modelTexts[j].aabb),
                                    $"Наложение подписей «{s1}» и «{s2}» в ModelSpace",
                                    "Сместите одну из подписей через modify_dwg_geometry(move) или уменьшите высоту текста.");
                            }
                        }
                    }
                }
            }

            // Check ModelSpace Insert blocks (axis bubbles, room tags, symbols) colliding with ModelSpace tables
            foreach (var tb in modelTables)
            {
                foreach (var ab in modelAttrBoxes)
                {
                    if (BoxesOverlapWithMargin(tb, ab.box, 5.0))
                    {
                        textOverlaps++;
                        AddIssue("text_overlap", "high", "Model",
                            new[] { ab.handle },
                            UnionBoxes(tb, ab.box),
                            $"Блок «{ab.label}» (#{ab.handle}) перекрывает таблицу в ModelSpace",
                            "Сместите таблицу или блок через modify_dwg_geometry(move) либо вынесите таблицу на лист Paper Space.");
                    }
                }
            }

            // Check ModelSpace texts crossed by lines, closed detail contours, circles, or arcs (ignore masked MText!)
            if (modelTexts.Count > 0 && modelLineSegs.Count > 0 && modelLineSegs.Count <= 8000)
            {
                var segTree = RTree2D<int>.BuildFrom(
                    modelLineSegs.Select((s, idx) => new RTreeEntry<int>(s.box, idx)).ToList());
                for (int i = 0; i < Math.Min(modelTexts.Count, 400); i++)
                {
                    var mt = modelTexts[i];
                    if (mt.masked || IsNonObstacleLayerForTextCrossing(mt.layer)) continue; // BackgroundFill or auxiliary axis/dim annotation
                    // Shrink box slightly so touching a baseline/shelf/frame border doesn't trigger a false positive
                    var core = new Box2D(
                        mt.aabb.MinX + mt.height * 0.16,
                        mt.aabb.MinY + mt.height * 0.22,
                        mt.aabb.MaxX - mt.height * 0.16,
                        mt.aabb.MaxY - mt.height * 0.22);
                    if (!core.IsValid || core.Width <= 1e-3 || core.Height <= 1e-3) continue;

                    bool crossed = false;
                    foreach (var hit in segTree.Query(core))
                    {
                        var seg = modelLineSegs[hit.Value];
                        double segLen = GeometryMath2D.Distance(seg.a, seg.b);
                        if (segLen < mt.height * 0.25) continue;
                        if (SegmentCrossesBoxInterior(seg.a, seg.b, core, mt.height * 0.20))
                        {
                            crossed = true;
                            break;
                        }
                    }
                    if (crossed)
                    {
                        geometryTextCrossings++;
                        string snippet = mt.text.Length > 26 ? mt.text.Substring(0, 25) + "…" : mt.text;
                        if (crossedLabelSamples.Count < 4)
                            crossedLabelSamples.Add($"«{snippet}» (#{mt.handle}, слой {mt.layer})");
                        if (geometryTextCrossings <= 12)
                        {
                            AddIssue("geometry_text_crossing", "medium", "Model",
                                new[] { mt.handle },
                                mt.aabb,
                                $"Подпись «{snippet}» (#{mt.handle}, слой {mt.layer}) перечеркнута геометрией",
                                "Сместите подпись (modify_dwg_geometry move) или включите background_mask.");
                        }
                    }
                }
            }

            // Check overlapping parallel DimensionLinear chains (e.g. auto_dimension colliding with spds_grid!)
            if (linearDims.Count >= 2 && linearDims.Count <= 400)
            {
                for (int i = 0; i < linearDims.Count; i++)
                {
                    var a = linearDims[i];
                    bool aHoriz = Math.Abs(Math.Sin(a.Rotation)) < 0.5;
                    double aLine = aHoriz ? a.DefinitionPoint.Y : a.DefinitionPoint.X;
                    double aMin = aHoriz ? Math.Min(a.FirstPoint.X, a.SecondPoint.X) : Math.Min(a.FirstPoint.Y, a.SecondPoint.Y);
                    double aMax = aHoriz ? Math.Max(a.FirstPoint.X, a.SecondPoint.X) : Math.Max(a.FirstPoint.Y, a.SecondPoint.Y);
                    double aSpan = aMax - aMin;
                    if (aSpan < 10.0) continue;
                    double aTextH = (a.Style?.TextHeight > 0 ? a.Style.TextHeight : 2.5) * Math.Max(1.0, a.Style?.ScaleFactor ?? 1.0);

                    for (int j = i + 1; j < linearDims.Count; j++)
                    {
                        var b = linearDims[j];
                        bool bHoriz = Math.Abs(Math.Sin(b.Rotation)) < 0.5;
                        if (aHoriz != bHoriz) continue;
                        double bLine = bHoriz ? b.DefinitionPoint.Y : b.DefinitionPoint.X;
                        double bTextH = (b.Style?.TextHeight > 0 ? b.Style.TextHeight : 2.5) * Math.Max(1.0, b.Style?.ScaleFactor ?? 1.0);
                        double dimClear = Math.Max(3.5, Math.Max(aTextH, bTextH) * 1.4);
                        if (Math.Abs(aLine - bLine) > dimClear) continue;
                        double bMin = bHoriz ? Math.Min(b.FirstPoint.X, b.SecondPoint.X) : Math.Min(b.FirstPoint.Y, b.SecondPoint.Y);
                        double bMax = bHoriz ? Math.Max(b.FirstPoint.X, b.SecondPoint.X) : Math.Max(b.FirstPoint.Y, b.SecondPoint.Y);
                        double overlap = Math.Min(aMax, bMax) - Math.Max(aMin, bMin);
                        double minSpan = Math.Min(aSpan, bMax - bMin);
                        if (minSpan > 10.0 && overlap > minSpan * 0.25)
                        {
                            overlappingDimensions++;
                            if (overlappingDimensions <= 8)
                            {
                                var dimBox = Box2D.Empty;
                                dimBox.Include(new XY(a.FirstPoint.X, a.FirstPoint.Y));
                                dimBox.Include(new XY(a.DefinitionPoint.X, a.DefinitionPoint.Y));
                                dimBox.Include(new XY(b.FirstPoint.X, b.FirstPoint.Y));
                                dimBox.Include(new XY(b.DefinitionPoint.X, b.DefinitionPoint.Y));
                                AddIssue("overlapping_dimensions", "medium", "Model",
                                    new[] { DwgHelpers.FormatHandle(a.Handle), DwgHelpers.FormatHandle(b.Handle) },
                                    dimBox,
                                    "Наложение параллельных размерных цепочек в ModelSpace",
                                    "Разнесите размерные линии на шаг >= 8–10 мм (в бумагах) или удалите дубликат через modify_dwg_geometry.");
                            }
                        }
                    }
                }
            }

            // Check SPDS room tags stranded strictly outside the building wall envelope (catches [x,y,w,h] vs [x1,y1,x2,y2] mistakes!)
            if (wallEnvelope.IsValid && wallEnvelope.Width > 500.0 && wallEnvelope.Height > 500.0)
            {
                var safeEnv = wallEnvelope.Inflate(350.0);
                foreach (var ab in modelAttrBoxes)
                {
                    if (ab.ownerBlock.IndexOf("ROOM_TAG", StringComparison.OrdinalIgnoreCase) < 0) continue;
                    if (ab.insertPt.X < safeEnv.MinX || ab.insertPt.X > safeEnv.MaxX ||
                        ab.insertPt.Y < safeEnv.MinY || ab.insertPt.Y > safeEnv.MaxY)
                    {
                        orphanRoomTags++;
                        if (orphanRoomSamples.Count < 4)
                            orphanRoomSamples.Add($"«{ab.label}» (#{ab.handle})");
                        AddIssue("orphan_room_tag", "high", "Model",
                            new[] { ab.handle },
                            ab.box,
                            $"Марка помещения «{ab.label}» (#{ab.handle}) за пределами контура стен",
                            "Сместите марку внутрь помещения (modify_dwg_geometry move) или проверьте координаты rooms[].");
                    }
                }
            }

            // 2. Paper Space sheets: Viewport framing, Paper Space table/notes/stamp/border collisions, & accurate tiny text
            foreach (var lay in DwgHelpers.GetLayouts(doc).Where(l => l.IsPaperSpace))
            {
                var ents = lay.Block.Entities.Where(e => e != null && !e.IsInvisible).ToList();
                var vps = ents.OfType<Viewport>().Where(v => !v.RepresentsPaper && v.Width > 5 && v.Height > 5).ToList();
                var paperTables = ents.OfType<TableEntity>().ToList();
                var paperStamps = ents.OfType<Insert>()
                    .Where(ins => (ins.Block?.Name ?? "").IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0)
                    .ToList();
                var paperNotes = ents.OfType<MText>()
                    .Where(m => !string.IsNullOrWhiteSpace(DwgHelpers.GetMTextPlain(m)))
                    .ToList();

                // Estimate sheet inner frame bounds from layout limits (Left=20, Right=5, Top=5, Bot=5)
                var sheetInnerFrame = (lay.LayoutObj?.MaxLimits.X > 100 && lay.LayoutObj?.MaxLimits.Y > 100)
                    ? new Box2D(19.0, 4.0, lay.LayoutObj.MaxLimits.X - 4.0, lay.LayoutObj.MaxLimits.Y - 4.0)
                    : Box2D.Empty;

                var tableBoxes = new List<(Box2D box, string handle)>();
                foreach (var tbl in paperTables)
                {
                    int tblOv = CountTableCellOverflows(tbl);
                    tableOverflows += tblOv;
                    double tw = tbl.Columns.Sum(c => c.Width);
                    double th = tbl.Rows.Sum(r => r.Height);
                    var tb = new Box2D(tbl.InsertPoint.X, tbl.InsertPoint.Y - th, tbl.InsertPoint.X + tw, tbl.InsertPoint.Y);
                    string tblH = DwgHelpers.FormatHandle(tbl.Handle);
                    tableBoxes.Add((tb, tblH));
                    if (tblOv > 0)
                    {
                        AddIssue("table_overflow", "high", lay.Name, new[] { tblH }, tb,
                            $"Выход текста за границы в {tblOv} яч. таблицы на листе «{lay.Name}»",
                            "Увеличьте ширину столбцов col_widths таблицы.");
                    }

                    // Table crashing into Title Block or overflowing outside the sheet frame!
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(tb, sb, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { tblH, DwgHelpers.FormatHandle(st.Handle) },
                                UnionBoxes(tb, sb),
                                $"Таблица (#{tblH}) перекрывает штамп на листе «{lay.Name}»",
                                "Переместите таблицу выше/левее через modify_dwg_geometry(move) или dock='top_right'.");
                        }
                    }
                    if (sheetInnerFrame.IsValid &&
                        (tb.MinX < sheetInnerFrame.MinX - 1.0 || tb.MaxX > sheetInnerFrame.MaxX + 1.0 ||
                         tb.MinY < sheetInnerFrame.MinY - 1.0 || tb.MaxY > sheetInnerFrame.MaxY + 1.0))
                    {
                        paperCollisions++;
                        AddIssue("paper_space_collision", "critical", lay.Name,
                            new[] { tblH },
                            tb,
                            $"Таблица (#{tblH}) выходит за внутреннюю рамку листа «{lay.Name}»",
                            "Сдвиньте таблицу внутрь рамки или увеличьте формат листа.");
                    }
                }

                // Check Paper Space notes (MText like "Общие указания") vs Tables, Stamps, and Viewports
                var noteBoxes = new List<(Box2D box, string handle)>();
                foreach (var nm in paperNotes)
                {
                    string pl = DwgHelpers.GetMTextPlain(nm);
                    double wf = TextMetrics.ExtractMTextWidthFactor(nm);
                    var nb = TextMetrics.ComputeTextObb(pl, new XY(nm.InsertPoint.X, nm.InsertPoint.Y), nm.Height, wf, nm.Rotation, nm.AttachmentPoint, nm.RectangleWidth).ToAabb();
                    if (!nb.IsValid) continue;
                    string nmH = DwgHelpers.FormatHandle(nm.Handle);
                    noteBoxes.Add((nb, nmH));
                    foreach (var tb in tableBoxes)
                        if (BoxesOverlapWithMargin(nb, tb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { nmH, tb.handle }, UnionBoxes(nb, tb.box),
                                $"Примечание (#{nmH}) наезжает на таблицу (#{tb.handle}) на листе «{lay.Name}»",
                                "Сместите текст или таблицу в свободное поле листа.");
                        }
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(nb, sb, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { nmH, DwgHelpers.FormatHandle(st.Handle) }, UnionBoxes(nb, sb),
                                $"Примечание (#{nmH}) перекрывает штамп на листе «{lay.Name}»",
                                "Переместите примечание выше основной надписи.");
                        }
                    }
                }

                foreach (var vp in vps)
                {
                    double vpW = vp.Width, vpH = vp.Height;
                    double vpMinX = vp.Center.X - vpW * 0.5, vpMaxX = vp.Center.X + vpW * 0.5;
                    double vpMinY = vp.Center.Y - vpH * 0.5, vpMaxY = vp.Center.Y + vpH * 0.5;
                    var vpBox = new Box2D(vpMinX, vpMinY, vpMaxX, vpMaxY);
                    string vpHdl = DwgHelpers.FormatHandle(vp.Handle);

                    double scaleDenom = vp.ViewHeight > 1e-4 ? (vp.ViewHeight / vpH) : 1.0;
                    double viewW = vpW * scaleDenom;
                    double viewH = vpH * scaleDenom;
                    var vpModelBox = new Box2D(
                        vp.ViewCenter.X - viewW * 0.5, vp.ViewCenter.Y - viewH * 0.5,
                        vp.ViewCenter.X + viewW * 0.5, vp.ViewCenter.Y + viewH * 0.5);

                    double fillRatio = 0.0;
                    bool clipped = false;
                    if (modelBounds.IsValid && viewW > 1e-4 && viewH > 1e-4)
                    {
                        double ix = Math.Max(0.0, Math.Min(vpModelBox.MaxX, modelBounds.MaxX) - Math.Max(vpModelBox.MinX, modelBounds.MinX));
                        double iy = Math.Max(0.0, Math.Min(vpModelBox.MaxY, modelBounds.MaxY) - Math.Max(vpModelBox.MinY, modelBounds.MinY));
                        double visibleW = ix / viewW;
                        double visibleH = iy / viewH;
                        fillRatio = Math.Max(visibleW, visibleH);
                        if (vps.Count == 1 && (modelBounds.Width > viewW * 1.05 || modelBounds.Height > viewH * 1.05))
                            clipped = true;
                    }

                    // Check collisions between this Viewport and Paper Space tables / notes / stamps
                    foreach (var tb in tableBoxes)
                        if (BoxesOverlapWithMargin(vpBox, tb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { vpHdl, tb.handle }, UnionBoxes(vpBox, tb.box),
                                $"Видовой экран (#{vpHdl}) перекрывает таблицу (#{tb.handle}) на листе «{lay.Name}»",
                                "Уменьшите видовой экран (viewport_rect) или перенесите таблицу (dock='top_right').");
                        }
                    foreach (var nb in noteBoxes)
                        if (BoxesOverlapWithMargin(vpBox, nb.box, 1.5))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "high", lay.Name,
                                new[] { vpHdl, nb.handle }, UnionBoxes(vpBox, nb.box),
                                $"Видовой экран (#{vpHdl}) перекрывает примечания (#{nb.handle}) на листе «{lay.Name}»",
                                "Сдвиньте примечания или подрежьте область видового экрана.");
                        }
                    foreach (var st in paperStamps)
                    {
                        var sb = GeometryMath2D.ComputeEntityBounds(st, Xform2D.Identity);
                        if (sb.IsValid && BoxesOverlapWithMargin(vpBox, sb, 2.0))
                        {
                            paperCollisions++;
                            AddIssue("paper_space_collision", "critical", lay.Name,
                                new[] { vpHdl, DwgHelpers.FormatHandle(st.Handle) }, UnionBoxes(vpBox, sb),
                                $"Видовой экран (#{vpHdl}) заходит на штамп на листе «{lay.Name}»",
                                "Уменьшите высоту видового экрана выше зоны штампа.");
                        }
                    }

                    // Check tiny (< 1.35 mm) AND oversized (> 14.5 mm) text on paper for texts visible inside this Viewport!
                    if (scaleDenom > 0.05 && viewW > 1e-4 && viewH > 1e-4)
                    {
                        foreach (var mt in modelTexts)
                        {
                            if (!mt.aabb.IsValid || !vpModelBox.Intersects(mt.aabb)) continue;
                            double paperMm = mt.height / scaleDenom;
                            if (paperMm > 0.05 && paperMm < 1.35)
                            {
                                tinyPaperTexts++;
                                if (tinyTextSamples.Count < 3)
                                    tinyTextSamples.Add($"#{mt.handle} ({paperMm:0.0} мм)");
                                if (tinyPaperTexts <= 4)
                                {
                                    AddIssue("tiny_paper_text", "low", lay.Name, new[] { mt.handle }, mt.aabb,
                                        $"Мелкий текст #{mt.handle} ({paperMm:0.0} мм на листе «{lay.Name}»)",
                                        "Увеличьте высоту текста (height) или укрупните масштаб видового экрана.");
                                }
                            }
                            else if (paperMm > 14.5)
                            {
                                oversizedPaperTexts++;
                                string sn = mt.text.Length > 20 ? mt.text.Substring(0, 19) + "…" : mt.text;
                                if (oversizedTextSamples.Count < 3)
                                    oversizedTextSamples.Add($"«{sn}» (#{mt.handle}, {paperMm:0.0} мм на листе)");
                                if (oversizedPaperTexts <= 4)
                                {
                                    AddIssue("oversized_paper_text", "medium", lay.Name, new[] { mt.handle }, mt.aabb,
                                        $"Слишком крупный текст «{sn}» (#{mt.handle}, {paperMm:0.0} мм на листе «{lay.Name}»)",
                                        "Уменьшите высоту текста или согласуйте scale.");
                                }
                            }
                        }
                    }

                    // Check scale consistency on single-main-viewport sheets:
                    // (a) explicit title-block МАСШТАБ attribute vs actual Viewport scale;
                    // (b) ModelSpace Dimension annotation scale vs actual Viewport scale (> 2.8x mismatch = unit/scale blunder!)
                    if (vps.Count == 1 && scaleDenom > 0.05)
                    {
                        bool reportedStampMismatch = false;
                        foreach (var st in paperStamps)
                        {
                            var scAtt = st.Attributes?.FirstOrDefault(a =>
                                a != null && string.Equals(a.Tag, "МАСШТАБ", StringComparison.OrdinalIgnoreCase) &&
                                !string.IsNullOrWhiteSpace(a.Value));
                            if (scAtt != null)
                            {
                                double stampDenom = GostStandards.ParseScaleDenominator(scAtt.Value, 0.0);
                                if (stampDenom > 0.05 && Math.Abs(scaleDenom - stampDenom) / Math.Max(scaleDenom, stampDenom) > 0.15)
                                {
                                    scaleMismatches++;
                                    reportedStampMismatch = true;
                                    string fixMsg = $"Лист «{lay.Name}»: в штампе указан масштаб {GostStandards.FormatScaleLabel(stampDenom)}, но фактический масштаб ВЭ {GostStandards.FormatScaleLabel(scaleDenom)} — согласуйте scale модели и штампа или проверьте единицы детали (мм 1:1).";
                                    fixes.Add(fixMsg);
                                    AddIssue("scale_mismatch", "high", lay.Name,
                                        new[] { vpHdl, DwgHelpers.FormatHandle(st.Handle) }, vpBox,
                                        $"Несовпадение масштаба штампа ({GostStandards.FormatScaleLabel(stampDenom)}) и ВЭ ({GostStandards.FormatScaleLabel(scaleDenom)})",
                                        fixMsg);
                                    break;
                                }
                            }
                        }
                        if (!reportedStampMismatch && dimStyleScales.Count > 0)
                        {
                            dimStyleScales.Sort();
                            double medDimScale = dimStyleScales[dimStyleScales.Count / 2];
                            double ratio = medDimScale / scaleDenom;
                            if (ratio > 2.8 || ratio < 0.35)
                            {
                                scaleMismatches++;
                                string fixMsg = $"Лист «{lay.Name}»: масштаб размеров/аннотаций ({GostStandards.FormatScaleLabel(medDimScale)}) резко не совпадает с масштабом видового экрана ({GostStandards.FormatScaleLabel(scaleDenom)}) — задайте scale='{GostStandards.FormatScaleLabel(scaleDenom)}' (или проверьте единицы координат детали в мм 1:1).";
                                fixes.Add(fixMsg);
                                AddIssue("scale_mismatch", "high", lay.Name,
                                    new[] { vpHdl }, vpBox,
                                    $"Масштаб размеров ({GostStandards.FormatScaleLabel(medDimScale)}) не совпадает с ВЭ ({GostStandards.FormatScaleLabel(scaleDenom)})",
                                    fixMsg);
                            }
                        }
                    }

                    vpReports.Add(new JObject
                    {
                        ["layout"] = lay.Name,
                        ["scale"] = GostStandards.FormatScaleLabel(scaleDenom),
                        ["fill_ratio"] = Math.Round(fillRatio, 2),
                        ["clipped"] = clipped
                    });

                    if (fillRatio > 0.0 && fillRatio < 0.14)
                    {
                        score -= 18;
                        string fixMsg = $"Лист «{lay.Name}»: чертёж занимает лишь {Math.Round(fillRatio * 100)}% видового экрана (слишком мелко). Проверьте масштаб scale или вынесите крупную таблицу на лист Paper Space (dock='top_right').";
                        fixes.Add(fixMsg);
                        AddIssue("viewport_underfill", "medium", lay.Name, new[] { vpHdl }, vpBox,
                            $"Мелкое заполнение ВЭ ({Math.Round(fillRatio * 100)}%) на листе «{lay.Name}»",
                            fixMsg);
                    }
                    else if (clipped)
                    {
                        score -= 15;
                        string fixMsg = $"Лист «{lay.Name}»: модель частично обрезается границами видового экрана — увеличьте знаменатель scale или используйте формат листа покрупнее.";
                        fixes.Add(fixMsg);
                        AddIssue("viewport_clipped", "high", lay.Name, new[] { vpHdl }, vpBox,
                            $"Модель обрезается видовым экраном на листе «{lay.Name}»",
                            fixMsg);
                    }
                }
            }

            if (tableOverflows > 0)
            {
                score -= Math.Min(30, tableOverflows * 8);
                fixes.Add($"Обнаружено {tableOverflows} ячеек таблиц с выходом текста за границы — расширьте col_widths.");
            }
            if (paperCollisions > 0)
            {
                score -= Math.Min(35, paperCollisions * 15);
                fixes.Add($"Коллизия компоновки Paper Space ({paperCollisions} совпадений: ВЭ/таблица/примечания/штамп/рамка) — используйте dock='top_right', скорректируйте viewport_rect или перенесите таблицу на лист продолжения.");
            }
            if (textOverlaps > 0)
            {
                score -= Math.Min(25, textOverlaps * 4);
                fixes.Add($"Найдено {textOverlaps} пересечений подписей/блоков в ModelSpace — включите auto_resolve_overlaps=true или вынесите таблицу на лист.");
            }
            if (geometryTextCrossings > 0)
            {
                score -= Math.Min(20, geometryTextCrossings * 3);
                string samplesStr = crossedLabelSamples.Count > 0 ? $" ({string.Join(", ", crossedLabelSamples)})" : "";
                fixes.Add($"Найдено {geometryTextCrossings} подписей, перечёркнутых линиями{samplesStr} — сместите эти подписи (modify_dwg_geometry move) или включите background_mask.");
            }
            if (overlappingDimensions > 0)
            {
                score -= Math.Min(20, overlappingDimensions * 5);
                fixes.Add($"Найдено {overlappingDimensions} накладывающихся размерных цепочек — уберите дублирующиеся размеры или отключите auto_dimension при наличии spds_grid.");
            }
            if (orphanRoomTags > 0)
            {
                score -= Math.Min(25, orphanRoomTags * 10);
                string rStr = orphanRoomSamples.Count > 0 ? $" ({string.Join(", ", orphanRoomSamples)})" : "";
                fixes.Add($"Марки помещений за пределами контура стен: {orphanRoomTags} шт.{rStr} — проверьте координаты rooms[].rect ([x,y,w,h] vs [x1,y1,x2,y2]).");
            }
            if (tinyPaperTexts > 0)
            {
                score -= Math.Min(15, tinyPaperTexts * 2);
                string tStr = tinyTextSamples.Count > 0 ? $" ({string.Join(", ", tinyTextSamples)})" : "";
                fixes.Add($"Найдено {tinyPaperTexts} подписей мельче 1.35 мм на листе{tStr} (нечитаемы при печати) — увеличьте height или масштаб.");
            }
            if (oversizedPaperTexts > 0)
            {
                score -= Math.Min(15, oversizedPaperTexts * 4);
                string oStr = oversizedTextSamples.Count > 0 ? $" ({string.Join(", ", oversizedTextSamples)})" : "";
                fixes.Add($"Найдено {oversizedPaperTexts} гигантских подписей крупнее 14.5 мм на листе{oStr} (норма ГОСТ 2.5–7 мм) — уменьшите height или согласуйте scale.");
            }
            if (scaleMismatches > 0)
            {
                score -= Math.Min(20, scaleMismatches * 12);
            }

            score = Math.Max(0, Math.Min(100, score));
            string grade = score >= 90 ? "A" : (score >= 75 ? "B" : (score >= 55 ? "C" : "D"));

            var topIssuesArr = new JArray();
            foreach (var iss in issues.OrderBy(i => i.rank).Take(8))
            {
                var io = new JObject
                {
                    ["kind"] = iss.kind,
                    ["severity"] = iss.severity,
                    ["layout"] = iss.layout,
                    ["handles"] = new JArray(iss.handles),
                    ["summary"] = iss.summary,
                    ["fix_hint"] = iss.fixHint
                };
                if (iss.bbox.IsValid && !double.IsInfinity(iss.bbox.MinX) && !double.IsNaN(iss.bbox.MinX))
                {
                    io["bbox"] = new JArray(
                        Math.Round(iss.bbox.MinX, 2),
                        Math.Round(iss.bbox.MinY, 2),
                        Math.Round(iss.bbox.MaxX, 2),
                        Math.Round(iss.bbox.MaxY, 2));
                }
                topIssuesArr.Add(io);
            }

            return new JObject
            {
                ["score"] = score,
                ["grade"] = grade,
                ["viewports"] = vpReports,
                ["table_cell_overflows"] = tableOverflows,
                ["paper_space_collisions"] = paperCollisions,
                ["text_overlaps"] = textOverlaps,
                ["geometry_text_crossings"] = geometryTextCrossings,
                ["overlapping_dimensions"] = overlappingDimensions,
                ["orphan_room_tags"] = orphanRoomTags,
                ["tiny_paper_texts"] = tinyPaperTexts,
                ["oversized_paper_texts"] = oversizedPaperTexts,
                ["scale_mismatches"] = scaleMismatches,
                ["top_issues"] = topIssuesArr,
                ["actionable_fixes"] = new JArray(fixes)
            };
        }

        private static bool IsNonObstacleLayerForTextCrossing(string lyr)
        {
            if (string.IsNullOrWhiteSpace(lyr)) return false;
            return lyr.IndexOf("Штрих", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Выноск", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("HATCH", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Оси", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Ось", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("AXIS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("AXES", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("GRID", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Сетк", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Размер", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DIM", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Помещен", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("ROOM", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("Рамк", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("BORDER", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   lyr.IndexOf("DEFPOINTS", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool SegmentCrossesBoxInterior(XY a, XY b, Box2D box, double minClipLen = 0.0)
        {
            // Liang-Barsky parametric clipping against box
            double dx = b.X - a.X, dy = b.Y - a.Y;
            double segLen = Math.Sqrt(dx * dx + dy * dy);
            if (segLen < 1e-7) return false;
            double t0 = 0.0, t1 = 1.0;
            bool Clip(double p, double q)
            {
                if (Math.Abs(p) < 1e-9) return q >= 0.0;
                double r = q / p;
                if (p < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
                else { if (r < t0) return false; if (r < t1) t1 = r; }
                return true;
            }
            if (!Clip(-dx, a.X - box.MinX)) return false;
            if (!Clip(dx, box.MaxX - a.X)) return false;
            if (!Clip(-dy, a.Y - box.MinY)) return false;
            if (!Clip(dy, box.MaxY - a.Y)) return false;
            double clippedLen = (t1 - t0) * segLen;
            if (minClipLen > 1e-6)
                return clippedLen > minClipLen;
            // Require strictly crossing through the interior (not merely touching an endpoint on the border)
            return (t1 - t0) > 0.02 && t0 > 0.01 && t1 < 0.99;
        }

        private static bool BoxesOverlapWithMargin(Box2D a, Box2D b, double margin)
        {
            double ox = Math.Min(a.MaxX, b.MaxX) - Math.Max(a.MinX, b.MinX);
            double oy = Math.Min(a.MaxY, b.MaxY) - Math.Max(a.MinY, b.MinY);
            return ox > margin && oy > margin;
        }

        private static int CountTableCellOverflows(TableEntity tbl)
        {
            if (tbl?.Block?.Entities == null || tbl.Columns == null || tbl.Rows == null) return 0;
            var colW = tbl.Columns.Select(c => c.Width).ToArray();
            var rowH = tbl.Rows.Select(r => r.Height).ToArray();
            if (colW.Length == 0 || rowH.Length == 0) return 0;

            var cells = new List<Box2D>();
            double y = 0.0;
            for (int r = 0; r < rowH.Length; r++)
            {
                double x = 0.0;
                for (int c = 0; c < colW.Length; c++)
                {
                    cells.Add(new Box2D(x, y - rowH[r], x + colW[c], y));
                    x += colW[c];
                }
                y -= rowH[r];
            }

            int overflows = 0;
            foreach (var ent in tbl.Block.Entities.OfType<MText>())
            {
                string pl = DwgHelpers.GetMTextPlain(ent);
                if (string.IsNullOrWhiteSpace(pl)) continue;
                var a = new XY(ent.InsertPoint.X, ent.InsertPoint.Y);
                var cell = cells.FirstOrDefault(b => a.X >= b.MinX - 0.1 && a.X <= b.MaxX + 0.1 && a.Y >= b.MinY - 0.1 && a.Y <= b.MaxY + 0.1);
                if (!cell.IsValid) continue;

                double wf = TextMetrics.ExtractMTextWidthFactor(ent);
                var box = TextMetrics.ComputeTextObb(pl, a, ent.Height, wf, ent.Rotation, ent.AttachmentPoint, ent.RectangleWidth).ToAabb();
                if (box.MinX < cell.MinX - 0.1 || box.MaxX > cell.MaxX + 0.1 ||
                    box.MinY < cell.MinY - 0.1 || box.MaxY > cell.MaxY + 0.1)
                {
                    overflows++;
                }
            }
            return overflows;
        }
    }
}
