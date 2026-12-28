using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Port-based parametric engineering schematic generator (ЭОМ, ОВиК/ВК/P&amp;ID, пневмо/гидро,
    /// пользовательские блоки из template_dwg_path) с автокомпоновкой (bus_tree / top_down / left_right),
    /// ортогональным трассировщиком (Hanan-grid Manhattan A*), дуговыми мостиками пересечений,
    /// узловыми точками, выносками маркировки и автотаблицей оборудования.
    /// Совместим с net48 и net8.0.
    /// </summary>
    internal static class PortSchematicEngine
    {
        private sealed class PortInfo
        {
            public string Name;
            public XY LocalPos;
            public XY Normal; // unit outward direction
        }

        private sealed class PlacedNode
        {
            public string Id;
            public string Symbol;
            public string Tag;
            public string Label;
            public int Level;
            public int? Col;
            public int? Row;
            public bool HasManualPos;
            public XY Center;
            public double HalfW;
            public double HalfH;
            public int BusTaps;
            public bool IsCustomTemplateBlock;
            public string CustomBlockName;
            public Dictionary<string, PortInfo> Ports = new Dictionary<string, PortInfo>(StringComparer.OrdinalIgnoreCase);
            public Box2D SymbolBox;

            public XY GetPortWorld(string portName, out XY normal)
            {
                if (!string.IsNullOrWhiteSpace(portName) && Ports.TryGetValue(portName.Trim(), out var pi))
                {
                    normal = pi.Normal;
                    return new XY(Center.X + pi.LocalPos.X, Center.Y + pi.LocalPos.Y);
                }
                if (Ports.TryGetValue("out", out var pOut))
                {
                    normal = pOut.Normal;
                    return new XY(Center.X + pOut.LocalPos.X, Center.Y + pOut.LocalPos.Y);
                }
                if (Ports.TryGetValue("in", out var pIn))
                {
                    normal = pIn.Normal;
                    return new XY(Center.X + pIn.LocalPos.X, Center.Y + pIn.LocalPos.Y);
                }
                normal = new XY(0, -1);
                return Center;
            }
        }

        private sealed class ConnSpec
        {
            public string FromNodeId;
            public string FromPort;
            public string ToNodeId;
            public string ToPort;
            public string Label;
            public string NetId;
            public List<XY> Points = new List<XY>();
        }

        private sealed class Seg2D
        {
            public int ConnIdx;
            public XY A;
            public XY B;
            public bool IsHoriz => Math.Abs(A.Y - B.Y) < 1e-5;
            public bool IsVert => Math.Abs(A.X - B.X) < 1e-5;
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            DrawingStandardProfile profile = null,
            double modelScale = 1.0,
            IList<JObject> outDeferredPaperTables = null,
            FileBoundaryGuard boundaryGuard = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            profile = profile ?? DrawingStandardProfile.ResolveFromToken("RU_GOST");
            double scale = Math.Max(0.25, GostStandards.ParseScaleDenominator(spec["scale"], modelScale > 0.1 ? modelScale : 1.0));
            string discipline = (spec.Value<string>("discipline") ?? "electrical").Trim().ToLowerInvariant();
            string layoutMode = (spec.Value<string>("layout_mode") ?? (discipline == "electrical" ? "bus_tree" : "left_right")).Trim().ToLowerInvariant();
            string crossingStyle = (spec.Value<string>("crossing_style") ?? "bridge").Trim().ToLowerInvariant();
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);

            bool isRussian = profile.StandardFamily.Equals("RU_GOST", StringComparison.OrdinalIgnoreCase);

            // Import optional custom UGO template library
            var customBlockTemplates = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            string tplPath = (spec.Value<string>("template_dwg_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(tplPath))
            {
                if (boundaryGuard != null && !boundaryGuard.IsReadAllowed(tplPath, "", out string bErr))
                    throw new UnauthorizedAccessException(bErr);
                if (File.Exists(tplPath))
                {
                    var beforeNames = new HashSet<string>(doc.BlockRecords.Select(b => b.Name), StringComparer.OrdinalIgnoreCase);
                    BlockLibraryImporter.ImportBlocksFromLibrary(doc, tplPath);
                    foreach (var br in doc.BlockRecords)
                    {
                        if (!beforeNames.Contains(br.Name) && !br.Name.StartsWith("*"))
                            customBlockTemplates.Add(br.Name);
                    }
                }
            }

            // Layers
            string lyrEquipName = spec.Value<string>("equip_layer") ?? (discipline == "electrical" ? "ЭОМ_Оборудование" : "ТХ_Оборудование");
            string lyrLineName = spec.Value<string>("line_layer") ?? (discipline == "electrical" ? "ЭОМ_Сети" : "ТХ_Трубопроводы");
            var lyrEquip = GostStandards.EnsureLayer(doc, lyrEquipName, 5, 0.35);
            var lyrLines = GostStandards.EnsureLayer(doc, lyrLineName, 1, 0.35);
            var lyrBus = GostStandards.EnsureLayer(doc, "ЭОМ_Шины", 3, 0.70);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // 1. Parse nodes & connections
            var rawNodes = (spec["nodes"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();
            var rawConns = (spec["connections"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();
            if (rawNodes.Count == 0) return created;

            var nodes = new List<PlacedNode>();
            var nodeById = new Dictionary<string, PlacedNode>(StringComparer.OrdinalIgnoreCase);
            int customBlocksUsed = 0;

            for (int i = 0; i < rawNodes.Count; i++)
            {
                var jo = rawNodes[i];
                string id = (jo.Value<string>("id") ?? $"N{i + 1}").Trim();
                string sym = (jo.Value<string>("symbol") ?? jo.Value<string>("type") ?? "load").Trim();
                string tag = (jo.Value<string>("tag") ?? id).Trim();
                string lbl = (jo.Value<string>("label") ?? "").Trim();

                var pn = new PlacedNode
                {
                    Id = id,
                    Symbol = sym,
                    Tag = tag,
                    Label = lbl,
                    Level = jo.Value<int?>("level") ?? -1,
                    Col = jo.Value<int?>("col"),
                    Row = jo.Value<int?>("row"),
                    BusTaps = Math.Max(1, jo.Value<int?>("taps") ?? 1)
                };

                if (jo["pos"] != null || (jo["x"] != null && jo["y"] != null))
                {
                    pn.HasManualPos = true;
                    pn.Center = jo["pos"] != null
                        ? PrimitiveBuilder.ParseXY(jo["pos"])
                        : new XY(PrimitiveBuilder.ToDouble(jo["x"]), PrimitiveBuilder.ToDouble(jo["y"]));
                }

                // Check if symbol matches an imported/existing custom block
                if (!IsBuiltInSymbol(sym) && doc.BlockRecords.TryGetValue(sym, out var existingBlk))
                {
                    pn.IsCustomTemplateBlock = true;
                    pn.CustomBlockName = existingBlk.Name;
                    customBlocksUsed++;
                    DefineCustomBlockPorts(existingBlk, pn, scale);
                }
                else
                {
                    DefineBuiltInGeometryAndPorts(pn, scale, discipline, layoutMode);
                }

                nodes.Add(pn);
                if (!nodeById.ContainsKey(id)) nodeById[id] = pn;
            }

            var conns = new List<ConnSpec>();
            for (int i = 0; i < rawConns.Count; i++)
            {
                var co = rawConns[i];
                ParseEndpoint(co.Value<string>("from"), co.Value<string>("from_port"), out string fn, out string fp);
                ParseEndpoint(co.Value<string>("to"), co.Value<string>("to_port"), out string tn, out string tp);
                if (string.IsNullOrEmpty(fn) || string.IsNullOrEmpty(tn)) continue;
                if (!nodeById.ContainsKey(fn) || !nodeById.ContainsKey(tn)) continue;
                conns.Add(new ConnSpec
                {
                    FromNodeId = fn,
                    FromPort = string.IsNullOrEmpty(fp) ? "out" : fp,
                    ToNodeId = tn,
                    ToPort = string.IsNullOrEmpty(tp) ? "in" : tp,
                    Label = (co.Value<string>("label") ?? "").Trim(),
                    NetId = (co.Value<string>("net") ?? fn + "." + fp).Trim()
                });
            }

            // Update dynamic busbar tap counts from actual outgoing connections if higher than specified
            foreach (var n in nodes)
            {
                if (NormalizeSymbol(n.Symbol) == "busbar")
                {
                    int maxTap = n.BusTaps;
                    foreach (var c in conns)
                    {
                        if (string.Equals(c.FromNodeId, n.Id, StringComparison.OrdinalIgnoreCase) &&
                            c.FromPort.StartsWith("tap_", StringComparison.OrdinalIgnoreCase) &&
                            int.TryParse(c.FromPort.Substring(4), out int tIdx))
                        {
                            if (tIdx > maxTap) maxTap = tIdx;
                        }
                    }
                    n.BusTaps = Math.Max(1, maxTap);
                }
            }

            // 2. Auto-layout nodes (preserving any manually positioned nodes)
            double colStep = PrimitiveBuilder.ToDouble(spec["col_spacing"], layoutMode == "bus_tree" ? 32.0 * scale : 38.0 * scale);
            double rowStep = PrimitiveBuilder.ToDouble(spec["row_spacing"], layoutMode == "bus_tree" ? 30.0 * scale : 32.0 * scale);

            ComputeAutoLayout(nodes, nodeById, conns, layoutMode, origin, scale, colStep, rowStep);

            // Finalize busbar widths and port coordinates now that child positions are known
            FinalizeBusbarGeometry(nodes, nodeById, conns, scale, colStep);

            // Compute final symbol bounding boxes
            foreach (var n in nodes)
            {
                n.SymbolBox = new Box2D(
                    n.Center.X - n.HalfW, n.Center.Y - n.HalfH,
                    n.Center.X + n.HalfW, n.Center.Y + n.HalfH);
            }

            // 3. Emit UGO symbol blocks/geometry into ModelSpace
            var occupiedTextAndSymbolBoxes = new List<Box2D>();
            var obstacleBoxesByNode = new Dictionary<string, Box2D>(StringComparer.OrdinalIgnoreCase);

            foreach (var n in nodes)
            {
                if (n.IsCustomTemplateBlock && doc.BlockRecords.TryGetValue(n.CustomBlockName, out var cBlk))
                {
                    var ins = new Insert(cBlk)
                    {
                        InsertPoint = new XYZ(n.Center.X, n.Center.Y, 0),
                        XScale = 1.0,
                        YScale = 1.0,
                        ZScale = 1.0,
                        Layer = lyrEquip
                    };
                    Emit(ins);
                }
                else
                {
                    EmitBuiltInSymbol(doc, targetBlock, created, n, scale, lyrEquip, lyrBus, lyrText, textStyle);
                }

                double pad = 1.4 * scale;
                var obs = new Box2D(
                    n.SymbolBox.MinX - pad, n.SymbolBox.MinY - pad,
                    n.SymbolBox.MaxX + pad, n.SymbolBox.MaxY + pad);
                obstacleBoxesByNode[n.Id] = obs;
                occupiedTextAndSymbolBoxes.Add(obs);
            }

            // 4. Route all port-to-port connections via Hanan-grid obstacle-aware Manhattan A*
            double stubLen = 3.2 * scale;
            var allSegments = new List<Seg2D>();
            int routedCount = 0;

            for (int ci = 0; ci < conns.Count; ci++)
            {
                var c = conns[ci];
                var nFrom = nodeById[c.FromNodeId];
                var nTo = nodeById[c.ToNodeId];
                XY pStart = nFrom.GetPortWorld(c.FromPort, out XY normStart);
                XY pEnd = nTo.GetPortWorld(c.ToPort, out XY normEnd);

                // Exclude only the two endpoint symbol boxes from immediate port stub exit,
                // while keeping ALL symbol boxes protected for interior routing!
                var interiorObstacles = new List<Box2D>();
                foreach (var n in nodes)
                {
                    if (string.Equals(n.Id, nFrom.Id, StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(n.Id, nTo.Id, StringComparison.OrdinalIgnoreCase))
                        continue;
                    interiorObstacles.Add(obstacleBoxesByNode[n.Id]);
                }

                var poly = RouteOrthogonal(pStart, normStart, pEnd, normEnd, stubLen, scale, interiorObstacles, allSegments);
                c.Points = SimplifyOrthogonal(poly);
                if (c.Points.Count >= 2)
                {
                    routedCount++;
                    for (int k = 0; k + 1 < c.Points.Count; k++)
                    {
                        if (Dist(c.Points[k], c.Points[k + 1]) > 1e-4)
                            allSegments.Add(new Seg2D { ConnIdx = ci, A = c.Points[k], B = c.Points[k + 1] });
                    }
                }
            }

            // 5. Detect crossings (emit bridge arcs or gaps) and T-junctions (emit solder dots)
            int bridgeArcsCreated = 0;
            int junctionDotsCreated = 0;
            double bridgeR = 1.6 * scale;
            var horizCuts = new Dictionary<int, List<double>>(); // seg index -> sorted X bridge centers

            for (int i = 0; i < allSegments.Count; i++)
            {
                var sh = allSegments[i];
                if (!sh.IsHoriz) continue;
                double hx1 = Math.Min(sh.A.X, sh.B.X), hx2 = Math.Max(sh.A.X, sh.B.X);
                double hy = sh.A.Y;

                for (int j = 0; j < allSegments.Count; j++)
                {
                    if (i == j) continue;
                    var sv = allSegments[j];
                    if (!sv.IsVert) continue;
                    if (sh.ConnIdx == sv.ConnIdx) continue;

                    double vy1 = Math.Min(sv.A.Y, sv.B.Y), vy2 = Math.Max(sv.A.Y, sv.B.Y);
                    double vx = sv.A.X;

                    // Strict interior crossing (away from endpoints by bridgeR * 1.3)
                    if (vx > hx1 + bridgeR * 1.4 && vx < hx2 - bridgeR * 1.4 &&
                        hy > vy1 + bridgeR * 1.4 && hy < vy2 - bridgeR * 1.4)
                    {
                        bool sameNet = string.Equals(conns[sh.ConnIdx].NetId, conns[sv.ConnIdx].NetId, StringComparison.OrdinalIgnoreCase);
                        if (!sameNet)
                        {
                            if (!horizCuts.TryGetValue(i, out var cuts))
                            {
                                cuts = new List<double>();
                                horizCuts[i] = cuts;
                            }
                            if (!cuts.Any(cx => Math.Abs(cx - vx) < bridgeR * 2.2))
                                cuts.Add(vx);
                        }
                    }
                }
            }

            // Emit wire segments (splitting horizontal segments at crossing bridges)
            var finalWireSegs = new List<(XY a, XY b)>();
            for (int i = 0; i < allSegments.Count; i++)
            {
                var seg = allSegments[i];
                if (seg.IsHoriz && horizCuts.TryGetValue(i, out var cuts) && cuts.Count > 0)
                {
                    cuts.Sort();
                    double x0 = Math.Min(seg.A.X, seg.B.X);
                    double x1 = Math.Max(seg.A.X, seg.B.X);
                    double y = seg.A.Y;
                    double curX = x0;
                    foreach (double cx in cuts)
                    {
                        double leftX = cx - bridgeR;
                        double rightX = cx + bridgeR;
                        if (leftX > curX + 1e-3)
                        {
                            Emit(new Line(new XYZ(curX, y, 0), new XYZ(leftX, y, 0)) { Layer = lyrLines });
                            finalWireSegs.Add((new XY(curX, y), new XY(leftX, y)));
                        }
                        if (crossingStyle != "gap")
                        {
                            Emit(new Arc
                            {
                                Center = new XYZ(cx, y, 0),
                                Radius = bridgeR,
                                StartAngle = 0.0,
                                EndAngle = Math.PI,
                                Layer = lyrLines
                            });
                            bridgeArcsCreated++;
                        }
                        curX = rightX;
                    }
                    if (x1 > curX + 1e-3)
                    {
                        Emit(new Line(new XYZ(curX, y, 0), new XYZ(x1, y, 0)) { Layer = lyrLines });
                        finalWireSegs.Add((new XY(curX, y), new XY(x1, y)));
                    }
                }
                else
                {
                    Emit(new Line(new XYZ(seg.A.X, seg.A.Y, 0), new XYZ(seg.B.X, seg.B.Y, 0)) { Layer = lyrLines });
                    finalWireSegs.Add((seg.A, seg.B));
                }
            }

            // Detect junction dots (shared endpoints with degree >= 3 or T-junctions on bus/lines)
            var ptDegree = new Dictionary<string, (XY pt, int deg)>();
            string PtKey(XY p) => $"{Math.Round(p.X, 1).ToString(CultureInfo.InvariantCulture)}|{Math.Round(p.Y, 1).ToString(CultureInfo.InvariantCulture)}";
            void AddPt(XY p)
            {
                string k = PtKey(p);
                if (ptDegree.TryGetValue(k, out var cur)) ptDegree[k] = (cur.pt, cur.deg + 1);
                else ptDegree[k] = (p, 1);
            }
            foreach (var c in conns)
            {
                if (c.Points.Count < 2) continue;
                AddPt(c.Points[0]);
                AddPt(c.Points[c.Points.Count - 1]);
            }
            var emittedDots = new HashSet<string>();
            foreach (var kv in ptDegree)
            {
                if (kv.Value.deg >= 2)
                {
                    // Place dot when 2+ connections branch from the exact same port or T-junction
                    bool isBranchNode = kv.Value.deg >= 3;
                    if (!isBranchNode)
                    {
                        // Also place crisp tap dot on busbars
                        foreach (var n in nodes)
                        {
                            if (NormalizeSymbol(n.Symbol) == "busbar" && Math.Abs(kv.Value.pt.Y - (n.Center.Y - n.HalfH)) < 0.5 * scale)
                                isBranchNode = true;
                        }
                    }
                    if (isBranchNode && emittedDots.Add(kv.Key))
                    {
                        EmitJunctionDot(Emit, kv.Value.pt, 0.7 * scale, lyrLines);
                        junctionDotsCreated++;
                    }
                }
            }
            // Also place crisp tap dots at every busbar outgoing tap connection
            foreach (var c in conns)
            {
                if (c.Points.Count < 2) continue;
                if (nodeById.TryGetValue(c.FromNodeId, out var nf) && NormalizeSymbol(nf.Symbol) == "busbar")
                {
                    string dk = PtKey(c.Points[0]);
                    if (emittedDots.Add(dk))
                    {
                        EmitJunctionDot(Emit, c.Points[0], 0.75 * scale, lyrBus);
                        junctionDotsCreated++;
                    }
                }
            }

            // 6. Verify wire-through-symbol intersections (for quality guarantee)
            int wireSymbolIntersections = 0;
            foreach (var c in conns)
            {
                if (c.Points.Count < 2) continue;
                for (int k = 0; k + 1 < c.Points.Count; k++)
                {
                    XY a = c.Points[k], b = c.Points[k + 1];
                    foreach (var n in nodes)
                    {
                        if (string.Equals(n.Id, c.FromNodeId, StringComparison.OrdinalIgnoreCase) ||
                            string.Equals(n.Id, c.ToNodeId, StringComparison.OrdinalIgnoreCase))
                            continue;
                        // Shrink symbol box slightly (inner body) to check genuine penetration
                        var body = new Box2D(
                            n.SymbolBox.MinX + 0.2 * scale, n.SymbolBox.MinY + 0.2 * scale,
                            n.SymbolBox.MaxX - 0.2 * scale, n.SymbolBox.MaxY - 0.2 * scale);
                        if (SegmentIntersectsBox(a, b, body))
                            wireSymbolIntersections++;
                    }
                }
            }

            // 7. Emit non-overlapping node tags, node labels, connection callouts, and schematic title
            double tagH = 2.6 * scale;
            double lblH = 2.2 * scale;
            var placedTextBoxes = new List<Box2D>();

            // Reserve all wire segment thin boxes so labels never cross wires either!
            var wireAvoidBoxes = new List<Box2D>();
            foreach (var seg in finalWireSegs)
            {
                double m = 0.6 * scale;
                wireAvoidBoxes.Add(new Box2D(
                    Math.Min(seg.a.X, seg.b.X) - m, Math.Min(seg.a.Y, seg.b.Y) - m,
                    Math.Max(seg.a.X, seg.b.X) + m, Math.Max(seg.a.Y, seg.b.Y) + m));
            }

            bool IsBoxFree(Box2D cand)
            {
                foreach (var b in placedTextBoxes) if (BoxesOverlap(cand, b)) return false;
                foreach (var b in occupiedTextAndSymbolBoxes) if (BoxesOverlap(cand, b)) return false;
                foreach (var b in wireAvoidBoxes) if (BoxesOverlap(cand, b)) return false;
                return true;
            }

            void EmitCleanText(string txt, double h, List<XY> candidates, AttachmentPointType align = AttachmentPointType.MiddleLeft)
            {
                if (string.IsNullOrWhiteSpace(txt)) return;
                string[] lines = txt.Split('\n');
                double lineStep = h * 1.45;
                double blockH = h + (lines.Length - 1) * lineStep;
                double wEst = Math.Max(h * 1.2, lines.Max(l => l.Length) * h * 0.68);
                XY bestPt = candidates[0];
                Box2D bestBox = MakeTextAabb(bestPt, wEst, blockH, align);
                bool foundFree = false;

                foreach (var cand in candidates)
                {
                    var box = MakeTextAabb(cand, wEst, blockH, align);
                    if (IsBoxFree(box))
                    {
                        bestPt = cand;
                        bestBox = box;
                        foundFree = true;
                        break;
                    }
                }
                // Search small spiral offsets around the first candidate: clear of wires first, then clear of texts & symbols only
                for (int pass = 0; pass < 2 && !foundFree; pass++)
                {
                    double stepY = h * 1.45;
                    for (int ring = 1; ring <= 8 && !foundFree; ring++)
                    {
                        XY[] dirs =
                        {
                            new XY(0, -ring * stepY),
                            new XY(0, ring * stepY),
                            new XY(ring * h * 2.0, 0),
                            new XY(-ring * h * 2.0, 0)
                        };
                        foreach (var d in dirs)
                        {
                            var pt = new XY(candidates[0].X + d.X, candidates[0].Y + d.Y);
                            var box = MakeTextAabb(pt, wEst, blockH, align);
                            bool textOrSym = placedTextBoxes.Any(b => BoxesOverlap(box, b)) ||
                                             occupiedTextAndSymbolBoxes.Any(b => BoxesOverlap(box, b));
                            if (pass == 0 ? IsBoxFree(box) : !textOrSym)
                            {
                                bestPt = pt;
                                bestBox = box;
                                foundFree = true;
                                break;
                            }
                        }
                    }
                }

                placedTextBoxes.Add(bestBox);
                for (int li = 0; li < lines.Length; li++)
                {
                    double y = bestPt.Y + ((lines.Length - 1) * 0.5 - li) * lineStep;
                    Emit(new TextEntity
                    {
                        Value = lines[li],
                        InsertPoint = new XYZ(bestPt.X, y, 0),
                        AlignmentPoint = new XYZ(bestPt.X, y, 0),
                        Height = h,
                        WidthFactor = 0.80,
                        Style = textStyle,
                        Layer = lyrText,
                        HorizontalAlignment = align == AttachmentPointType.MiddleCenter ? TextHorizontalAlignment.Center
                            : align == AttachmentPointType.MiddleRight ? TextHorizontalAlignment.Right : TextHorizontalAlignment.Left,
                        VerticalAlignment = TextVerticalAlignmentType.Middle
                    });
                }
            }

            foreach (var n in nodes)
            {
                string normSym = NormalizeSymbol(n.Symbol);
                string combined = string.IsNullOrEmpty(n.Label)
                    ? n.Tag
                    : (string.Equals(n.Tag, n.Label, StringComparison.OrdinalIgnoreCase) ? n.Tag : $"{n.Tag} {n.Label}");
                // Keep label compact so it never invades neighbor columns
                if (combined.Length > 24 && layoutMode == "bus_tree" && normSym != "busbar")
                    combined = n.Tag;

                if (normSym == "busbar")
                {
                    var cands = new List<XY>
                    {
                        new XY(n.SymbolBox.MinX, n.SymbolBox.MaxY + tagH * 1.4),
                        new XY(n.Center.X - combined.Length * tagH * 0.68 - 1.2 * scale, n.SymbolBox.MaxY + tagH * 1.4), // left of the incoming line
                        new XY(n.SymbolBox.MaxX + 2.5 * scale, n.Center.Y)
                    };
                    EmitCleanText(combined, tagH, cands, AttachmentPointType.MiddleLeft);
                }
                else if (layoutMode == "bus_tree" || layoutMode == "top_down")
                {
                    // Vertical signal flow: place tag/label cleanly to the right (or below leaf loads)
                    bool isLeafLoad = normSym == "motor" || normSym == "lamp" || normSym == "socket" || normSym == "load";
                    if (isLeafLoad)
                    {
                        var cands = new List<XY>
                        {
                            new XY(n.Center.X, n.SymbolBox.MinY - tagH * 1.25),
                            new XY(n.SymbolBox.MaxX + 2.0 * scale, n.Center.Y)
                        };
                        EmitCleanText(n.Tag, lblH, cands, AttachmentPointType.MiddleCenter);
                        if (!string.IsNullOrEmpty(n.Label))
                        {
                            var subCands = new List<XY>
                            {
                                new XY(n.Center.X, n.SymbolBox.MinY - tagH * 2.65),
                                new XY(n.Center.X, n.SymbolBox.MinY - tagH * 3.8)
                            };
                            EmitCleanText(n.Label, lblH * 0.9, subCands, AttachmentPointType.MiddleCenter);
                        }
                    }
                    else
                    {
                        var cands = new List<XY>
                        {
                            new XY(n.SymbolBox.MaxX + 2.2 * scale, n.Center.Y + lblH * 0.55),
                            new XY(n.SymbolBox.MinX - 2.2 * scale, n.Center.Y + lblH * 0.55)
                        };
                        EmitCleanText(n.Tag, lblH, cands, AttachmentPointType.MiddleLeft);
                        if (!string.IsNullOrEmpty(n.Label))
                        {
                            var subCands = new List<XY>
                            {
                                new XY(n.SymbolBox.MaxX + 2.2 * scale, n.Center.Y - lblH * 0.85),
                                new XY(n.SymbolBox.MaxX + 2.2 * scale, n.Center.Y - lblH * 2.0)
                            };
                            EmitCleanText(n.Label, lblH * 0.88, subCands, AttachmentPointType.MiddleLeft);
                        }
                    }
                }
                else
                {
                    // Horizontal flow (P&ID / HVAC / pneumatic): place tag cleanly below or above symbol
                    bool isTopInstrument = normSym == "sensor" || normSym == "pi" || normSym == "ti" || normSym == "fi" || normSym == "pdt";
                    var cands = isTopInstrument
                        ? new List<XY>
                        {
                            new XY(n.Center.X, n.SymbolBox.MaxY + lblH * 1.3),
                            new XY(n.SymbolBox.MaxX + 2.2 * scale, n.Center.Y)
                        }
                        : new List<XY>
                        {
                            new XY(n.Center.X, n.SymbolBox.MinY - lblH * 1.35),
                            new XY(n.Center.X, n.SymbolBox.MaxY + lblH * 1.35)
                        };
                    EmitCleanText(n.Tag, lblH, cands, AttachmentPointType.MiddleCenter);
                    if (!string.IsNullOrEmpty(n.Label))
                    {
                        var subCands = isTopInstrument
                            ? new List<XY> { new XY(n.Center.X, n.SymbolBox.MaxY + lblH * 2.75) }
                            : new List<XY> { new XY(n.Center.X, n.SymbolBox.MinY - lblH * 2.75) };
                        EmitCleanText(n.Label, lblH * 0.85, subCands, AttachmentPointType.MiddleCenter);
                    }
                }
            }

            // Connection wire/pipe labels placed off the longest clear straight leg
            int labelsPlaced = 0;
            foreach (var c in conns)
            {
                if (string.IsNullOrWhiteSpace(c.Label) || c.Points.Count < 2) continue;
                int bestSeg = 0;
                double bestLen = -1.0;
                for (int k = 0; k + 1 < c.Points.Count; k++)
                {
                    double len = Dist(c.Points[k], c.Points[k + 1]);
                    if (len > bestLen) { bestLen = len; bestSeg = k; }
                }
                XY a = c.Points[bestSeg], b = c.Points[bestSeg + 1];
                bool horiz = Math.Abs(a.Y - b.Y) < 1e-4;
                double ch = 1.9 * scale;

                // The whole label, wrapped at spaces: beside a vertical wire in short lines, above a horizontal one as long as the wire
                int maxChars = horiz ? Math.Max(12, (int)(bestLen / (ch * 0.68))) : 12;
                var wrapped = new List<string>();
                foreach (string word in c.Label.Split(new[] { ' ', '\n' }, StringSplitOptions.RemoveEmptyEntries))
                {
                    int last = wrapped.Count - 1;
                    if (last >= 0 && wrapped[last].Length + 1 + word.Length <= maxChars) wrapped[last] += " " + word;
                    else wrapped.Add(word);
                }
                double halfW = wrapped.Max(l => l.Length) * ch * 0.34;
                double offY = 0.65 * ch * (1.0 + (wrapped.Count - 1) * 1.45) + 0.8 * scale;
                var cands = new List<XY>();
                foreach (double f in new[] { 0.5, 0.35, 0.65, 0.2, 0.8 })
                {
                    double x = a.X + f * (b.X - a.X), y = a.Y + f * (b.Y - a.Y);
                    double dx = horiz ? 0.0 : halfW + 1.0 * scale, dy = horiz ? offY : 0.0;
                    cands.Add(new XY(x + dx, y + dy));
                    cands.Add(new XY(x - dx, y - dy));
                }
                EmitCleanText(string.Join("\n", wrapped), ch, cands, AttachmentPointType.MiddleCenter);
                labelsPlaced++;
            }

            // Schematic overall title centered above full bounds
            var allBounds = Box2D.Empty;
            foreach (var n in nodes) allBounds.Include(n.SymbolBox);
            foreach (var b in placedTextBoxes) allBounds.Include(b);
            string title = (spec.Value<string>("title") ?? "").Trim();
            if (!string.IsNullOrEmpty(title) && allBounds.IsValid)
            {
                double th = 4.0 * scale;
                var titlePos = new XY(0.5 * (allBounds.MinX + allBounds.MaxX), allBounds.MaxY + th * 2.2);
                var te = new TextEntity
                {
                    Value = title,
                    InsertPoint = new XYZ(titlePos.X, titlePos.Y, 0),
                    AlignmentPoint = new XYZ(titlePos.X, titlePos.Y, 0),
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Height = th,
                    WidthFactor = 0.85,
                    Style = textStyle,
                    Layer = lyrText
                };
                Emit(te);
            }

            // 8. Auto Equipment / Cable Schedule Table
            bool buildTable = spec.Value<bool?>("build_equipment_table") ?? true;
            if (buildTable)
            {
                JObject tblSpec = spec["equipment_table"] as JObject;
                if (tblSpec == null)
                {
                    var rows = new JArray();
                    int posIdx = 1;
                    foreach (var n in nodes)
                    {
                        rows.Add(new JArray(
                            posIdx.ToString(CultureInfo.InvariantCulture),
                            n.Tag,
                            n.Symbol,
                            string.IsNullOrEmpty(n.Label) ? "-" : n.Label));
                        posIdx++;
                    }
                    tblSpec = new JObject
                    {
                        ["title"] = isRussian ? "Перечень элементов схемы" : "Schematic Equipment Schedule",
                        ["dock"] = "top_right",
                        ["headers"] = isRussian
                            ? new JArray("Поз.", "Обозн.", "УГО", "Характеристика")
                            : new JArray("Pos.", "Tag", "Symbol", "Specification"),
                        ["col_widths"] = new JArray(12, 24, 30, 48),
                        ["rows"] = rows
                    };
                }
                else
                {
                    tblSpec = (JObject)tblSpec.DeepClone();
                    if (tblSpec["dock"] == null) tblSpec["dock"] = "top_right";
                }

                if (outDeferredPaperTables != null)
                {
                    outDeferredPaperTables.Add(tblSpec);
                }
                else if (allBounds.IsValid)
                {
                    tblSpec["origin"] = new JArray(allBounds.MinX, allBounds.MinY - 12.0 * scale);
                    var tbl = GostTableGenerator.BuildTable(doc, tblSpec, scale);
                    if (tbl != null) Emit(tbl);
                }
            }

            // Attach structured summary for caller / quality tests
            spec["_last_summary"] = new JObject
            {
                ["discipline"] = discipline,
                ["layout_mode"] = layoutMode,
                ["nodes_placed"] = nodes.Count,
                ["connections_routed"] = routedCount,
                ["bridge_arcs_created"] = bridgeArcsCreated,
                ["junction_dots_created"] = junctionDotsCreated,
                ["wire_labels_placed"] = labelsPlaced,
                ["wire_symbol_intersections"] = wireSymbolIntersections,
                ["custom_template_blocks_used"] = customBlocksUsed
            };

            return created;
        }

        // =====================================================================
        // SYMBOL CATALOG & NAMED PORTS
        // =====================================================================

        private static string NormalizeSymbol(string raw)
        {
            string s = (raw ?? "").Trim().ToLowerInvariant();
            switch (s)
            {
                case "incomer": case "tr": case "xfmr": return "transformer";
                case "bus": case "bars": return "busbar";
                case "qf": case "breaker": case "mcb": case "mccb": case "eom_breaker": return "breaker_qf";
                case "qfd": case "rcd": case "rcbo": case "diff_breaker": return "rcd_qfd";
                case "km": case "contactor": return "contactor_km";
                case "kk": case "thermal_relay": case "relay": return "thermal_relay_kk";
                case "fu": case "fuse": return "fuse_fu";
                case "ta": case "ct": case "current_transformer": return "ct_ta";
                case "wh": case "meter": case "energy_meter": return "meter_wh";
                case "m": case "electric_motor": return "motor";
                case "luminaire": case "lighting": case "light": return "lamp";
                case "outlet": case "receptacle": return "socket";
                case "consumer": case "group": return "load";
                case "gate_valve": case "ball_valve": case "valve": return "valve_gate";
                case "reg_valve": case "balancing_valve": return "control_valve";
                case "strainer": return "filter";
                case "hx": return "heat_exchanger";
                case "calorifier": case "coil": return "heater";
                case "air_terminal": return "diffuser";
                case "vessel": return "tank";
                case "kip": case "instrument": return "sensor";
                case "distributor": return "directional_valve";
                case "orifice": return "throttle";
                default: return s;
            }
        }

        private static bool IsBuiltInSymbol(string raw)
        {
            string n = NormalizeSymbol(raw);
            switch (n)
            {
                case "transformer":
                case "busbar":
                case "breaker_qf":
                case "rcd_qfd":
                case "contactor_km":
                case "thermal_relay_kk":
                case "fuse_fu":
                case "ct_ta":
                case "meter_wh":
                case "motor":
                case "lamp":
                case "socket":
                case "load":
                case "pump":
                case "fan":
                case "valve_gate":
                case "control_valve":
                case "check_valve":
                case "filter":
                case "heat_exchanger":
                case "heater":
                case "diffuser":
                case "tank":
                case "sensor":
                case "pi":
                case "ti":
                case "fi":
                case "pdt":
                case "cylinder":
                case "directional_valve":
                case "throttle":
                    return true;
                default:
                    return false;
            }
        }

        private static void DefineBuiltInGeometryAndPorts(PlacedNode pn, double scale, string discipline, string layoutMode)
        {
            string s = NormalizeSymbol(pn.Symbol);
            bool verticalFlow = (layoutMode == "bus_tree" || layoutMode == "top_down" || discipline == "electrical");

            double hw = 5.0 * scale;
            double hh = 5.0 * scale;

            switch (s)
            {
                case "transformer": hw = 5.5 * scale; hh = 8.0 * scale; break;
                case "busbar": hw = Math.Max(20.0 * scale, pn.BusTaps * 14.0 * scale); hh = 1.5 * scale; break;
                case "breaker_qf": case "rcd_qfd": case "contactor_km": hw = 4.2 * scale; hh = 6.5 * scale; break;
                case "thermal_relay_kk": case "fuse_fu": hw = 3.5 * scale; hh = 6.0 * scale; break;
                case "ct_ta": hw = 4.0 * scale; hh = 4.5 * scale; break;
                case "meter_wh": hw = 5.5 * scale; hh = 5.5 * scale; break;
                case "motor": case "lamp": case "socket": case "load": hw = 5.0 * scale; hh = 5.0 * scale; break;
                case "pump": case "fan": hw = 6.0 * scale; hh = 6.0 * scale; break;
                case "valve_gate": case "check_valve": case "throttle": hw = 6.0 * scale; hh = 4.0 * scale; break;
                case "control_valve": hw = 6.0 * scale; hh = 6.5 * scale; break;
                case "filter": hw = 5.5 * scale; hh = 5.5 * scale; break;
                case "heat_exchanger": case "heater": hw = 8.0 * scale; hh = 6.0 * scale; break;
                case "diffuser": hw = 6.5 * scale; hh = 4.5 * scale; break;
                case "tank": hw = 7.5 * scale; hh = 9.0 * scale; break;
                case "sensor": case "pi": case "ti": case "fi": case "pdt": hw = 5.0 * scale; hh = 5.0 * scale; break;
                case "cylinder": hw = 10.0 * scale; hh = 4.5 * scale; break;
                case "directional_valve": hw = 8.0 * scale; hh = 5.0 * scale; break;
            }

            pn.HalfW = hw;
            pn.HalfH = hh;

            // Register standard cardinal ports + semantic in/out/ctrl/pe ports
            pn.Ports["top"] = new PortInfo { Name = "top", LocalPos = new XY(0, hh), Normal = new XY(0, 1) };
            pn.Ports["bottom"] = new PortInfo { Name = "bottom", LocalPos = new XY(0, -hh), Normal = new XY(0, -1) };
            pn.Ports["left"] = new PortInfo { Name = "left", LocalPos = new XY(-hw, 0), Normal = new XY(-1, 0) };
            pn.Ports["right"] = new PortInfo { Name = "right", LocalPos = new XY(hw, 0), Normal = new XY(1, 0) };
            pn.Ports["pe"] = new PortInfo { Name = "pe", LocalPos = new XY(-hw, -hh * 0.5), Normal = new XY(-1, 0) };

            bool isInstrument = s == "sensor" || s == "pi" || s == "ti" || s == "fi" || s == "pdt";
            if (isInstrument)
            {
                pn.Ports["in"] = pn.Ports["bottom"];
                pn.Ports["out"] = pn.Ports["right"];
                pn.Ports["ctrl"] = pn.Ports["right"];
            }
            else if (verticalFlow)
            {
                pn.Ports["in"] = pn.Ports["top"];
                pn.Ports["out"] = pn.Ports["bottom"];
                pn.Ports["ctrl"] = pn.Ports["right"];
            }
            else
            {
                pn.Ports["in"] = pn.Ports["left"];
                pn.Ports["out"] = pn.Ports["right"];
                pn.Ports["ctrl"] = pn.Ports["top"];
            }

            if (s == "busbar")
            {
                RebuildBusbarTapPorts(pn);
            }
        }

        private static void RebuildBusbarTapPorts(PlacedNode pn)
        {
            pn.Ports["in"] = new PortInfo { Name = "in", LocalPos = new XY(0, pn.HalfH), Normal = new XY(0, 1) };
            pn.Ports["top"] = pn.Ports["in"];
            pn.Ports["out"] = new PortInfo { Name = "out", LocalPos = new XY(0, -pn.HalfH), Normal = new XY(0, -1) };
            pn.Ports["bottom"] = pn.Ports["out"];
            pn.Ports["left"] = new PortInfo { Name = "left", LocalPos = new XY(-pn.HalfW, 0), Normal = new XY(-1, 0) };
            pn.Ports["right"] = new PortInfo { Name = "right", LocalPos = new XY(pn.HalfW, 0), Normal = new XY(1, 0) };

            int taps = Math.Max(1, pn.BusTaps);
            if (taps == 1)
            {
                pn.Ports["tap_1"] = new PortInfo { Name = "tap_1", LocalPos = new XY(0, -pn.HalfH), Normal = new XY(0, -1) };
            }
            else
            {
                double usableW = pn.HalfW * 1.85;
                double startX = -usableW * 0.5;
                double step = usableW / (taps - 1);
                for (int k = 1; k <= taps; k++)
                {
                    double x = startX + (k - 1) * step;
                    pn.Ports[$"tap_{k}"] = new PortInfo { Name = $"tap_{k}", LocalPos = new XY(x, -pn.HalfH), Normal = new XY(0, -1) };
                }
            }
        }

        private static void DefineCustomBlockPorts(BlockRecord blk, PlacedNode pn, double scale)
        {
            var bounds = Box2D.Empty;
            var candidatePts = new List<XY>();
            foreach (var ent in blk.Entities)
            {
                var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                if (b.IsValid) bounds.Include(b);
                if (ent is Line ln)
                {
                    candidatePts.Add(new XY(ln.StartPoint.X, ln.StartPoint.Y));
                    candidatePts.Add(new XY(ln.EndPoint.X, ln.EndPoint.Y));
                }
            }
            if (!bounds.IsValid)
            {
                pn.HalfW = 6.0 * scale;
                pn.HalfH = 4.0 * scale;
                bounds = new Box2D(-pn.HalfW, -pn.HalfH, pn.HalfW, pn.HalfH);
            }
            else
            {
                pn.HalfW = Math.Max(2.0 * scale, Math.Max(Math.Abs(bounds.MinX), Math.Abs(bounds.MaxX)));
                pn.HalfH = Math.Max(2.0 * scale, Math.Max(Math.Abs(bounds.MinY), Math.Abs(bounds.MaxY)));
            }

            // Auto-detect perimeter port candidates near left/right/top/bottom edges of custom block
            XY leftPt = new XY(bounds.MinX, 0.5 * (bounds.MinY + bounds.MaxY));
            XY rightPt = new XY(bounds.MaxX, 0.5 * (bounds.MinY + bounds.MaxY));
            XY topPt = new XY(0.5 * (bounds.MinX + bounds.MaxX), bounds.MaxY);
            XY botPt = new XY(0.5 * (bounds.MinX + bounds.MaxX), bounds.MinY);

            double eps = Math.Max(0.25, bounds.Width * 0.05);
            var nearLeft = candidatePts.Where(p => Math.Abs(p.X - bounds.MinX) <= eps).ToList();
            if (nearLeft.Count > 0) leftPt = nearLeft[0];
            var nearRight = candidatePts.Where(p => Math.Abs(p.X - bounds.MaxX) <= eps).ToList();
            if (nearRight.Count > 0) rightPt = nearRight[0];
            var nearTop = candidatePts.Where(p => Math.Abs(p.Y - bounds.MaxY) <= eps).ToList();
            if (nearTop.Count > 0) topPt = nearTop[0];
            var nearBot = candidatePts.Where(p => Math.Abs(p.Y - bounds.MinY) <= eps).ToList();
            if (nearBot.Count > 0) botPt = nearBot[0];

            pn.Ports["left"] = new PortInfo { Name = "left", LocalPos = leftPt, Normal = new XY(-1, 0) };
            pn.Ports["right"] = new PortInfo { Name = "right", LocalPos = rightPt, Normal = new XY(1, 0) };
            pn.Ports["top"] = new PortInfo { Name = "top", LocalPos = topPt, Normal = new XY(0, 1) };
            pn.Ports["bottom"] = new PortInfo { Name = "bottom", LocalPos = botPt, Normal = new XY(0, -1) };
            pn.Ports["in"] = pn.Ports["left"];
            pn.Ports["out"] = pn.Ports["right"];
            pn.Ports["ctrl"] = pn.Ports["top"];
        }

        // =====================================================================
        // AUTO-LAYOUT ENGINE (bus_tree, top_down, left_right)
        // =====================================================================

        private static void ComputeAutoLayout(
            List<PlacedNode> nodes,
            Dictionary<string, PlacedNode> nodeById,
            List<ConnSpec> conns,
            string layoutMode,
            XY origin,
            double scale,
            double colStep,
            double rowStep)
        {
            // Assign topological level to nodes lacking explicit level/col
            var outAdj = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
            var inDeg = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            foreach (var n in nodes)
            {
                outAdj[n.Id] = new List<string>();
                inDeg[n.Id] = 0;
            }
            foreach (var c in conns)
            {
                if (!outAdj[c.FromNodeId].Contains(c.ToNodeId))
                {
                    outAdj[c.FromNodeId].Add(c.ToNodeId);
                    inDeg[c.ToNodeId] = inDeg[c.ToNodeId] + 1;
                }
            }

            bool anyMissingLevel = nodes.Any(n => n.Level < 0 && !n.Col.HasValue && !n.HasManualPos);
            if (anyMissingLevel)
            {
                var q = new Queue<string>();
                foreach (var n in nodes)
                {
                    if (inDeg[n.Id] == 0)
                    {
                        if (n.Level < 0) n.Level = 0;
                        q.Enqueue(n.Id);
                    }
                }
                int guard = 0;
                while (q.Count > 0 && guard++ < nodes.Count * 6)
                {
                    string cur = q.Dequeue();
                    int curLvl = Math.Max(0, nodeById[cur].Level);
                    foreach (string nxt in outAdj[cur])
                    {
                        if (nodeById[nxt].Level < curLvl + 1)
                        {
                            nodeById[nxt].Level = curLvl + 1;
                            q.Enqueue(nxt);
                        }
                    }
                }
                foreach (var n in nodes)
                    if (n.Level < 0) n.Level = 0;
            }

            if (layoutMode == "left_right")
            {
                // Place nodes by (col, row) if given, else (level, rank-in-level)
                var byCol = new Dictionary<int, List<PlacedNode>>();
                foreach (var n in nodes)
                {
                    if (n.HasManualPos) continue;
                    int c = n.Col ?? Math.Max(0, n.Level);
                    if (!byCol.TryGetValue(c, out var list))
                    {
                        list = new List<PlacedNode>();
                        byCol[c] = list;
                    }
                    list.Add(n);
                }
                foreach (var kv in byCol)
                {
                    int col = kv.Key;
                    var list = kv.Value;
                    for (int r = 0; r < list.Count; r++)
                    {
                        var n = list[r];
                        int row = n.Row ?? r;
                        n.Center = new XY(origin.X + col * colStep, origin.Y - row * rowStep);
                    }
                }
                return;
            }

            // bus_tree / top_down layout: hierarchical columns aligned from leaves upward!
            // Build tree children (avoiding cycles)
            var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var treeChildren = new Dictionary<string, List<PlacedNode>>(StringComparer.OrdinalIgnoreCase);
            var hasParent = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var n in nodes) treeChildren[n.Id] = new List<PlacedNode>();

            // Order outgoing edges from busbars by tap index so tap_1..tap_N are strictly left-to-right!
            var orderedConns = conns
                .OrderBy(c => ExtractTapIndex(c.FromPort))
                .ToList();

            foreach (var c in orderedConns)
            {
                if (hasParent.Contains(c.ToNodeId)) continue;
                if (string.Equals(c.FromNodeId, c.ToNodeId, StringComparison.OrdinalIgnoreCase)) continue;
                // Keep side-ctrl devices (e.g. TA1.ctrl -> WH1) offset to the right at same level if same level
                treeChildren[c.FromNodeId].Add(nodeById[c.ToNodeId]);
                hasParent.Add(c.ToNodeId);
            }

            var roots = nodes.Where(n => !hasParent.Contains(n.Id)).ToList();
            if (roots.Count == 0) roots.Add(nodes[0]);

            double nextLeafX = origin.X;
            double AssignX(PlacedNode n)
            {
                if (!visited.Add(n.Id)) return n.Center.X;
                if (n.HasManualPos) return n.Center.X;

                // Separate main vertical children vs horizontal side-branch children (same level)
                var mainChildren = new List<PlacedNode>();
                var sideChildren = new List<PlacedNode>();
                foreach (var ch in treeChildren[n.Id])
                {
                    if (ch.Level == n.Level && ch.Level >= 0) sideChildren.Add(ch);
                    else mainChildren.Add(ch);
                }

                double x;
                if (mainChildren.Count == 0)
                {
                    x = nextLeafX;
                    nextLeafX += colStep;
                }
                else
                {
                    var childXs = new List<double>();
                    foreach (var ch in mainChildren) childXs.Add(AssignX(ch));
                    x = 0.5 * (childXs[0] + childXs[childXs.Count - 1]);
                }

                int lvl = Math.Max(0, n.Level);
                n.Center = new XY(x, origin.Y - lvl * rowStep);

                // Place same-level side children (like Wh1 off TA1.ctrl) cleanly to the right
                double sideX = x + colStep * 1.15;
                foreach (var sc in sideChildren)
                {
                    if (visited.Add(sc.Id) && !sc.HasManualPos)
                    {
                        sc.Center = new XY(sideX, origin.Y - Math.Max(0, sc.Level) * rowStep);
                        sideX += colStep;
                    }
                }
                return x;
            }

            foreach (var r in roots) AssignX(r);
            foreach (var n in nodes)
            {
                if (!visited.Contains(n.Id) && !n.HasManualPos)
                {
                    n.Center = new XY(nextLeafX, origin.Y - Math.Max(0, n.Level) * rowStep);
                    nextLeafX += colStep;
                }
            }
        }

        private static void FinalizeBusbarGeometry(
            List<PlacedNode> nodes,
            Dictionary<string, PlacedNode> nodeById,
            List<ConnSpec> conns,
            double scale,
            double colStep)
        {
            foreach (var n in nodes)
            {
                if (NormalizeSymbol(n.Symbol) != "busbar") continue;
                var tapChildren = new List<(int tapIdx, PlacedNode child)>();
                foreach (var c in conns)
                {
                    if (!string.Equals(c.FromNodeId, n.Id, StringComparison.OrdinalIgnoreCase)) continue;
                    int idx = ExtractTapIndex(c.FromPort);
                    if (idx >= 1 && nodeById.TryGetValue(c.ToNodeId, out var ch))
                        tapChildren.Add((idx, ch));
                }
                if (tapChildren.Count > 0)
                {
                    double minX = tapChildren.Min(t => t.child.Center.X);
                    double maxX = tapChildren.Max(t => t.child.Center.X);
                    double padX = Math.Max(8.0 * scale, colStep * 0.35);
                    if (!n.HasManualPos)
                        n.Center = new XY(0.5 * (minX + maxX), n.Center.Y);
                    n.HalfW = Math.Max(14.0 * scale, 0.5 * (maxX - minX) + padX);
                    RebuildBusbarTapPorts(n);
                    // Snap each tap_k port X directly above its connected child's X for straight vertical drops!
                    foreach (var tc in tapChildren)
                    {
                        double localX = tc.child.Center.X - n.Center.X;
                        n.Ports[$"tap_{tc.tapIdx}"] = new PortInfo
                        {
                            Name = $"tap_{tc.tapIdx}",
                            LocalPos = new XY(localX, -n.HalfH),
                            Normal = new XY(0, -1)
                        };
                    }
                }
            }
        }

        private static int ExtractTapIndex(string portName)
        {
            if (string.IsNullOrEmpty(portName)) return 9999;
            if (portName.StartsWith("tap_", StringComparison.OrdinalIgnoreCase) &&
                int.TryParse(portName.Substring(4), out int idx))
                return idx;
            return 9999;
        }

        // =====================================================================
        // HANAN-GRID MANHATTAN A* ORTHOGONAL ROUTER
        // =====================================================================

        private static List<XY> RouteOrthogonal(
            XY pStart, XY normStart,
            XY pEnd, XY normEnd,
            double stubLen,
            double scale,
            List<Box2D> obstacles,
            List<Seg2D> existingSegments)
        {
            // Fast path 0: straight collinear direct connection with zero obstacles between ports
            bool alignedX = Math.Abs(pStart.X - pEnd.X) < 1e-3;
            bool alignedY = Math.Abs(pStart.Y - pEnd.Y) < 1e-3;
            if ((alignedX || alignedY) && !SegmentBlocked(pStart, pEnd, obstacles))
            {
                return new List<XY> { pStart, pEnd };
            }

            XY s1 = new XY(pStart.X + normStart.X * stubLen, pStart.Y + normStart.Y * stubLen);
            XY e1 = new XY(pEnd.X + normEnd.X * stubLen, pEnd.Y + normEnd.Y * stubLen);

            // Fast path 1: clean L-shape or Z-shape between port stubs if completely obstacle-free
            var fastCandidates = new List<List<XY>>
            {
                new List<XY> { pStart, s1, new XY(e1.X, s1.Y), e1, pEnd },
                new List<XY> { pStart, s1, new XY(s1.X, e1.Y), e1, pEnd },
                new List<XY> { pStart, s1, new XY(0.5 * (s1.X + e1.X), s1.Y), new XY(0.5 * (s1.X + e1.X), e1.Y), e1, pEnd },
                new List<XY> { pStart, s1, new XY(s1.X, 0.5 * (s1.Y + e1.Y)), new XY(e1.X, 0.5 * (s1.Y + e1.Y)), e1, pEnd }
            };

            List<XY> bestFast = null;
            double bestFastCost = double.MaxValue;
            foreach (var cand in fastCandidates)
            {
                var simp = SimplifyOrthogonal(cand);
                if (PathBlocked(simp, obstacles)) continue;
                double cost = PathCost(simp, existingSegments, scale);
                if (cost < bestFastCost)
                {
                    bestFastCost = cost;
                    bestFast = simp;
                }
            }
            if (bestFast != null) return bestFast;

            // General Hanan-grid Manhattan A* avoiding all obstacle bounding boxes
            var xs = new List<double> { s1.X, e1.X, 0.5 * (s1.X + e1.X) };
            var ys = new List<double> { s1.Y, e1.Y, 0.5 * (s1.Y + e1.Y) };
            double margin = 2.6 * scale;
            foreach (var b in obstacles)
            {
                xs.Add(b.MinX - margin);
                xs.Add(b.MaxX + margin);
                ys.Add(b.MinY - margin);
                ys.Add(b.MaxY + margin);
            }
            double minX = xs.Min() - margin * 2.0, maxX = xs.Max() + margin * 2.0;
            double minY = ys.Min() - margin * 2.0, maxY = ys.Max() + margin * 2.0;
            xs.Add(minX); xs.Add(maxX);
            ys.Add(minY); ys.Add(maxY);

            var ux = DedupeSorted(xs, 0.5 * scale);
            var uy = DedupeSorted(ys, 0.5 * scale);

            int sx = NearestIdx(ux, s1.X);
            int sy = NearestIdx(uy, s1.Y);
            int ex = NearestIdx(ux, e1.X);
            int ey = NearestIdx(uy, e1.Y);

            int nx = ux.Count, ny = uy.Count;
            // State: (ix, iy, dir) where dir: 0=none, 1=horiz, 2=vert
            int totalStates = nx * ny * 3;
            var gScore = new double[totalStates];
            var parent = new int[totalStates];
            var closed = new bool[totalStates];
            for (int i = 0; i < totalStates; i++) { gScore[i] = double.MaxValue; parent[i] = -1; }

            int StateId(int ix, int iy, int dir) => ((iy * nx) + ix) * 3 + dir;

            // Simple binary min-heap (net48 + net8.0 compatible!)
            var open = new MinHeap();
            int startSt = StateId(sx, sy, 0);
            gScore[startSt] = 0.0;
            open.Push(startSt, Math.Abs(ux[sx] - ux[ex]) + Math.Abs(uy[sy] - uy[ey]));

            int[] dx = { 1, -1, 0, 0 };
            int[] dy = { 0, 0, 1, -1 };
            int[] dDir = { 1, 1, 2, 2 };
            double bendPenalty = 8.0 * scale;

            int goalState = -1;
            int exp = 0;
            while (open.Count > 0 && exp++ < 25000)
            {
                int cur = open.Pop();
                if (closed[cur]) continue;
                closed[cur] = true;

                int cDir = cur % 3;
                int cell = cur / 3;
                int cx = cell % nx;
                int cy = cell / nx;

                if (cx == ex && cy == ey)
                {
                    goalState = cur;
                    break;
                }

                XY pCur = new XY(ux[cx], uy[cy]);
                for (int k = 0; k < 4; k++)
                {
                    int nx2 = cx + dx[k];
                    int ny2 = cy + dy[k];
                    if (nx2 < 0 || nx2 >= nx || ny2 < 0 || ny2 >= ny) continue;

                    XY pNxt = new XY(ux[nx2], uy[ny2]);
                    if (SegmentBlocked(pCur, pNxt, obstacles)) continue;

                    int nDir = dDir[k];
                    int nxtSt = StateId(nx2, ny2, nDir);
                    if (closed[nxtSt]) continue;

                    double stepDist = Math.Abs(pNxt.X - pCur.X) + Math.Abs(pNxt.Y - pCur.Y);
                    double turn = (cDir != 0 && cDir != nDir) ? bendPenalty : 0.0;
                    double crossPen = SegmentCrossCount(pCur, pNxt, existingSegments) * 14.0 * scale;
                    double candG = gScore[cur] + stepDist + turn + crossPen;
                    if (candG < gScore[nxtSt])
                    {
                        gScore[nxtSt] = candG;
                        parent[nxtSt] = cur;
                        double h = Math.Abs(pNxt.X - ux[ex]) + Math.Abs(pNxt.Y - uy[ey]);
                        open.Push(nxtSt, candG + h);
                    }
                }
            }

            if (goalState >= 0)
            {
                var rev = new List<XY>();
                int cur = goalState;
                while (cur >= 0)
                {
                    int cell = cur / 3;
                    rev.Add(new XY(ux[cell % nx], uy[cell / nx]));
                    cur = parent[cur];
                }
                rev.Reverse();
                var full = new List<XY> { pStart, s1 };
                full.AddRange(rev);
                full.Add(e1);
                full.Add(pEnd);
                return SimplifyOrthogonal(full);
            }

            // Fallback: route cleanly around outer perimeter above/below all obstacles
            double safeY = maxY;
            return SimplifyOrthogonal(new List<XY>
            {
                pStart, s1, new XY(s1.X, safeY), new XY(e1.X, safeY), e1, pEnd
            });
        }

        private sealed class MinHeap
        {
            private readonly List<(int id, double prio)> _items = new List<(int, double)>();
            public int Count => _items.Count;

            public void Push(int id, double prio)
            {
                _items.Add((id, prio));
                int i = _items.Count - 1;
                while (i > 0)
                {
                    int p = (i - 1) >> 1;
                    if (_items[p].prio <= _items[i].prio) break;
                    var tmp = _items[p]; _items[p] = _items[i]; _items[i] = tmp;
                    i = p;
                }
            }

            public int Pop()
            {
                int top = _items[0].id;
                int last = _items.Count - 1;
                _items[0] = _items[last];
                _items.RemoveAt(last);
                int i = 0;
                while (true)
                {
                    int l = (i << 1) + 1, r = l + 1, s = i;
                    if (l < _items.Count && _items[l].prio < _items[s].prio) s = l;
                    if (r < _items.Count && _items[r].prio < _items[s].prio) s = r;
                    if (s == i) break;
                    var tmp = _items[i]; _items[i] = _items[s]; _items[s] = tmp;
                    i = s;
                }
                return top;
            }
        }

        private static List<double> DedupeSorted(List<double> vals, double tol)
        {
            vals.Sort();
            var res = new List<double>();
            foreach (double v in vals)
            {
                if (res.Count == 0 || Math.Abs(v - res[res.Count - 1]) > tol)
                    res.Add(v);
            }
            return res;
        }

        private static int NearestIdx(List<double> sorted, double target)
        {
            int best = 0;
            double bestD = double.MaxValue;
            for (int i = 0; i < sorted.Count; i++)
            {
                double d = Math.Abs(sorted[i] - target);
                if (d < bestD) { bestD = d; best = i; }
            }
            return best;
        }

        private static List<XY> SimplifyOrthogonal(List<XY> pts)
        {
            if (pts == null || pts.Count <= 2) return pts ?? new List<XY>();
            var dedup = new List<XY> { pts[0] };
            for (int i = 1; i < pts.Count; i++)
            {
                if (Dist(pts[i], dedup[dedup.Count - 1]) > 1e-4)
                    dedup.Add(pts[i]);
            }
            if (dedup.Count <= 2) return dedup;
            var res = new List<XY> { dedup[0] };
            for (int i = 1; i + 1 < dedup.Count; i++)
            {
                XY a = res[res.Count - 1], b = dedup[i], c = dedup[i + 1];
                bool colX = Math.Abs(a.X - b.X) < 1e-4 && Math.Abs(b.X - c.X) < 1e-4;
                bool colY = Math.Abs(a.Y - b.Y) < 1e-4 && Math.Abs(b.Y - c.Y) < 1e-4;
                if (!colX && !colY) res.Add(b);
            }
            res.Add(dedup[dedup.Count - 1]);
            return res;
        }

        private static bool PathBlocked(List<XY> pts, List<Box2D> obstacles)
        {
            for (int i = 0; i + 1 < pts.Count; i++)
                if (SegmentBlocked(pts[i], pts[i + 1], obstacles)) return true;
            return false;
        }

        private static bool SegmentBlocked(XY a, XY b, List<Box2D> obstacles)
        {
            foreach (var box in obstacles)
                if (SegmentIntersectsBox(a, b, box)) return true;
            return false;
        }

        private static bool SegmentIntersectsBox(XY a, XY b, Box2D box)
        {
            double minX = Math.Min(a.X, b.X), maxX = Math.Max(a.X, b.X);
            double minY = Math.Min(a.Y, b.Y), maxY = Math.Max(a.Y, b.Y);
            if (maxX < box.MinX || minX > box.MaxX || maxY < box.MinY || minY > box.MaxY) return false;
            // Orthogonal segment inside box X/Y span
            if (Math.Abs(a.X - b.X) < 1e-5)
                return a.X > box.MinX && a.X < box.MaxX && maxY > box.MinY && minY < box.MaxY;
            if (Math.Abs(a.Y - b.Y) < 1e-5)
                return a.Y > box.MinY && a.Y < box.MaxY && maxX > box.MinX && minX < box.MaxX;
            return true;
        }

        private static double PathCost(List<XY> pts, List<Seg2D> existing, double scale)
        {
            double len = 0.0;
            int crossings = 0;
            for (int i = 0; i + 1 < pts.Count; i++)
            {
                len += Dist(pts[i], pts[i + 1]);
                crossings += SegmentCrossCount(pts[i], pts[i + 1], existing);
            }
            int bends = Math.Max(0, pts.Count - 2);
            return len + bends * 8.0 * scale + crossings * 16.0 * scale;
        }

        private static int SegmentCrossCount(XY a, XY b, List<Seg2D> existing)
        {
            int cnt = 0;
            bool horiz = Math.Abs(a.Y - b.Y) < 1e-4;
            bool vert = Math.Abs(a.X - b.X) < 1e-4;
            double minX = Math.Min(a.X, b.X), maxX = Math.Max(a.X, b.X);
            double minY = Math.Min(a.Y, b.Y), maxY = Math.Max(a.Y, b.Y);
            foreach (var s in existing)
            {
                if (horiz && s.IsVert)
                {
                    double sy1 = Math.Min(s.A.Y, s.B.Y), sy2 = Math.Max(s.A.Y, s.B.Y);
                    if (s.A.X > minX + 1e-3 && s.A.X < maxX - 1e-3 && a.Y > sy1 + 1e-3 && a.Y < sy2 - 1e-3) cnt++;
                }
                else if (vert && s.IsHoriz)
                {
                    double sx1 = Math.Min(s.A.X, s.B.X), sx2 = Math.Max(s.A.X, s.B.X);
                    if (a.X > sx1 + 1e-3 && a.X < sx2 - 1e-3 && s.A.Y > minY + 1e-3 && s.A.Y < maxY - 1e-3) cnt++;
                }
            }
            return cnt;
        }

        // =====================================================================
        // VECTOR UGO GEOMETRY BUILDERS (GOST / IEC / ISO 10628 / ISO 1219)
        // =====================================================================

        private static void EmitBuiltInSymbol(
            CadDocument doc, BlockRecord target, List<Entity> created,
            PlacedNode n, double scale, Layer lyrEquip, Layer lyrBus, Layer lyrText, TextStyle textStyle)
        {
            void Add(Entity e) { target.Entities.Add(e); created.Add(e); }
            void Ln(double x1, double y1, double x2, double y2, Layer lyr = null) =>
                Add(new Line(new XYZ(n.Center.X + x1, n.Center.Y + y1, 0), new XYZ(n.Center.X + x2, n.Center.Y + y2, 0)) { Layer = lyr ?? lyrEquip });
            void Circ(double cx, double cy, double r, Layer lyr = null) =>
                Add(new Circle { Center = new XYZ(n.Center.X + cx, n.Center.Y + cy, 0), Radius = r, Layer = lyr ?? lyrEquip });
            void Rect(double x1, double y1, double x2, double y2, Layer lyr = null)
            {
                var pl = new LwPolyline { IsClosed = true, Layer = lyr ?? lyrEquip };
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X + x1, n.Center.Y + y1)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X + x2, n.Center.Y + y1)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X + x2, n.Center.Y + y2)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X + x1, n.Center.Y + y2)));
                Add(pl);
            }
            void InnerTxt(string txt, double cx, double cy, double h)
            {
                Add(new TextEntity
                {
                    Value = txt,
                    InsertPoint = new XYZ(n.Center.X + cx, n.Center.Y + cy, 0),
                    AlignmentPoint = new XYZ(n.Center.X + cx, n.Center.Y + cy, 0),
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Height = h,
                    WidthFactor = 0.80,
                    Style = textStyle,
                    Layer = lyrText
                });
            }

            string s = NormalizeSymbol(n.Symbol);
            double hw = n.HalfW, hh = n.HalfH;

            switch (s)
            {
                case "transformer":
                    Circ(0, 2.2 * scale, 3.6 * scale);
                    Circ(0, -2.2 * scale, 3.6 * scale);
                    Ln(0, hh, 0, 5.8 * scale);
                    Ln(0, -5.8 * scale, 0, -hh);
                    break;

                case "busbar":
                {
                    var pl = new LwPolyline { IsClosed = false, ConstantWidth = 1.2 * scale, Layer = lyrBus };
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X - hw, n.Center.Y)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(n.Center.X + hw, n.Center.Y)));
                    Add(pl);
                    Ln(0, hh, 0, 0, lyrBus);
                    foreach (var p in n.Ports.Values)
                    {
                        if (p.Name.StartsWith("tap_", StringComparison.OrdinalIgnoreCase))
                            Ln(p.LocalPos.X, 0, p.LocalPos.X, -hh, lyrBus);
                    }
                    break;
                }

                case "breaker_qf":
                    Ln(0, hh, 0, 2.8 * scale);
                    Ln(0, -2.8 * scale, 0, -hh);
                    Ln(0, -2.8 * scale, -2.4 * scale, 2.4 * scale); // angled switch blade
                    // Cross mark at top contact
                    Ln(-1.0 * scale, 3.6 * scale, 1.0 * scale, 1.8 * scale);
                    Ln(-1.0 * scale, 1.8 * scale, 1.0 * scale, 3.6 * scale);
                    break;

                case "rcd_qfd":
                    Ln(0, hh, 0, 2.8 * scale);
                    Ln(0, -2.8 * scale, 0, -hh);
                    Ln(0, -2.8 * scale, -2.4 * scale, 2.4 * scale);
                    Circ(0, -1.0 * scale, 1.8 * scale);
                    Rect(-3.6 * scale, -2.0 * scale, -1.6 * scale, 1.0 * scale);
                    break;

                case "contactor_km":
                    Ln(0, hh, 0, 2.6 * scale);
                    Ln(0, -2.6 * scale, 0, -hh);
                    Ln(0, -2.6 * scale, -2.2 * scale, 2.2 * scale);
                    Add(new Arc { Center = new XYZ(n.Center.X, n.Center.Y + 2.6 * scale, 0), Radius = 1.1 * scale, StartAngle = Math.PI, EndAngle = 2 * Math.PI, Layer = lyrEquip });
                    break;

                case "thermal_relay_kk":
                    Ln(0, hh, 0, 3.0 * scale);
                    Ln(0, -3.0 * scale, 0, -hh);
                    Ln(0, 3.0 * scale, 2.0 * scale, 1.5 * scale);
                    Ln(2.0 * scale, 1.5 * scale, -2.0 * scale, -1.5 * scale);
                    Ln(-2.0 * scale, -1.5 * scale, 0, -3.0 * scale);
                    break;

                case "fuse_fu":
                    Rect(-1.8 * scale, -4.0 * scale, 1.8 * scale, 4.0 * scale);
                    Ln(0, hh, 0, -hh);
                    break;

                case "ct_ta":
                    Ln(0, hh, 0, -hh);
                    Circ(0, 0, 2.6 * scale);
                    Ln(2.6 * scale, 0, hw, 0);
                    break;

                case "meter_wh":
                    Rect(-hw, -hh, hw, hh);
                    Ln(-hw, hh * 0.45, hw, hh * 0.45);
                    InnerTxt("Wh", 0, -0.8 * scale, 2.6 * scale);
                    break;

                case "motor":
                    Circ(0, 0, 4.4 * scale);
                    Ln(0, hh, 0, 4.4 * scale);
                    InnerTxt("M", 0, 0, 3.0 * scale);
                    break;

                case "lamp":
                    Circ(0, 0, 4.0 * scale);
                    Ln(-2.8 * scale, -2.8 * scale, 2.8 * scale, 2.8 * scale);
                    Ln(-2.8 * scale, 2.8 * scale, 2.8 * scale, -2.8 * scale);
                    Ln(0, hh, 0, 4.0 * scale);
                    break;

                case "socket":
                    Add(new Arc { Center = new XYZ(n.Center.X, n.Center.Y, 0), Radius = 3.2 * scale, StartAngle = Math.PI, EndAngle = 2 * Math.PI, Layer = lyrEquip });
                    Ln(0, hh, 0, -3.2 * scale);
                    Ln(-2.5 * scale, 0, 2.5 * scale, 0);
                    break;

                case "load":
                    Ln(0, hh, 0, -2.0 * scale);
                    Ln(-2.4 * scale, 0.5 * scale, 0, -3.8 * scale);
                    Ln(2.4 * scale, 0.5 * scale, 0, -3.8 * scale);
                    Ln(-2.4 * scale, 0.5 * scale, 2.4 * scale, 0.5 * scale);
                    break;

                case "pump":
                    Circ(0, 0, 4.8 * scale);
                    Ln(-3.6 * scale, 3.2 * scale, 4.8 * scale, 0);
                    Ln(-3.6 * scale, -3.2 * scale, 4.8 * scale, 0);
                    Ln(-3.6 * scale, 3.2 * scale, -3.6 * scale, -3.2 * scale);
                    Ln(-hw, 0, -4.8 * scale, 0);
                    Ln(4.8 * scale, 0, hw, 0);
                    break;

                case "fan":
                    Circ(0, 0, 4.8 * scale);
                    Ln(-3.2 * scale, 3.5 * scale, 3.8 * scale, 1.5 * scale);
                    Ln(-3.2 * scale, -3.5 * scale, 3.8 * scale, -1.5 * scale);
                    Ln(-hw, 0, -4.8 * scale, 0);
                    Ln(4.8 * scale, 0, hw, 0);
                    break;

                case "valve_gate":
                    Ln(-hw, -3.2 * scale, hw, 3.2 * scale);
                    Ln(-hw, 3.2 * scale, hw, -3.2 * scale);
                    Ln(-hw, -3.2 * scale, -hw, 3.2 * scale);
                    Ln(hw, -3.2 * scale, hw, 3.2 * scale);
                    break;

                case "control_valve":
                    Ln(-hw, -3.2 * scale, hw, 3.2 * scale);
                    Ln(-hw, 3.2 * scale, hw, -3.2 * scale);
                    Ln(-hw, -3.2 * scale, -hw, 3.2 * scale);
                    Ln(hw, -3.2 * scale, hw, 3.2 * scale);
                    Ln(0, 0, 0, 4.0 * scale);
                    Add(new Arc { Center = new XYZ(n.Center.X, n.Center.Y + 4.0 * scale, 0), Radius = 2.4 * scale, StartAngle = 0, EndAngle = Math.PI, Layer = lyrEquip });
                    Ln(-2.4 * scale, 4.0 * scale, 2.4 * scale, 4.0 * scale);
                    break;

                case "check_valve":
                    Ln(-hw, -3.0 * scale, -hw, 3.0 * scale);
                    Ln(hw, -3.0 * scale, hw, 3.0 * scale);
                    Ln(-hw, 3.0 * scale, hw, -3.0 * scale);
                    Ln(-hw, -3.0 * scale, hw, -3.0 * scale);
                    Circ(hw * 0.65, -2.0 * scale, 0.8 * scale);
                    break;

                case "filter":
                    Ln(-hw, 0, 0, hh);
                    Ln(0, hh, hw, 0);
                    Ln(hw, 0, 0, -hh);
                    Ln(0, -hh, -hw, 0);
                    Ln(0, hh * 0.75, 0, -hh * 0.75);
                    break;

                case "heat_exchanger":
                    Rect(-hw, -hh, hw, hh);
                    Ln(-hw, 0, -hw * 0.5, 3.0 * scale);
                    Ln(-hw * 0.5, 3.0 * scale, 0, -3.0 * scale);
                    Ln(0, -3.0 * scale, hw * 0.5, 3.0 * scale);
                    Ln(hw * 0.5, 3.0 * scale, hw, 0);
                    break;

                case "heater":
                    Rect(-hw, -hh, hw, hh);
                    Ln(-hw, -hh, hw, hh);
                    Ln(-hw, hh, hw, -hh);
                    break;

                case "diffuser":
                    Ln(-hw, -2.0 * scale, hw, -hh);
                    Ln(-hw, 2.0 * scale, hw, hh);
                    Ln(-hw, -2.0 * scale, -hw, 2.0 * scale);
                    Ln(hw, -hh, hw, hh);
                    break;

                case "tank":
                    Rect(-hw, -hh, hw, hh);
                    Ln(-hw * 0.7, hh * 0.3, hw * 0.7, hh * 0.3);
                    break;

                case "sensor": case "pi": case "ti": case "fi": case "pdt":
                {
                    Circ(0, 0, 4.4 * scale);
                    Ln(-4.4 * scale, 0, 4.4 * scale, 0);
                    string code = s == "sensor" ? "KIP" : s.ToUpperInvariant();
                    InnerTxt(code, 0, 1.4 * scale, 2.0 * scale);
                    break;
                }

                case "cylinder":
                    Rect(-hw, -hh, hw * 0.5, hh);
                    Ln(-hw * 0.2, -hh, -hw * 0.2, hh);
                    Ln(-hw * 0.2, 0, hw, 0);
                    break;

                case "directional_valve":
                    Rect(-hw, -hh, 0, hh);
                    Rect(0, -hh, hw, hh);
                    Ln(-hw * 0.5, -hh * 0.7, -hw * 0.5, hh * 0.7);
                    Ln(hw * 0.3, -hh * 0.7, hw * 0.7, hh * 0.7);
                    Ln(hw * 0.7, -hh * 0.7, hw * 0.3, hh * 0.7);
                    break;

                case "throttle":
                    Ln(-hw, 0, hw, 0);
                    Add(new Arc { Center = new XYZ(n.Center.X, n.Center.Y + 3.6 * scale, 0), Radius = 3.0 * scale, StartAngle = 1.2 * Math.PI, EndAngle = 1.8 * Math.PI, Layer = lyrEquip });
                    Add(new Arc { Center = new XYZ(n.Center.X, n.Center.Y - 3.6 * scale, 0), Radius = 3.0 * scale, StartAngle = 0.2 * Math.PI, EndAngle = 0.8 * Math.PI, Layer = lyrEquip });
                    Ln(-3.0 * scale, -3.0 * scale, 3.0 * scale, 3.0 * scale);
                    break;

                default:
                    Rect(-hw, -hh, hw, hh);
                    break;
            }
        }

        private static void EmitJunctionDot(Action<Entity> emit, XY pt, double radius, Layer layer)
        {
            emit(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = radius, Layer = layer });
            emit(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = radius * 0.45, Layer = layer });
        }

        private static void ParseEndpoint(string rawEndpoint, string explicitPort, out string nodeId, out string portName)
        {
            nodeId = "";
            portName = (explicitPort ?? "").Trim();
            if (string.IsNullOrWhiteSpace(rawEndpoint)) return;
            string s = rawEndpoint.Trim();
            int dot = s.IndexOf('.');
            if (dot > 0)
            {
                nodeId = s.Substring(0, dot).Trim();
                if (string.IsNullOrEmpty(portName))
                    portName = s.Substring(dot + 1).Trim();
            }
            else
            {
                nodeId = s;
            }
        }

        private static Box2D MakeTextAabb(XY pt, double w, double h, AttachmentPointType align)
        {
            double hh = h * 0.65;
            if (align == AttachmentPointType.MiddleCenter)
                return new Box2D(pt.X - w * 0.5, pt.Y - hh, pt.X + w * 0.5, pt.Y + hh);
            if (align == AttachmentPointType.MiddleRight)
                return new Box2D(pt.X - w, pt.Y - hh, pt.X, pt.Y + hh);
            return new Box2D(pt.X, pt.Y - hh, pt.X + w, pt.Y + hh);
        }

        private static bool BoxesOverlap(Box2D a, Box2D b)
        {
            return a.MinX < b.MaxX && a.MaxX > b.MinX && a.MinY < b.MaxY && a.MaxY > b.MinY;
        }

        private static double Dist(XY a, XY b)
        {
            double dx = b.X - a.X, dy = b.Y - a.Y;
            return Math.Sqrt(dx * dx + dy * dy);
        }
    }
}
