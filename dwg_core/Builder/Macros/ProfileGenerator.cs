using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Parametric GOST longitudinal utility network profile generator (ГОСТ 21.604 / 21.704):
    /// - Draws profiles directly in Paper/Sheet millimeters according to horizontal (e.g. 1:500)
    ///   and vertical (e.g. 1:100) GOST scales;
    /// - Builds the standard 7-row GOST profile footer table ("подвал профиля": грунт, отметки земли,
    ///   отметки лотка/трубы, глубина заложения, уклон/длина, расстояния, колодцы/пикеты);
    /// - Draws vertical datum scale ruler, ground surface with GOST 2.306 SOIL hatch,
    ///   design pipe double-contour, vertical manholes/wells, and crossing utilities.
    /// </summary>
    internal static class ProfileGenerator
    {
        private sealed class ProfileStation
        {
            public string Picket;
            public string WellName;
            public double ChainageM; // cumulative horizontal distance in meters
            public double GroundElevM;
            public double PipeElevM;
            public string Soil;
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            var stArr = spec["stations"] as JArray ?? spec["points"] as JArray;
            if (stArr == null || stArr.Count < 2) return created;

            double hScale = GostStandards.ParseScaleDenominator(spec["h_scale"]?.ToString(), 500.0); // 1:500 -> 1 m = 2 mm
            double vScale = GostStandards.ParseScaleDenominator(spec["v_scale"]?.ToString(), 100.0); // 1:100 -> 1 m = 10 mm
            double mmPerMeterX = 1000.0 / Math.Max(1.0, hScale);
            double mmPerMeterY = 1000.0 / Math.Max(1.0, vScale);

            double pipeDiamMm = PrimitiveBuilder.ToDouble(spec["pipe_diameter_mm"] ?? spec["diameter_mm"], 200.0);
            string networkLabel = spec.Value<string>("network_name") ?? spec.Value<string>("system") ?? "К1";
            string title = (spec.Value<string>("title") ?? $"Продольный профиль сети {networkLabel} (Мг 1:{hScale:0}, Мв 1:{vScale:0})").Trim();
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);

            var stations = new List<ProfileStation>();
            double cumM = 0.0;
            int idx = 0;
            foreach (var st in stArr.OfType<JObject>())
            {
                if (st["chainage_m"] != null || st["x_m"] != null || st["dist_m"] != null)
                    cumM = PrimitiveBuilder.ToDouble(st["chainage_m"] ?? st["x_m"] ?? st["dist_m"]);
                else if (idx > 0)
                    cumM += PrimitiveBuilder.ToDouble(st["step_m"] ?? st["span_m"], 25.0);

                double gElev = PrimitiveBuilder.ToDouble(st["ground_elev"] ?? st["ground"], 100.0);
                double pElev = PrimitiveBuilder.ToDouble(st["pipe_elev"] ?? st["invert_elev"] ?? st["design_elev"], gElev - 1.8);

                stations.Add(new ProfileStation
                {
                    Picket = st.Value<string>("picket") ?? $"ПК{ (int)(cumM / 100) }+{(cumM % 100):00}",
                    WellName = st.Value<string>("well") ?? st.Value<string>("manhole") ?? "",
                    ChainageM = cumM,
                    GroundElevM = gElev,
                    PipeElevM = pElev,
                    Soil = st.Value<string>("soil") ?? ""
                });
                idx++;
            }

            stations.Sort((a, b) => a.ChainageM.CompareTo(b.ChainageM));
            double startChainM = stations.First().ChainageM;

            double minElev = stations.Min(s => Math.Min(s.GroundElevM, s.PipeElevM));
            double maxElev = stations.Max(s => Math.Max(s.GroundElevM, s.PipeElevM));
            double datumM = spec["datum_elev"] != null
                ? PrimitiveBuilder.ToDouble(spec["datum_elev"])
                : Math.Floor(minElev - 2.0);

            var lyrTable = GostStandards.EnsureLayer(doc, "СПДС_Таблицы", 7, 0.45);
            var lyrThin = GostStandards.EnsureLayer(doc, "СПДС_Штамп_Тонкие", 8, 0.18);
            var lyrGround = GostStandards.EnsureLayer(doc, "ГП_Земля", 3, 0.35);
            var lyrNet = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "ВК_Сети", 4, 0.50);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // GOST Profile Footer geometry:
            // Left header column width = 65 mm, profile starts at xPlot0 = origin.X + 65
            const double HeaderW = 65.0;
            double[] rowHeights = { 10.0, 15.0, 15.0, 15.0, 15.0, 10.0, 10.0 }; // Total footer height = 90 mm
            string[] rowTitles =
            {
                "Характеристика грунта",
                "Отметка земли, м",
                "Отметка лотка трубы, м",
                "Глубина заложения, м",
                "Уклон, ‰ / Длина, м",
                "Расстояние, м",
                "Номера колодцев / Пикеты"
            };

            double footerTotalH = rowHeights.Sum(); // 90 mm
            double xFooterLeft = origin.X;
            double xPlot0 = origin.X + HeaderW;
            double totalLengthMm = Math.Max(40.0, (stations.Last().ChainageM - startChainM) * mmPerMeterX);
            double xFooterRight = xPlot0 + totalLengthMm + 12.0;

            double yFooterBot = origin.Y;
            double yFooterTop = origin.Y + footerTotalH;
            double yDatum = yFooterTop + 12.0; // gap between footer top and datum elevation line

            double XOf(double chainM) => xPlot0 + (chainM - startChainM) * mmPerMeterX;
            double YOf(double elevM) => yDatum + (elevM - datumM) * mmPerMeterY;

            // 1. Draw 7-row GOST Footer Table
            var footerOuter = new LwPolyline { IsClosed = true, Layer = lyrTable };
            footerOuter.Vertices.Add(new LwPolyline.Vertex(new XY(xFooterLeft, yFooterBot)));
            footerOuter.Vertices.Add(new LwPolyline.Vertex(new XY(xFooterRight, yFooterBot)));
            footerOuter.Vertices.Add(new LwPolyline.Vertex(new XY(xFooterRight, yFooterTop)));
            footerOuter.Vertices.Add(new LwPolyline.Vertex(new XY(xFooterLeft, yFooterTop)));
            Emit(footerOuter);

            Emit(new Line(new XYZ(xPlot0, yFooterBot, 0), new XYZ(xPlot0, yFooterTop, 0)) { Layer = lyrTable });

            var rowTopY = new double[rowHeights.Length];
            double curTop = yFooterTop;
            for (int r = 0; r < rowHeights.Length; r++)
            {
                rowTopY[r] = curTop;
                double rowBot = curTop - rowHeights[r];
                if (r < rowHeights.Length - 1)
                    Emit(new Line(new XYZ(xFooterLeft, rowBot, 0), new XYZ(xFooterRight, rowBot, 0)) { Layer = lyrThin });

                Emit(new TextEntity(rowTitles[r])
                {
                    InsertPoint = new XYZ(xFooterLeft + 2.0, (curTop + rowBot) * 0.5, 0),
                    AlignmentPoint = new XYZ(xFooterLeft + 2.0, (curTop + rowBot) * 0.5, 0),
                    Height = 2.5,
                    WidthFactor = 0.82,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrText
                });
                curTop = rowBot;
            }

            // Datum reference line caption
            Emit(new Line(new XYZ(xPlot0 - 10.0, yDatum, 0), new XYZ(xFooterRight, yDatum, 0)) { Layer = lyrThin });
            Emit(new TextEntity($"Усл. гор. {datumM:0.00} м")
            {
                InsertPoint = new XYZ(xFooterLeft + 2.0, yDatum, 0),
                AlignmentPoint = new XYZ(xFooterLeft + 2.0, yDatum, 0),
                Height = 2.5,
                WidthFactor = 0.82,
                HorizontalAlignment = TextHorizontalAlignment.Left,
                VerticalAlignment = TextVerticalAlignmentType.Middle,
                Style = ts,
                Layer = lyrText
            });

            // Vertical elevation scale ruler on the left
            int minTickM = (int)Math.Ceiling(datumM);
            int maxTickM = (int)Math.Ceiling(maxElev + 1.0);
            Emit(new Line(new XYZ(xPlot0 - 8.0, yDatum, 0), new XYZ(xPlot0 - 8.0, YOf(maxTickM), 0)) { Layer = lyrTable });
            for (int em = minTickM; em <= maxTickM; em++)
            {
                double ty = YOf(em);
                Emit(new Line(new XYZ(xPlot0 - 10.0, ty, 0), new XYZ(xPlot0 - 8.0, ty, 0)) { Layer = lyrTable });
                Emit(new TextEntity(em.ToString(CultureInfo.InvariantCulture))
                {
                    InsertPoint = new XYZ(xPlot0 - 11.2, ty, 0),
                    AlignmentPoint = new XYZ(xPlot0 - 11.2, ty, 0),
                    Height = 2.5,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Right,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrText
                });
            }

            // 2. Vertical ordinate guidelines, station values, and span slopes
            string Fmt2(double v) => v.ToString("0.00", CultureInfo.InvariantCulture).Replace('.', ',');

            for (int i = 0; i < stations.Count; i++)
            {
                var s = stations[i];
                double sx = XOf(s.ChainageM);
                double gy = YOf(s.GroundElevM);
                double py = YOf(s.PipeElevM);
                double depthM = s.GroundElevM - s.PipeElevM;

                // Vertical ordinate dashed line from datum up to ground
                Emit(new Line(new XYZ(sx, yDatum, 0), new XYZ(sx, gy, 0))
                {
                    Layer = lyrThin,
                    LineType = GostStandards.ResolveLineType(doc, "DASHED")
                });

                // Dividers inside footer rows 1, 2, 3, 5, 6
                Emit(new Line(new XYZ(sx, rowTopY[1], 0), new XYZ(sx, rowTopY[3] - rowHeights[3], 0)) { Layer = lyrThin });
                Emit(new Line(new XYZ(sx, rowTopY[5], 0), new XYZ(sx, yFooterBot, 0)) { Layer = lyrThin });

                // Vertical rotated numbers for Ground Elev (row 1), Pipe Elev (row 2), Depth (row 3)
                double numX = i == 0 ? sx + 3.7 : sx - 1.2; // left of the first line is the header column
                void VNum(int rowIdx, string txt)
                {
                    double cy = rowTopY[rowIdx] - rowHeights[rowIdx] * 0.5;
                    Emit(new TextEntity(txt)
                    {
                        InsertPoint = new XYZ(numX, cy, 0),
                        AlignmentPoint = new XYZ(numX, cy, 0),
                        Height = 2.5,
                        WidthFactor = 0.82,
                        Rotation = Math.PI * 0.5,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = ts,
                        Layer = lyrText
                    });
                }

                VNum(1, Fmt2(s.GroundElevM));
                VNum(2, Fmt2(s.PipeElevM));
                VNum(3, Fmt2(depthM));

                // Row 6: Well / Picket label
                string lbl = !string.IsNullOrEmpty(s.WellName) ? s.WellName : s.Picket;
                double lblRoom = (i < stations.Count - 1 ? XOf(stations[i + 1].ChainageM) : xFooterRight) - sx - 1.6;
                double lblWidth = TextMetrics.MeasureLineWidth(lbl ?? "", 2.5, 0.82);
                Emit(new TextEntity(lbl)
                {
                    InsertPoint = new XYZ(sx + 1.0, rowTopY[6] - rowHeights[6] * 0.5, 0),
                    AlignmentPoint = new XYZ(sx + 1.0, rowTopY[6] - rowHeights[6] * 0.5, 0),
                    Height = 2.5,
                    WidthFactor = lblWidth > lblRoom ? Math.Max(0.5, 0.82 * lblRoom / lblWidth) : 0.82,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrText
                });

                // Manhole vertical shaft from ground to pipe invert - 0.3 m
                if (!string.IsNullOrEmpty(s.WellName))
                {
                    double mhHalfW = 1.6; // mm on profile
                    double sumpY = YOf(s.PipeElevM - 0.3);
                    var mh = new LwPolyline { IsClosed = true, Layer = lyrTable };
                    mh.Vertices.Add(new LwPolyline.Vertex(new XY(sx - mhHalfW, sumpY)));
                    mh.Vertices.Add(new LwPolyline.Vertex(new XY(sx + mhHalfW, sumpY)));
                    mh.Vertices.Add(new LwPolyline.Vertex(new XY(sx + mhHalfW, gy + 0.6)));
                    mh.Vertices.Add(new LwPolyline.Vertex(new XY(sx - mhHalfW, gy + 0.6)));
                    Emit(mh);

                    Emit(new TextEntity(s.WellName)
                    {
                        InsertPoint = new XYZ(sx, gy + 2.5, 0),
                        AlignmentPoint = new XYZ(sx, gy + 2.5, 0),
                        Height = 2.8,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = ts,
                        Layer = lyrText
                    });
                }

                // Span cells (Row 4: Slope/Length diagonal; Row 5: Distance; Row 0: Soil)
                if (i < stations.Count - 1)
                {
                    var sNext = stations[i + 1];
                    double sxNext = XOf(sNext.ChainageM);
                    double spanM = Math.Max(0.01, sNext.ChainageM - s.ChainageM);
                    double dropM = s.PipeElevM - sNext.PipeElevM;
                    double slopePermille = Math.Abs(dropM) / spanM * 1000.0;
                    double midX = (sx + sxNext) * 0.5;

                    // Row 4 divider + GOST slope diagonal line
                    double r4Top = rowTopY[4];
                    double r4Bot = r4Top - rowHeights[4];
                    Emit(new Line(new XYZ(sxNext, r4Bot, 0), new XYZ(sxNext, r4Top, 0)) { Layer = lyrThin });

                    double diagY1 = dropM >= 0 ? r4Top : r4Bot;
                    double diagY2 = dropM >= 0 ? r4Bot : r4Top;
                    Emit(new Line(new XYZ(sx, diagY1, 0), new XYZ(sxNext, diagY2, 0)) { Layer = lyrThin });

                    // Slope above diagonal, Length below diagonal
                    Emit(new TextEntity($"{slopePermille:0.0}‰".Replace('.', ','))
                    {
                        InsertPoint = new XYZ(midX, r4Top - 3.5, 0),
                        AlignmentPoint = new XYZ(midX, r4Top - 3.5, 0),
                        Height = 2.5,
                        WidthFactor = 0.82,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrText
                    });
                    Emit(new TextEntity($"{spanM:0.0}".Replace('.', ','))
                    {
                        InsertPoint = new XYZ(midX, r4Bot + 3.5, 0),
                        AlignmentPoint = new XYZ(midX, r4Bot + 3.5, 0),
                        Height = 2.5,
                        WidthFactor = 0.82,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrText
                    });

                    // Row 5: Distance between stations
                    Emit(new TextEntity($"{spanM:0.0}".Replace('.', ','))
                    {
                        InsertPoint = new XYZ(midX, rowTopY[5] - rowHeights[5] * 0.5, 0),
                        AlignmentPoint = new XYZ(midX, rowTopY[5] - rowHeights[5] * 0.5, 0),
                        Height = 2.5,
                        WidthFactor = 0.82,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrText
                    });

                    if (!string.IsNullOrEmpty(s.Soil))
                    {
                        Emit(new TextEntity(s.Soil)
                        {
                            InsertPoint = new XYZ(midX, rowTopY[0] - rowHeights[0] * 0.5, 0),
                            AlignmentPoint = new XYZ(midX, rowTopY[0] - rowHeights[0] * 0.5, 0),
                            Height = 2.5,
                            WidthFactor = 0.82,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = ts,
                            Layer = lyrText
                        });
                    }
                }
            }

            // 3. Ground Surface Polyline + GOST 2.306 Soil Hatch Band
            var groundLine = new LwPolyline { Layer = lyrGround, LineWeight = GostStandards.MillimetersToLineWeight(0.40) };
            var soilRing = new List<XY>();
            foreach (var s in stations)
            {
                var pt = new XY(XOf(s.ChainageM), YOf(s.GroundElevM));
                groundLine.Vertices.Add(new LwPolyline.Vertex(pt));
                soilRing.Add(pt);
            }
            Emit(groundLine);

            for (int i = stations.Count - 1; i >= 0; i--)
                soilRing.Add(new XY(XOf(stations[i].ChainageM), YOf(stations[i].GroundElevM) - 3.5));

            var soilHatch = PrimitiveBuilder.BuildHatchFromRings(soilRing, null, "SOIL", 1.2);
            if (soilHatch != null) { soilHatch.Layer = lyrThin; Emit(soilHatch); }

            // 4. Design Pipe Invert + Crown Polylines
            double pipeVisualH = Math.Max(1.2, (pipeDiamMm / 1000.0) * mmPerMeterY);
            var pipeInvert = new LwPolyline { Layer = lyrNet, LineWeight = GostStandards.MillimetersToLineWeight(0.50) };
            var pipeCrown = new LwPolyline { Layer = lyrNet, LineWeight = GostStandards.MillimetersToLineWeight(0.35) };
            foreach (var s in stations)
            {
                double sx = XOf(s.ChainageM);
                double iy = YOf(s.PipeElevM);
                pipeInvert.Vertices.Add(new LwPolyline.Vertex(new XY(sx, iy)));
                pipeCrown.Vertices.Add(new LwPolyline.Vertex(new XY(sx, iy + pipeVisualH)));
            }
            Emit(pipeInvert);
            Emit(pipeCrown);

            // Pipe diameter & material callout on middle span
            int midSpan = stations.Count / 2;
            var sA = stations[Math.Max(0, midSpan - 1)];
            var sB = stations[Math.Min(stations.Count - 1, midSpan)];
            double lblX = (XOf(sA.ChainageM) + XOf(sB.ChainageM)) * 0.5;
            double lblY = (YOf(sA.PipeElevM) + YOf(sB.PipeElevM)) * 0.5 + pipeVisualH + 2.0;
            Emit(new MText($"{networkLabel} Ø{pipeDiamMm:0}")
            {
                InsertPoint = new XYZ(lblX, lblY, 0),
                Height = 2.5,
                AttachmentPoint = AttachmentPointType.BottomCenter,
                Style = ts,
                Layer = lyrText,
                BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                BackgroundScale = 1.15
            });

            // 4b. Optional Groundwater Level Line (УГВ) with standard hydro triangle
            if (spec["groundwater_elev"] != null || spec["ugv_elev"] != null)
            {
                double ugvM = PrimitiveBuilder.ToDouble(spec["groundwater_elev"] ?? spec["ugv_elev"]);
                double ugvY = YOf(ugvM);
                var lyrUgv = GostStandards.EnsureLayer(doc, "ГП_УГВ", 5, 0.25, "DASHED");
                Emit(new Line(new XYZ(xPlot0, ugvY, 0), new XYZ(xFooterRight - 6.0, ugvY, 0))
                {
                    Layer = lyrUgv,
                    LineType = GostStandards.ResolveLineType(doc, "DASHED")
                });
                double triX = xPlot0 + 14.0;
                var tri = new LwPolyline { IsClosed = true, Layer = lyrUgv };
                tri.Vertices.Add(new LwPolyline.Vertex(new XY(triX, ugvY)));
                tri.Vertices.Add(new LwPolyline.Vertex(new XY(triX - 2.0, ugvY + 2.8)));
                tri.Vertices.Add(new LwPolyline.Vertex(new XY(triX + 2.0, ugvY + 2.8)));
                Emit(tri);
                Emit(new TextEntity($"УГВ {Fmt2(ugvM)}")
                {
                    InsertPoint = new XYZ(triX + 3.0, ugvY + 1.0, 0),
                    AlignmentPoint = new XYZ(triX + 3.0, ugvY + 1.0, 0),
                    Height = 2.5,
                    WidthFactor = 0.82,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = ts,
                    Layer = lyrUgv
                });
            }

            // 4c. Directional flow/slope arrows above pipe spans
            for (int i = 0; i < stations.Count - 1; i++)
            {
                double x1 = XOf(stations[i].ChainageM), x2 = XOf(stations[i + 1].ChainageM);
                if (x2 - x1 < 18.0) continue;
                double y1 = YOf(stations[i].PipeElevM), y2 = YOf(stations[i + 1].PipeElevM);
                double mx = (x1 + x2) * 0.5;
                double my = (y1 + y2) * 0.5 + pipeVisualH + 1.4;
                double dir = stations[i].PipeElevM >= stations[i + 1].PipeElevM ? 1.0 : -1.0;
                Emit(new Line(new XYZ(mx - 4.0 * dir, my, 0), new XYZ(mx + 4.0 * dir, my, 0)) { Layer = lyrThin });
                Emit(new Line(new XYZ(mx + 4.0 * dir, my, 0), new XYZ(mx + 2.0 * dir, my + 0.9, 0)) { Layer = lyrThin });
                Emit(new Line(new XYZ(mx + 4.0 * dir, my, 0), new XYZ(mx + 2.0 * dir, my - 0.9, 0)) { Layer = lyrThin });
            }

            // 5. Optional Crossing Utilities (with optional protective steel casing sleeve + leader de-overlap!)
            if (spec["crossings"] is JArray crArr)
            {
                int crIdx = 0;
                foreach (var cr in crArr.OfType<JObject>())
                {
                    double cx = XOf(PrimitiveBuilder.ToDouble(cr["chainage_m"] ?? cr["x_m"]));
                    double elevVal = PrimitiveBuilder.ToDouble(cr["elev"] ?? cr["elev_m"]);
                    double cy = YOf(elevVal);
                    string cLbl = cr.Value<string>("label") ?? "Пересекаемая сеть";
                    double cDiam = PrimitiveBuilder.ToDouble(cr["diameter_mm"], 200.0);
                    double rPipe = Math.Max(1.0, Math.Min(3.0, (cDiam / 1000.0) * mmPerMeterY * 0.5));
                    Emit(new Circle { Center = new XYZ(cx, cy, 0), Radius = rPipe, Layer = lyrNet });

                    double casingD = PrimitiveBuilder.ToDouble(cr["casing_diameter_mm"], 0.0);
                    if (casingD > cDiam)
                    {
                        double rCas = Math.Max(rPipe + 0.8, Math.Min(4.5, (casingD / 1000.0) * mmPerMeterY * 0.5));
                        Emit(new Circle
                        {
                            Center = new XYZ(cx, cy, 0),
                            Radius = rCas,
                            Layer = lyrTable,
                            LineType = GostStandards.ResolveLineType(doc, "DASHED")
                        });
                    }

                    // Route crossing callout shelves cleanly ABOVE the ground line & consistently rightward (staggered height)
                    // so two crossing leaders NEVER point into each other or collide with manhole shafts!
                    double topGroundY = YOf(maxElev);
                    double landX = cx + 6.0;
                    double landY = Math.Max(cy + 10.0, topGroundY + 5.5 + (crIdx % 2) * 8.5);
                    var leadSpec = new JObject
                    {
                        ["target"] = new JArray(cx, cy),
                        ["landing"] = new JArray(landX, landY),
                        ["text"] = cLbl,
                        ["under_text"] = $"отм. {Fmt2(elevVal)}",
                        ["height"] = 2.5
                    };
                    foreach (var le in PrimitiveBuilder.BuildGostLeader(doc, leadSpec, 1.0))
                    {
                        le.Layer = lyrThin;
                        Emit(le);
                    }
                    crIdx++;
                }
            }

            // Profile title header (strictly above any crossing callouts!)
            double titleTopY = YOf(maxElev) + (spec["crossings"] is JArray ca && ca.Count > 0 ? 22.0 : 12.0);
            Emit(new TextEntity(title)
            {
                InsertPoint = new XYZ((xPlot0 + xFooterRight) * 0.5, titleTopY, 0),
                AlignmentPoint = new XYZ((xPlot0 + xFooterRight) * 0.5, titleTopY, 0),
                Height = 4.0,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts,
                Layer = lyrText
            });

            return created;
        }
    }
}
