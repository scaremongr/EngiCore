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
    /// Parametric GOST Engineering Generators for Architecture & Structural Disciplines (АР / КР / КЖ / КМ):
    /// 1. detail_assembly:
    ///    - Multi-layer construction cross-section ("пирог" стены / кровли / пола) with GOST 2.306 hatches,
    ///      thickness dimension chain, and GOST R 21.101 comb-leader ("гребёнка-выноска");
    ///    - Parametric architectural facade / building elevation (floors, SPDS level marks, window bays, vertical axes).
    /// 2. reinforcement:
    ///    - КЖ Reinforced Concrete section (beam / slab / column): cover, main longitudinal bars, stirrups (хомуты),
    ///      rebar leaders, dimensions, AND deterministic GOST 21.501 ВРС (Ведомость расхода стали) + Спецификация арматуры!
    ///    - КМ Steel Node (steel_joint): I-beam/channel/tube sections, gusset plate (фасонка), bolt group with axes/pitch dims,
    ///      GOST 2.312 weld marks, and steel summary table!
    /// </summary>
    internal static class DetailAndStructuralGenerator
    {
        // ==================== 1. DETAIL ASSEMBLY (ПИРОГ + ГРЕБЁНКА / ФАСАД) ====================

        public static List<Entity> GenerateDetailAssembly(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 20.0)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            string kind = (spec.Value<string>("kind") ?? spec.Value<string>("mode") ?? "assembly").Trim().ToLowerInvariant();
            if (kind == "facade" || kind == "elevation" || kind == "section")
                return GenerateFacadeOrSection(doc, targetBlock, spec, modelScale);

            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            string orient = (spec.Value<string>("orientation") ?? "horizontal").Trim().ToLowerInvariant();
            bool isWall = orient == "vertical" || orient == "wall" || kind == "wall_pie";

            var layersArr = spec["layers"] as JArray;
            if (layersArr == null || layersArr.Count == 0) return created;

            var lyrMain = GostStandards.EnsureLayer(doc, "АР_Стены", 7, 0.50);
            var lyrHatch = GostStandards.EnsureLayer(doc, "АР_Штриховка", 8, 0.18);
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 2, 0.20);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);
            var ds = GostStandards.EnsureGostDimStyle(doc, scale);
            var inv = CultureInfo.InvariantCulture;

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // Parse layers with thickness (mm) and GOST 2.306 hatch pattern
            var layers = new List<(string name, double thk, string hatch)>();
            foreach (var lt in layersArr.OfType<JObject>())
            {
                string nm = (lt.Value<string>("name") ?? lt.Value<string>("material") ?? "Слой").Trim();
                double thk = BuildNotes.Size(lt, 100.0, $"Толщина слоя «{nm}», мм", "thickness_mm", "thickness");
                string h = (lt.Value<string>("hatch") ?? GuessGostHatch(nm)).Trim();
                layers.Add((nm, thk, h));
            }

            double totalThk = layers.Sum(l => l.thk);
            double spanMm = Math.Max(totalThk * 1.4, PrimitiveBuilder.ToDouble(spec["span_mm"] ?? spec["width_mm"], Math.Max(600.0, totalThk * 1.8)));

            // Visual minimum slice thickness so thin membranes (e.g. 10 mm waterproofing) remain visible & cleanly dimensioned
            double minVisual = Math.Max(22.0, Math.Max(2.2 * scale, totalThk * 0.04));
            var drawThks = layers.Select(l => Math.Max(l.thk, minVisual)).ToList();
            double drawTotal = drawThks.Sum();

            var layerCenters = new List<XY>();
            double cursor = 0.0;

            for (int i = 0; i < layers.Count; i++)
            {
                double dt = drawThks[i];
                LwPolyline rect = new LwPolyline { IsClosed = true, Layer = lyrMain };
                XY center;
                if (isWall)
                {
                    // Vertical wall assembly: layers left -> right
                    double x0 = origin.X + cursor;
                    double x1 = x0 + dt;
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(x0, origin.Y)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(x1, origin.Y)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(x1, origin.Y + spanMm)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(x0, origin.Y + spanMm)));
                    center = new XY((x0 + x1) * 0.5, origin.Y + spanMm * 0.52);
                }
                else
                {
                    // Horizontal roof / floor assembly: layers bottom -> top (layer 0 = bottom structural slab, or top -> bottom if reversed)
                    double y0 = origin.Y + cursor;
                    double y1 = y0 + dt;
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X, y0)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X + spanMm, y0)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X + spanMm, y1)));
                    rect.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X, y1)));
                    center = new XY(origin.X + spanMm * 0.52, (y0 + y1) * 0.5);
                }
                Emit(rect);
                layerCenters.Add(center);

                if (!string.IsNullOrEmpty(layers[i].hatch) && !layers[i].hatch.Equals("NONE", StringComparison.OrdinalIgnoreCase))
                {
                    var hEnt = PrimitiveBuilder.BuildHatchFromPolyline(rect, layers[i].hatch, Math.Max(1.0, scale * 0.65));
                    if (hEnt != null)
                    {
                        hEnt.Layer = lyrHatch;
                        Emit(hEnt);
                    }
                }
                cursor += dt;
            }

            // Draw GOST break-lines on both cut ends
            double breakOver = 2.5 * scale;
            if (isWall)
            {
                EmitBreakLine(new XY(origin.X - breakOver, origin.Y), new XY(origin.X + drawTotal + breakOver, origin.Y), lyrDim, scale, Emit);
                EmitBreakLine(new XY(origin.X - breakOver, origin.Y + spanMm), new XY(origin.X + drawTotal + breakOver, origin.Y + spanMm), lyrDim, scale, Emit);
            }
            else
            {
                EmitBreakLine(new XY(origin.X, origin.Y - breakOver), new XY(origin.X, origin.Y + drawTotal + breakOver), lyrDim, scale, Emit);
                EmitBreakLine(new XY(origin.X + spanMm, origin.Y - breakOver), new XY(origin.X + spanMm, origin.Y + drawTotal + breakOver), lyrDim, scale, Emit);
            }

            // Thickness dimension chain + overall thickness dimension (stagger narrow thin-layer dims cleanly so zero digits collide!)
            double dimOff1 = 10.0 * scale;
            double dimOff2 = 19.0 * scale;
            cursor = 0.0;
            double lastOff = dimOff1 + 4.2 * scale;
            for (int i = 0; i < layers.Count; i++)
            {
                double dt = drawThks[i];
                string realTxt = layers[i].thk.ToString("0", inv);
                // The number of a layer narrower than it goes outside, over the next layer: such a dimension takes the
                // line its neighbour does not use.
                bool isNarrow = dt < (realTxt.Length * 2.0 + 2.0) * scale;
                double thisOff = isNarrow && lastOff == dimOff1 ? dimOff1 + 4.2 * scale : dimOff1;
                lastOff = thisOff;
                if (isWall)
                {
                    var d = new DimensionLinear
                    {
                        FirstPoint = new XYZ(origin.X + cursor, origin.Y, 0),
                        SecondPoint = new XYZ(origin.X + cursor + dt, origin.Y, 0),
                        DefinitionPoint = new XYZ(origin.X + cursor + dt, origin.Y - thisOff, 0),
                        Rotation = 0.0,
                        Text = realTxt,
                        Style = ds,
                        Layer = lyrDim
                    };
                    PrimitiveBuilder.FinalizeDimension(doc, d, scale);
                    Emit(d);
                }
                else
                {
                    var d = new DimensionLinear
                    {
                        FirstPoint = new XYZ(origin.X, origin.Y + cursor, 0),
                        SecondPoint = new XYZ(origin.X, origin.Y + cursor + dt, 0),
                        DefinitionPoint = new XYZ(origin.X - thisOff, origin.Y + cursor + dt, 0),
                        Rotation = Math.PI * 0.5,
                        Text = realTxt,
                        Style = ds,
                        Layer = lyrDim
                    };
                    PrimitiveBuilder.FinalizeDimension(doc, d, scale);
                    Emit(d);
                }
                cursor += dt;
            }
            // Overall thickness dimension
            {
                string totTxt = totalThk.ToString("0", inv);
                var dTot = isWall
                    ? new DimensionLinear
                    {
                        FirstPoint = new XYZ(origin.X, origin.Y, 0),
                        SecondPoint = new XYZ(origin.X + drawTotal, origin.Y, 0),
                        DefinitionPoint = new XYZ(origin.X + drawTotal, origin.Y - dimOff2, 0),
                        Rotation = 0.0,
                        Text = totTxt,
                        Style = ds,
                        Layer = lyrDim
                    }
                    : new DimensionLinear
                    {
                        FirstPoint = new XYZ(origin.X, origin.Y, 0),
                        SecondPoint = new XYZ(origin.X, origin.Y + drawTotal, 0),
                        DefinitionPoint = new XYZ(origin.X - dimOff2, origin.Y + drawTotal, 0),
                        Rotation = Math.PI * 0.5,
                        Text = totTxt,
                        Style = ds,
                        Layer = lyrDim
                    };
                PrimitiveBuilder.FinalizeDimension(doc, dTot, scale);
                Emit(dTot);
            }

            // GOST R 21.101 Multi-Shelf Comb-Leader ("Гребёнка-выноска")!
            // Every layer gets a crisp dot inside its body connected to a shared leader stem with numbered horizontal shelves.
            double txtH = 2.5 * scale;
            double shelfStep = 6.2 * scale;
            double dotR = 0.65 * scale;

            // Display layers from top-to-bottom on the comb shelves (for roof/floor: top layer = #1; for wall: left/outer layer = #1)
            var shelfOrder = isWall
                ? Enumerable.Range(0, layers.Count).ToList()
                : Enumerable.Range(0, layers.Count).Reverse().ToList();

            double shelfStartX = isWall
                ? (origin.X + drawTotal + 16.0 * scale)
                : (origin.X + spanMm + 16.0 * scale);
            double topShelfY = isWall
                ? (origin.Y + spanMm + 4.0 * scale)
                : (origin.Y + Math.Max(drawTotal, shelfOrder.Count * shelfStep) + 6.0 * scale);

            // Compute shelf width from longest layer description
            var shelfTexts = new List<string>(shelfOrder.Count);
            double maxTextW = 35.0 * scale;
            for (int k = 0; k < shelfOrder.Count; k++)
            {
                var lyrInfo = layers[shelfOrder[k]];
                string line = $"{k + 1}. {lyrInfo.name} — {lyrInfo.thk:0} мм";
                shelfTexts.Add(line);
                double w = TextMetrics.MeasureLineWidth(line, txtH, 0.85) + 4.0 * scale;
                if (w > maxTextW) maxTextW = w;
            }

            double stemX = isWall
                ? (origin.X + drawTotal + 8.0 * scale)
                : (origin.X + spanMm * 0.68);

            if (!isWall)
            {
                // Classic vertical comb stem piercing all horizontal layers at stemX, ascending to top shelf!
                double lowestDotY = layerCenters.Min(c => c.Y);
                Emit(new Line(new XYZ(stemX, lowestDotY, 0), new XYZ(stemX, topShelfY, 0)) { Layer = lyrDim });
                // Angled knee from stemX to shelfStartX
                for (int k = 0; k < shelfOrder.Count; k++)
                {
                    var lc = layerCenters[shelfOrder[k]];
                    EmitDot(new XY(stemX, lc.Y), dotR, lyrDim, Emit);
                }
            }
            else
            {
                // For vertical wall layers: horizontal comb bar piercing all wall layers at mid-height, then rising cleanly to shelves
                double barY = origin.Y + spanMm * 0.58;
                double leftmostDotX = layerCenters.Min(c => c.X);
                Emit(new Line(new XYZ(leftmostDotX, barY, 0), new XYZ(stemX, barY, 0)) { Layer = lyrDim });
                Emit(new Line(new XYZ(stemX, barY, 0), new XYZ(stemX, topShelfY, 0)) { Layer = lyrDim });
                foreach (var lc in layerCenters)
                    EmitDot(new XY(lc.X, barY), dotR, lyrDim, Emit);
            }

            // Vertical spine connecting all shelves on the right
            double bottomShelfY = topShelfY - (shelfOrder.Count - 1) * shelfStep;
            Emit(new Line(new XYZ(stemX, topShelfY, 0), new XYZ(shelfStartX, topShelfY, 0)) { Layer = lyrDim });
            if (shelfOrder.Count > 1)
                Emit(new Line(new XYZ(shelfStartX, topShelfY, 0), new XYZ(shelfStartX, bottomShelfY, 0)) { Layer = lyrDim });

            for (int k = 0; k < shelfOrder.Count; k++)
            {
                double sy = topShelfY - k * shelfStep;
                Emit(new Line(new XYZ(shelfStartX, sy, 0), new XYZ(shelfStartX + maxTextW, sy, 0)) { Layer = lyrDim });
                Emit(new TextEntity(shelfTexts[k])
                {
                    InsertPoint = new XYZ(shelfStartX + 1.5 * scale, sy + 1.0 * scale, 0),
                    AlignmentPoint = new XYZ(shelfStartX + 1.5 * scale, sy + 1.0 * scale, 0),
                    Height = txtH,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = ts,
                    Layer = lyrText
                });
            }

            string title = (spec.Value<string>("title") ?? (isWall ? "Узел наружной стены" : "Конструкция кровли / перекрытия")).Trim();
            if (!string.IsNullOrEmpty(title))
            {
                double titleY = Math.Max(origin.Y + (isWall ? spanMm : drawTotal), topShelfY) + 9.0 * scale;
                Emit(new TextEntity($"{title} (М 1:{scale:0})")
                {
                    InsertPoint = new XYZ(origin.X + (isWall ? drawTotal : spanMm) * 0.5, titleY, 0),
                    AlignmentPoint = new XYZ(origin.X + (isWall ? drawTotal : spanMm) * 0.5, titleY, 0),
                    Height = 3.8 * scale,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = ts,
                    Layer = lyrText
                });
            }

            return created;
        }

        private static List<Entity> GenerateFacadeOrSection(
            CadDocument doc, BlockRecord targetBlock, JObject spec, double modelScale)
        {
            var created = new List<Entity>();
            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            double widthMm = BuildNotes.Size(spec, 18000.0, "Ширина фасада, мм", "width_mm", "width");
            double roofParapetMm = PrimitiveBuilder.ToDouble(spec["parapet_mm"], 900.0);

            var floorElevsMm = new List<double>();
            if (spec["floors"] is JArray fArr && fArr.Count >= 2)
                foreach (var ft in fArr) floorElevsMm.Add(PrimitiveBuilder.ToDouble(ft));
            else
                floorElevsMm.AddRange(new[] { 0.0, 3300.0, 6600.0, 9900.0 });
            floorElevsMm.Sort();

            if (!(spec["floors"] is JArray given && given.Count >= 2)) BuildNotes.Assume("Отметки этажей фасада: 0,000, +3,300, +6,600, +9,900, в запросе не заданы (floors)");
            double topSlabY = floorElevsMm.Last();
            double roofTopY = topSlabY + roofParapetMm;
            double groundY = PrimitiveBuilder.ToDouble(spec["ground_elev_mm"], -450.0);

            var lyrWall = GostStandards.EnsureLayer(doc, "АР_Стены", 7, 0.50);
            var lyrWin = GostStandards.EnsureLayer(doc, "АР_Окна", 4, 0.25);
            var lyrAxis = GostStandards.EnsureLayer(doc, "СПДС_Оси", 1, 0.18, "DASHDOT");
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 2, 0.20);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void Emit(Entity e) { if (e != null) { targetBlock.Entities.Add(e); created.Add(e); } }

            // Ground line (thick GOST earth datum)
            Emit(new Line(
                new XYZ(origin.X - 2500.0, origin.Y + groundY, 0),
                new XYZ(origin.X + widthMm + 2500.0, origin.Y + groundY, 0))
            { Layer = lyrWall, LineWeight = GostStandards.MillimetersToLineWeight(0.70) });

            // Exterior building envelope
            var outline = new LwPolyline { IsClosed = true, Layer = lyrWall };
            outline.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X, origin.Y + groundY)));
            outline.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X + widthMm, origin.Y + groundY)));
            outline.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X + widthMm, origin.Y + roofTopY)));
            outline.Vertices.Add(new LwPolyline.Vertex(new XY(origin.X, origin.Y + roofTopY)));
            Emit(outline);

            // Floor slab lines & GOST level marks
            var lvlBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_LEVEL_MARK");
            var levels = new List<double>();
            void PlaceLevel(double elevMm) => levels.Add(elevMm);
            void DrawLevel(double elevMm, bool second)
            {
                if (lvlBlk == null) return;
                double lx = origin.X + widthMm + (second ? 34.0 : 12.0) * scale;
                if (second)
                    Emit(new Line(new XYZ(origin.X + widthMm + 2.0 * scale, origin.Y + elevMm, 0), new XYZ(lx, origin.Y + elevMm, 0)) { Layer = lyrDim });
                double m = elevMm / 1000.0;
                string txt = Math.Abs(m) < 0.0005 ? "0,000" : ((m > 0 ? "+" : "-") + Math.Abs(m).ToString("0.000", CultureInfo.InvariantCulture).Replace('.', ','));
                Emit(GostSymbols.CreateBlockInsert(
                    lvlBlk, new XYZ(lx, origin.Y + elevMm, 0), lyrDim,
                    scale, scale, 0.0, new Dictionary<string, string> { ["LEVEL"] = txt }));
            }

            if (spec["ground_elev_mm"] == null) BuildNotes.Assume("Отметка земли фасада: −0,450, в запросе не задана (ground_elev_mm)");
            if (spec["parapet_mm"] == null) BuildNotes.Assume("Высота парапета фасада: 0,900 м, в запросе не задана (parapet_mm)");
            if (spec["windows_per_floor"] == null) BuildNotes.Assume("Окна фасада: число и размеры приняты, в запросе не заданы (windows_per_floor)");
            PlaceLevel(groundY);
            int winPerFloor = Math.Max(1, spec.Value<int?>("windows_per_floor") ?? (int)Math.Max(2, Math.Round(widthMm / 3000.0)));
            double winW = Math.Min(1800.0, (widthMm / winPerFloor) * 0.55);
            double winH = 1500.0;

            for (int f = 0; f < floorElevsMm.Count; f++)
            {
                double fy = floorElevsMm[f];
                Emit(new Line(new XYZ(origin.X, origin.Y + fy, 0), new XYZ(origin.X + widthMm, origin.Y + fy, 0))
                {
                    Layer = lyrDim,
                    LineType = GostStandards.ResolveLineType(doc, "DASHED"),
                    LineTypeScale = scale
                });
                PlaceLevel(fy);

                if (f < floorElevsMm.Count - 1)
                {
                    double floorH = floorElevsMm[f + 1] - fy;
                    double sillY = fy + Math.Min(900.0, floorH * 0.28);
                    double actualWinH = Math.Min(winH, floorH - 1200.0);
                    double bayStep = widthMm / winPerFloor;
                    for (int b = 0; b < winPerFloor; b++)
                    {
                        double wx = origin.X + bayStep * (b + 0.5) - winW * 0.5;
                        var wRect = new LwPolyline { IsClosed = true, Layer = lyrWin };
                        wRect.Vertices.Add(new LwPolyline.Vertex(new XY(wx, origin.Y + sillY)));
                        wRect.Vertices.Add(new LwPolyline.Vertex(new XY(wx + winW, origin.Y + sillY)));
                        wRect.Vertices.Add(new LwPolyline.Vertex(new XY(wx + winW, origin.Y + sillY + actualWinH)));
                        wRect.Vertices.Add(new LwPolyline.Vertex(new XY(wx, origin.Y + sillY + actualWinH)));
                        Emit(wRect);
                        // Window mullion cross
                        Emit(new Line(new XYZ(wx + winW * 0.5, origin.Y + sillY, 0), new XYZ(wx + winW * 0.5, origin.Y + sillY + actualWinH, 0)) { Layer = lyrWin });
                        Emit(new Line(new XYZ(wx, origin.Y + sillY + actualWinH * 0.68, 0), new XYZ(wx + winW, origin.Y + sillY + actualWinH * 0.68, 0)) { Layer = lyrWin });
                    }
                }
            }
            PlaceLevel(roofTopY);
            // A mark takes 9.3 mm of paper above its level: the lower one of two close levels goes to the second column.
            double lastFirst = double.MaxValue;
            foreach (double level in levels.Distinct().OrderByDescending(l => l))
            {
                bool second = lastFirst - level < 9.5 * scale;
                DrawLevel(level, second);
                if (!second) lastFirst = level;
            }

            // Vertical SPDS axis lines & bubbles at bottom
            var axisBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_AXIS_BUBBLE");
            var axisLabels = spec["axes"] is JArray axA && axA.Count >= 2
                ? axA.Select(t => t.ToString()).ToList()
                : new List<string>();
            if (axisLabels.Count == 0) BuildNotes.Assume("Оси фасада в запросе не заданы (axes) и на чертеже не показаны");
            double axStep = widthMm / Math.Max(1, axisLabels.Count - 1);
            for (int a = 0; a < axisLabels.Count; a++)
            {
                double axX = origin.X + a * axStep;
                Emit(new Line(new XYZ(axX, origin.Y + groundY - 12.0 * scale, 0), new XYZ(axX, origin.Y + roofTopY + 8.0 * scale, 0))
                {
                    Layer = lyrAxis,
                    LineTypeScale = scale
                });
                if (axisBlk != null)
                {
                    Emit(GostSymbols.CreateBlockInsert(
                        axisBlk, new XYZ(axX, origin.Y + groundY - 17.0 * scale, 0), lyrAxis,
                        scale, scale, 0.0, new Dictionary<string, string> { ["AXIS"] = axisLabels[a] }));
                }
            }

            string title = (spec.Value<string>("title") ?? (axisLabels.Count > 0 ? $"Фасад {axisLabels.First()}–{axisLabels.Last()}" : "Фасад")).Trim();
            Emit(new TextEntity(title)
            {
                InsertPoint = new XYZ(origin.X + widthMm * 0.5, origin.Y + roofTopY + 12.0 * scale, 0),
                AlignmentPoint = new XYZ(origin.X + widthMm * 0.5, origin.Y + roofTopY + 12.0 * scale, 0),
                Height = 4.2 * scale,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts,
                Layer = lyrText
            });

            return created;
        }

        // ==================== 2. REINFORCEMENT (КЖ АРМИРОВАНИЕ + ВРС / КМ СТАЛЬНОЙ УЗЕЛ) ====================

        public static List<Entity> GenerateReinforcement(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 20.0,
            IList<JObject> outDeferredPaperTables = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            string mode = (spec.Value<string>("mode") ?? spec.Value<string>("kind") ?? "beam").Trim().ToLowerInvariant();
            if (mode == "steel_joint" || mode == "km_node" || mode == "km" || mode == "steel")
                return GenerateKmSteelJoint(doc, targetBlock, spec, modelScale, outDeferredPaperTables);

            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            double widthMm = BuildNotes.Size(spec, 400.0, "Ширина сечения, мм", "width_mm", "b_mm");
            double heightMm = BuildNotes.Size(spec, 600.0, "Высота сечения, мм", "height_mm", "h_mm");
            double lengthMm = BuildNotes.Size(spec, 6000.0, "Длина элемента, мм", "length_mm", "span_mm");
            double coverMm = BuildNotes.Size(spec, 35.0, "Защитный слой, мм", "cover_mm");
            if (2 * coverMm >= Math.Min(widthMm, heightMm)) throw new ArgumentException("reinforcement: защитный слой не меньше половины сечения.");
            string concreteClass = BuildNotes.Text(spec, "B25", "Класс бетона", "concrete");
            string elemName = (spec.Value<string>("name") ?? spec.Value<string>("mark") ?? spec.Value<string>("element_name") ?? "").Trim();
            if (elemName.Length == 0) BuildNotes.Assume("Марка элемента в запросе не задана и на чертеже не указана");
            // Compute exact cut length of longitudinal rebar once so callouts AND specification table ALWAYS match!
            double barCutLenMm = Math.Max(200.0, lengthMm - 2.0 * coverMm);

            var topObj = spec["top_bars"] as JObject;
            var botObj = spec["bottom_bars"] as JObject;
            var stObj = spec["stirrups"] as JObject;

            // Bars across the width: the number given, or as many as the step needs.
            int BarCount(JObject bars, int fallback, string what)
            {
                double step = PrimitiveBuilder.ToDouble(bars?["step_mm"] ?? bars?["step"] ?? bars?["spacing_mm"] ?? bars?["spacing"], 0.0);
                if (bars?["count"] == null && step > 0)
                    return (int)Math.Ceiling((widthMm - 2.0 * coverMm) / step - 1e-9) + 1;
                return Math.Max(1, (int)Math.Round(BuildNotes.Size(bars, fallback, what, "count")));
            }

            int topCount = BarCount(topObj, 3, "Число верхних стержней");
            double topDiam = BuildNotes.Size(topObj, 16.0, "Диаметр верхних стержней, мм", "diameter_mm", "diameter");
            string topCls = BuildNotes.Text(topObj, "A500C", "Класс верхней арматуры", "class");

            int botCount = BarCount(botObj, 4, "Число нижних стержней");
            double botDiam = BuildNotes.Size(botObj, 20.0, "Диаметр нижних стержней, мм", "diameter_mm", "diameter");
            string botCls = BuildNotes.Text(botObj, "A500C", "Класс нижней арматуры", "class");

            double stDiam = BuildNotes.Size(stObj, 8.0, "Диаметр хомутов, мм", "diameter_mm", "diameter");
            double stStep = BuildNotes.Size(stObj, 200.0, "Шаг хомутов, мм", "step_mm", "step");
            string stCls = BuildNotes.Text(stObj, "A240", "Класс хомутов", "class");

            var lyrConc = GostStandards.EnsureLayer(doc, "КЖ_Бетон", 7, 0.35);
            var lyrRebar = GostStandards.EnsureLayer(doc, "КЖ_Арматура", 1, 0.60);
            var lyrStirrup = GostStandards.EnsureLayer(doc, "КЖ_Хомуты", 5, 0.35);
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 2, 0.20);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);
            var ds = GostStandards.EnsureGostDimStyle(doc, scale);
            var inv = CultureInfo.InvariantCulture;

            void Emit(Entity e) { if (e != null) { targetBlock.Entities.Add(e); created.Add(e); } }

            // --- A. Cross-Section View (Сечение 1-1) at origin ---
            var secRect = MakeRectPoly(origin.X, origin.Y, widthMm, heightMm, lyrConc);
            Emit(secRect);

            // Stirrup closed rectangular hoop inset by coverMm
            double stX0 = origin.X + coverMm;
            double stY0 = origin.Y + coverMm;
            double stW = Math.Max(40.0, widthMm - 2.0 * coverMm);
            double stH = Math.Max(40.0, heightMm - 2.0 * coverMm);
            var hoop = MakeRectPoly(stX0, stY0, stW, stH, lyrStirrup);
            hoop.ConstantWidth = Math.Max(4.0, stDiam * 0.45);
            Emit(hoop);

            // Top and bottom longitudinal bar dots (filled circles)
            var topPts = new List<XY>();
            var botPts = new List<XY>();
            double barInset = coverMm + stDiam + Math.Max(topDiam, botDiam) * 0.5;
            double xSpanBars = Math.Max(20.0, widthMm - 2.0 * barInset);

            for (int i = 0; i < topCount; i++)
            {
                double bx = origin.X + barInset + (topCount > 1 ? xSpanBars * i / (topCount - 1) : xSpanBars * 0.5);
                double by = origin.Y + heightMm - coverMm - stDiam - topDiam * 0.5;
                var pt = new XY(bx, by);
                topPts.Add(pt);
                EmitFilledBarDot(pt, Math.Max(6.0, topDiam * 0.55), lyrRebar, Emit);
            }
            for (int i = 0; i < botCount; i++)
            {
                double bx = origin.X + barInset + (botCount > 1 ? xSpanBars * i / (botCount - 1) : xSpanBars * 0.5);
                double by = origin.Y + coverMm + stDiam + botDiam * 0.5;
                var pt = new XY(bx, by);
                botPts.Add(pt);
                EmitFilledBarDot(pt, Math.Max(6.0, botDiam * 0.55), lyrRebar, Emit);
            }

            // Section dimensions (width & height)
            var dimW = new DimensionLinear
            {
                FirstPoint = new XYZ(origin.X, origin.Y, 0),
                SecondPoint = new XYZ(origin.X + widthMm, origin.Y, 0),
                DefinitionPoint = new XYZ(origin.X + widthMm, origin.Y - 12.0 * scale, 0),
                Rotation = 0.0,
                Style = ds,
                Layer = lyrDim
            };
            PrimitiveBuilder.FinalizeDimension(doc, dimW, scale);
            Emit(dimW);

            var dimH = new DimensionLinear
            {
                FirstPoint = new XYZ(origin.X, origin.Y, 0),
                SecondPoint = new XYZ(origin.X, origin.Y + heightMm, 0),
                DefinitionPoint = new XYZ(origin.X - 12.0 * scale, origin.Y + heightMm, 0),
                Rotation = Math.PI * 0.5,
                Style = ds,
                Layer = lyrDim
            };
            PrimitiveBuilder.FinalizeDimension(doc, dimH, scale);
            Emit(dimH);

            // Section rebar callout leaders (Поз. 1 top, Поз. 2 bottom, Поз. 3 stirrup)
            void EmitRebarLeader(XY target, XY landing, string topTxt, string subTxt)
            {
                var lSpec = new JObject
                {
                    ["target"] = new JArray(target.X, target.Y),
                    ["landing"] = new JArray(landing.X, landing.Y),
                    ["text"] = topTxt,
                    ["under_text"] = subTxt,
                    ["arrow"] = "dot",
                    ["layer"] = lyrDim.Name
                };
                foreach (var e in PrimitiveBuilder.BuildGostLeader(doc, lSpec, scale))
                    Emit(e);
            }

            // A thin slab leaves no room between the leaders: they stand at least 9 mm of paper apart.
            double leaderStep = Math.Max(heightMm * 0.5 + 4.0 * scale, 9.0 * scale), leaderMid = origin.Y + heightMm * 0.5;
            EmitRebarLeader(topPts.Last(), new XY(origin.X + widthMm + 12.0 * scale, leaderMid + leaderStep),
                $"Поз. 1: {topCount}Ø{topDiam:0} {topCls}", $"L={barCutLenMm:0} мм");
            EmitRebarLeader(new XY(stX0 + stW, origin.Y + heightMm * 0.5), new XY(origin.X + widthMm + 12.0 * scale, origin.Y + heightMm * 0.5),
                $"Поз. 3: Ø{stDiam:0} {stCls}", $"Хомут ш.{stStep:0}");
            EmitRebarLeader(botPts.Last(), new XY(origin.X + widthMm + 12.0 * scale, leaderMid - leaderStep),
                $"Поз. 2: {botCount}Ø{botDiam:0} {botCls}", $"L={barCutLenMm:0} мм");

            Emit(new TextEntity($"Сечение 1-1 ({(elemName.Length > 0 ? elemName + ", " : "")}{concreteClass})")
            {
                InsertPoint = new XYZ(origin.X + widthMm * 0.5, origin.Y + Math.Max(heightMm + 14.0 * scale, heightMm * 0.5 + leaderStep + 6.0 * scale), 0),
                AlignmentPoint = new XYZ(origin.X + widthMm * 0.5, origin.Y + Math.Max(heightMm + 14.0 * scale, heightMm * 0.5 + leaderStep + 6.0 * scale), 0),
                Height = 3.5 * scale,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts,
                Layer = lyrText
            });

            // --- B. Longitudinal Elevation View (TRUE 1:1 span up to 9000 mm; GOST 2.303 zigzag break ONLY for longer spans!) ---
            double elevGap = Math.Max(widthMm + 62.0 * scale, 85.0 * scale);
            double elevX = origin.X + elevGap;
            bool compressedBreak = lengthMm > 9000.0;
            double drawSpan = compressedBreak ? Math.Max(heightMm * 5.0, 4200.0) : lengthMm;
            double topBarY = origin.Y + heightMm - coverMm - stDiam - topDiam * 0.5;
            double botBarY = origin.Y + coverMm + stDiam + botDiam * 0.5;

            if (!compressedBreak)
            {
                // True-proportion longitudinal beam envelope with exact real stirrup spacing!
                Emit(MakeRectPoly(elevX, origin.Y, drawSpan, heightMm, lyrConc));

                var topLine = new LwPolyline { Layer = lyrRebar, ConstantWidth = Math.Max(6.0, topDiam * 0.55) };
                topLine.Vertices.Add(new LwPolyline.Vertex(new XY(elevX + coverMm, topBarY)));
                topLine.Vertices.Add(new LwPolyline.Vertex(new XY(elevX + drawSpan - coverMm, topBarY)));
                Emit(topLine);

                var botLine = new LwPolyline { Layer = lyrRebar, ConstantWidth = Math.Max(6.0, botDiam * 0.55) };
                botLine.Vertices.Add(new LwPolyline.Vertex(new XY(elevX + coverMm, botBarY)));
                botLine.Vertices.Add(new LwPolyline.Vertex(new XY(elevX + drawSpan - coverMm, botBarY)));
                Emit(botLine);

                int realStirrups = (int)Math.Ceiling(Math.Max(1.0, (lengthMm - 2.0 * coverMm) / stStep));
                double actualStep = (drawSpan - 2.0 * coverMm) / Math.Max(1, realStirrups);
                for (int s = 0; s <= realStirrups; s++)
                {
                    double sx = elevX + coverMm + s * actualStep;
                    Emit(new Line(new XYZ(sx, origin.Y + coverMm, 0), new XYZ(sx, origin.Y + heightMm - coverMm, 0)) { Layer = lyrStirrup });
                }
            }
            else
            {
                // Compressed girder (> 9 m) with proper GOST 2.303 zigzag break gap in the middle!
                double halfL = drawSpan * 0.44;
                double gapW = drawSpan - 2.0 * halfL;
                double leftBreakX = elevX + halfL;
                double rightBreakX = elevX + halfL + gapW;

                void DrawHalfSegment(double segX, double segW, bool breakOnRight)
                {
                    // Concrete top, bottom, and solid outer end
                    Emit(new Line(new XYZ(segX, origin.Y, 0), new XYZ(segX + segW, origin.Y, 0)) { Layer = lyrConc });
                    Emit(new Line(new XYZ(segX, origin.Y + heightMm, 0), new XYZ(segX + segW, origin.Y + heightMm, 0)) { Layer = lyrConc });
                    double endX = breakOnRight ? segX : (segX + segW);
                    Emit(new Line(new XYZ(endX, origin.Y, 0), new XYZ(endX, origin.Y + heightMm, 0)) { Layer = lyrConc });

                    // GOST 2.303 zigzag break line at cut edge
                    double bx = breakOnRight ? (segX + segW) : segX;
                    double zig = Math.Min(heightMm * 0.14, 90.0);
                    var zPl = new LwPolyline { Layer = lyrDim };
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx, origin.Y - 40.0)));
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx, origin.Y + heightMm * 0.36)));
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx - zig, origin.Y + heightMm * 0.45)));
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx + zig, origin.Y + heightMm * 0.55)));
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx, origin.Y + heightMm * 0.64)));
                    zPl.Vertices.Add(new LwPolyline.Vertex(new XY(bx, origin.Y + heightMm + 40.0)));
                    Emit(zPl);

                    double barX0 = breakOnRight ? (segX + coverMm) : segX;
                    double barX1 = breakOnRight ? (segX + segW) : (segX + segW - coverMm);
                    var tl = new LwPolyline { Layer = lyrRebar, ConstantWidth = Math.Max(6.0, topDiam * 0.55) };
                    tl.Vertices.Add(new LwPolyline.Vertex(new XY(barX0, topBarY)));
                    tl.Vertices.Add(new LwPolyline.Vertex(new XY(barX1, topBarY)));
                    Emit(tl);
                    var bl = new LwPolyline { Layer = lyrRebar, ConstantWidth = Math.Max(6.0, botDiam * 0.55) };
                    bl.Vertices.Add(new LwPolyline.Vertex(new XY(barX0, botBarY)));
                    bl.Vertices.Add(new LwPolyline.Vertex(new XY(barX1, botBarY)));
                    Emit(bl);

                    int stCnt = Math.Max(3, (int)Math.Floor((barX1 - barX0) / stStep));
                    double sp = (barX1 - barX0) / Math.Max(1, stCnt);
                    for (int s = 0; s <= stCnt; s++)
                    {
                        double sx = barX0 + s * sp;
                        Emit(new Line(new XYZ(sx, origin.Y + coverMm, 0), new XYZ(sx, origin.Y + heightMm - coverMm, 0)) { Layer = lyrStirrup });
                    }
                }
                DrawHalfSegment(elevX, halfL, breakOnRight: true);
                DrawHalfSegment(rightBreakX, halfL, breakOnRight: false);
            }

            void Mark(MText m) { AnnotationLayoutSolver.Pin(m); Emit(m); } // the number belongs to its arrow
            // GOST Section Cut Symbol "1 — 1" on longitudinal view (at 28% span, looking right)
            double cutX = elevX + drawSpan * 0.28;
            double cutStub = Math.Max(95.0, heightMm * 0.24);
            double cutGap = Math.Max(85.0, heightMm * 0.18);
            var cutTop = new LwPolyline { Layer = lyrConc, ConstantWidth = Math.Max(14.0, 0.8 * scale) };
            cutTop.Vertices.Add(new LwPolyline.Vertex(new XY(cutX, origin.Y + heightMm + cutGap)));
            cutTop.Vertices.Add(new LwPolyline.Vertex(new XY(cutX, origin.Y + heightMm + cutGap + cutStub)));
            Emit(cutTop);
            var cutBot = new LwPolyline { Layer = lyrConc, ConstantWidth = Math.Max(14.0, 0.8 * scale) };
            cutBot.Vertices.Add(new LwPolyline.Vertex(new XY(cutX, origin.Y - cutGap)));
            cutBot.Vertices.Add(new LwPolyline.Vertex(new XY(cutX, origin.Y - cutGap - cutStub)));
            Emit(cutBot);
            // Section view direction arrows & labels "1" (masked MText so solver keeps them anchored to arrows!)
            double arrLen = Math.Max(120.0, 4.5 * scale);
            double topArrY = origin.Y + heightMm + cutGap + cutStub * 0.65;
            double botArrY = origin.Y - cutGap - cutStub * 0.65;
            Emit(new Line(new XYZ(cutX, topArrY, 0), new XYZ(cutX + arrLen, topArrY, 0)) { Layer = lyrDim });
            Emit(new Line(new XYZ(cutX, botArrY, 0), new XYZ(cutX + arrLen, botArrY, 0)) { Layer = lyrDim });
            Mark(new MText("1")
            {
                InsertPoint = new XYZ(cutX + arrLen + 2.5 * scale, topArrY, 0),
                Height = 3.2 * scale,
                AttachmentPoint = AttachmentPointType.MiddleLeft,
                Style = ts, Layer = lyrText,
                BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor, BackgroundScale = 1.1
            });
            Mark(new MText("1")
            {
                InsertPoint = new XYZ(cutX + arrLen + 2.5 * scale, botArrY, 0),
                Height = 3.2 * scale,
                AttachmentPoint = AttachmentPointType.MiddleLeft,
                Style = ts, Layer = lyrText,
                BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor, BackgroundScale = 1.1
            });

            // Elevation overall length dimension (exact geometric match when !compressedBreak, zero audit warning!)
            var dimL = new DimensionLinear
            {
                FirstPoint = new XYZ(elevX, origin.Y, 0),
                SecondPoint = new XYZ(elevX + drawSpan, origin.Y, 0),
                DefinitionPoint = new XYZ(elevX + drawSpan, origin.Y - Math.Max(14.0 * scale, cutGap + cutStub + 4.0 * scale), 0),
                Rotation = 0.0,
                Text = compressedBreak ? lengthMm.ToString("0", inv) : "",
                Style = ds,
                Layer = lyrDim
            };
            PrimitiveBuilder.FinalizeDimension(doc, dimL, scale);
            Emit(dimL);

            Emit(new TextEntity($"Схема армирования{(elemName.Length > 0 ? " " + elemName : "")} (L={lengthMm:0} мм, хомуты ш.{stStep:0})")
            {
                InsertPoint = new XYZ(elevX + drawSpan * 0.5, origin.Y + heightMm + Math.Max(16.0 * scale, cutGap + cutStub + 6.0 * scale), 0),
                AlignmentPoint = new XYZ(elevX + drawSpan * 0.5, origin.Y + heightMm + Math.Max(16.0 * scale, cutGap + cutStub + 6.0 * scale), 0),
                Height = 3.5 * scale,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts,
                Layer = lyrText
            });

            // --- C. Exact GOST 34028 Steel Mass Calculation -> ВРС (ГОСТ 21.501) + Спецификация арматуры in Paper Space! ---
            if (outDeferredPaperTables != null && (spec.Value<bool?>("build_vrs_table") ?? true))
            {
                double KgPerM(double dMm) => 0.006165375 * dMm * dMm; // exact π/4 * d² * 7850 kg/m³

                double topLenM = barCutLenMm / 1000.0;
                double botLenM = topLenM;
                double stPerimM = (2.0 * (stW + stH) + 20.0 * stDiam) / 1000.0; // perimeter + 2x 10d hooks
                int stCount = (int)Math.Ceiling(Math.Max(1.0, (lengthMm - 2.0 * coverMm) / stStep)) + 1;

                double topUnitKg = Math.Round(topLenM * KgPerM(topDiam), 2);
                double botUnitKg = Math.Round(botLenM * KgPerM(botDiam), 2);
                double stUnitKg = Math.Round(stPerimM * KgPerM(stDiam), 2);

                double topTotKg = Math.Round(topUnitKg * topCount, 1);
                double botTotKg = Math.Round(botUnitKg * botCount, 1);
                double stTotKg = Math.Round(stUnitKg * stCount, 1);
                double grandKg = Math.Round(topTotKg + botTotKg + stTotKg, 1);

                // 1. Спецификация арматуры
                var specRows = new JArray
                {
                    new JArray("1", $"Ø{topDiam:0} {topCls} ГОСТ 34028, L={topLenM * 1000:0}", topCount.ToString(inv), topUnitKg.ToString("0.00", inv).Replace('.', ','), topTotKg.ToString("0.0", inv).Replace('.', ',')),
                    new JArray("2", $"Ø{botDiam:0} {botCls} ГОСТ 34028, L={botLenM * 1000:0}", botCount.ToString(inv), botUnitKg.ToString("0.00", inv).Replace('.', ','), botTotKg.ToString("0.0", inv).Replace('.', ',')),
                    new JArray("3", $"Ø{stDiam:0} {stCls} (хомут {stW:0}×{stH:0}), L={stPerimM * 1000:0}", stCount.ToString(inv), stUnitKg.ToString("0.00", inv).Replace('.', ','), stTotKg.ToString("0.0", inv).Replace('.', ',')),
                    new JArray("", $"Бетон класса {concreteClass}, м³", Math.Round(widthMm * heightMm * lengthMm / 1e9, 2).ToString("0.00", inv).Replace('.', ','), "—", "—")
                };
                outDeferredPaperTables.Add(new JObject
                {
                    ["title"] = elemName.Length > 0 ? $"Спецификация на элемент {elemName}" : "Спецификация",
                    ["dock"] = "top_right",
                    ["headers"] = new JArray("Поз.", "Наименование", "Кол.", "Масса ед., кг", "Всего, кг"),
                    ["col_widths"] = new JArray(12, 68, 16, 22, 22),
                    ["rows"] = specRows
                });

                // 2. Ведомость расхода стали (ВРС, ГОСТ 21.501) grouped by steel class & diameter
                var vrsMap = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
                void AddVrs(string cls, double d, double kg)
                {
                    string k = $"{cls} Ø{d:0}";
                    vrsMap[k] = (vrsMap.TryGetValue(k, out double old) ? old : 0.0) + kg;
                }
                AddVrs(topCls, topDiam, topTotKg);
                AddVrs(botCls, botDiam, botTotKg);
                AddVrs(stCls, stDiam, stTotKg);

                var vrsHeaders = new JArray("Марка эл.");
                var vrsRow = new JArray(elemName);
                var vrsWidths = new JArray(26);
                foreach (var kv in vrsMap.OrderBy(k => k.Key))
                {
                    vrsHeaders.Add(kv.Key);
                    vrsRow.Add(kv.Value.ToString("0.0", inv).Replace('.', ','));
                    vrsWidths.Add(22);
                }
                vrsHeaders.Add("Всего, кг");
                vrsRow.Add(grandKg.ToString("0.0", inv).Replace('.', ','));
                vrsWidths.Add(24);

                outDeferredPaperTables.Add(new JObject
                {
                    ["title"] = "Ведомость расхода стали на элемент, кг (ГОСТ 21.501)",
                    ["dock"] = "top_right",
                    ["headers"] = vrsHeaders,
                    ["col_widths"] = vrsWidths,
                    ["rows"] = new JArray { vrsRow }
                });
            }

            return created;
        }

        private static List<Entity> GenerateKmSteelJoint(
            CadDocument doc, BlockRecord targetBlock, JObject spec, double modelScale, IList<JObject> outDeferredPaperTables)
        {
            var created = new List<Entity>();
            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], Math.Min(modelScale, 10.0)));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            var inv = CultureInfo.InvariantCulture;

            var lyrSteel = GostStandards.EnsureLayer(doc, "КМ_Металл", 7, 0.50);
            var lyrHidden = GostStandards.EnsureLayer(doc, "КМ_Невидимые", 8, 0.20, "DASHED");
            var lyrAxis = GostStandards.EnsureLayer(doc, "СПДС_Оси", 1, 0.18, "DASHDOT");
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 2, 0.20);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);
            var ds = GostStandards.EnsureGostDimStyle(doc, scale);

            void Emit(Entity e) { if (e != null) { targetBlock.Entities.Add(e); created.Add(e); } }

            double colW = BuildNotes.Size(spec, 250.0, "Ширина колонны, мм", "column_width_mm");
            double colH = BuildNotes.Size(spec, 900.0, "Высота участка колонны, мм", "column_height_mm");
            double beamH = BuildNotes.Size(spec, 300.0, "Высота балки, мм", "beam_height_mm");
            double beamLen = BuildNotes.Size(spec, 650.0, "Длина участка балки, мм", "beam_length_mm");
            double flangeT = BuildNotes.Size(spec, 14.0, "Толщина полки, мм", "flange_mm");
            double gussetW = BuildNotes.Size(spec, 220.0, "Ширина фасонки, мм", "gusset_width_mm");
            double gussetH = BuildNotes.Size(spec, 340.0, "Высота фасонки, мм", "gusset_height_mm");
            double gussetT = BuildNotes.Size(spec, 12.0, "Толщина фасонки, мм", "gusset_thickness_mm");
            string steelGrade = BuildNotes.Text(spec, "С255", "Марка стали", "steel_grade");

            // 1. Vertical Steel Column (I-beam elevation: outer flanges + inner flange lines + axis)
            Emit(MakeRectPoly(origin.X, origin.Y, colW, colH, lyrSteel));
            Emit(new Line(new XYZ(origin.X + flangeT, origin.Y, 0), new XYZ(origin.X + flangeT, origin.Y + colH, 0)) { Layer = lyrSteel });
            Emit(new Line(new XYZ(origin.X + colW - flangeT, origin.Y, 0), new XYZ(origin.X + colW - flangeT, origin.Y + colH, 0)) { Layer = lyrSteel });
            Emit(new Line(new XYZ(origin.X + colW * 0.5, origin.Y - 40, 0), new XYZ(origin.X + colW * 0.5, origin.Y + colH + 40, 0)) { Layer = lyrAxis, LineTypeScale = scale });

            // 2. Gusset / End-Plate (Фасонка) welded to right column flange
            double midY = origin.Y + colH * 0.5;
            double gx0 = origin.X + colW;
            double gy0 = midY - gussetH * 0.5;
            Emit(MakeRectPoly(gx0, gy0, gussetW, gussetH, lyrSteel));

            // 3. Horizontal Steel Beam (I-beam) bolted to gusset plate
            double bx0 = gx0 + 18.0;
            double by0 = midY - beamH * 0.5;
            Emit(MakeRectPoly(bx0, by0, beamLen, beamH, lyrSteel));
            Emit(new Line(new XYZ(bx0, by0 + flangeT, 0), new XYZ(bx0 + beamLen, by0 + flangeT, 0)) { Layer = lyrSteel });
            Emit(new Line(new XYZ(bx0, by0 + beamH - flangeT, 0), new XYZ(bx0 + beamLen, by0 + beamH - flangeT, 0)) { Layer = lyrSteel });
            Emit(new Line(new XYZ(bx0 - 30, midY, 0), new XYZ(bx0 + beamLen + 30, midY, 0)) { Layer = lyrAxis, LineTypeScale = scale });

            // 4. Bolt Group (Болтовое соединение M20 кл. 8.8)
            var boltObj = spec["bolts"] as JObject;
            int bRows = Math.Max(1, (int)BuildNotes.Size(boltObj, 3, "Рядов болтов", "rows"));
            int bCols = Math.Max(1, (int)BuildNotes.Size(boltObj, 2, "Болтов в ряду", "cols"));
            double pitchX = BuildNotes.Size(boltObj, 70.0, "Шаг болтов по X, мм", "pitch_x");
            double pitchY = BuildNotes.Size(boltObj, 80.0, "Шаг болтов по Y, мм", "pitch_y");
            double boltD = BuildNotes.Size(boltObj, 20.0, "Диаметр болтов, мм", "diameter_mm");
            string boltGrade = BuildNotes.Text(boltObj, "8.8", "Класс прочности болтов", "grade");

            double bStartX = gx0 + (gussetW - (bCols - 1) * pitchX) * 0.5 + 8.0;
            double bStartY = midY - (bRows - 1) * pitchY * 0.5;
            for (int r = 0; r < bRows; r++)
            {
                double by = bStartY + r * pitchY;
                Emit(new Line(new XYZ(bStartX - 25, by, 0), new XYZ(bStartX + (bCols - 1) * pitchX + 25, by, 0)) { Layer = lyrAxis, LineTypeScale = scale });
                for (int c = 0; c < bCols; c++)
                {
                    double bx = bStartX + c * pitchX;
                    if (r == 0)
                        Emit(new Line(new XYZ(bx, bStartY - 25, 0), new XYZ(bx, bStartY + (bRows - 1) * pitchY + 25, 0)) { Layer = lyrAxis, LineTypeScale = scale });
                    Emit(new Circle { Center = new XYZ(bx, by, 0), Radius = boltD * 0.5, Layer = lyrSteel });
                    Emit(new Circle { Center = new XYZ(bx, by, 0), Radius = boltD * 0.85, Layer = lyrHidden, LineTypeScale = scale });
                }
            }

            // 5. GOST 2.312 Fillet Weld Mark on column-to-gusset vertical weld
            double weldK = PrimitiveBuilder.ToDouble(spec["weld_leg_mm"], 8.0);
            var weldBlk = GostSymbols.EnsureSymbolBlock(doc, "KM_WELD_MARK");
            if (weldBlk != null)
            {
                Emit(GostSymbols.CreateBlockInsert(
                    weldBlk, new XYZ(gx0, gy0 + gussetH * 0.82, 0), lyrDim,
                    scale, scale, 0.0,
                    new Dictionary<string, string> { ["TAG"] = $"{weldK:0} ГОСТ 5264-80" }));
            }

            // Bolt pitch & beam height dimensions
            if (bRows > 1)
            {
                var dPy = new DimensionLinear
                {
                    FirstPoint = new XYZ(bStartX, bStartY, 0),
                    SecondPoint = new XYZ(bStartX, bStartY + pitchY, 0),
                    DefinitionPoint = new XYZ(gx0 + gussetW + 45.0, bStartY + pitchY, 0),
                    Rotation = Math.PI * 0.5,
                    Style = ds,
                    Layer = lyrDim
                };
                PrimitiveBuilder.FinalizeDimension(doc, dPy, scale);
                Emit(dPy);
            }
            var dBeam = new DimensionLinear
            {
                FirstPoint = new XYZ(bx0 + beamLen, by0, 0),
                SecondPoint = new XYZ(bx0 + beamLen, by0 + beamH, 0),
                DefinitionPoint = new XYZ(bx0 + beamLen + 14.0 * scale, by0 + beamH, 0),
                Rotation = Math.PI * 0.5,
                Style = ds,
                Layer = lyrDim
            };
            PrimitiveBuilder.FinalizeDimension(doc, dBeam, scale);
            Emit(dBeam);

            string title = (spec.Value<string>("title") ?? $"Узел КМ: шарнирное опирание балки ({steelGrade})").Trim();
            Emit(new TextEntity($"{title} (М 1:{scale:0})")
            {
                InsertPoint = new XYZ(origin.X + (colW + beamLen) * 0.5, origin.Y + colH + 12.0 * scale, 0),
                AlignmentPoint = new XYZ(origin.X + (colW + beamLen) * 0.5, origin.Y + colH + 12.0 * scale, 0),
                Height = 3.6 * scale,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts,
                Layer = lyrText
            });

            if (outDeferredPaperTables != null)
            {
                double gussetKg = Math.Round((gussetW * gussetH * gussetT / 1e9) * 7850.0, 1);
                int totalBolts = bRows * bCols;
                outDeferredPaperTables.Add(new JObject
                {
                    ["title"] = "Спецификация металлопроката узла (КМ)",
                    ["dock"] = "top_right",
                    ["headers"] = new JArray("Поз.", "Профиль / изделие", "Сталь / ГОСТ", "Кол.", "Масса, кг"),
                    ["col_widths"] = new JArray(12, 54, 34, 14, 20),
                    ["rows"] = new JArray
                    {
                        new JArray("1", $"Двутавр колонны h={colW:0}", $"{steelGrade} ГОСТ 27772", "1", "—"),
                        new JArray("2", $"Двутавр балки h={beamH:0}", $"{steelGrade} ГОСТ 27772", "1", "—"),
                        new JArray("3", $"Фасонка −{gussetT:0}×{gussetW:0}×{gussetH:0}", $"{steelGrade} ГОСТ 19903", "1", gussetKg.ToString("0.0", inv).Replace('.', ',')),
                        new JArray("4", $"Болт M{boltD:0} кл.{boltGrade} с гайкой и шайбой", "ГОСТ 7798-70", totalBolts.ToString(inv), Math.Round(totalBolts * 0.32, 1).ToString("0.0", inv).Replace('.', ','))
                    }
                });
            }

            return created;
        }

        // ==================== HELPERS ====================

        private static LwPolyline MakeRectPoly(double x, double y, double w, double h, Layer layer)
        {
            var pl = new LwPolyline { IsClosed = true, Layer = layer };
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y + h)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y + h)));
            return pl;
        }

        private static void EmitDot(XY pt, double radius, Layer layer, Action<Entity> emit)
        {
            emit(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = radius, Layer = layer });
            var h = PrimitiveBuilder.BuildHatchFromRings(
                GeometryMath2D.SampleArc(pt, radius, 0, 2 * Math.PI, true, 12), null, "SOLID", 1.0);
            if (h != null) { h.Layer = layer; emit(h); }
        }

        private static void EmitFilledBarDot(XY pt, double radius, Layer layer, Action<Entity> emit)
        {
            emit(new Circle { Center = new XYZ(pt.X, pt.Y, 0), Radius = radius, Layer = layer });
            var h = PrimitiveBuilder.BuildHatchFromRings(
                GeometryMath2D.SampleArc(pt, radius, 0, 2 * Math.PI, true, 14), null, "SOLID", 1.0);
            if (h != null) { h.Layer = layer; emit(h); }
        }

        private static void EmitBreakLine(XY a, XY b, Layer layer, double scale, Action<Entity> emit)
        {
            double len = GeometryMath2D.Distance(a, b);
            if (len < 1.0) return;
            double ux = (b.X - a.X) / len, uy = (b.Y - a.Y) / len;
            double nx = -uy, ny = ux;
            double mid = len * 0.5;
            double zig = Math.Min(len * 0.08, 2.2 * scale);
            var pl = new LwPolyline { Layer = layer };
            pl.Vertices.Add(new LwPolyline.Vertex(a));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(a.X + ux * (mid - zig), a.Y + uy * (mid - zig))));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(a.X + ux * (mid - zig * 0.3) + nx * zig * 1.1, a.Y + uy * (mid - zig * 0.3) + ny * zig * 1.1)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(a.X + ux * (mid + zig * 0.3) - nx * zig * 1.1, a.Y + uy * (mid + zig * 0.3) - ny * zig * 1.1)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(a.X + ux * (mid + zig), a.Y + uy * (mid + zig))));
            pl.Vertices.Add(new LwPolyline.Vertex(b));
            emit(pl);
        }

        private static string GuessGostHatch(string layerName)
        {
            string u = (layerName ?? "").ToUpperInvariant();
            if (u.Contains("КИРПИЧ") || u.Contains("BRICK")) return "BRICK";
            if (u.Contains("УТЕПЛ") || u.Contains("ВАТ") || u.Contains("ПЕНО") || u.Contains("INSUL")) return "INSULATION";
            if (u.Contains("ЖЕЛЕЗОБЕТОН") || u.Contains("Ж/Б") || u.Contains("ПЛИТ")) return "REINFORCED_CONCRETE";
            if (u.Contains("БЕТОН") || u.Contains("СТЯЖК") || u.Contains("ШТУКАТУР")) return "CONCRETE";
            if (u.Contains("ГРАВ") || u.Contains("ЩЕБЕН") || u.Contains("ПЕСОК")) return "GRAVEL";
            if (u.Contains("ДЕРЕВ") || u.Contains("БРУС") || u.Contains("ДОСК")) return "WOOD";
            if (u.Contains("ГРУНТ") || u.Contains("ЗЕМЛ")) return "SOIL";
            if (u.Contains("МЕТАЛ") || u.Contains("СТАЛ")) return "STEEL";
            if (u.Contains("ГИДРО") || u.Contains("ПАРО") || u.Contains("МЕМБРАН")) return "SOLID";
            return "ANSI31";
        }
    }
}
