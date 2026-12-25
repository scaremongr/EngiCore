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

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Parametric GOST schematic & single-line diagram generator (ЭОМ / ОВ / ТМ / СС):
    /// - Automatic grid or explicit coordinate placement of GOST UGO nodes and busbars;
    /// - Obstacle-aware Manhattan A* orthogonal auto-router avoiding node bounding boxes;
    /// - Automatic T-junction solder dots and cable/pipe labels along the longest straight leg.
    /// </summary>
    internal static class SchematicGenerator
    {
        private sealed class SchematicNode
        {
            public string Id;
            public string Symbol;
            public string Label;
            public string Params;
            public XY Center;
            public Box2D ObstacleBox;
            public double Scale;
        }

        private static string FormatNodeParams(JToken tok)
        {
            if (tok == null || tok.Type == JTokenType.Null) return "";
            if (tok is JObject obj)
            {
                var parts = new List<string>();
                foreach (var p in obj.Properties())
                {
                    string pv = (p.Value?.ToString() ?? "").Trim();
                    if (!string.IsNullOrEmpty(pv)) parts.Add($"{p.Name}: {pv}");
                }
                return string.Join("\n", parts);
            }
            if (tok is JArray arr)
            {
                return string.Join("\n", arr.Select(x => (x?.ToString() ?? "").Trim()).Where(s => !string.IsNullOrEmpty(s)));
            }
            return (tok.ToString() ?? "").Trim();
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 1.0,
            IList<JObject> outDeferredPaperTables = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            // Schematics per GOST 2.702 / 21.613 honor explicit spec["scale"] or inherited modelScale (default 1.0)
            double scale = Math.Max(0.2, GostStandards.ParseScaleDenominator(spec["scale"], modelScale > 0.1 ? modelScale : 1.0));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            double colStep = PrimitiveBuilder.ToDouble(spec["col_spacing"], 55.0 * scale);
            double rowStep = PrimitiveBuilder.ToDouble(spec["row_spacing"], 42.0 * scale);

            var lyrEquip = GostStandards.EnsureLayer(doc, spec.Value<string>("equip_layer") ?? "ЭОМ_Оборудование", 5, 0.35);
            var lyrLines = GostStandards.EnsureLayer(doc, spec.Value<string>("line_layer") ?? "ЭОМ_Сети", 1, 0.40);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // Optional title above schematic
            string title = (spec.Value<string>("title") ?? "").Trim();

            var nodesById = new Dictionary<string, SchematicNode>(StringComparer.OrdinalIgnoreCase);
            var allNodes = new List<SchematicNode>();

            // Detect GOST 21.613 single-line schematics where auto-layout is requested or LLM coordinates are missing/collapsed/detached
            var rawGroupsArr = (spec["feeder_table"] as JObject)?["groups"] as JArray
                               ?? (spec["feeder_table"] as JArray)
                               ?? (spec["groups"] as JArray);
            var rawNodesList = (spec["nodes"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();
            var rawBusesList = (spec["buses"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();
            var rawConnsList = (spec["connections"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();

            var autoLayoutPos = new Dictionary<string, XY>(StringComparer.OrdinalIgnoreCase);
            var autoLayoutSkipIds = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            (XY p1, XY p2)? autoBusSpan = null;

            bool needsSingleLineAutoLayout = ShouldAutoLayoutSingleLine(
                spec, rawNodesList, rawBusesList, rawConnsList, rawGroupsArr, scale);
            if (needsSingleLineAutoLayout)
            {
                ComputeGost21613AutoLayout(
                    origin, scale, Math.Max(42.0 * scale, colStep * 0.80),
                    rawNodesList, rawBusesList, rawConnsList, rawGroupsArr,
                    autoLayoutPos, autoLayoutSkipIds, out autoBusSpan);
            }

            if (rawNodesList.Count > 0)
            {
                int autoIdx = 0;
                foreach (var nt in rawNodesList)
                {
                    string id = (nt.Value<string>("id") ?? $"N{autoIdx + 1}").Trim();
                    if (autoLayoutSkipIds.Contains(id))
                    {
                        autoIdx++;
                        continue;
                    }
                    string sym = (nt.Value<string>("symbol") ?? nt.Value<string>("type") ?? "EOM_BREAKER").Trim();
                    string lbl = (nt.Value<string>("label") ?? nt.Value<string>("tag") ?? id).Trim();
                    string prm = FormatNodeParams(nt["params"] ?? nt["subtitle"]);

                    XY pos;
                    if (autoLayoutPos.TryGetValue(id, out var ap))
                    {
                        pos = ap;
                    }
                    else if (nt["pos"] != null || nt["point"] != null)
                    {
                        pos = PrimitiveBuilder.ParseXY(nt["pos"] ?? nt["point"]);
                    }
                    else
                    {
                        int col = nt.Value<int?>("col") ?? (autoIdx % 4);
                        int row = nt.Value<int?>("row") ?? (autoIdx / 4);
                        pos = new XY(origin.X + col * colStep, origin.Y - row * rowStep);
                    }
                    autoIdx++;

                    double nodeScale = PrimitiveBuilder.ToDouble(nt["scale"], scale);
                    double rotRad = GeometryMath2D.DegToRad(PrimitiveBuilder.ToDouble(nt["rotation_deg"], 0.0));

                    var blk = GostSymbols.EnsureSymbolBlock(doc, sym);
                    Box2D obsBox;

                    if (blk != null)
                    {
                        var ins = GostSymbols.CreateBlockInsert(
                            blk,
                            new XYZ(pos.X, pos.Y, 0),
                            lyrEquip,
                            nodeScale, nodeScale, rotRad,
                            new Dictionary<string, string> { ["TAG"] = lbl });
                        Emit(ins);
                        obsBox = GeometryMath2D.ComputeEntityBounds(ins, Xform2D.Identity);
                        if (!obsBox.IsValid)
                            obsBox = new Box2D(pos.X - 6 * nodeScale, pos.Y - 6 * nodeScale, pos.X + 6 * nodeScale, pos.Y + 6 * nodeScale);
                    }
                    else
                    {
                        // Generic rectangular equipment block with centered label
                        double bw = Math.Max(18.0 * nodeScale, lbl.Length * 2.4 * nodeScale);
                        double bh = 10.0 * nodeScale;
                        var rect = new LwPolyline { IsClosed = true, Layer = lyrEquip };
                        rect.Vertices.Add(new LwPolyline.Vertex(new XY(pos.X - bw * 0.5, pos.Y - bh * 0.5)));
                        rect.Vertices.Add(new LwPolyline.Vertex(new XY(pos.X + bw * 0.5, pos.Y - bh * 0.5)));
                        rect.Vertices.Add(new LwPolyline.Vertex(new XY(pos.X + bw * 0.5, pos.Y + bh * 0.5)));
                        rect.Vertices.Add(new LwPolyline.Vertex(new XY(pos.X - bw * 0.5, pos.Y + bh * 0.5)));
                        Emit(rect);
                        Emit(new TextEntity(lbl)
                        {
                            InsertPoint = new XYZ(pos.X, pos.Y, 0),
                            AlignmentPoint = new XYZ(pos.X, pos.Y, 0),
                            Height = 2.8 * nodeScale,
                            WidthFactor = 0.85,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = textStyle,
                            Layer = lyrText
                        });
                        obsBox = new Box2D(pos.X - bw * 0.5, pos.Y - bh * 0.5, pos.X + bw * 0.5, pos.Y + bh * 0.5);
                    }

                    if (!string.IsNullOrEmpty(prm))
                    {
                        Emit(new MText(prm.Replace("\n", "\\P"))
                        {
                            InsertPoint = new XYZ(obsBox.MaxX + 2.0 * nodeScale, pos.Y - 2.0 * nodeScale, 0),
                            Height = 2.2 * nodeScale,
                            AttachmentPoint = AttachmentPointType.TopLeft,
                            Style = textStyle,
                            Layer = lyrText
                        });
                    }

                    var sn = new SchematicNode
                    {
                        Id = id,
                        Symbol = sym,
                        Label = lbl,
                        Params = prm,
                        Center = pos,
                        ObstacleBox = obsBox,
                        Scale = nodeScale
                    };
                    nodesById[id] = sn;
                    allNodes.Add(sn);
                }
            }

            // Optional horizontal busbars (шины ЩР / ГЗШ / коллекторы) — act as real electrical busbar routing targets!
            var busbars = new List<(string id, XY p1, XY p2, double y, double minX, double maxX)>();
            if (rawBusesList.Count > 0)
            {
                int bSeq = 1;
                for (int bi = 0; bi < rawBusesList.Count; bi++)
                {
                    var bt = rawBusesList[bi];
                    string bid = (bt.Value<string>("id") ?? bt.Value<string>("name") ?? $"BUS_{bSeq++}").Trim();
                    var p1 = (bi == 0 && autoBusSpan.HasValue) ? autoBusSpan.Value.p1 : PrimitiveBuilder.ParseXY(bt["start"] ?? bt["from"]);
                    var p2 = (bi == 0 && autoBusSpan.HasValue) ? autoBusSpan.Value.p2 : PrimitiveBuilder.ParseXY(bt["end"] ?? bt["to"]);
                    var busPl = new LwPolyline { Layer = lyrEquip, ConstantWidth = 0.8 * scale };
                    busPl.Vertices.Add(new LwPolyline.Vertex(p1));
                    busPl.Vertices.Add(new LwPolyline.Vertex(p2));
                    Emit(busPl);
                    if (Math.Abs(p1.Y - p2.Y) < 2.0 * scale)
                        busbars.Add((bid, p1, p2, (p1.Y + p2.Y) * 0.5, Math.Min(p1.X, p2.X), Math.Max(p1.X, p2.X)));

                    string bLbl = bt.Value<string>("label");
                    if (!string.IsNullOrWhiteSpace(bLbl))
                    {
                        Emit(new TextEntity(bLbl)
                        {
                            InsertPoint = new XYZ(Math.Max(p1.X, p2.X) + 2.5 * scale, (p1.Y + p2.Y) * 0.5, 0),
                            AlignmentPoint = new XYZ(Math.Max(p1.X, p2.X) + 2.5 * scale, (p1.Y + p2.Y) * 0.5, 0),
                            Height = 2.6 * scale,
                            WidthFactor = 0.85,
                            HorizontalAlignment = TextHorizontalAlignment.Left,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = textStyle,
                            Layer = lyrText
                        });
                    }
                }
            }
            else if (autoBusSpan.HasValue)
            {
                // Synthesized busbar when auto-layout promoted a bus node into a true horizontal busbar
                var p1 = autoBusSpan.Value.p1;
                var p2 = autoBusSpan.Value.p2;
                var busPl = new LwPolyline { Layer = lyrEquip, ConstantWidth = 0.8 * scale };
                busPl.Vertices.Add(new LwPolyline.Vertex(p1));
                busPl.Vertices.Add(new LwPolyline.Vertex(p2));
                Emit(busPl);
                string synthId = autoLayoutSkipIds.FirstOrDefault() ?? "BUS1";
                busbars.Add((synthId, p1, p2, (p1.Y + p2.Y) * 0.5, Math.Min(p1.X, p2.X), Math.Max(p1.X, p2.X)));
            }

            // Register any skipped bus-node aliases (e.g. LLM put both a BUS node and a BUS1 busbar) onto primary busbar
            if (busbars.Count > 0 && autoLayoutSkipIds.Count > 0)
            {
                var primaryBus = busbars[0];
                foreach (var skipId in autoLayoutSkipIds)
                {
                    if (!busbars.Any(b => b.id.Equals(skipId, StringComparison.OrdinalIgnoreCase)))
                        busbars.Add((skipId, primaryBus.p1, primaryBus.p2, primaryBus.y, primaryBus.minX, primaryBus.maxX));
                }
            }

            // 2. Orthogonal Manhattan A* Auto-Router for Connections (busbar-aware: zero duplicate stacked wires!)
            var degreeAtPoint = new Dictionary<string, (XY pt, int count)>();
            var explicitBusDots = new List<XY>();
            var tappedUpstreamToBus = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            void RecordEndpoint(XY p)
            {
                string key = $"{Math.Round(p.X, 1)}:{Math.Round(p.Y, 1)}";
                if (degreeAtPoint.TryGetValue(key, out var cur))
                    degreeAtPoint[key] = (cur.pt, cur.count + 1);
                else
                    degreeAtPoint[key] = (p, 1);
            }

            void EmitWirePolyline(List<XY> pts, Layer wLyr, string lStyle)
            {
                if (pts == null || pts.Count < 2) return;
                var wire = new LwPolyline
                {
                    Layer = wLyr,
                    LineType = GostStandards.ResolveLineType(doc, lStyle),
                    LineTypeScale = scale
                };
                foreach (var p in pts)
                    wire.Vertices.Add(new LwPolyline.Vertex(p));
                Emit(wire);
                foreach (var p in pts) RecordEndpoint(p);
            }

            if (spec["connections"] is JArray cArr)
            {
                foreach (var ct in cArr.OfType<JObject>())
                {
                    string fromId = (ct.Value<string>("from") ?? "").Trim();
                    string toId = (ct.Value<string>("to") ?? "").Trim();
                    string lineStyle = ct.Value<string>("linetype") ?? "Continuous";
                    var wireLayer = !string.IsNullOrWhiteSpace(ct.Value<string>("layer"))
                        ? GostStandards.EnsureLayer(doc, ct.Value<string>("layer"), 1, 0.35, lineStyle)
                        : lyrLines;

                    // Case A: Direct connection to/from a named busbar id
                    bool fromIsBus = busbars.Any(b => b.id.Equals(fromId, StringComparison.OrdinalIgnoreCase));
                    bool toIsBus = busbars.Any(b => b.id.Equals(toId, StringComparison.OrdinalIgnoreCase));
                    List<XY> pathPts = null;

                    if (fromIsBus && nodesById.TryGetValue(toId, out var busDst))
                    {
                        var bus = busbars.First(b => b.id.Equals(fromId, StringComparison.OrdinalIgnoreCase));
                        double tapX = Math.Max(bus.minX, Math.Min(bus.maxX, busDst.Center.X));
                        var tapPt = new XY(tapX, bus.y);
                        double dstSpan = GetSymbolTerminalHalfSpan(busDst.Symbol) * busDst.Scale;
                        var dstPort = new XY(busDst.Center.X, busDst.Center.Y <= bus.y
                            ? (dstSpan > 0 ? busDst.Center.Y + dstSpan : busDst.ObstacleBox.MaxY)
                            : (dstSpan > 0 ? busDst.Center.Y - dstSpan : busDst.ObstacleBox.MinY));
                        // Strictly orthogonal drop (NEVER draw a diagonal wire if node sits outside bus span!)
                        if (Math.Abs(tapPt.X - dstPort.X) > 0.5 * scale)
                        {
                            double jogY = (tapPt.Y + dstPort.Y) * 0.5;
                            pathPts = new List<XY> { tapPt, new XY(tapPt.X, jogY), new XY(dstPort.X, jogY), dstPort };
                        }
                        else
                        {
                            pathPts = new List<XY> { tapPt, dstPort };
                        }
                        explicitBusDots.Add(tapPt);
                        EmitWirePolyline(pathPts, wireLayer, lineStyle);
                    }
                    else if (toIsBus && nodesById.TryGetValue(fromId, out var busSrc))
                    {
                        var bus = busbars.First(b => b.id.Equals(toId, StringComparison.OrdinalIgnoreCase));
                        double tapX = Math.Max(bus.minX, Math.Min(bus.maxX, busSrc.Center.X));
                        var tapPt = new XY(tapX, bus.y);
                        double srcSpan = GetSymbolTerminalHalfSpan(busSrc.Symbol) * busSrc.Scale;
                        var srcPort = new XY(busSrc.Center.X, busSrc.Center.Y >= bus.y
                            ? (srcSpan > 0 ? busSrc.Center.Y - srcSpan : busSrc.ObstacleBox.MinY)
                            : (srcSpan > 0 ? busSrc.Center.Y + srcSpan : busSrc.ObstacleBox.MaxY));
                        if (Math.Abs(srcPort.X - tapPt.X) > 0.5 * scale)
                        {
                            double jogY = (srcPort.Y + tapPt.Y) * 0.5;
                            pathPts = new List<XY> { srcPort, new XY(srcPort.X, jogY), new XY(tapPt.X, jogY), tapPt };
                        }
                        else
                        {
                            pathPts = new List<XY> { srcPort, tapPt };
                        }
                        explicitBusDots.Add(tapPt);
                        EmitWirePolyline(pathPts, wireLayer, lineStyle);
                    }
                    else if (nodesById.TryGetValue(fromId, out var nFrom) && nodesById.TryGetValue(toId, out var nTo))
                    {
                        // Case B: Auto-detect intervening horizontal busbar between nFrom and nTo!
                        // Taps nFrom ONCE onto the busbar and drops each outgoing feeder vertically from the busbar
                        // with crisp T-junction solder dots (zero overlapping horizontal wire duplicates!).
                        double minY = Math.Min(nFrom.Center.Y, nTo.Center.Y);
                        double maxY = Math.Max(nFrom.Center.Y, nTo.Center.Y);
                        var midBus = busbars.FirstOrDefault(b =>
                            b.y > minY + 3.0 * scale && b.y < maxY - 3.0 * scale &&
                            nTo.Center.X >= b.minX - 2.0 * scale && nTo.Center.X <= b.maxX + 2.0 * scale &&
                            nFrom.Center.X >= b.minX - 2.0 * scale && nFrom.Center.X <= b.maxX + 2.0 * scale);

                        ResolveExitPorts(nFrom, nTo, out XY startPort, out XY endPort);
                        if (!string.IsNullOrEmpty(midBus.id))
                        {
                            string upKey = $"{nFrom.Id}->{midBus.id}";
                            if (tappedUpstreamToBus.Add(upKey))
                            {
                                var upTap = new XY(startPort.X, midBus.y);
                                EmitWirePolyline(new List<XY> { startPort, upTap }, wireLayer, lineStyle);
                                explicitBusDots.Add(upTap);
                            }
                            var dnTap = new XY(endPort.X, midBus.y);
                            pathPts = new List<XY> { dnTap, endPort };
                            EmitWirePolyline(pathPts, wireLayer, lineStyle);
                            explicitBusDots.Add(dnTap);
                        }
                        else
                        {
                            pathPts = RouteOrthogonal(startPort, endPort, nFrom, nTo, allNodes, 5.0 * scale);
                            EmitWirePolyline(pathPts, wireLayer, lineStyle);
                        }
                    }
                    else
                    {
                        continue;
                    }

                    string cableLabel = (ct.Value<string>("label") ?? "").Trim();
                    if (!string.IsNullOrEmpty(cableLabel) && pathPts != null && pathPts.Count >= 2)
                    {
                        // Place label on the longest straight segment — ROTATED 90° on vertical feeders per GOST 2.702 / 21.613
                        // so labels run cleanly parallel to feeders and NEVER cross neighboring vertical lines!
                        int bestIdx = 0;
                        double bestLen = -1;
                        for (int i = 0; i < pathPts.Count - 1; i++)
                        {
                            double segL = GeometryMath2D.Distance(pathPts[i], pathPts[i + 1]);
                            if (segL > bestLen) { bestLen = segL; bestIdx = i; }
                        }
                        var a = pathPts[bestIdx];
                        var b = pathPts[bestIdx + 1];
                        bool horiz = Math.Abs(b.X - a.X) >= Math.Abs(b.Y - a.Y);
                        var mid = new XY((a.X + b.X) * 0.5, (a.Y + b.Y) * 0.5);

                        double lblH = 2.0 * scale;
                        var lblMt = new MText(cableLabel)
                        {
                            InsertPoint = horiz
                                ? new XYZ(mid.X, mid.Y + 1.0 * scale, 0)
                                : new XYZ(mid.X - 1.2 * scale, mid.Y, 0),
                            Height = lblH,
                            AttachmentPoint = AttachmentPointType.BottomCenter,
                            Style = textStyle,
                            Layer = lyrText,
                            BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                            BackgroundScale = 1.15
                        };
                        if (!horiz)
                        {
                            // Rotate +90° (vertical bottom-to-top per GOST 2.304/2.702!)
                            lblMt.AlignmentPoint = new XYZ(0.0, 1.0, 0.0);
                        }
                        Emit(lblMt);
                    }
                }
            }

            // 3. Draw GOST 2.721 solder junction dots at 3+ wire meets AND every busbar tap point!
            var emittedDotKeys = new HashSet<string>();
            void EmitSolderDot(XY pt)
            {
                string dk = $"{Math.Round(pt.X, 1)}:{Math.Round(pt.Y, 1)}";
                if (!emittedDotKeys.Add(dk)) return;
                double dotR = 0.85 * scale;
                Emit(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = dotR, Layer = lyrLines });
                var h = PrimitiveBuilder.BuildHatchFromRings(
                    GeometryMath2D.SampleArc(pt, dotR, 0, 2 * Math.PI, true, 16), null, "SOLID", 1.0);
                if (h != null) { h.Layer = lyrLines; Emit(h); }
            }
            foreach (var kv in degreeAtPoint.Values)
                if (kv.count >= 3) EmitSolderDot(kv.pt);
            foreach (var bp in explicitBusDots)
                EmitSolderDot(bp);

            // 4. Optional GOST 21.613-2014 Under-Schematic Feeder Calculation Table ("Таблица расчётных данных под схемой")
            //    + optional Paper-Space Cable Journal ("Кабельный журнал")!
            var groupsArr = (spec["feeder_table"] as JObject)?["groups"] as JArray
                            ?? (spec["feeder_table"] as JArray)
                            ?? (spec["groups"] as JArray);
            if (groupsArr != null && groupsArr.Count > 0)
            {
                BuildGost21613FeederTable(
                    doc, targetBlock, spec, groupsArr, allNodes, nodesById, created,
                    scale, lyrEquip, lyrLines, lyrText, textStyle, outDeferredPaperTables);
            }

            if (!string.IsNullOrEmpty(title) && allNodes.Count > 0)
            {
                var box = Box2D.Empty;
                foreach (var e in created) box.Include(GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity));
                if (box.IsValid)
                {
                    Emit(new TextEntity(title)
                    {
                        InsertPoint = new XYZ(box.Center.X, box.MaxY + 8.0 * scale, 0),
                        AlignmentPoint = new XYZ(box.Center.X, box.MaxY + 8.0 * scale, 0),
                        Height = 4.0 * scale,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = textStyle,
                        Layer = lyrText
                    });
                }
            }

            return created;
        }

        private static void BuildGost21613FeederTable(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            JArray groupsArr,
            List<SchematicNode> allNodes,
            Dictionary<string, SchematicNode> nodesById,
            List<Entity> created,
            double scale,
            Layer lyrEquip,
            Layer lyrLines,
            Layer lyrText,
            TextStyle textStyle,
            IList<JObject> outDeferredPaperTables)
        {
            var lyrThin = GostStandards.EnsureLayer(doc, "СПДС_Штамп_Тонкие", 7, 0.20);
            var lyrTbl = GostStandards.EnsureLayer(doc, "СПДС_Таблицы", 7, 0.40);
            var inv = System.Globalization.CultureInfo.InvariantCulture;

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            var groups = groupsArr.OfType<JObject>().ToList();
            if (groups.Count == 0) return;

            // Compute schematic vertical bottom so table sits cleanly below lowest load node
            double lowestY = allNodes.Count > 0 ? allNodes.Min(n => n.ObstacleBox.MinY) : 0.0;
            double tableTopY = lowestY - 12.0 * scale;

            // Determine X center for every group column (linked to node_id / feeder_id / x, or evenly spaced)
            double defaultColW = PrimitiveBuilder.ToDouble(spec["col_spacing"], 34.0 * scale);
            var colCenters = new double[groups.Count];
            var linkedNodes = new SchematicNode[groups.Count];

            for (int i = 0; i < groups.Count; i++)
            {
                var g = groups[i];
                string refId = (g.Value<string>("node_id") ?? g.Value<string>("feeder_id") ?? g.Value<string>("load_id") ?? g.Value<string>("breaker_id") ?? "").Trim();
                if (!string.IsNullOrEmpty(refId) && nodesById.TryGetValue(refId, out var sn))
                {
                    colCenters[i] = sn.Center.X;
                    linkedNodes[i] = sn;
                }
                else if (g["x"] != null)
                {
                    colCenters[i] = PrimitiveBuilder.ToDouble(g["x"]);
                }
                else
                {
                    double baseX = allNodes.Count > 0 ? allNodes.Min(n => n.Center.X) : 0.0;
                    colCenters[i] = baseX + i * defaultColW;
                }
            }

            // Sort groups left-to-right by column X (preserving original index on ties)
            var order = Enumerable.Range(0, groups.Count).OrderBy(i => colCenters[i]).ThenBy(i => i).ToList();
            var sortedGroups = order.Select(i => groups[i]).ToList();
            var sortedX = order.Select(i => colCenters[i]).ToArray();
            var sortedNodes = order.Select(i => linkedNodes[i]).ToArray();

            int n = sortedGroups.Count;
            // Guard against collapsed/coincident column X positions (e.g. LLM stacked breakers vertically!)
            double minColPitch = 34.0 * scale;
            bool hasCollapsedCols = false;
            for (int i = 1; i < n; i++)
            {
                if (sortedX[i] - sortedX[i - 1] < minColPitch * 0.72)
                {
                    hasCollapsedCols = true;
                    break;
                }
            }
            if (hasCollapsedCols && n > 1)
            {
                double startX = sortedX[0];
                double pitch = Math.Max(minColPitch, defaultColW);
                for (int i = 0; i < n; i++)
                    sortedX[i] = startX + i * pitch;
            }

            double avgStep = n > 1 ? Math.Max(minColPitch, (sortedX[n - 1] - sortedX[0]) / (n - 1)) : Math.Max(minColPitch, defaultColW);
            var colLeft = new double[n];
            var colRight = new double[n];
            for (int i = 0; i < n; i++)
            {
                colLeft[i] = (i == 0) ? (sortedX[0] - avgStep * 0.5) : ((sortedX[i - 1] + sortedX[i]) * 0.5);
                colRight[i] = (i == n - 1) ? (sortedX[n - 1] + avgStep * 0.5) : ((sortedX[i] + sortedX[i + 1]) * 0.5);
            }

            double hdrW = 46.0 * scale;
            double xLeft = colLeft[0] - hdrW;
            double xRight = colRight[n - 1];

            // Standard GOST 21.613-2014 rows below single-line schematic
            string[] rowLabels =
            {
                "Номер группы",
                "Марка, сечение кабеля",
                "Длина расч., м",
                "Pу, кВт",
                "cos φ",
                "Iр, А",
                "ΔU, %",
                "Наименование потребителя"
            };
            double[] rowH = { 8.0 * scale, 18.0 * scale, 8.0 * scale, 8.0 * scale, 7.5 * scale, 8.0 * scale, 8.0 * scale, 22.0 * scale };
            double totalH = rowH.Sum();
            double yBot = tableTopY - totalH;

            // Outer thick border & header divider
            var outer = new LwPolyline { IsClosed = true, Layer = lyrTbl, LineWeight = GostStandards.MillimetersToLineWeight(0.45) };
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(xLeft, tableTopY)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(xRight, tableTopY)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(xRight, yBot)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(xLeft, yBot)));
            Emit(outer);

            Emit(new Line(new XYZ(colLeft[0], tableTopY, 0), new XYZ(colLeft[0], yBot, 0)) { Layer = lyrTbl });

            // Horizontal row lines & left column row titles
            var rowTopY = new double[rowLabels.Length];
            double curY = tableTopY;
            for (int r = 0; r < rowLabels.Length; r++)
            {
                rowTopY[r] = curY;
                double nextY = curY - rowH[r];
                if (r < rowLabels.Length - 1)
                    Emit(new Line(new XYZ(xLeft, nextY, 0), new XYZ(xRight, nextY, 0)) { Layer = lyrThin });

                Emit(new TextEntity(rowLabels[r])
                {
                    InsertPoint = new XYZ(xLeft + 2.0 * scale, (curY + nextY) * 0.5, 0),
                    AlignmentPoint = new XYZ(xLeft + 2.0 * scale, (curY + nextY) * 0.5, 0),
                    Height = 2.2 * scale,
                    WidthFactor = 0.82,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = textStyle,
                    Layer = lyrText
                });
                curY = nextY;
            }

            // Prepare optional Cable Journal rows for Paper Space docking — extract crisp short panel designation ("ЩР-1", "ВРУ-1")!
            string panelName = ExtractShortPanelName(spec.Value<string>("panel_name"), spec.Value<string>("title"));
            var cableJournalRows = new JArray();

            string FmtNum(double v, string fmt) => v.ToString(fmt, inv).Replace('.', ',');

            for (int i = 0; i < n; i++)
            {
                var g = sortedGroups[i];
                double cx = sortedX[i];
                double cw = Math.Max(minColPitch * 0.75, colRight[i] - colLeft[i]);

                if (i < n - 1)
                    Emit(new Line(new XYZ(colRight[i], tableTopY, 0), new XYZ(colRight[i], yBot, 0)) { Layer = lyrThin });

                // Connect vertical (or clean orthogonal Z-jog) dashed leader from load node down to its table column
                if (sortedNodes[i] != null)
                {
                    double srcX = sortedNodes[i].Center.X;
                    double srcY = sortedNodes[i].ObstacleBox.MinY - 1.5 * scale;
                    if (srcY > tableTopY + 1.0 * scale)
                    {
                        var dashLt = GostStandards.ResolveLineType(doc, "DASHED");
                        if (Math.Abs(srcX - cx) <= 1.0 * scale)
                        {
                            Emit(new Line(new XYZ(cx, srcY, 0), new XYZ(cx, tableTopY, 0))
                            {
                                Layer = lyrLines,
                                LineType = dashLt,
                                LineTypeScale = scale
                            });
                        }
                        else
                        {
                            double jogY = tableTopY + (srcY - tableTopY) * 0.45;
                            var leaderPl = new LwPolyline { Layer = lyrLines, LineType = dashLt, LineTypeScale = scale };
                            leaderPl.Vertices.Add(new LwPolyline.Vertex(new XY(srcX, srcY)));
                            leaderPl.Vertices.Add(new LwPolyline.Vertex(new XY(srcX, jogY)));
                            leaderPl.Vertices.Add(new LwPolyline.Vertex(new XY(cx, jogY)));
                            leaderPl.Vertices.Add(new LwPolyline.Vertex(new XY(cx, tableTopY)));
                            Emit(leaderPl);
                        }
                    }
                }

                string grpNum = (g.Value<string>("group") ?? g.Value<string>("id") ?? $"Гр.{i + 1}").Trim();
                string cable = (g.Value<string>("cable") ?? g.Value<string>("cable_mark") ?? "ВВГнг(А)-LS 3х2,5").Trim();
                double lenM = PrimitiveBuilder.ToDouble(g["length_m"] ?? g["length"], 25.0);
                double pKw = PrimitiveBuilder.ToDouble(g["power_kw"] ?? g["p_kw"] ?? g["p"], 2.0);
                double cosPhi = Math.Max(0.5, Math.Min(1.0, PrimitiveBuilder.ToDouble(g["cos_phi"], 0.90)));
                int phases = g.Value<int?>("phases") ?? ((cable.Contains("5х") || cable.Contains("5x") || cable.Contains("4х") || cable.Contains("4x")) ? 3 : 1);
                double uNom = phases == 3 ? 400.0 : 230.0;

                // Deterministic PUE-7 calculation if Iр or ΔU% omitted
                double iCalc = g["current_a"] != null || g["i_a"] != null
                    ? PrimitiveBuilder.ToDouble(g["current_a"] ?? g["i_a"])
                    : (phases == 3
                        ? (pKw * 1000.0) / (Math.Sqrt(3.0) * uNom * cosPhi)
                        : (pKw * 1000.0) / (uNom * cosPhi));

                double dU;
                if (g["delta_u_pct"] != null || g["du_pct"] != null)
                {
                    dU = PrimitiveBuilder.ToDouble(g["delta_u_pct"] ?? g["du_pct"]);
                }
                else
                {
                    // Parse conductor cross-section mm² from cable string (e.g. "3х2,5" -> 2.5)
                    double secMm2 = PrimitiveBuilder.ToDouble(g["section_mm2"], 0.0);
                    if (secMm2 <= 0.1)
                    {
                        var m = System.Text.RegularExpressions.Regex.Match(cable, @"[xхXХ]\s*(\d+(?:[,\.]\d+)?)");
                        if (m.Success)
                            double.TryParse(m.Groups[1].Value.Replace(',', '.'), System.Globalization.NumberStyles.Any, inv, out secMm2);
                        if (secMm2 <= 0.1) secMm2 = 2.5;
                    }
                    bool isAl = cable.IndexOf("АВВГ", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                cable.IndexOf("АПв", StringComparison.OrdinalIgnoreCase) >= 0;
                    double rho = isAl ? 0.0285 : 0.0175; // Ohm*mm²/m
                    double kPhase = phases == 3 ? Math.Sqrt(3.0) : 2.0;
                    dU = (kPhase * iCalc * rho * lenM * cosPhi / Math.Max(0.5, secMm2)) / uNom * 100.0;
                }

                string consumer = (g.Value<string>("consumer") ?? g.Value<string>("name") ?? g.Value<string>("load") ?? $"Потребитель {grpNum}").Trim();

                string[] vals =
                {
                    grpNum,
                    cable,
                    FmtNum(lenM, "0.0"),
                    FmtNum(pKw, "0.00"),
                    FmtNum(cosPhi, "0.00"),
                    FmtNum(iCalc, "0.0"),
                    FmtNum(dU, "0.00"),
                    consumer
                };

                for (int r = 0; r < vals.Length; r++)
                {
                    double cy = rowTopY[r] - rowH[r] * 0.5;
                    double availW = Math.Max(18.0 * scale, cw - 2.4 * scale);
                    double txtH = (r == 1 || r == 7) ? 2.15 * scale : 2.35 * scale;
                    var wrapped = TextMetrics.WrapTextToWidth(vals[r], availW, txtH, 0.80);
                    // Shrink height gently if narrow feeder column wraps too tall, keeping legible >= 1.55*scale!
                    double maxCellH = rowH[r] - 1.4 * scale;
                    while (wrapped.Count * txtH * TextMetrics.DefaultLineSpacing > maxCellH && txtH > 1.55 * scale)
                    {
                        txtH *= 0.88;
                        wrapped = TextMetrics.WrapTextToWidth(vals[r], availW, txtH, 0.75);
                    }
                    Emit(new MText(string.Join("\\P", wrapped))
                    {
                        InsertPoint = new XYZ(cx, cy, 0),
                        Height = txtH,
                        RectangleWidth = availW,
                        AttachmentPoint = AttachmentPointType.MiddleCenter,
                        Style = textStyle,
                        Layer = lyrText
                    });
                }

                cableJournalRows.Add(new JArray(
                    grpNum,
                    panelName,
                    consumer,
                    cable,
                    FmtNum(lenM, "0.0"),
                    $"Pу={FmtNum(pKw, "0.0")} кВт, ΔU={FmtNum(dU, "0.0")}%"
                ));
            }

            if ((spec.Value<bool?>("build_cable_journal") ?? false) && cableJournalRows.Count > 0 && outDeferredPaperTables != null)
            {
                outDeferredPaperTables.Add(new JObject
                {
                    ["title"] = "Кабельный журнал",
                    ["dock"] = "top_right",
                    ["headers"] = new JArray("№ гр.", "Начало", "Конец (потребитель)", "Марка, сечение", "L, м", "Примечание"),
                    ["col_widths"] = new JArray(14, 18, 44, 38, 13, 30),
                    ["rows"] = cableJournalRows
                });
            }
        }

        private static string ExtractShortPanelName(string explicitPanel, string title)
        {
            string p = (explicitPanel ?? "").Trim();
            if (!string.IsNullOrEmpty(p) && p.Length <= 14) return p;
            string src = !string.IsNullOrEmpty(p) ? p : (title ?? "").Trim();
            if (!string.IsNullOrEmpty(src))
            {
                var m = System.Text.RegularExpressions.Regex.Match(
                    src,
                    @"(?:ГРЩ|ВРУ|ЩР|ЩО|ЩС|ЩА|ЩУ|ЩК|ШУ|ШР|АВР|РП|ТП|ЩЭ|ЩП)[\-\s]?[А-ЯЁA-Z0-9\.\-]*",
                    System.Text.RegularExpressions.RegexOptions.IgnoreCase);
                if (m.Success)
                {
                    string found = m.Value.Trim().TrimEnd('.', ',', ';', ')');
                    if (found.Length >= 2 && found.Length <= 16) return found;
                }
                if (src.Length <= 14) return src;
            }
            return "ЩР-1";
        }

        private static bool ShouldAutoLayoutSingleLine(
            JObject spec,
            List<JObject> nodes,
            List<JObject> buses,
            List<JObject> conns,
            JArray groupsArr,
            double scale)
        {
            if (spec["auto_layout"] != null)
                return spec.Value<bool>("auto_layout");
            if (nodes.Count < 2 || groupsArr == null || groupsArr.Count < 2)
                return false;

            // 1. Trigger if nodes lack explicit pos/point (default 4-col wrap breaks busbar topologies!)
            int withPos = nodes.Count(n => n["pos"] != null || n["point"] != null);
            if (withPos < nodes.Count)
                return true;

            // 2. Trigger if linked group nodes share identical/near-identical X (vertical stack collapses GOST table!)
            var nodePosById = new Dictionary<string, XY>(StringComparer.OrdinalIgnoreCase);
            foreach (var n in nodes)
            {
                string id = (n.Value<string>("id") ?? "").Trim();
                if (!string.IsNullOrEmpty(id))
                    nodePosById[id] = PrimitiveBuilder.ParseXY(n["pos"] ?? n["point"]);
            }
            var grpXs = new List<double>();
            foreach (var g in groupsArr.OfType<JObject>())
            {
                string refId = (g.Value<string>("node_id") ?? g.Value<string>("feeder_id") ?? g.Value<string>("load_id") ?? g.Value<string>("breaker_id") ?? "").Trim();
                if (!string.IsNullOrEmpty(refId) && nodePosById.TryGetValue(refId, out var gp))
                    grpXs.Add(gp.X);
            }
            if (grpXs.Count >= 2)
            {
                grpXs.Sort();
                for (int i = 1; i < grpXs.Count; i++)
                {
                    if (grpXs[i] - grpXs[i - 1] < 20.0 * scale)
                        return true;
                }
            }

            // 3. Trigger if explicit busbar is detached horizontally/vertically from the nodes
            if (buses.Count > 0 && nodePosById.Count > 0)
            {
                var bp1 = PrimitiveBuilder.ParseXY(buses[0]["start"] ?? buses[0]["from"]);
                var bp2 = PrimitiveBuilder.ParseXY(buses[0]["end"] ?? buses[0]["to"]);
                double busY = (bp1.Y + bp2.Y) * 0.5;
                double maxNodeY = nodePosById.Values.Max(p => p.Y);
                if (busY > maxNodeY + 55.0 * scale)
                    return true;
            }
            return false;
        }

        private static void ComputeGost21613AutoLayout(
            XY origin,
            double scale,
            double feederStep,
            List<JObject> nodes,
            List<JObject> buses,
            List<JObject> conns,
            JArray groupsArr,
            Dictionary<string, XY> outPos,
            HashSet<string> outSkipIds,
            out (XY p1, XY p2)? outBusSpan)
        {
            outBusSpan = null;
            var nodeIds = new HashSet<string>(
                nodes.Select(n => (n.Value<string>("id") ?? "").Trim()).Where(s => !string.IsNullOrEmpty(s)),
                StringComparer.OrdinalIgnoreCase);
            var busIds = new HashSet<string>(
                buses.Select((b, idx) => (b.Value<string>("id") ?? b.Value<string>("name") ?? $"BUS_{idx + 1}").Trim()),
                StringComparer.OrdinalIgnoreCase);

            // Detect fake duplicate "bus" node inside nodes[] (e.g. Nemotron puts both BUS1 in buses[] AND a node labeled "Шина")
            foreach (var n in nodes)
            {
                string id = (n.Value<string>("id") ?? "").Trim();
                string lbl = (n.Value<string>("label") ?? "").Trim();
                string sym = (n.Value<string>("symbol") ?? n.Value<string>("type") ?? "").Trim();
                bool looksLikeBus = busIds.Contains(id) ||
                                    sym.IndexOf("bus", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                    lbl.IndexOf("шина", StringComparison.OrdinalIgnoreCase) >= 0;
                if (looksLikeBus && !string.IsNullOrEmpty(id))
                {
                    outSkipIds.Add(id);
                    busIds.Add(id);
                }
            }

            // Build directed adjacency (from -> to and to -> from)
            var outgoing = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
            var incoming = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
            foreach (var c in conns)
            {
                string f = (c.Value<string>("from") ?? "").Trim();
                string t = (c.Value<string>("to") ?? "").Trim();
                if (string.IsNullOrEmpty(f) || string.IsNullOrEmpty(t)) continue;
                if (!outgoing.TryGetValue(f, out var ol)) outgoing[f] = ol = new List<string>();
                ol.Add(t);
                if (!incoming.TryGetValue(t, out var il)) incoming[t] = il = new List<string>();
                il.Add(f);
            }

            // Build ordered feeder columns from groups[]!
            // Each column traces upwards from group.node_id to the busbar, yielding top-to-bottom chain [breaker, ..., load].
            var columns = new List<List<string>>();
            var assigned = new HashSet<string>(outSkipIds, StringComparer.OrdinalIgnoreCase);

            foreach (var g in groupsArr.OfType<JObject>())
            {
                string leafId = (g.Value<string>("node_id") ?? g.Value<string>("feeder_id") ?? g.Value<string>("load_id") ?? g.Value<string>("breaker_id") ?? "").Trim();
                if (string.IsNullOrEmpty(leafId) || !nodeIds.Contains(leafId) || assigned.Contains(leafId))
                    continue;

                var chain = new List<string> { leafId };
                assigned.Add(leafId);

                // Walk upstream until busbar (or root)
                string cur = leafId;
                for (int hop = 0; hop < 6; hop++)
                {
                    if (!incoming.TryGetValue(cur, out var parents) || parents.Count == 0) break;
                    string parent = parents.FirstOrDefault(p => !busIds.Contains(p) && nodeIds.Contains(p) && !assigned.Contains(p));
                    if (string.IsNullOrEmpty(parent)) break;
                    // Stop if parent fans out to > 1 feeder (that's the common incomer breaker QF0!)
                    if (outgoing.TryGetValue(parent, out var kids) && kids.Count > 1) break;
                    chain.Insert(0, parent);
                    assigned.Add(parent);
                    cur = parent;
                }

                // Walk downstream in case group.node_id pointed to the breaker (QF1) instead of load (LD1)
                cur = leafId;
                for (int hop = 0; hop < 6; hop++)
                {
                    if (!outgoing.TryGetValue(cur, out var kids) || kids.Count == 0) break;
                    string child = kids.FirstOrDefault(k => !busIds.Contains(k) && nodeIds.Contains(k) && !assigned.Contains(k));
                    if (string.IsNullOrEmpty(child)) break;
                    chain.Add(child);
                    assigned.Add(child);
                    cur = child;
                }

                columns.Add(chain);
            }

            // Collect incomer chain (remaining unassigned nodes feeding INTO a busbar or upstream of feeders)
            var incomers = new List<string>();
            foreach (var n in nodes)
            {
                string id = (n.Value<string>("id") ?? "").Trim();
                if (string.IsNullOrEmpty(id) || assigned.Contains(id)) continue;
                incomers.Add(id);
                assigned.Add(id);
            }

            if (columns.Count == 0) return;

            double colPitch = Math.Max(42.0 * scale, feederStep);
            double firstColX = origin.X + 64.0 * scale; // leaves clean room on left for GOST 21.613 row headers
            double lastColX = firstColX + (columns.Count - 1) * colPitch;
            int maxChainDepth = columns.Max(c => c.Count);
            double rowGap = 36.0 * scale;
            double busY = origin.Y + Math.Max(110.0 * scale, (maxChainDepth + 1) * rowGap + 24.0 * scale);

            // Position busbar cleanly spanning all outgoing feeders
            outBusSpan = (new XY(firstColX - 16.0 * scale, busY), new XY(lastColX + 16.0 * scale, busY));

            // Position incomer breaker(s) cleanly above the busbar (aligned above first feeder or center)
            double incX = columns.Count >= 3 ? firstColX : (firstColX + lastColX) * 0.5;
            for (int ii = 0; ii < incomers.Count; ii++)
            {
                // Place last incomer (closest to bus) at busY + 26*scale, earlier upstream ones higher
                int fromBusIdx = incomers.Count - 1 - ii;
                outPos[incomers[ii]] = new XY(incX, busY + (28.0 + fromBusIdx * 28.0) * scale);
            }

            // Position each outgoing feeder column vertically downward under the busbar
            for (int ci = 0; ci < columns.Count; ci++)
            {
                double cx = firstColX + ci * colPitch;
                var chain = columns[ci];
                for (int ri = 0; ri < chain.Count; ri++)
                {
                    // First drop under busbar is 38*scale so vertical 90° cable mark ("ВВГнг(А)-LS 3х1,5") fits with huge clearance!
                    double cy = busY - (38.0 + ri * rowGap) * scale;
                    outPos[chain[ri]] = new XY(cx, cy);
                }
            }
        }

        private static void ResolveExitPorts(SchematicNode from, SchematicNode to, out XY startPort, out XY endPort)
        {
            bool fromVert = IsVerticalTerminalSymbol(from.Symbol);
            bool toVert = IsVerticalTerminalSymbol(to.Symbol);
            double dx = to.Center.X - from.Center.X;
            double dy = to.Center.Y - from.Center.Y;

            if (fromVert || toVert || Math.Abs(dy) >= Math.Abs(dx) * 0.45)
            {
                double fromHalfH = GetSymbolTerminalHalfSpan(from.Symbol) * from.Scale;
                double toHalfH = GetSymbolTerminalHalfSpan(to.Symbol) * to.Scale;
                startPort = dy <= 0
                    ? new XY(from.Center.X, fromHalfH > 0 ? from.Center.Y - fromHalfH : from.ObstacleBox.MinY)
                    : new XY(from.Center.X, fromHalfH > 0 ? from.Center.Y + fromHalfH : from.ObstacleBox.MaxY);
                endPort = dy <= 0
                    ? new XY(to.Center.X, toHalfH > 0 ? to.Center.Y + toHalfH : to.ObstacleBox.MaxY)
                    : new XY(to.Center.X, toHalfH > 0 ? to.Center.Y - toHalfH : to.ObstacleBox.MinY);
            }
            else
            {
                double fromHalfW = GetSymbolTerminalHalfSpan(from.Symbol) * from.Scale;
                double toHalfW = GetSymbolTerminalHalfSpan(to.Symbol) * to.Scale;
                startPort = dx >= 0
                    ? new XY(fromHalfW > 0 ? from.Center.X + fromHalfW : from.ObstacleBox.MaxX, from.Center.Y)
                    : new XY(fromHalfW > 0 ? from.Center.X - fromHalfW : from.ObstacleBox.MinX, from.Center.Y);
                endPort = dx >= 0
                    ? new XY(toHalfW > 0 ? to.Center.X - toHalfW : to.ObstacleBox.MinX, to.Center.Y)
                    : new XY(toHalfW > 0 ? to.Center.X + toHalfW : to.ObstacleBox.MaxX, to.Center.Y);
            }
        }

        private static bool IsVerticalTerminalSymbol(string sym)
        {
            string s = (sym ?? "").ToUpperInvariant();
            return s.Contains("EOM_") || s.Contains("BREAKER") || s.Contains("TRANSFORMER") ||
                   s.Contains("MOTOR") || s.Contains("PANEL") || s.Contains("LUMINAIRE") ||
                   s.Contains("GROUND") || s.Contains("DISCONNECTOR") || (s.Contains("FUSE") && !s.Contains("DIFFUSER")) ||
                   s.Contains("RELAY") || s.Contains("SURGE") || s.Contains("AMMETER") || s.Contains("VOLTMETER");
        }

        private static double GetSymbolTerminalHalfSpan(string sym)
        {
            string s = (sym ?? "").ToUpperInvariant();
            if (s.Contains("CURRENT_TRANSFORMER") || s.Contains("AMMETER") || s.Contains("VOLTMETER") || s.Contains("RELAY") || (s.Contains("FUSE") && !s.Contains("DIFFUSER")) || s.Contains("SURGE") || s.Contains("УЗИП")) return 5.0;
            if (s.Contains("TRANSFORMER")) return 7.5;
            if (s.Contains("BREAKER") || s.Contains("QF") || s.Contains("RCD") || s.Contains("УЗО") || s.Contains("DISCONNECTOR") || s.Contains("QS") || s.Contains("АВДТ")) return 6.0;
            if (s.Contains("METER") || s.Contains("WH")) return 5.0;
            if (s.Contains("CONTACTOR") || s.Contains("KM")) return 6.0;
            if (s.Contains("MOTOR") || s.Contains("PUMP") || s.Contains("FAN")) return 4.5;
            if (s.Contains("PANEL")) return 3.5;
            if (s.Contains("LUMINAIRE") || s.Contains("SOCKET") || s.Contains("SWITCH")) return 3.2;
            if (s.Contains("VALVE") || s.Contains("FILTER")) return 3.5;
            return 0.0;
        }

        private static List<XY> RouteOrthogonal(
            XY start, XY end, SchematicNode fromNode, SchematicNode toNode,
            List<SchematicNode> allNodes, double gridStep)
        {
            var obstacles = allNodes
                .Where(n => n != fromNode && n != toNode)
                .Select(n => n.ObstacleBox.Inflate(gridStep * 0.6))
                .ToList();

            bool SegmentClear(XY a, XY b)
            {
                var segBox = new Box2D(Math.Min(a.X, b.X), Math.Min(a.Y, b.Y), Math.Max(a.X, b.X), Math.Max(a.Y, b.Y));
                return !obstacles.Any(obs => obs.Intersects(segBox));
            }

            // 1. Direct straight horizontal or vertical line
            if ((Math.Abs(start.X - end.X) < 0.05 || Math.Abs(start.Y - end.Y) < 0.05) && SegmentClear(start, end))
            {
                return new List<XY> { start, end };
            }

            // 2. Clean Z-bend via midpoint Y or midpoint X
            double midY = (start.Y + end.Y) * 0.5;
            var z1a = new XY(start.X, midY);
            var z1b = new XY(end.X, midY);
            if (SegmentClear(start, z1a) && SegmentClear(z1a, z1b) && SegmentClear(z1b, end))
                return SimplifyCollinear(new List<XY> { start, z1a, z1b, end });

            double midX = (start.X + end.X) * 0.5;
            var z2a = new XY(midX, start.Y);
            var z2b = new XY(midX, end.Y);
            if (SegmentClear(start, z2a) && SegmentClear(z2a, z2b) && SegmentClear(z2b, end))
                return SimplifyCollinear(new List<XY> { start, z2a, z2b, end });

            // 3. Bounded grid A* Manhattan search around obstacles
            double step = Math.Max(2.0, gridStep);
            var worldBounds = new Box2D(
                Math.Min(start.X, end.X) - step * 8,
                Math.Min(start.Y, end.Y) - step * 8,
                Math.Max(start.X, end.X) + step * 8,
                Math.Max(start.Y, end.Y) + step * 8);

            (int gx, int gy) ToGrid(XY p) =>
                ((int)Math.Round((p.X - start.X) / step), (int)Math.Round((p.Y - start.Y) / step));
            XY FromGrid(int gx, int gy) =>
                new XY(start.X + gx * step, start.Y + gy * step);

            var gGoal = ToGrid(end);
            var open = new List<(int gx, int gy, double g, double f, int dir)>();
            var cameFrom = new Dictionary<(int, int), (int, int)>();
            var gScore = new Dictionary<(int, int), double>();

            open.Add((0, 0, 0, Math.Abs(gGoal.gx) + Math.Abs(gGoal.gy), -1));
            gScore[(0, 0)] = 0;

            int[] dx = { 1, -1, 0, 0 };
            int[] dy = { 0, 0, 1, -1 };
            int iter = 0;

            while (open.Count > 0 && iter++ < 1800)
            {
                int bestIdx = 0;
                for (int i = 1; i < open.Count; i++)
                    if (open[i].f < open[bestIdx].f) bestIdx = i;

                var cur = open[bestIdx];
                open.RemoveAt(bestIdx);

                if (cur.gx == gGoal.gx && cur.gy == gGoal.gy)
                {
                    var rev = new List<XY> { end };
                    var node = (cur.gx, cur.gy);
                    while (cameFrom.TryGetValue(node, out var prev))
                    {
                        node = prev;
                        if (node != (0, 0))
                            rev.Add(FromGrid(node.Item1, node.Item2));
                    }
                    rev.Add(start);
                    rev.Reverse();
                    // Snap last corner orthogonally onto exact end port
                    if (rev.Count >= 2)
                    {
                        var pre = rev[rev.Count - 2];
                        if (Math.Abs(pre.X - end.X) > 0.1 && Math.Abs(pre.Y - end.Y) > 0.1)
                            rev.Insert(rev.Count - 1, new XY(end.X, pre.Y));
                    }
                    return SimplifyCollinear(rev);
                }

                for (int d = 0; d < 4; d++)
                {
                    int nx = cur.gx + dx[d];
                    int ny = cur.gy + dy[d];
                    var wPt = FromGrid(nx, ny);
                    if (!worldBounds.Contains(wPt.X, wPt.Y)) continue;
                    if ((nx != gGoal.gx || ny != gGoal.gy) && obstacles.Any(o => o.Contains(wPt.X, wPt.Y)))
                        continue;

                    double turnPenalty = (cur.dir >= 0 && cur.dir != d) ? 0.35 : 0.0;
                    double tentativeG = cur.g + 1.0 + turnPenalty;
                    if (!gScore.TryGetValue((nx, ny), out double prevG) || tentativeG < prevG)
                    {
                        gScore[(nx, ny)] = tentativeG;
                        cameFrom[(nx, ny)] = (cur.gx, cur.gy);
                        double h = Math.Abs(gGoal.gx - nx) + Math.Abs(gGoal.gy - ny);
                        open.Add((nx, ny, tentativeG, tentativeG + h, d));
                    }
                }
            }

            // Fallback L-bend
            return SimplifyCollinear(new List<XY> { start, new XY(start.X, end.Y), end });
        }

        private static List<XY> SimplifyCollinear(List<XY> pts)
        {
            if (pts.Count <= 2) return pts;
            var outPts = new List<XY> { pts[0] };
            for (int i = 1; i < pts.Count - 1; i++)
            {
                var prev = outPts[outPts.Count - 1];
                var cur = pts[i];
                var next = pts[i + 1];
                if (GeometryMath2D.Distance(prev, cur) < 0.05) continue;
                bool sameX = Math.Abs(prev.X - cur.X) < 0.05 && Math.Abs(cur.X - next.X) < 0.05;
                bool sameY = Math.Abs(prev.Y - cur.Y) < 0.05 && Math.Abs(cur.Y - next.Y) < 0.05;
                if (!sameX && !sameY)
                    outPts.Add(cur);
            }
            outPts.Add(pts[pts.Count - 1]);
            return outPts;
        }
    }
}
