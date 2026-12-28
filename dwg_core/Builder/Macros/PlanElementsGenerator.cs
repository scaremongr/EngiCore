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
    /// Parametric architectural & structural floor-plan generator:
    /// - Double-contour walls from centerlines with automatic L/T corner extension, opening cuts, and GOST 2.306 material hatches;
    /// - Structural columns (rectangular/circular) subtracted from room areas;
    /// - Doors (single/double with configurable swing) and windows (with jambs & triple glass lines);
    /// - Room tags (SPDS_ROOM_TAG) with deterministic net area calculation in m² and automatic GOST room explication table.
    /// </summary>
    internal static class PlanElementsGenerator
    {
        private sealed class WallDef
        {
            public int Index;
            public XY Start;
            public XY End;
            public double Thickness;
            public string Material;
            public string LayerName;
            public List<(double t0, double t1, OpeningDef op)> Openings = new List<(double, double, OpeningDef)>();
        }

        private sealed class OpeningDef
        {
            public string Kind; // "door" | "door_double" | "window"
            public int WallIndex = -1;
            public double OffsetAlongWall = -1;
            public XY? ExplicitPos;
            public double Width;
            public int SwingSide = 1; // +1 or -1
            public bool FlipHinge;
            public string Mark;
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 100.0,
            JArray outRoomsSummary = null,
            IList<JObject> outDeferredPaperExplication = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            GostStandards.EnsureStandardSpdsLayers(doc);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // 1. Parse Walls
            var walls = new List<WallDef>();
            if (spec["walls"] is JArray wArr)
            {
                int idx = 0;
                foreach (var wt in wArr.OfType<JObject>())
                {
                    var p1 = PrimitiveBuilder.ParseXY(wt["from"] ?? wt["start"] ?? wt["p1"]);
                    var p2 = PrimitiveBuilder.ParseXY(wt["to"] ?? wt["end"] ?? wt["p2"]);
                    if (GeometryMath2D.Distance(p1, p2) < 1.0) { idx++; continue; }

                    double thk = PrimitiveBuilder.ToDouble(wt["thickness"] ?? wt["width"], 250.0);
                    bool isPartition = thk <= 160.0 || (wt.Value<bool?>("is_partition") ?? false);
                    string defMat = isPartition ? "BRICK" : "REINFORCED_CONCRETE";
                    string defLayer = isPartition ? "АР_Перегородки" : "АР_Стены";

                    walls.Add(new WallDef
                    {
                        Index = idx++,
                        Start = p1,
                        End = p2,
                        Thickness = Math.Max(40.0, thk),
                        Material = wt.Value<string>("material") ?? wt.Value<string>("hatch") ?? defMat,
                        LayerName = wt.Value<string>("layer") ?? defLayer
                    });
                }
            }

            // 2. Parse Openings (doors & windows) and bind each opening to its host wall
            var allOpenings = new List<OpeningDef>();
            void CollectOpenings(JToken arrTok, string defaultKind)
            {
                if (!(arrTok is JArray arr)) return;
                foreach (var ot in arr.OfType<JObject>())
                {
                    string kind = (ot.Value<string>("type") ?? ot.Value<string>("kind") ?? defaultKind).Trim().ToLowerInvariant();
                    double defW = kind.Contains("window") || kind.Contains("окно") ? 1500.0 : (kind.Contains("double") ? 1400.0 : 900.0);

                    var od = new OpeningDef
                    {
                        Kind = kind,
                        WallIndex = ot.Value<int?>("wall") ?? ot.Value<int?>("wall_index") ?? -1,
                        OffsetAlongWall = PrimitiveBuilder.ToDouble(ot["offset"], -1.0),
                        Width = Math.Max(300.0, PrimitiveBuilder.ToDouble(ot["width"], defW)),
                        SwingSide = (ot.Value<string>("swing") ?? "+").Contains("-") || (ot.Value<string>("swing") ?? "").Equals("right", StringComparison.OrdinalIgnoreCase) ? -1 : 1,
                        FlipHinge = ot.Value<bool?>("flip_hinge") ?? false,
                        Mark = ot.Value<string>("mark") ?? ot.Value<string>("tag") ?? ""
                    };
                    if (ot["pos"] != null || ot["center"] != null || ot["point"] != null)
                        od.ExplicitPos = PrimitiveBuilder.ParseXY(ot["pos"] ?? ot["center"] ?? ot["point"]);
                    allOpenings.Add(od);
                }
            }

            CollectOpenings(spec["openings"], "door");
            CollectOpenings(spec["doors"], "door");
            CollectOpenings(spec["windows"], "window");

            foreach (var op in allOpenings)
            {
                WallDef host = null;
                double centerDist = 0.0;

                if (op.WallIndex >= 0 && op.WallIndex < walls.Count)
                {
                    host = walls[op.WallIndex];
                    double wLen = GeometryMath2D.Distance(host.Start, host.End);
                    if (op.ExplicitPos.HasValue)
                    {
                        GeometryMath2D.DistancePointToSegment(op.ExplicitPos.Value, host.Start, host.End, out XY proj);
                        centerDist = GeometryMath2D.Distance(host.Start, proj);
                    }
                    else
                    {
                        centerDist = op.OffsetAlongWall >= 0 ? (op.OffsetAlongWall + op.Width * 0.5) : wLen * 0.5;
                    }
                }
                else if (op.ExplicitPos.HasValue && walls.Count > 0)
                {
                    double bestD = double.PositiveInfinity;
                    foreach (var w in walls)
                    {
                        double d = GeometryMath2D.DistancePointToSegment(op.ExplicitPos.Value, w.Start, w.End, out XY proj);
                        if (d < bestD)
                        {
                            bestD = d;
                            host = w;
                            centerDist = GeometryMath2D.Distance(w.Start, proj);
                        }
                    }
                }

                if (host != null)
                {
                    double wLen = GeometryMath2D.Distance(host.Start, host.End);
                    double d0 = Math.Max(0.0, centerDist - op.Width * 0.5);
                    double d1 = Math.Min(wLen, centerDist + op.Width * 0.5);
                    if (d1 - d0 >= 200.0)
                        host.Openings.Add((d0, d1, op));
                }
            }

            // 3. Emit Wall Solid Segments (with corner outer-face extension at L-joints) + Opening Symbols
            var lyrHatch = GostStandards.EnsureLayer(doc, "АР_Штриховка", 8, 0.15);
            var lyrDoors = GostStandards.EnsureLayer(doc, "АР_Двери", 4, 0.25);
            var lyrWins = GostStandards.EnsureLayer(doc, "АР_Окна", 4, 0.25);

            foreach (var w in walls)
            {
                double len = GeometryMath2D.Distance(w.Start, w.End);
                double ux = (w.End.X - w.Start.X) / len;
                double uy = (w.End.Y - w.Start.Y) / len;
                double nx = -uy;
                double ny = ux;
                double halfT = w.Thickness * 0.5;
                double angleRad = Math.Atan2(uy, ux);

                // Clean L/T-joint extension: extend L-corner walls to close outer faces,
                // and retract interior partitions stopping at a thicker perpendicular wall to its inner face (no overlap!).
                double startExt = ComputeWallEndAdjustment(w.Start, w, walls);
                double endExt = ComputeWallEndAdjustment(w.End, w, walls);

                w.Openings.Sort((a, b) => a.t0.CompareTo(b.t0));

                var solidSpans = new List<(double s0, double s1)>();
                double cursor = -startExt;
                foreach (var (t0, t1, _) in w.Openings)
                {
                    if (t0 > cursor + 1.0)
                        solidSpans.Add((cursor, t0));
                    cursor = Math.Max(cursor, t1);
                }
                if (len + endExt > cursor + 1.0)
                    solidSpans.Add((cursor, len + endExt));

                var lyrWall = GostStandards.EnsureLayer(doc, w.LayerName, w.Thickness > 160 ? (short)7 : (short)3, w.Thickness > 160 ? 0.50 : 0.35);

                foreach (var (s0, s1) in solidSpans)
                {
                    var pA = new XY(w.Start.X + ux * s0, w.Start.Y + uy * s0);
                    var pB = new XY(w.Start.X + ux * s1, w.Start.Y + uy * s1);

                    var poly = new LwPolyline { IsClosed = true, Layer = lyrWall };
                    poly.Vertices.Add(new LwPolyline.Vertex(new XY(pA.X + nx * halfT, pA.Y + ny * halfT)));
                    poly.Vertices.Add(new LwPolyline.Vertex(new XY(pB.X + nx * halfT, pB.Y + ny * halfT)));
                    poly.Vertices.Add(new LwPolyline.Vertex(new XY(pB.X - nx * halfT, pB.Y - ny * halfT)));
                    poly.Vertices.Add(new LwPolyline.Vertex(new XY(pA.X - nx * halfT, pA.Y - ny * halfT)));
                    Emit(poly);

                    if (!string.IsNullOrWhiteSpace(w.Material) &&
                        !w.Material.Equals("NONE", StringComparison.OrdinalIgnoreCase))
                    {
                        var h = PrimitiveBuilder.BuildHatchFromPolyline(poly, w.Material, scale);
                        if (h != null)
                        {
                            h.Layer = lyrHatch;
                            Emit(h);
                        }
                    }
                }

                // Emit Doors & Windows inside the cut wall openings
                foreach (var (t0, t1, op) in w.Openings)
                {
                    double spanW = t1 - t0;
                    var pStart = new XY(w.Start.X + ux * t0, w.Start.Y + uy * t0);
                    var pEnd = new XY(w.Start.X + ux * t1, w.Start.Y + uy * t1);
                    bool isWindow = op.Kind.Contains("win") || op.Kind.Contains("окн");

                    if (isWindow)
                    {
                        // Thin sill lines + AR_WINDOW glazing block
                        Emit(new Line(
                            new XYZ(pStart.X + nx * halfT, pStart.Y + ny * halfT, 0),
                            new XYZ(pEnd.X + nx * halfT, pEnd.Y + ny * halfT, 0))
                        { Layer = lyrWins });
                        Emit(new Line(
                            new XYZ(pStart.X - nx * halfT, pStart.Y - ny * halfT, 0),
                            new XYZ(pEnd.X - nx * halfT, pEnd.Y - ny * halfT, 0))
                        { Layer = lyrWins });

                        var winBlk = GostSymbols.EnsureSymbolBlock(doc, "AR_WINDOW");
                        if (winBlk != null)
                        {
                            Emit(GostSymbols.CreateBlockInsert(
                                winBlk, new XYZ(pStart.X, pStart.Y, 0),
                                lyrWins, spanW, w.Thickness * 0.55, angleRad));
                        }
                    }
                    else
                    {
                        bool isDouble = op.Kind.Contains("double") || op.Kind.Contains("2") || op.Kind.Contains("дву");
                        var doorBlk = GostSymbols.EnsureSymbolBlock(doc, isDouble ? "AR_DOOR_DOUBLE" : "AR_DOOR_SINGLE");
                        if (doorBlk != null)
                        {
                            XY hinge = op.FlipHinge ? pEnd : pStart;
                            double sx = op.FlipHinge ? -spanW : spanW;
                            double sy = spanW * op.SwingSide;
                            Emit(GostSymbols.CreateBlockInsert(
                                doorBlk, new XYZ(hinge.X, hinge.Y, 0),
                                lyrDoors, sx, sy, angleRad));
                        }
                    }

                    // Render GOST/SPDS opening mark (e.g. "ОК-1", "Д-1") cleanly offset outside the wall face!
                    if (!string.IsNullOrWhiteSpace(op.Mark))
                    {
                        string markStr = op.Mark.Trim();
                        double markH = 2.5 * scale;
                        double markW = TextMetrics.MeasureLineWidth(markStr, markH, 0.85);
                        // Account for projected text half-extent along wall normal so vertical-wall marks NEVER clip the wall!
                        double normalTextHalf = Math.Abs(nx) * (markW * 0.5) + Math.Abs(ny) * (markH * 0.5);
                        var midOp = new XY((pStart.X + pEnd.X) * 0.5, (pStart.Y + pEnd.Y) * 0.5);
                        double markSide = isWindow ? 1.0 : -op.SwingSide;
                        double markOff = halfT + normalTextHalf + 1.8 * scale;
                        var markPos = new XY(midOp.X + nx * markSide * markOff, midOp.Y + ny * markSide * markOff);
                        var lyrTxt = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
                        var ts = GostStandards.EnsureGostTextStyle(doc);
                        Emit(new TextEntity(markStr)
                        {
                            InsertPoint = new XYZ(markPos.X, markPos.Y, 0),
                            AlignmentPoint = new XYZ(markPos.X, markPos.Y, 0),
                            Height = markH,
                            WidthFactor = 0.85,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = ts,
                            Layer = lyrTxt
                        });
                    }
                }
            }

            // 4. Structural Columns
            var columnAreas = new List<(Box2D box, double areaMm2)>();
            if (spec["columns"] is JArray colArr)
            {
                var lyrCols = GostStandards.EnsureLayer(doc, "КР_Колонны", 5, 0.50);
                foreach (var ct in colArr.OfType<JObject>())
                {
                    var center = PrimitiveBuilder.ParseXY(ct["pos"] ?? ct["center"]);
                    double radius = PrimitiveBuilder.ToDouble(ct["radius"], 0);
                    if (radius > 10)
                    {
                        var cir = new Circle { Center = new XYZ(center.X, center.Y, 0), Radius = radius, Layer = lyrCols };
                        Emit(cir);
                        var ring = GeometryMath2D.SampleArc(center, radius, 0, 2 * Math.PI, true, 32);
                        var h = PrimitiveBuilder.BuildHatchFromRings(ring, null, "SOLID", 1.0);
                        if (h != null) { h.Layer = lyrCols; Emit(h); }
                        columnAreas.Add((new Box2D(center.X - radius, center.Y - radius, center.X + radius, center.Y + radius),
                                         Math.PI * radius * radius));
                    }
                    else
                    {
                        double cw = PrimitiveBuilder.ToDouble(ct["width"] ?? ct["size"], 400.0);
                        double ch = PrimitiveBuilder.ToDouble(ct["height"] ?? ct["depth"] ?? ct["size"], cw);
                        var pl = new LwPolyline { IsClosed = true, Layer = lyrCols };
                        pl.Vertices.Add(new LwPolyline.Vertex(new XY(center.X - cw * 0.5, center.Y - ch * 0.5)));
                        pl.Vertices.Add(new LwPolyline.Vertex(new XY(center.X + cw * 0.5, center.Y - ch * 0.5)));
                        pl.Vertices.Add(new LwPolyline.Vertex(new XY(center.X + cw * 0.5, center.Y + ch * 0.5)));
                        pl.Vertices.Add(new LwPolyline.Vertex(new XY(center.X - cw * 0.5, center.Y + ch * 0.5)));
                        Emit(pl);
                        var h = PrimitiveBuilder.BuildHatchFromPolyline(pl, "REINFORCED_CONCRETE", scale * 0.6);
                        if (h != null) { h.Layer = lyrHatch; Emit(h); }
                        columnAreas.Add((new Box2D(center.X - cw * 0.5, center.Y - ch * 0.5, center.X + cw * 0.5, center.Y + ch * 0.5),
                                         cw * ch));
                    }
                }
            }

            // 4b. Parametric Architectural Stairs & Ramps (ГОСТ 21.501)
            if (spec["stairs"] is JArray stairsArr)
            {
                var lyrStair = GostStandards.EnsureLayer(doc, "АР_Лестницы", 7, 0.35);
                var lyrStairThin = GostStandards.EnsureLayer(doc, "СПДС_Штамп_Тонкие", 8, 0.18);
                var lyrTxt = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
                var ts = GostStandards.EnsureGostTextStyle(doc);

                foreach (var st in stairsArr.OfType<JObject>())
                {
                    var stOrig = PrimitiveBuilder.ParseXY(st["origin"] ?? st["pos"]);
                    double flightW = Math.Max(800.0, PrimitiveBuilder.ToDouble(st["flight_width"] ?? st["width"], 1200.0));
                    int treads = Math.Max(3, st.Value<int?>("treads") ?? st.Value<int?>("steps") ?? 10);
                    double treadDepth = Math.Max(220.0, PrimitiveBuilder.ToDouble(st["tread_depth"], 300.0));
                    double flightLen = PrimitiveBuilder.ToDouble(st["length"], treads * treadDepth);
                    int flights = Math.Max(1, Math.Min(2, st.Value<int?>("flights") ?? 2));
                    double wellGap = PrimitiveBuilder.ToDouble(st["gap"], 120.0);
                    double landingD = PrimitiveBuilder.ToDouble(st["landing_depth"], Math.Max(1200.0, flightW));
                    double rotRad = GeometryMath2D.DegToRad(PrimitiveBuilder.ToDouble(st["angle_deg"] ?? st["rotation_deg"], 0.0));
                    double cos = Math.Cos(rotRad), sin = Math.Sin(rotRad);
                    string mark = (st.Value<string>("mark") ?? st.Value<string>("label") ?? "ЛК-1").Trim();

                    XY Xf(double lx, double ly) => new XY(stOrig.X + lx * cos - ly * sin, stOrig.Y + lx * sin + ly * cos);
                    void EmitSeg(double x1, double y1, double x2, double y2, Layer lyr)
                    {
                        var a = Xf(x1, y1);
                        var b = Xf(x2, y2);
                        Emit(new Line(new XYZ(a.X, a.Y, 0), new XYZ(b.X, b.Y, 0)) { Layer = lyr });
                    }

                    double totalW = flights == 2 ? (flightW * 2.0 + wellGap) : flightW;
                    double totalL = flightLen + (flights == 2 ? landingD : 0.0);

                    // Outer stair enclosure box
                    var box = new LwPolyline { IsClosed = true, Layer = lyrStair };
                    box.Vertices.Add(new LwPolyline.Vertex(Xf(0, 0)));
                    box.Vertices.Add(new LwPolyline.Vertex(Xf(totalL, 0)));
                    box.Vertices.Add(new LwPolyline.Vertex(Xf(totalL, totalW)));
                    box.Vertices.Add(new LwPolyline.Vertex(Xf(0, totalW)));
                    Emit(box);

                    // Flight 1 treads + walk line with start dot & direction arrow
                    double stepDx = flightLen / treads;
                    for (int t = 1; t < treads; t++)
                        EmitSeg(t * stepDx, 0, t * stepDx, flightW, lyrStairThin);
                    EmitSeg(flightLen, 0, flightLen, totalW, lyrStair);

                    // Walk-line Flight 1 (upwards +X)
                    double wlY1 = flightW * 0.5;
                    EmitSeg(stepDx * 0.4, wlY1, flightLen + (flights == 2 ? landingD * 0.5 : -stepDx * 0.4), wlY1, lyrStair);
                    var startDot = Xf(stepDx * 0.4, wlY1);
                    Emit(new Circle { Center = new XYZ(startDot.X, startDot.Y, 0), Radius = 1.4 * scale, Layer = lyrStair });

                    if (flights == 2)
                    {
                        double y2Bot = flightW + wellGap;
                        EmitSeg(0, flightW, flightLen, flightW, lyrStair);
                        EmitSeg(0, y2Bot, flightLen, y2Bot, lyrStair);
                        for (int t = 1; t < treads; t++)
                            EmitSeg(t * stepDx, y2Bot, t * stepDx, totalW, lyrStairThin);

                        // Walk-line turnaround on landing + return along Flight 2 (-X) with GOST arrowhead
                        double wlY2 = y2Bot + flightW * 0.5;
                        EmitSeg(flightLen + landingD * 0.5, wlY1, flightLen + landingD * 0.5, wlY2, lyrStair);
                        EmitSeg(flightLen + landingD * 0.5, wlY2, stepDx * 0.5, wlY2, lyrStair);
                        // Arrowhead at end of Flight 2
                        EmitSeg(stepDx * 0.5, wlY2, stepDx * 0.5 + 3.2 * scale, wlY2 + 1.5 * scale, lyrStair);
                        EmitSeg(stepDx * 0.5, wlY2, stepDx * 0.5 + 3.2 * scale, wlY2 - 1.5 * scale, lyrStair);
                    }
                    else
                    {
                        // Arrowhead at end of single flight (+X)
                        double ex = flightLen - stepDx * 0.4;
                        EmitSeg(ex, wlY1, ex - 3.2 * scale, wlY1 + 1.5 * scale, lyrStair);
                        EmitSeg(ex, wlY1, ex - 3.2 * scale, wlY1 - 1.5 * scale, lyrStair);
                    }

                    // GOST diagonal cut-line across Flight 1 at 65% length
                    EmitSeg(flightLen * 0.58, -120, flightLen * 0.72, flightW + 120, lyrStair);

                    if (!string.IsNullOrEmpty(mark))
                    {
                        // Place stair mark on the clear side of the landing (offset from turnaround walk-line at 0.50!)
                        var mp = Xf(flights == 2 ? (flightLen + landingD * 0.76) : (flightLen * 0.5), totalW * 0.5);
                        Emit(new MText(mark)
                        {
                            InsertPoint = new XYZ(mp.X, mp.Y, 0),
                            Height = 2.6 * scale,
                            AttachmentPoint = AttachmentPointType.MiddleCenter,
                            Style = ts,
                            Layer = lyrTxt,
                            BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                            BackgroundScale = 1.15
                        });
                    }
                }
            }

            // 5. Rooms, Area Calculation (m²), SPDS Room Tags, and Automatic GOST Room Explication Table
            var explicationRows = new JArray();
            double totalRoomsM2 = 0.0;

            if (spec["rooms"] is JArray roomsArr && roomsArr.Count > 0)
            {
                var lyrRooms = GostStandards.EnsureLayer(doc, "АР_Помещения", 2, 0.20);
                var tagBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_ROOM_TAG");
                int rIdx = 1;

                // Compute building wall envelope to auto-detect whether caller passed rect as [x1,y1,x2,y2] (bbox) vs [x,y,w,h]!
                Box2D wallsEnv = Box2D.Empty;
                foreach (var w in walls)
                {
                    double ht = w.Thickness * 0.5;
                    wallsEnv.Include(new XY(w.Start.X - ht, w.Start.Y - ht));
                    wallsEnv.Include(new XY(w.Start.X + ht, w.Start.Y + ht));
                    wallsEnv.Include(new XY(w.End.X - ht, w.End.Y - ht));
                    wallsEnv.Include(new XY(w.End.X + ht, w.End.Y + ht));
                }
                bool batchRectIsBbox = false;
                bool buildList = spec.Value<bool?>("build_explication") ?? true; // the full name is there
                if (wallsEnv.IsValid)
                {
                    const double envPad = 450.0;
                    foreach (var rtCheck in roomsArr.OfType<JObject>())
                    {
                        if (rtCheck["rect"] is JArray rca && rca.Count >= 4)
                        {
                            double r0 = PrimitiveBuilder.ToDouble(rca[0]), r1 = PrimitiveBuilder.ToDouble(rca[1]);
                            double r2 = PrimitiveBuilder.ToDouble(rca[2]), r3 = PrimitiveBuilder.ToDouble(rca[3]);
                            bool whExceeds = (r0 + r2 > wallsEnv.MaxX + envPad) || (r1 + r3 > wallsEnv.MaxY + envPad);
                            bool bboxFits = (r2 > r0 + 100.0) && (r3 > r1 + 100.0) &&
                                            (r2 <= wallsEnv.MaxX + envPad) && (r3 <= wallsEnv.MaxY + envPad);
                            if (whExceeds && bboxFits)
                            {
                                batchRectIsBbox = true;
                                break;
                            }
                        }
                    }
                }

                foreach (var rt in roomsArr.OfType<JObject>())
                {
                    string num = (rt.Value<string>("num") ?? rt.Value<string>("number") ?? rIdx.ToString(CultureInfo.InvariantCulture)).Trim();
                    string name = (rt.Value<string>("name") ?? rt.Value<string>("title") ?? $"Помещение {num}").Trim();
                    string category = (rt.Value<string>("category") ?? "—").Trim();

                    var polyPts = PrimitiveBuilder.ParsePointList(rt["points"] ?? rt["polygon"]);
                    if (polyPts.Count < 3 && (rt["bbox"] is JArray bba && bba.Count >= 4))
                    {
                        double x1 = PrimitiveBuilder.ToDouble(bba[0]), y1 = PrimitiveBuilder.ToDouble(bba[1]);
                        double x2 = PrimitiveBuilder.ToDouble(bba[2]), y2 = PrimitiveBuilder.ToDouble(bba[3]);
                        double minX = Math.Min(x1, x2), maxX = Math.Max(x1, x2);
                        double minY = Math.Min(y1, y2), maxY = Math.Max(y1, y2);
                        if (maxX - minX > 50.0 && maxY - minY > 50.0)
                            polyPts.AddRange(new[] { new XY(minX, minY), new XY(maxX, minY), new XY(maxX, maxY), new XY(minX, maxY) });
                    }
                    else if (polyPts.Count < 3 && (rt["rect"] is JArray ra && ra.Count >= 4))
                    {
                        double x = PrimitiveBuilder.ToDouble(ra[0]), y = PrimitiveBuilder.ToDouble(ra[1]);
                        double v2 = PrimitiveBuilder.ToDouble(ra[2]), v3 = PrimitiveBuilder.ToDouble(ra[3]);
                        string rectMode = (rt.Value<string>("rect_mode") ?? "").Trim().ToLowerInvariant();
                        bool useBbox = rectMode == "bbox" || rectMode == "minmax" ||
                                       (rectMode != "wh" && rectMode != "size" && batchRectIsBbox && v2 > x + 50.0 && v3 > y + 50.0);
                        double w = useBbox ? (v2 - x) : v2;
                        double h = useBbox ? (v3 - y) : v3;
                        if (w > 50.0 && h > 50.0)
                            polyPts.AddRange(new[] { new XY(x, y), new XY(x + w, y), new XY(x + w, y + h), new XY(x, y + h) });
                    }
                    else if (polyPts.Count < 3 && rt["width"] != null && rt["height"] != null)
                    {
                        var o = PrimitiveBuilder.ParseXY(rt["origin"] ?? rt["min"]);
                        double w = PrimitiveBuilder.ToDouble(rt["width"]);
                        double h = PrimitiveBuilder.ToDouble(rt["height"]);
                        polyPts.AddRange(new[] { o, new XY(o.X + w, o.Y), new XY(o.X + w, o.Y + h), new XY(o.X, o.Y + h) });
                    }

                    double areaM2;
                    XY tagPos;

                    if (polyPts.Count >= 3)
                    {
                        double grossMm2 = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(polyPts));
                        // Subtract half-thickness of walls that lie directly on room polygon edges (converts centerline gross -> SPDS net area!)
                        double wallDeductMm2 = EstimateEdgeWallDeductionMm2(polyPts, walls);
                        double deductColsMm2 = 0.0;
                        foreach (var (cBox, cArea) in columnAreas)
                        {
                            if (GeometryMath2D.PointInPolygon(cBox.Center, polyPts))
                                deductColsMm2 += cArea;
                        }
                        areaM2 = Math.Max(0.1, (grossMm2 - wallDeductMm2 - deductColsMm2) / 1e6);
                        tagPos = rt["tag_pos"] != null
                            ? PrimitiveBuilder.ParseXY(rt["tag_pos"])
                            : GeometryMath2D.ComputePolygonCentroid(polyPts);
                    }
                    else
                    {
                        areaM2 = PrimitiveBuilder.ToDouble(rt["area_m2"] ?? rt["area"], 0.0);
                        tagPos = PrimitiveBuilder.ParseXY(rt["tag_pos"] ?? rt["pos"]);
                    }

                    areaM2 = Math.Round(areaM2, 1);
                    totalRoomsM2 += areaM2;
                    string areaStr = areaM2.ToString("0.0", CultureInfo.InvariantCulture).Replace('.', ',');

                    if (tagBlk != null)
                    {
                        Emit(GostSymbols.FitRoomName(GostSymbols.CreateBlockInsert(
                            tagBlk,
                            new XYZ(tagPos.X, tagPos.Y, 0),
                            lyrRooms,
                            scale, scale, 0.0,
                            new Dictionary<string, string>
                            {
                                ["NUM"] = num,
                                ["NAME"] = name,
                                ["AREA"] = areaStr
                            }), FreeWidthAt(polyPts, tagPos, scale), scale, centre: rt["tag_pos"] == null,
                            maxHeight: polyPts.Count >= 3 && buildList ? polyPts.Max(p => p.Y) - polyPts.Min(p => p.Y) - 200.0 : 0.0));
                    }

                    explicationRows.Add(new JArray(num, name, areaStr, category));
                    outRoomsSummary?.Add(new JObject
                    {
                        ["number"] = num,
                        ["name"] = name,
                        ["area_m2"] = areaM2,
                        ["category"] = category
                    });
                    rIdx++;
                }

                if (explicationRows.Count > 1)
                {
                    explicationRows.Add(new JArray(
                        "",
                        "Итого общая площадь:",
                        Math.Round(totalRoomsM2, 1).ToString("0.0", CultureInfo.InvariantCulture).Replace('.', ','),
                        ""));
                }

                // Auto-generate GOST Room Explication table (outside ALL existing ModelSpace geometry including right-side SPDS axes!)
                // If caller supplied paperExplicationOut and no explicit explication_pos, emit into Paper Space dock='top_right'
                // so the table NEVER collides with SPDS axis bubbles or shrinks the Viewport scale!
                bool buildExpl = spec.Value<bool?>("build_explication") ?? true;
                if (buildExpl && explicationRows.Count > 0)
                {
                    bool dockToPaper = (spec.Value<bool?>("explication_on_sheet") ?? (spec["explication_pos"] == null)) &&
                                       doc.Layouts.Any(l => l.IsPaperSpace);
                    // Also check full targetBlock bounds (including SPDS grid bubbles already emitted before plan_elements!)
                    Box2D fullBox = Box2D.Empty;
                    foreach (var ce in targetBlock.Entities)
                    {
                        if (ce != null && !ce.IsInvisible)
                            fullBox.Include(GeometryMath2D.ComputeEntityBounds(ce, Xform2D.Identity));
                    }

                    XY tblPos = spec["explication_pos"] != null
                        ? PrimitiveBuilder.ParseXY(spec["explication_pos"])
                        : (fullBox.IsValid
                            ? new XY(fullBox.MaxX + 20.0 * scale, fullBox.MaxY)
                            : new XY(15000, 6000));

                    var tblSpec = new JObject
                    {
                        ["title"] = "Экспликация помещений",
                        ["pos"] = new JArray(tblPos.X, tblPos.Y),
                        ["scale"] = scale,
                        ["headers"] = new JArray("Номер", "Наименование", "Площадь, м²", "Кат."),
                        ["col_widths"] = new JArray(15, 65, 20, 15),
                        ["rows"] = explicationRows
                    };
                    if (outDeferredPaperExplication != null && spec["explication_pos"] == null && (spec.Value<bool?>("explication_on_sheet") ?? true))
                    {
                        var paperSpec = (JObject)tblSpec.DeepClone();
                        paperSpec.Remove("pos");
                        paperSpec.Remove("scale");
                        paperSpec["dock"] = "top_right";
                        paperSpec["col_widths"] = new JArray(14, 62, 20, 14);
                        outDeferredPaperExplication.Add(paperSpec);
                    }
                    else
                    {
                        var tblEnt = GostTableGenerator.BuildTable(doc, tblSpec, scale);
                        if (tblEnt != null) Emit(tblEnt);
                    }
                }
            }

            return created;
        }

        /// <summary>Width for a text centred at the point between the sides of the room, without walls and gaps; 0 when unknown.</summary>
        private static double FreeWidthAt(List<XY> poly, XY at, double scale)
        {
            if (poly == null || poly.Count < 3) return 0.0;
            double left = double.MaxValue, right = double.MaxValue;
            // The name stands above the tag, so a side of the room is looked for over its whole height.
            foreach (double y in new[] { at.Y - 8.0 * scale, at.Y, at.Y + 10.0 * scale, at.Y + 16.0 * scale })
                for (int i = 0; i < poly.Count; i++)
                {
                    var a = poly[i];
                    var b = poly[(i + 1) % poly.Count];
                    if ((a.Y > y) == (b.Y > y)) continue;
                    double x = a.X + (y - a.Y) / (b.Y - a.Y) * (b.X - a.X);
                    if (x <= at.X) left = Math.Min(left, at.X - x);
                    else right = Math.Min(right, x - at.X);
                }
            double half = Math.Min(left, right);
            return half < double.MaxValue ? Math.Max(1.0, 2.0 * (half - 100.0 - 1.5 * scale)) : 0.0;
        }

        private static double EstimateEdgeWallDeductionMm2(List<XY> poly, List<WallDef> walls)
        {
            if (poly == null || poly.Count < 3 || walls == null || walls.Count == 0) return 0.0;
            double deduct = 0.0;
            int n = poly.Count;
            for (int i = 0; i < n; i++)
            {
                var a = poly[i];
                var b = poly[(i + 1) % n];
                double edgeLen = GeometryMath2D.Distance(a, b);
                if (edgeLen < 100.0) continue;
                var mid = new XY((a.X + b.X) * 0.5, (a.Y + b.Y) * 0.5);
                double eux = (b.X - a.X) / edgeLen, euy = (b.Y - a.Y) / edgeLen;

                foreach (var w in walls)
                {
                    double wLen = GeometryMath2D.Distance(w.Start, w.End);
                    if (wLen < 100.0) continue;
                    double wux = (w.End.X - w.Start.X) / wLen, wuy = (w.End.Y - w.Start.Y) / wLen;
                    // Parallel and collinear (edge sits right on wall centerline within 25 mm)
                    if (Math.Abs(eux * wux + euy * wuy) > 0.96 &&
                        GeometryMath2D.DistancePointToSegment(mid, w.Start, w.End, out _) <= 25.0)
                    {
                        deduct += edgeLen * (w.Thickness * 0.5);
                        break;
                    }
                }
            }
            // Cap deduction so small rooms never go negative
            double gross = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(poly));
            return Math.Min(deduct, gross * 0.35);
        }

        private static double ComputeWallEndAdjustment(XY endpoint, WallDef self, List<WallDef> allWalls)
        {
            double selfLen = GeometryMath2D.Distance(self.Start, self.End);
            if (selfLen < 1e-4) return 0.0;
            double sux = (self.End.X - self.Start.X) / selfLen;
            double suy = (self.End.Y - self.Start.Y) / selfLen;

            double maxExtend = 0.0;
            double maxRetract = 0.0;

            foreach (var other in allWalls)
            {
                if (other == self) continue;
                double oLen = GeometryMath2D.Distance(other.Start, other.End);
                if (oLen < 1e-4) continue;
                double oux = (other.End.X - other.Start.X) / oLen;
                double ouy = (other.End.Y - other.Start.Y) / oLen;

                // Nearly perpendicular L/T joint (|dot| < 0.35)
                if (Math.Abs(sux * oux + suy * ouy) >= 0.35) continue;

                double dStart = GeometryMath2D.Distance(endpoint, other.Start);
                double dEnd = GeometryMath2D.Distance(endpoint, other.End);
                bool hitsEndpoint = dStart <= other.Thickness * 0.6 || dEnd <= other.Thickness * 0.6;

                if (hitsEndpoint)
                {
                    // True L-corner: extend ONLY the wall with lower index (or thicker wall) to close corner without double-hatching!
                    if (self.Thickness > other.Thickness + 1.0 ||
                        (Math.Abs(self.Thickness - other.Thickness) <= 1.0 && self.Index < other.Index))
                    {
                        maxExtend = Math.Max(maxExtend, other.Thickness * 0.5);
                    }
                    else
                    {
                        maxRetract = Math.Max(maxRetract, other.Thickness * 0.5);
                    }
                }
                else
                {
                    // T-junction mid-span along `other`: retract flush to `other`'s inner face (no overlapping hatch!)
                    double dSeg = GeometryMath2D.DistancePointToSegment(endpoint, other.Start, other.End, out _);
                    if (dSeg <= other.Thickness * 0.6)
                        maxRetract = Math.Max(maxRetract, other.Thickness * 0.5);
                }
            }

            if (maxRetract > 0.0) return -maxRetract;
            return maxExtend;
        }
    }
}
