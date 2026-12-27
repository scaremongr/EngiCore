using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Parametric 3D -> 2D GOST 2.317 Axonometric / Isometric Generator for HVAC & Plumbing (ОВ / ВК / ТМ):
    /// - True 30° standard isometry (iso30) or 45° frontal dimetry (dim45) projection of 3D nodes, pipes, and vertical risers;
    /// - Floor-elevation dashed reference ticks (+0,000, +3,300, +6,600) along risers;
    /// - Isometric equipment & valve UGO blocks, diameter/slope callouts aligned to pipe angles, automatic crossing jump-breaks;
    /// - Exact 3D Euclidean length pipe & equipment summary table docked cleanly to Paper Space!
    /// </summary>
    internal static class AxonometricGenerator
    {
        private sealed class Node3D
        {
            public string Id;
            public double X, Y, Z;
            public XY Proj;
            public string Symbol;
            public string Label;
            public string FloorMark;
        }

        private sealed class PipeSeg3D
        {
            public XYZ A3;
            public XYZ B3;
            public XY A2;
            public XY B2;
            public double AvgDepth;
            public double LengthM;
            public string Diameter;
            public string System;
            public string Label;
            public string Slope;
            public string LayerName;
            public string LineType;
            public short ColorIndex;
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 100.0,
            IList<JObject> outDeferredPaperTables = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            string unitsStr = (spec.Value<string>("units") ?? "mm").Trim().ToLowerInvariant();
            double coordMult = (unitsStr == "m" || unitsStr == "meters") ? 1000.0 : 1.0;

            string projMode = (spec.Value<string>("projection") ?? "iso30").Trim().ToLowerInvariant();
            bool isDim45 = projMode.Contains("45") || projMode.Contains("dim");
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            string sysName = (spec.Value<string>("system") ?? "В1").Trim();

            var inv = CultureInfo.InvariantCulture;
            const double Cos30 = 0.8660254037844386;
            const double Sin30 = 0.5;
            const double Cos45Half = 0.3535533905932738; // 0.5 * cos(45°) per GOST 2.317 frontal dimetry

            XY Project(double xMm, double yMm, double zMm)
            {
                if (isDim45)
                {
                    return new XY(
                        origin.X + xMm - yMm * Cos45Half,
                        origin.Y + zMm - yMm * Cos45Half);
                }
                return new XY(
                    origin.X + (xMm - yMm) * Cos30,
                    origin.Y + (xMm + yMm) * Sin30 + zMm);
            }

            // Depth metric: larger = closer to viewer (in iso30 viewer looks along (-1,-1,-1), so smaller x+y is closer)
            double DepthOf(double xMm, double yMm, double zMm)
            {
                return isDim45 ? (-yMm + zMm * 0.01) : (-(xMm + yMm) + zMm * 0.01);
            }

            short defaultPipeColor = ResolveSystemColor(sysName);
            string defaultLayerName = spec.Value<string>("layer") ?? ResolveSystemLayer(sysName);
            var lyrPipe = GostStandards.EnsureLayer(doc, defaultLayerName, defaultPipeColor, 0.50);
            var lyrEquip = GostStandards.EnsureLayer(doc, "ВК_Оборудование", 7, 0.35);
            var lyrThin = GostStandards.EnsureLayer(doc, "СПДС_Штамп_Тонкие", 8, 0.18);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            var nodesById = new Dictionary<string, Node3D>(StringComparer.OrdinalIgnoreCase);
            var risersById = new Dictionary<string, (double X, double Y, double ZStart, double ZEnd, string Id)>(StringComparer.OrdinalIgnoreCase);
            var allNodes = new List<Node3D>();
            var pipeSegs = new List<PipeSeg3D>();
            var equipCounts = new Dictionary<string, (int count, HashSet<string> marks)>(StringComparer.OrdinalIgnoreCase);

            // 1. Parse 3D Nodes (and auto-spread coincident nodes placed at identical XYZ by LLM!)
            if (spec["nodes"] is JArray nArr)
            {
                int autoId = 1;
                foreach (var nt in nArr.OfType<JObject>())
                {
                    string id = (nt.Value<string>("id") ?? $"N{autoId++}").Trim();
                    double x = PrimitiveBuilder.ToDouble(nt["x"]) * coordMult;
                    double y = PrimitiveBuilder.ToDouble(nt["y"]) * coordMult;
                    double z = PrimitiveBuilder.ToDouble(nt["z"]) * coordMult;
                    if (nt["pos"] is JArray pa && pa.Count >= 3)
                    {
                        x = PrimitiveBuilder.ToDouble(pa[0]) * coordMult;
                        y = PrimitiveBuilder.ToDouble(pa[1]) * coordMult;
                        z = PrimitiveBuilder.ToDouble(pa[2]) * coordMult;
                    }

                    var node = new Node3D
                    {
                        Id = id,
                        X = x,
                        Y = y,
                        Z = z,
                        Proj = Project(x, y, z),
                        Symbol = (nt.Value<string>("symbol") ?? nt.Value<string>("type") ?? "").Trim(),
                        Label = (nt.Value<string>("label") ?? nt.Value<string>("tag") ?? "").Trim(),
                        FloorMark = (nt.Value<string>("floor_mark") ?? "").Trim()
                    };
                    nodesById[id] = node;
                    allNodes.Add(node);
                }

                // Auto-spread coincident nodes (e.g. LLM places 4 entry valves/meters all at [0,0,0])
                var coordGroups = allNodes.GroupBy(n => $"{Math.Round(n.X / 10.0)}|{Math.Round(n.Y / 10.0)}|{Math.Round(n.Z / 10.0)}").ToList();
                foreach (var grp in coordGroups)
                {
                    var list = grp.ToList();
                    if (list.Count < 2) continue;
                    double spreadStep = Math.Max(800.0, 14.0 * scale);
                    for (int gi = 0; gi < list.Count; gi++)
                    {
                        // Spread upstream along -Y (incoming main into riser at 0,0,0) so last node sits closest to riser
                        double offset = -(list.Count - 1 - gi) * spreadStep;
                        list[gi].Y += offset;
                        list[gi].Proj = Project(list[gi].X, list[gi].Y, list[gi].Z);
                    }
                }
            }

            // 2. Parse Vertical Risers (стояки) with automatic floor-elevation ticks (+0,000, +3,300, +6,600)
            if (spec["risers"] is JArray rArr)
            {
                int rIdx = 1;
                foreach (var rt in rArr.OfType<JObject>())
                {
                    string rid = (rt.Value<string>("id") ?? rt.Value<string>("name") ?? $"Ст.{sysName}-{rIdx++}").Trim();
                    double rx = PrimitiveBuilder.ToDouble(rt["x"]) * coordMult;
                    double ry = PrimitiveBuilder.ToDouble(rt["y"]) * coordMult;
                    double z0 = PrimitiveBuilder.ToDouble(rt["z_start"] ?? rt["z0"], 0.0) * coordMult;
                    double z1 = PrimitiveBuilder.ToDouble(rt["z_end"] ?? rt["z1"], 6600.0) * coordMult;
                    string diam = (rt.Value<string>("diameter") ?? rt.Value<string>("dn") ?? "Ø50").Trim();
                    string rSys = (rt.Value<string>("system") ?? sysName).Trim();
                    string rLyr = rt.Value<string>("layer") ?? ResolveSystemLayer(rSys);
                    short rCol = ResolveSystemColor(rSys);

                    var pBot = Project(rx, ry, z0);
                    var pTop = Project(rx, ry, z1);

                    pipeSegs.Add(new PipeSeg3D
                    {
                        A3 = new XYZ(rx, ry, z0),
                        B3 = new XYZ(rx, ry, z1),
                        A2 = pBot,
                        B2 = pTop,
                        AvgDepth = DepthOf(rx, ry, (z0 + z1) * 0.5),
                        LengthM = Math.Abs(z1 - z0) / 1000.0,
                        Diameter = diam,
                        System = rSys,
                        Label = (rt.Value<string>("label") ?? "").Trim(),
                        Slope = "",
                        LayerName = rLyr,
                        LineType = rt.Value<string>("linetype") ?? "Continuous",
                        ColorIndex = rCol
                    });

                    // Register top and bottom riser endpoints + full vertical shaft metadata for Riser-Aware Auto-Tapping!
                    risersById[rid] = (rx, ry, Math.Min(z0, z1), Math.Max(z0, z1), rid);
                    nodesById[rid + "_bot"] = new Node3D { Id = rid + "_bot", X = rx, Y = ry, Z = z0, Proj = pBot };
                    nodesById[rid + "_top"] = new Node3D { Id = rid + "_top", X = rx, Y = ry, Z = z1, Proj = pTop };
                    nodesById[rid] = new Node3D { Id = rid, X = rx, Y = ry, Z = z0, Proj = pBot };

                    // Riser callout cap at top ("Ст.В1-1 / Ø50")
                    Emit(new TextEntity($"{rid} ({diam})")
                    {
                        InsertPoint = new XYZ(pTop.X, pTop.Y + 3.2 * scale, 0),
                        AlignmentPoint = new XYZ(pTop.X, pTop.Y + 3.2 * scale, 0),
                        Height = 2.6 * scale,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = ts,
                        Layer = lyrText
                    });

                    // Floor-level ticks along riser
                    var floors = new List<double>();
                    if (rt["floors"] is JArray fArr)
                    {
                        foreach (var ft in fArr)
                            floors.Add(PrimitiveBuilder.ToDouble(ft) * coordMult);
                    }
                    foreach (double fz in floors)
                    {
                        var fp = Project(rx, ry, fz);
                        double tickLen = 9.0 * scale;
                        Emit(new Line(new XYZ(fp.X - tickLen * 0.4, fp.Y, 0), new XYZ(fp.X + tickLen, fp.Y, 0))
                        {
                            Layer = lyrThin,
                            LineType = GostStandards.ResolveLineType(doc, "DASHDOT"),
                            LineTypeScale = scale
                        });
                        string elevStr = FormatElevM(fz / 1000.0);
                        Emit(new TextEntity(elevStr)
                        {
                            InsertPoint = new XYZ(fp.X + tickLen + 1.0 * scale, fp.Y, 0),
                            AlignmentPoint = new XYZ(fp.X + tickLen + 1.0 * scale, fp.Y, 0),
                            Height = 2.1 * scale,
                            WidthFactor = 0.82,
                            HorizontalAlignment = TextHorizontalAlignment.Left,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = ts,
                            Layer = lyrText
                        });
                    }
                }
            }

            // 3. Parse 3D Pipes / Segments (with Riser-Aware Floor-Level Auto-Tapping & Duplicate Riser Guard!)
            var pipesArr = (spec["pipes"] as JArray) ?? (spec["segments"] as JArray);
            if (pipesArr != null)
            {
                foreach (var pt in pipesArr.OfType<JObject>())
                {
                    XYZ a3, b3;
                    if (!TryResolvePoint3D(pt["from"], nodesById, coordMult, out a3) ||
                        !TryResolvePoint3D(pt["to"], nodesById, coordMult, out b3))
                        continue;

                    string fromIdStr = pt["from"]?.Type == JTokenType.String ? pt["from"].ToString().Trim() : "";
                    string toIdStr = pt["to"]?.Type == JTokenType.String ? pt["to"].ToString().Trim() : "";
                    var rFrom = default((double X, double Y, double ZStart, double ZEnd, string Id));
                    var rTo = default((double X, double Y, double ZStart, double ZEnd, string Id));
                    bool fromIsRiser = !string.IsNullOrEmpty(fromIdStr) && risersById.TryGetValue(fromIdStr, out rFrom);
                    bool toIsRiser = !string.IsNullOrEmpty(toIdStr) && risersById.TryGetValue(toIdStr, out rTo);

                    // Riser-Aware Auto-Tapping: when branching from a vertical riser to a floor valve/node at z=3300/6600,
                    // tap horizontally from the riser at the destination's floor elevation instead of drawing a diagonal from z=0!
                    if (fromIsRiser && !toIsRiser)
                    {
                        double tapZ = Math.Max(rFrom.ZStart, Math.Min(rFrom.ZEnd, b3.Z));
                        a3 = new XYZ(rFrom.X, rFrom.Y, tapZ);
                        // If branch node shares exact XY with riser, project branch cleanly out along +Y so it's visible!
                        if (Math.Abs(b3.X - a3.X) < 50.0 && Math.Abs(b3.Y - a3.Y) < 50.0)
                        {
                            double branchLen = Math.Max(1000.0, 18.0 * scale);
                            b3 = new XYZ(b3.X, b3.Y + branchLen, b3.Z);
                            if (!string.IsNullOrEmpty(toIdStr) && nodesById.TryGetValue(toIdStr, out var dstNode))
                            {
                                dstNode.Y = b3.Y;
                                dstNode.Proj = Project(dstNode.X, dstNode.Y, dstNode.Z);
                            }
                        }
                    }
                    else if (toIsRiser && !fromIsRiser)
                    {
                        double tapZ = Math.Max(rTo.ZStart, Math.Min(rTo.ZEnd, a3.Z));
                        b3 = new XYZ(rTo.X, rTo.Y, tapZ);
                    }

                    // Deduplicate pipes that repeat an already-emitted riser or segment (prevents double-counted lengths in spec!)
                    bool isDuplicateSeg = pipeSegs.Any(ex =>
                        (Dist3D(ex.A3, a3) < 40.0 && Dist3D(ex.B3, b3) < 40.0) ||
                        (Dist3D(ex.A3, b3) < 40.0 && Dist3D(ex.B3, a3) < 40.0));
                    if (isDuplicateSeg) continue;

                    double lenMm = Dist3D(a3, b3);
                    if (lenMm < 1.0) continue;

                    string pSys = (pt.Value<string>("system") ?? sysName).Trim();
                    string diam = (pt.Value<string>("diameter") ?? pt.Value<string>("dn") ?? "").Trim();
                    string slope = (pt.Value<string>("slope") ?? "").Trim();
                    string lbl = (pt.Value<string>("label") ?? "").Trim();
                    if (string.IsNullOrEmpty(lbl))
                    {
                        if (!string.IsNullOrEmpty(diam) && !string.IsNullOrEmpty(slope))
                            lbl = $"{diam} i={slope}";
                        else if (!string.IsNullOrEmpty(diam))
                            lbl = diam;
                    }

                    var a2 = Project(a3.X, a3.Y, a3.Z);
                    var b2 = Project(b3.X, b3.Y, b3.Z);

                    pipeSegs.Add(new PipeSeg3D
                    {
                        A3 = a3,
                        B3 = b3,
                        A2 = a2,
                        B2 = b2,
                        AvgDepth = DepthOf((a3.X + b3.X) * 0.5, (a3.Y + b3.Y) * 0.5, (a3.Z + b3.Z) * 0.5),
                        LengthM = lenMm / 1000.0,
                        Diameter = string.IsNullOrEmpty(diam) ? "Ø32" : diam,
                        System = pSys,
                        Label = lbl,
                        Slope = slope,
                        LayerName = pt.Value<string>("layer") ?? ResolveSystemLayer(pSys),
                        LineType = pt.Value<string>("linetype") ?? "Continuous",
                        ColorIndex = ResolveSystemColor(pSys)
                    });
                }
            }

            // 4. Emit Pipe Segments with Automatic Crossing Jump-Breaks (background pipe breaks cleanly behind foreground pipe!)
            bool breakCrossings = spec.Value<bool?>("crossings_break") ?? true;
            double gapHalf = 1.6 * scale;
            var specLengthTotals = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);

            for (int i = 0; i < pipeSegs.Count; i++)
            {
                var seg = pipeSegs[i];
                string specKey = $"{seg.System}|{seg.Diameter}";
                specLengthTotals[specKey] = (specLengthTotals.TryGetValue(specKey, out double prevL) ? prevL : 0.0) + seg.LengthM;

                var pLyr = GostStandards.EnsureLayer(doc, seg.LayerName, seg.ColorIndex, 0.50);
                var pLt = GostStandards.ResolveLineType(doc, seg.LineType);
                double seg2dLen = GeometryMath2D.Distance(seg.A2, seg.B2);
                if (seg2dLen < 0.5) continue;

                // Collect parametric break intervals [t0, t1] where another closer segment crosses strictly interior to seg
                var breaks = new List<(double t0, double t1)>();
                if (breakCrossings && seg2dLen > gapHalf * 4.0)
                {
                    for (int j = 0; j < pipeSegs.Count; j++)
                    {
                        if (i == j) continue;
                        var other = pipeSegs[j];
                        if (other.AvgDepth <= seg.AvgDepth + 1e-3) continue; // only break behind strictly closer pipe
                        if (TrySegmentInteriorIntersection(seg.A2, seg.B2, other.A2, other.B2, out double tSeg, out double tOther))
                        {
                            if (tSeg > 0.06 && tSeg < 0.94 && tOther > 0.04 && tOther < 0.96)
                            {
                                double dt = gapHalf / seg2dLen;
                                breaks.Add((Math.Max(0.02, tSeg - dt), Math.Min(0.98, tSeg + dt)));
                            }
                        }
                    }
                }

                breaks.Sort((u, v) => u.t0.CompareTo(v.t0));
                double cursor = 0.0;
                foreach (var (bt0, bt1) in breaks)
                {
                    if (bt0 > cursor + 1e-4)
                        EmitPipeLine(seg.A2, seg.B2, cursor, bt0, pLyr, pLt, scale, Emit);
                    cursor = Math.Max(cursor, bt1);
                }
                if (1.0 > cursor + 1e-4)
                    EmitPipeLine(seg.A2, seg.B2, cursor, 1.0, pLyr, pLt, scale, Emit);

                // Emit aligned pipe label (Ø + slope) on segments long enough to clear adjacent node symbols cleanly
                if (!string.IsNullOrEmpty(seg.Label) && seg2dLen >= 13.0 * scale)
                {
                    var mid = new XY((seg.A2.X + seg.B2.X) * 0.5, (seg.A2.Y + seg.B2.Y) * 0.5);
                    double dx = seg.B2.X - seg.A2.X;
                    double dy = seg.B2.Y - seg.A2.Y;
                    double ang = Math.Atan2(dy, dx);
                    // Keep text readable (never upside down: -85°..+95°)
                    if (ang > Math.PI * 0.5 + 0.05) ang -= Math.PI;
                    if (ang < -Math.PI * 0.5 + 0.05) ang += Math.PI;
                    double nx = -Math.Sin(ang);
                    double ny = Math.Cos(ang);

                    // Skip emitting a pipe label right on top of a crowded equipment node
                    bool tooCloseToNode = allNodes.Any(nd => GeometryMath2D.Distance(nd.Proj, mid) < 6.5 * scale);
                    if (!tooCloseToNode)
                    {
                        Emit(new TextEntity(seg.Label)
                        {
                            InsertPoint = new XYZ(mid.X + nx * 2.2 * scale, mid.Y + ny * 2.2 * scale, 0),
                            AlignmentPoint = new XYZ(mid.X + nx * 2.2 * scale, mid.Y + ny * 2.2 * scale, 0),
                            Height = 2.1 * scale,
                            WidthFactor = 0.82,
                            Rotation = ang,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Bottom,
                            Style = ts,
                            Layer = lyrText
                        });
                    }
                }
            }

            // 5. Emit Isometric Equipment / Valve Symbols at Nodes (with clean offset labels) + Floor Elevation Marks
            int nodeLabelSlot = 0;
            foreach (var node in allNodes)
            {
                bool hasSym = false;
                if (!string.IsNullOrEmpty(node.Symbol))
                {
                    var blk = GostSymbols.EnsureSymbolBlock(doc, node.Symbol);
                    if (blk != null)
                    {
                        hasSym = true;
                        // Keep block TAG empty and place a clean offset callout label outside the pipe corridor!
                        var ins = GostSymbols.CreateBlockInsert(
                            blk, new XYZ(node.Proj.X, node.Proj.Y, 0), lyrEquip,
                            scale * 0.85, scale * 0.85, 0.0,
                            new Dictionary<string, string> { ["TAG"] = "" });
                        Emit(ins);
                        if (!equipCounts.TryGetValue(blk.Name, out var ec))
                            ec = (0, new HashSet<string>(StringComparer.OrdinalIgnoreCase));
                        ec.count++;
                        if (!string.IsNullOrWhiteSpace(node.Label)) ec.marks.Add(node.Label.Trim());
                        equipCounts[blk.Name] = ec;
                    }
                }
                else if (!string.IsNullOrEmpty(node.Label))
                {
                    Emit(new Circle { Center = new XYZ(node.Proj.X, node.Proj.Y, 0), Radius = 0.9 * scale, Layer = lyrPipe });
                }

                if (!string.IsNullOrEmpty(node.Label))
                {
                    // Alternate label side for closely packed basement nodes so tags never collide with pipes or each other
                    bool nearAnother = allNodes.Any(o => o != node && GeometryMath2D.Distance(o.Proj, node.Proj) < 18.0 * scale);
                    double sideSign = (nearAnother && (nodeLabelSlot % 2 == 1)) ? -1.0 : 1.0;
                    nodeLabelSlot++;
                    double lblOffY = (hasSym ? 4.2 : 2.2) * scale * sideSign;
                    double lblOffX = (hasSym ? 3.2 : 2.0) * scale;
                    Emit(new MText(node.Label)
                    {
                        InsertPoint = new XYZ(node.Proj.X + lblOffX, node.Proj.Y + lblOffY, 0),
                        Height = 2.1 * scale,
                        AttachmentPoint = sideSign > 0 ? AttachmentPointType.BottomLeft : AttachmentPointType.TopLeft,
                        Style = ts,
                        Layer = lyrText,
                        BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                        BackgroundScale = 1.15
                    });
                }

                if (!string.IsNullOrEmpty(node.FloorMark))
                {
                    var lvlBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_LEVEL_MARK");
                    if (lvlBlk != null)
                    {
                        Emit(GostSymbols.CreateBlockInsert(
                            lvlBlk, new XYZ(node.Proj.X + 3.0 * scale, node.Proj.Y, 0), lyrThin,
                            scale * 0.75, scale * 0.75, 0.0,
                            new Dictionary<string, string> { ["LEVEL"] = node.FloorMark }));
                    }
                }
            }

            // 6. Compute overall bounding box for title & X/Y/Z Isometric Axes Triad
            var bounds = Box2D.Empty;
            foreach (var e in created)
                bounds.Include(GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity));

            if (bounds.IsValid && (spec.Value<bool?>("show_axes_triad") ?? true))
            {
                double arm = 12.0 * scale;
                var tc = new XY(bounds.MinX - 8.0 * scale, bounds.MinY + 6.0 * scale);
                var vx = isDim45 ? new XY(arm, 0) : new XY(arm * Cos30, arm * Sin30);
                var vy = isDim45 ? new XY(-arm * Cos45Half * 1.4, -arm * Cos45Half * 1.4) : new XY(-arm * Cos30, arm * Sin30);
                var vz = new XY(0, arm);

                void DrawAxis(XY v, string lbl)
                {
                    var tip = new XY(tc.X + v.X, tc.Y + v.Y);
                    Emit(new Line(new XYZ(tc.X, tc.Y, 0), new XYZ(tip.X, tip.Y, 0)) { Layer = lyrThin });
                    Emit(new TextEntity(lbl)
                    {
                        InsertPoint = new XYZ(tip.X + v.X * 0.18, tip.Y + v.Y * 0.18, 0),
                        AlignmentPoint = new XYZ(tip.X + v.X * 0.18, tip.Y + v.Y * 0.18, 0),
                        Height = 2.2 * scale,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrText
                    });
                }
                DrawAxis(vx, "X");
                DrawAxis(vy, "Y");
                DrawAxis(vz, "Z");
            }

            string title = (spec.Value<string>("title") ?? $"Аксонометрическая схема системы {sysName}").Trim();
            if (bounds.IsValid && !string.IsNullOrEmpty(title))
            {
                Emit(new TextEntity(title)
                {
                    InsertPoint = new XYZ(bounds.Center.X, bounds.MaxY + 9.0 * scale, 0),
                    AlignmentPoint = new XYZ(bounds.Center.X, bounds.MaxY + 9.0 * scale, 0),
                    Height = 3.6 * scale,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = ts,
                    Layer = lyrText
                });
            }

            // 7. Auto-aggregate exact 3D pipe & equipment specification table onto Paper Space!
            if ((spec.Value<bool?>("build_spec_table") ?? true) && outDeferredPaperTables != null &&
                (specLengthTotals.Count > 0 || equipCounts.Count > 0))
            {
                var rows = new JArray();
                int pos = 1;
                foreach (var kv in specLengthTotals.OrderBy(k => k.Key))
                {
                    var parts = kv.Key.Split('|');
                    double designM = Math.Round(kv.Value, 1, MidpointRounding.AwayFromZero);
                    rows.Add(new JArray(
                        (pos++).ToString(inv),
                        ResolvePipeSpecTitle(parts[0]),
                        parts.Length > 1 ? parts[1] : "",
                        "м",
                        designM.ToString("0.0", inv).Replace('.', ',')
                    ));
                }
                foreach (var kv in equipCounts.OrderBy(k => k.Key))
                {
                    string markStr = kv.Value.marks.Count > 0
                        ? string.Join(", ", kv.Value.marks.OrderBy(m => m, StringComparer.OrdinalIgnoreCase))
                        : kv.Key;
                    rows.Add(new JArray(
                        (pos++).ToString(inv),
                        HumanizeIsoSymbol(kv.Key),
                        markStr,
                        "шт.",
                        kv.Value.count.ToString(inv)
                    ));
                }

                outDeferredPaperTables.Add(new JObject
                {
                    ["title"] = $"Спецификация системы {sysName}",
                    ["dock"] = "top_right",
                    ["headers"] = new JArray("Поз.", "Наименование", "Тип / Ø", "Ед.", "Кол."),
                    ["col_widths"] = new JArray(12, 60, 26, 12, 16),
                    ["rows"] = rows
                });
            }

            return created;
        }

        private static bool TryResolvePoint3D(JToken tok, Dictionary<string, Node3D> nodesById, double coordMult, out XYZ pt)
        {
            pt = XYZ.Zero;
            if (tok == null) return false;
            if (tok.Type == JTokenType.String)
            {
                string id = tok.ToString().Trim();
                if (nodesById.TryGetValue(id, out var n))
                {
                    pt = new XYZ(n.X, n.Y, n.Z);
                    return true;
                }
                return false;
            }
            if (tok is JArray arr && arr.Count >= 3)
            {
                pt = new XYZ(
                    PrimitiveBuilder.ToDouble(arr[0]) * coordMult,
                    PrimitiveBuilder.ToDouble(arr[1]) * coordMult,
                    PrimitiveBuilder.ToDouble(arr[2]) * coordMult);
                return true;
            }
            if (tok is JObject obj)
            {
                pt = new XYZ(
                    PrimitiveBuilder.ToDouble(obj["x"]) * coordMult,
                    PrimitiveBuilder.ToDouble(obj["y"]) * coordMult,
                    PrimitiveBuilder.ToDouble(obj["z"]) * coordMult);
                return true;
            }
            return false;
        }

        private static void EmitPipeLine(
            XY a, XY b, double t0, double t1,
            Layer lyr, LineType lt, double scale, Action<Entity> emit)
        {
            var p0 = new XY(a.X + (b.X - a.X) * t0, a.Y + (b.Y - a.Y) * t0);
            var p1 = new XY(a.X + (b.X - a.X) * t1, a.Y + (b.Y - a.Y) * t1);
            emit(new Line(new XYZ(p0.X, p0.Y, 0), new XYZ(p1.X, p1.Y, 0))
            {
                Layer = lyr,
                LineType = lt,
                LineTypeScale = scale
            });
        }

        private static bool TrySegmentInteriorIntersection(XY a1, XY a2, XY b1, XY b2, out double tA, out double tB)
        {
            tA = tB = 0.0;
            double rX = a2.X - a1.X, rY = a2.Y - a1.Y;
            double sX = b2.X - b1.X, sY = b2.Y - b1.Y;
            double denom = rX * sY - rY * sX;
            if (Math.Abs(denom) < 1e-6) return false;
            double qpX = b1.X - a1.X, qpY = b1.Y - a1.Y;
            tA = (qpX * sY - qpY * sX) / denom;
            tB = (qpX * rY - qpY * rX) / denom;
            return tA > 0.0 && tA < 1.0 && tB > 0.0 && tB < 1.0;
        }

        private static string FormatElevM(double zM)
        {
            if (Math.Abs(zM) < 0.0005) return "0,000";
            string sign = zM > 0 ? "+" : "-";
            return sign + Math.Abs(zM).ToString("0.000", CultureInfo.InvariantCulture).Replace('.', ',');
        }

        private static short ResolveSystemColor(string sys)
        {
            string u = (sys ?? "").ToUpperInvariant();
            if (u.StartsWith("Т1") || u.StartsWith("Т3") || u.StartsWith("ГВС") || u.StartsWith("П")) return 1; // Red (hot/supply)
            if (u.StartsWith("Т2") || u.StartsWith("Т4") || u.StartsWith("В1") || u.StartsWith("ХВС") || u.StartsWith("В")) return 5; // Blue (cold/return)
            if (u.StartsWith("К1") || u.StartsWith("К2") || u.StartsWith("КАН")) return 3; // Green/brown (sewer)
            return 4; // Cyan default
        }

        private static double Dist3D(XYZ a, XYZ b)
        {
            double dx = b.X - a.X, dy = b.Y - a.Y, dz = b.Z - a.Z;
            return Math.Sqrt(dx * dx + dy * dy + dz * dz);
        }

        private static string ResolvePipeSpecTitle(string sys)
        {
            string u = (sys ?? "").Trim().ToUpperInvariant();
            if (u.StartsWith("П") || u.StartsWith("ВЕ") || u.StartsWith("ДУ") || u.StartsWith("ПД") || u == "ОВ")
                return $"Воздуховод системы {sys}";
            if (u.StartsWith("К1") || u.StartsWith("К2") || u.StartsWith("КАН"))
                return $"Трубопровод канализации системы {sys}";
            if (u.StartsWith("Т1") || u.StartsWith("Т2"))
                return $"Трубопровод теплоснабжения системы {sys}";
            if (u.StartsWith("Т3") || u.StartsWith("Т4") || u.StartsWith("ГВС"))
                return $"Трубопровод ГВС системы {sys}";
            return $"Трубопровод водопровода системы {sys}";
        }

        private static string ResolveSystemLayer(string sys)
        {
            string u = (sys ?? "").ToUpperInvariant();
            if (u.StartsWith("П") || u.StartsWith("В") && !u.StartsWith("В1") && !u.StartsWith("В2")) return "ОВ_Воздуховоды";
            if (u.StartsWith("Т")) return "ОВ_Отопление";
            return "ВК_Сети";
        }

        private static string HumanizeIsoSymbol(string sym)
        {
            switch ((sym ?? "").ToUpperInvariant())
            {
                case "OV_VALVE": return "Кран шаровой / задвижка";
                case "OV_CHECK_VALVE": return "Клапан обратный";
                case "OV_VALVE_3WAY": return "Клапан регулирующий 3-ходовой";
                case "OV_PUMP": return "Насос циркуляционный";
                case "OV_RADIATOR": return "Радиатор отопления";
                case "OV_DIFFUSER": return "Воздухораспределитель";
                case "OV_FILTER": return "Фильтр сетчатый";
                case "OV_FAN": return "Вентилятор";
                case "OV_HEAT_EXCHANGER": return "Теплообменник";
                case "VK_METER": return "Водосчётчик";
                case "VK_MANOMETER": return "Манометр";
                case "VK_THERMOMETER": return "Термометр";
                case "VK_EXPANSION_TANK": return "Бак расширительный";
                case "VK_HYDRANT": return "Пожарный кран (ПК)";
                default: return $"Арматура / узел ({sym})";
            }
        }
    }
}
