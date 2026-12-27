using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// High-level procedural engineering generators for:
    /// 1) Road & Site Corridor plans (ГОСТ Р 21.508 / СП 34.13330): filleted centerline, lanes, markings,
    ///    curbs, sidewalks, shoulders, GOST 21.508 slope hachures ("бергштрихи"), PK stationing, dims & BOQ table.
    /// 2) Steel Roof/Bridge Trusses (ГОСТ 21.502 КМ): parallel, pitched (Молодечно), or arched trusses with
    ///    double-line steel profiles, centerlines, gussets, support symbols, dims, profile callouts & steel mass ВРС.
    /// </summary>
    internal static class RoadAndTrussGenerator
    {
        // =========================================================================
        // 1. ROAD CORRIDOR GENERATOR (ГП / АД)
        // =========================================================================
        public static List<Entity> GenerateRoadCorridor(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale,
            List<JObject> outPaperTables = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            double effScale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            var rawPts = PrimitiveBuilder.ParsePointList(spec["centerline"] ?? spec["points"] ?? spec["axis"]);
            if (rawPts.Count < 2)
            {
                rawPts = new List<XY>
                {
                    new XY(0, 0),
                    new XY(60000, 0),
                    new XY(105000, 35000)
                };
            }

            // Detect units (mm vs meters)
            double rawSpan = ProceduralGeometry.PolylineLength(rawPts, false);
            bool inMeters = string.Equals((spec.Value<string>("units") ?? "").Trim(), "m", StringComparison.OrdinalIgnoreCase)
                            || (spec["units"] == null && rawSpan > 0 && rawSpan < 800.0);
            double upm = inMeters ? 1.0 : 1000.0; // units per meter
            double unitScale = inMeters ? 0.001 : 1.0;

            double curveRadius = spec["radii"] is JArray || rawPts.Count < 3 ? PrimitiveBuilder.ToDouble(spec["curve_radius"] ?? spec["radius"], 15000.0 * unitScale)
                : BuildNotes.Size(spec, 15000.0 * unitScale, "Радиус кривых, ед. чертежа", "curve_radius", "radius");
            List<double> perVertexRadii = null;
            if (spec["radii"] is JArray rArr)
                perVertexRadii = rArr.Select(t => PrimitiveBuilder.ToDouble(t)).ToList();

            int lanes = Math.Max(1, Math.Min(8, spec.Value<int?>("lanes") ?? 2));
            double laneWidth = PrimitiveBuilder.ToDouble(spec["lane_width"], 3500.0 * unitScale);
            double carriageW = spec["carriageway_width"] != null
                ? PrimitiveBuilder.ToDouble(spec["carriageway_width"])
                : lanes * laneWidth;
            if (spec["carriageway_width"] == null && (spec["lanes"] == null || spec["lane_width"] == null))
                BuildNotes.Assume($"Проезжая часть: полос {lanes}, ширина полосы {laneWidth.ToString("0.###", CultureInfo.InvariantCulture)} ед. чертежа, в запросе задано не всё");
            string missing = string.Join(", ", new[] { "shoulder_width", "sidewalk_width", "curb_width", "slope_width" }.Where(k => spec[k] == null));
            if (missing.Length > 0) BuildNotes.Assume("Поперечный профиль дороги, приняты типовые размеры, в запросе не заданы: " + missing);
            double halfRoad = carriageW * 0.5;

            double shoulderW = PrimitiveBuilder.ToDouble(spec["shoulder_width"], 1500.0 * unitScale);
            double sidewalkW = PrimitiveBuilder.ToDouble(spec["sidewalk_width"], 1500.0 * unitScale);
            string swSides = (spec.Value<string>("sidewalk_sides") ?? (sidewalkW > 1e-4 ? "both" : "none")).Trim().ToLowerInvariant();
            bool swLeft = sidewalkW > 1e-4 && (swSides == "both" || swSides == "left");
            bool swRight = sidewalkW > 1e-4 && (swSides == "both" || swSides == "right");
            double curbW = (swLeft || swRight) ? PrimitiveBuilder.ToDouble(spec["curb_width"], 150.0 * unitScale) : 0.0;
            double slopeW = PrimitiveBuilder.ToDouble(spec["slope_width"], 2500.0 * unitScale);

            string roadName = (spec.Value<string>("name") ?? spec.Value<string>("title") ?? "Автодорога").Trim();
            double startPkM = PrimitiveBuilder.ToDouble(spec["start_pk_m"] ?? spec["start_m"], 0.0);

            // Ensure layers with authentic GOST GП colors & lineweights
            var lyrAxis = GostStandards.EnsureLayer(doc, "ГП_ОсьДороги", 1, 0.18, "CENTER");
            var lyrRoad = GostStandards.EnsureLayer(doc, "ГП_Дороги", 7, 0.50, "Continuous");
            var lyrMark = GostStandards.EnsureLayer(doc, "ГП_Разметка", 2, 0.25, "DASHED");
            var lyrCurb = GostStandards.EnsureLayer(doc, "ГП_Бордюр", 8, 0.25, "Continuous");
            var lyrSidewalk = GostStandards.EnsureLayer(doc, "ГП_Тротуары", 3, 0.30, "Continuous");
            var lyrShoulder = GostStandards.EnsureLayer(doc, "ГП_Обочины", 8, 0.20, "Continuous");
            var lyrSlope = GostStandards.EnsureLayer(doc, "ГП_Рельеф", 8, 0.18, "Continuous");
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 8, 0.18, "Continuous");
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25, "Continuous");

            void Emit(Entity e, Layer lyr)
            {
                if (e == null) return;
                e.Layer = lyr;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // 1. Filleted centerline (exact circular Bulge curves!)
            var clPl = ProceduralGeometry.BuildFilletedPolyline(rawPts, curveRadius, false, perVertexRadii);
            if (clPl == null || clPl.Vertices.Count < 2) return created;
            clPl.LineTypeScale = effScale;
            Emit(clPl, lyrAxis);

            var clSampled = ProceduralGeometry.SampleLwPolyline(clPl, 4.0);
            double totalLenUnits = ProceduralGeometry.PolylineLength(clSampled, false);
            double totalLenM = totalLenUnits / upm;

            // 2. Lane dividing stripes (dashed)
            if (lanes >= 2)
            {
                for (int li = 1; li < lanes; li++)
                {
                    double off = -halfRoad + (carriageW * li / lanes);
                    if (Math.Abs(off) < 1e-4)
                    {
                        // Center dividing line slightly dashed along centerline (skip duplicating axis if 2 lanes — draw on marking layer)
                        var midMark = ProceduralGeometry.OffsetLwPolyline(clPl, 0.0);
                        if (midMark != null)
                        {
                            midMark.LineTypeScale = effScale;
                            Emit(midMark, lyrMark);
                        }
                    }
                    else
                    {
                        var lMark = ProceduralGeometry.OffsetLwPolyline(clPl, off);
                        if (lMark != null)
                        {
                            lMark.LineTypeScale = effScale;
                            Emit(lMark, lyrMark);
                        }
                    }
                }
            }

            // 3. Carriageway edges (+halfRoad = left, -halfRoad = right)
            var leftEdgePl = ProceduralGeometry.OffsetLwPolyline(clPl, +halfRoad);
            var rightEdgePl = ProceduralGeometry.OffsetLwPolyline(clPl, -halfRoad);
            Emit(leftEdgePl, lyrRoad);
            Emit(rightEdgePl, lyrRoad);

            // Close carriageway start & end caps cleanly
            var leftEdgePts = ProceduralGeometry.SampleLwPolyline(leftEdgePl, 4.0);
            var rightEdgePts = ProceduralGeometry.SampleLwPolyline(rightEdgePl, 4.0);
            if (leftEdgePts.Count >= 2 && rightEdgePts.Count >= 2)
            {
                Emit(new Line(new XYZ(leftEdgePts[0].X, leftEdgePts[0].Y, 0), new XYZ(rightEdgePts[0].X, rightEdgePts[0].Y, 0)), lyrRoad);
                Emit(new Line(new XYZ(leftEdgePts[leftEdgePts.Count - 1].X, leftEdgePts[leftEdgePts.Count - 1].Y, 0),
                              new XYZ(rightEdgePts[rightEdgePts.Count - 1].X, rightEdgePts[rightEdgePts.Count - 1].Y, 0)), lyrRoad);
            }

            // 4. Curbs, Shoulders, Sidewalks
            double leftOuter = halfRoad;
            double rightOuter = halfRoad;

            if (curbW > 1e-4)
            {
                if (swLeft)
                {
                    leftOuter += curbW;
                    Emit(ProceduralGeometry.OffsetLwPolyline(clPl, +leftOuter), lyrCurb);
                }
                if (swRight)
                {
                    rightOuter += curbW;
                    Emit(ProceduralGeometry.OffsetLwPolyline(clPl, -rightOuter), lyrCurb);
                }
            }

            if (shoulderW > 1e-4)
            {
                leftOuter += shoulderW;
                rightOuter += shoulderW;
                Emit(ProceduralGeometry.OffsetLwPolyline(clPl, +leftOuter), lyrShoulder);
                Emit(ProceduralGeometry.OffsetLwPolyline(clPl, -rightOuter), lyrShoulder);
            }

            if (swLeft)
            {
                leftOuter += sidewalkW;
                var pl = ProceduralGeometry.OffsetLwPolyline(clPl, +leftOuter);
                Emit(pl, lyrSidewalk);
            }
            if (swRight)
            {
                rightOuter += sidewalkW;
                var pl = ProceduralGeometry.OffsetLwPolyline(clPl, -rightOuter);
                Emit(pl, lyrSidewalk);
            }

            // 5. Embankment / Cut Slopes with GOST 21.508 бергштрихи
            double leftTotal = leftOuter;
            double rightTotal = rightOuter;
            if (slopeW > 1e-4)
            {
                var leftTopPts = ProceduralGeometry.OffsetPolyline(clSampled, +leftOuter, false);
                leftTotal = leftOuter + slopeW;
                var leftToePl = ProceduralGeometry.OffsetLwPolyline(clPl, +leftTotal);
                var leftToePts = ProceduralGeometry.SampleLwPolyline(leftToePl, 4.0);
                Emit(leftToePl, lyrSlope);

                var rightTopPts = ProceduralGeometry.OffsetPolyline(clSampled, -rightOuter, false);
                rightTotal = rightOuter + slopeW;
                var rightToePl = ProceduralGeometry.OffsetLwPolyline(clPl, -rightTotal);
                var rightToePts = ProceduralGeometry.SampleLwPolyline(rightToePl, 4.0);
                Emit(rightToePl, lyrSlope);

                double hachStep = Math.Max(totalLenUnits / 85.0, 2.2 * effScale);
                foreach (var h in ProceduralGeometry.BuildSlopeHachures(leftTopPts, leftToePts, hachStep, lyrSlope))
                    Emit(h, lyrSlope);
                foreach (var h in ProceduralGeometry.BuildSlopeHachures(rightTopPts, rightToePts, hachStep, lyrSlope))
                    Emit(h, lyrSlope);
            }

            // 6. PK stationing ticks & labels placed OUTSIDE corridor envelope (zero text-over-road overlap!)
            double defaultPkStepM = totalLenM <= 60 ? 10.0 : (totalLenM <= 200 ? 20.0 : (totalLenM <= 600 ? 50.0 : 100.0));
            double pkStep = spec["pk_step"] != null
                ? PrimitiveBuilder.ToDouble(spec["pk_step"])
                : defaultPkStepM * upm;

            double tickHalf = Math.Min(halfRoad * 0.35, 3.0 * effScale);
            double lblOutDist = leftTotal + 2.8 * effScale;
            var ts = GostStandards.EnsureGostTextStyle(doc);
            double txtH = 2.6 * effScale;

            for (double d = 0.0; d <= totalLenUnits + 1e-3; d += pkStep)
            {
                double cd = Math.Min(d, totalLenUnits);
                XY pt, tan, norm;
                if (!ProceduralGeometry.SamplePointAtDistance(clSampled, cd, false, out pt, out tan, out norm))
                    continue;

                // Small crisp tick across centerline + short guide tick at outer left slope edge
                Emit(new Line(
                    new XYZ(pt.X - norm.X * tickHalf, pt.Y - norm.Y * tickHalf, 0),
                    new XYZ(pt.X + norm.X * tickHalf, pt.Y + norm.Y * tickHalf, 0)), lyrAxis);

                Emit(new Line(
                    new XYZ(pt.X + norm.X * (leftTotal + 0.4 * effScale), pt.Y + norm.Y * (leftTotal + 0.4 * effScale), 0),
                    new XYZ(pt.X + norm.X * (leftTotal + 2.2 * effScale), pt.Y + norm.Y * (leftTotal + 2.2 * effScale), 0)), lyrAxis);

                double meters = startPkM + cd / upm;
                int pkWhole = (int)Math.Floor(meters / 100.0 + 1e-6);
                double pkRem = Math.Max(0.0, meters - pkWhole * 100.0);
                string pkLbl = string.Format(CultureInfo.InvariantCulture, "ПК{0}+{1:00}", pkWhole, Math.Round(pkRem));

                // Horizontal or gently aligned label outside left slope edge
                XY lblPos = new XY(pt.X + norm.X * lblOutDist, pt.Y + norm.Y * lblOutDist);
                double ang = Math.Atan2(norm.Y, norm.X);
                bool flip = false;
                if (ang > Math.PI * 0.5 + 1e-3) { ang -= Math.PI; flip = true; }
                else if (ang <= -Math.PI * 0.5 + 1e-3) { ang += Math.PI; flip = true; }

                Emit(new TextEntity(pkLbl)
                {
                    InsertPoint = new XYZ(lblPos.X, lblPos.Y, 0),
                    AlignmentPoint = new XYZ(lblPos.X, lblPos.Y, 0),
                    Height = txtH,
                    Rotation = ang,
                    WidthFactor = 0.85,
                    HorizontalAlignment = flip ? TextHorizontalAlignment.Right : TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts
                }, lyrText);

                if (d < totalLenUnits && d + pkStep > totalLenUnits + 1e-3 && (totalLenUnits - d) > pkStep * 0.30)
                    d = totalLenUnits - pkStep;
            }

            // 7. Cross-section width dimensions near 25% of first leg
            double firstLegLen = GeometryMath2D.Distance(rawPts[0], rawPts[1]);
            double dimAt = Math.Min(firstLegLen * 0.45, totalLenUnits * 0.25);
            XY dimPt, dimTan, dimNorm;
            if (ProceduralGeometry.SamplePointAtDistance(clSampled, dimAt, false, out dimPt, out dimTan, out dimNorm))
            {
                // Carriageway width dimension
                XY pLeft = new XY(dimPt.X + dimNorm.X * halfRoad, dimPt.Y + dimNorm.Y * halfRoad);
                XY pRight = new XY(dimPt.X - dimNorm.X * halfRoad, dimPt.Y - dimNorm.Y * halfRoad);
                var dimSpec = new JObject
                {
                    ["kind"] = "aligned",
                    ["p1"] = new JArray(pRight.X, pRight.Y),
                    ["p2"] = new JArray(pLeft.X, pLeft.Y),
                    ["offset"] = -(rightTotal + 5.0 * effScale) * 0.0 + 4.5 * effScale
                };
                // Place cross-width dimension cleanly outside the start cap instead of crossing the road!
                XY startPt, startTan, startNorm;
                if (ProceduralGeometry.SamplePointAtDistance(clSampled, 0.0, false, out startPt, out startTan, out startNorm))
                {
                    XY sL = new XY(startPt.X + startNorm.X * halfRoad, startPt.Y + startNorm.Y * halfRoad);
                    XY sR = new XY(startPt.X - startNorm.X * halfRoad, startPt.Y - startNorm.Y * halfRoad);
                    var dCar = PrimitiveBuilder.BuildDimension(doc, new JObject
                    {
                        ["kind"] = "aligned",
                        ["p1"] = new JArray(sR.X, sR.Y),
                        ["p2"] = new JArray(sL.X, sL.Y),
                        ["dim_point"] = new JArray(sL.X - startTan.X * (7.5 * effScale), sL.Y - startTan.Y * (7.5 * effScale))
                    }, effScale);
                    Emit(dCar, lyrDim);

                    if (leftTotal > halfRoad + 1e-3 || rightTotal > halfRoad + 1e-3)
                    {
                        XY oL = new XY(startPt.X + startNorm.X * leftOuter, startPt.Y + startNorm.Y * leftOuter);
                        XY oR = new XY(startPt.X - startNorm.X * rightOuter, startPt.Y - startNorm.Y * rightOuter);
                        var dTot = PrimitiveBuilder.BuildDimension(doc, new JObject
                        {
                            ["kind"] = "aligned",
                            ["p1"] = new JArray(oR.X, oR.Y),
                            ["p2"] = new JArray(oL.X, oL.Y),
                            ["dim_point"] = new JArray(oL.X - startTan.X * (15.5 * effScale), oL.Y - startTan.Y * (15.5 * effScale))
                        }, effScale);
                        Emit(dTot, lyrDim);
                    }
                }
            }

            // 8. Horizontal curve radius callout on interior turns
            for (int vi = 0; vi < clPl.Vertices.Count - 1; vi++)
            {
                double b = clPl.Vertices[vi].Bulge;
                if (Math.Abs(b) < 1e-4) continue;
                XY a = clPl.Vertices[vi].Location;
                XY c = clPl.Vertices[vi + 1].Location;
                double chord = GeometryMath2D.Distance(a, c);
                double sweep = 4.0 * Math.Atan(b);
                double sinH = Math.Sin(Math.Abs(sweep) * 0.5);
                if (sinH < 1e-5) continue;
                double radVal = chord / (2.0 * sinH);
                double radM = radVal / upm;

                // Midpoint of arc -> callout pointing outward (toward outside of turn, clear of carriageway)
                double dx = c.X - a.X, dy = c.Y - a.Y;
                double ux = dx / chord, uy = dy / chord;
                double sign = b >= 0 ? 1.0 : -1.0;
                double nx = -uy * sign, ny = ux * sign; // toward center of circle
                double midX = (a.X + c.X) * 0.5;
                double midY = (a.Y + c.Y) * 0.5;
                double sag = (chord * 0.5) * Math.Abs(b);
                XY arcMid = new XY(midX - nx * sag, midY - ny * sag);
                // Place curve radius callout cleanly OUTSIDE the PK labels zone so it never crowds PK ticks!
                double rOutDist = Math.Max(leftTotal, rightTotal) + 12.5 * effScale;
                XY landPt = new XY(arcMid.X - nx * rOutDist, arcMid.Y - ny * rOutDist);

                string rTxt = string.Format(CultureInfo.InvariantCulture, "R={0:0.#} м", radM);
                var ldrEnts = PrimitiveBuilder.BuildGostLeader(doc, new JObject
                {
                    ["target"] = new JArray(arcMid.X, arcMid.Y),
                    ["landing"] = new JArray(landPt.X, landPt.Y),
                    ["text"] = rTxt,
                    ["under_text"] = string.Format(CultureInfo.InvariantCulture, "α={0:0}°", Math.Abs(GeometryMath2D.RadToDeg(sweep)))
                }, effScale);
                foreach (var le in ldrEnts) Emit(le, lyrText);
            }

            // 9. Auto-computed Road BOQ Table (Paper Space)
            if ((spec.Value<bool?>("build_boq_table") ?? true) && outPaperTables != null)
            {
                double carriageAreaM2 = totalLenM * (carriageW / upm);
                double shoulderAreaM2 = totalLenM * (2.0 * shoulderW / upm);
                double swAreaM2 = totalLenM * (((swLeft ? sidewalkW : 0.0) + (swRight ? sidewalkW : 0.0)) / upm);
                double curbLenM = ((swLeft ? 1.0 : 0.0) + (swRight ? 1.0 : 0.0)) * totalLenM;
                double slopeAreaM2 = totalLenM * (2.0 * slopeW / upm);

                var rows = new JArray
                {
                    new JArray("1", "Протяжённость оси трассы", "м", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", totalLenM)),
                    new JArray("2", string.Format(CultureInfo.InvariantCulture, "Проезжая часть ({0} пол., ш. {1:0.#} м)", lanes, carriageW / upm), "м²", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", carriageAreaM2))
                };
                int pos = 3;
                if (shoulderAreaM2 > 0.1)
                    rows.Add(new JArray((pos++).ToString(), "Обочины укреплённые", "м²", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", shoulderAreaM2)));
                if (swAreaM2 > 0.1)
                    rows.Add(new JArray((pos++).ToString(), "Тротуары с покрытием", "м²", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", swAreaM2)));
                if (curbLenM > 0.1)
                    rows.Add(new JArray((pos++).ToString(), "Бортовой камень БР 100.30.15", "м", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", curbLenM)));
                if (slopeAreaM2 > 0.1)
                    rows.Add(new JArray((pos++).ToString(), "Укрепление откосов (засев трав)", "м²", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", slopeAreaM2)));

                outPaperTables.Add(new JObject
                {
                    ["title"] = $"Ведомость объёмов — {roadName}",
                    ["dock"] = spec.Value<string>("table_dock") ?? "top_right",
                    ["headers"] = new JArray("№", "Наименование элемента", "Ед.", "Кол-во"),
                    ["col_widths"] = new JArray(10, 68, 14, 22),
                    ["rows"] = rows
                });
            }

            return created;
        }

        // =========================================================================
        // 2. STEEL TRUSS GENERATOR (КМ / ГОСТ 21.502)
        // =========================================================================
        public static List<Entity> GenerateSteelTruss(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale,
            List<JObject> outPaperTables = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            double effScale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            string mark = (spec.Value<string>("mark") ?? spec.Value<string>("name") ?? "ФМ-1").Trim();
            double span = BuildNotes.Size(spec, 18000.0, "Пролёт фермы, мм", "span_mm", "span");
            double hBase = spec["height_edge_mm"] != null && spec["height_ridge_mm"] != null ? 2200.0 : BuildNotes.Size(spec, 2200.0, "Высота фермы, мм", "height_mm", "height");
            double hEdge = spec["height_edge_mm"] != null ? PrimitiveBuilder.ToDouble(spec["height_edge_mm"]) : hBase;
            double hRidge = spec["height_ridge_mm"] != null ? PrimitiveBuilder.ToDouble(spec["height_ridge_mm"]) : hBase;
            double archRise = PrimitiveBuilder.ToDouble(spec["arch_rise_mm"], 0.0);

            int panels = Math.Max(2, Math.Min(48, spec.Value<int?>("panels") ?? Math.Max(6, (int)Math.Round(span / 2000.0))));
            if (panels % 2 != 0 && Math.Abs(hRidge - hEdge) > 10.0) panels++; // even panels for symmetric ridge!

            string bracing = (spec.Value<string>("bracing") ?? spec.Value<string>("style") ?? "warren_v").Trim().ToLowerInvariant();
            string topProfile = BuildNotes.Text(spec, "Гнз 140х140х5", "Сечение верхнего пояса", "top_chord_profile", "chord_profile");
            string botProfile = BuildNotes.Text(spec, "Гнз 120х120х5", "Сечение нижнего пояса", "bottom_chord_profile", "chord_profile");
            string webProfile = BuildNotes.Text(spec, "Гнз 100х100х4", "Сечение решётки", "web_profile");
            string steelGrade = BuildNotes.Text(spec, "С255", "Марка стали", "steel_grade");
            if (spec["panels"] == null) BuildNotes.Assume($"Число панелей фермы: {panels}, в запросе не задано");
            bool drawGussets = spec.Value<bool?>("gusset_plates") ?? true;
            XY origin = spec["origin"] != null ? PrimitiveBuilder.ParseXY(spec["origin"]) : new XY(0, 0);

            double topH = ParseProfileHeightMm(topProfile, 140.0);
            double botH = ParseProfileHeightMm(botProfile, 120.0);
            double webH = ParseProfileHeightMm(webProfile, 100.0);
            double topKgM = spec["top_chord_kg_m"] != null ? PrimitiveBuilder.ToDouble(spec["top_chord_kg_m"]) : EstimateProfileKgPerM(topProfile, 21.0);
            double botKgM = spec["bottom_chord_kg_m"] != null ? PrimitiveBuilder.ToDouble(spec["bottom_chord_kg_m"]) : EstimateProfileKgPerM(botProfile, 17.8);
            double webKgM = spec["web_kg_m"] != null ? PrimitiveBuilder.ToDouble(spec["web_kg_m"]) : EstimateProfileKgPerM(webProfile, 11.8);

            var lyrSteel = GostStandards.EnsureLayer(doc, "КМ_Стержни", 5, 0.45, "Continuous");
            var lyrNode = GostStandards.EnsureLayer(doc, "КМ_Узлы", 3, 0.25, "Continuous");
            var lyrAxis = GostStandards.EnsureLayer(doc, "СПДС_Оси", 1, 0.18, "CENTER");
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 8, 0.18, "Continuous");
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25, "Continuous");

            void Emit(Entity e, Layer lyr)
            {
                if (e == null) return;
                e.Layer = lyr;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // Compute top & bottom chord nodes
            var botNodes = new List<XY>(panels + 1);
            var topNodes = new List<XY>(panels + 1);
            double panelW = span / panels;

            for (int i = 0; i <= panels; i++)
            {
                double t = (double)i / panels;
                double x = origin.X + i * panelW;
                double yBot = origin.Y;
                double yTop;
                if (archRise > 1e-3)
                {
                    yTop = origin.Y + hEdge + 4.0 * archRise * t * (1.0 - t);
                }
                else
                {
                    double tri = 1.0 - Math.Abs(2.0 * t - 1.0); // 0 at ends, 1 at center
                    yTop = origin.Y + hEdge + (hRidge - hEdge) * tri;
                }
                botNodes.Add(new XY(x, yBot));
                topNodes.Add(new XY(x, yTop));
            }

            // Helper to draw double-line steel member with centerline
            double totalTopLenMm = 0, totalBotLenMm = 0, totalDiagLenMm = 0, totalVertLenMm = 0;

            void DrawSteelMember(XY a, XY b, double profWidthMm, double trimEndsMm, bool withCenterline)
            {
                double dx = b.X - a.X, dy = b.Y - a.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-3) return;
                double ux = dx / len, uy = dy / len;
                double nx = -uy, ny = ux;

                if (withCenterline)
                {
                    var cl = new Line(new XYZ(a.X, a.Y, 0), new XYZ(b.X, b.Y, 0)) { LineTypeScale = effScale };
                    Emit(cl, lyrAxis);
                }

                double trim = Math.Min(trimEndsMm, len * 0.28);
                XY p1 = new XY(a.X + ux * trim, a.Y + uy * trim);
                XY p2 = new XY(b.X - ux * trim, b.Y - uy * trim);
                double hw = Math.Max(20.0, profWidthMm * 0.5);

                var rect = new LwPolyline { IsClosed = true };
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(p1.X + nx * hw, p1.Y + ny * hw)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(p2.X + nx * hw, p2.Y + ny * hw)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(p2.X - nx * hw, p2.Y - ny * hw)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(p1.X - nx * hw, p1.Y - ny * hw)));
                Emit(rect, lyrSteel);
            }

            // 1. Top & Bottom chords
            for (int i = 0; i < panels; i++)
            {
                totalBotLenMm += GeometryMath2D.Distance(botNodes[i], botNodes[i + 1]);
                totalTopLenMm += GeometryMath2D.Distance(topNodes[i], topNodes[i + 1]);
                DrawSteelMember(botNodes[i], botNodes[i + 1], botH, 0.0, true);
                DrawSteelMember(topNodes[i], topNodes[i + 1], topH, 0.0, true);
            }

            // 2. Verticals
            bool allVerts = bracing != "warren";
            for (int i = 0; i <= panels; i++)
            {
                if (!allVerts && i != 0 && i != panels && i != panels / 2) continue;
                totalVertLenMm += GeometryMath2D.Distance(botNodes[i], topNodes[i]);
                DrawSteelMember(botNodes[i], topNodes[i], webH * 0.9, Math.Max(topH, botH) * 0.48, true);
            }

            // 3. Diagonals
            double midPanel = panels * 0.5;
            for (int i = 0; i < panels; i++)
            {
                XY t0 = topNodes[i], t1 = topNodes[i + 1];
                XY b0 = botNodes[i], b1 = botNodes[i + 1];
                double trimD = Math.Max(topH, botH) * 0.58;

                if (bracing == "x_brace" || bracing == "x")
                {
                    totalDiagLenMm += GeometryMath2D.Distance(b0, t1) + GeometryMath2D.Distance(t0, b1);
                    DrawSteelMember(b0, t1, webH * 0.85, trimD, true);
                    DrawSteelMember(t0, b1, webH * 0.85, trimD, true);
                }
                else if (bracing == "pratt")
                {
                    XY dA = (i < midPanel) ? t0 : b0;
                    XY dB = (i < midPanel) ? b1 : t1;
                    totalDiagLenMm += GeometryMath2D.Distance(dA, dB);
                    DrawSteelMember(dA, dB, webH, trimD, true);
                }
                else if (bracing == "howe")
                {
                    XY dA = (i < midPanel) ? b0 : t0;
                    XY dB = (i < midPanel) ? t1 : b1;
                    totalDiagLenMm += GeometryMath2D.Distance(dA, dB);
                    DrawSteelMember(dA, dB, webH, trimD, true);
                }
                else // warren / warren_v
                {
                    bool rise = (i < midPanel) ? (i % 2 == 0) : (i % 2 != 0);
                    XY dA = rise ? b0 : t0;
                    XY dB = rise ? t1 : b1;
                    totalDiagLenMm += GeometryMath2D.Distance(dA, dB);
                    DrawSteelMember(dA, dB, webH, trimD, true);
                }
            }

            // 4. Gusset plates at panel joints
            if (drawGussets)
            {
                double gw = Math.Max(topH, webH) * 1.45;
                double gh = Math.Max(topH, webH) * 0.95;
                for (int i = 0; i <= panels; i++)
                {
                    foreach (var nPt in new[] { botNodes[i], topNodes[i] })
                    {
                        var gpl = new LwPolyline { IsClosed = true };
                        gpl.Vertices.Add(new LwPolyline.Vertex(new XY(nPt.X - gw * 0.5, nPt.Y - gh * 0.5)));
                        gpl.Vertices.Add(new LwPolyline.Vertex(new XY(nPt.X + gw * 0.5, nPt.Y - gh * 0.5)));
                        gpl.Vertices.Add(new LwPolyline.Vertex(new XY(nPt.X + gw * 0.5, nPt.Y + gh * 0.5)));
                        gpl.Vertices.Add(new LwPolyline.Vertex(new XY(nPt.X - gw * 0.5, nPt.Y + gh * 0.5)));
                        Emit(gpl, lyrNode);
                    }
                }
            }

            // 5. Support symbols (pin left, roller right) + symmetry centerline at midspan
            double supH = Math.Max(280.0, 4.5 * effScale);
            foreach (var sup in new[] { (botNodes[0], true), (botNodes[panels], false) })
            {
                XY sp = new XY(sup.Item1.X, sup.Item1.Y - botH * 0.5);
                var tri = new LwPolyline { IsClosed = true };
                tri.Vertices.Add(new LwPolyline.Vertex(sp));
                tri.Vertices.Add(new LwPolyline.Vertex(new XY(sp.X - supH * 0.7, sp.Y - supH)));
                tri.Vertices.Add(new LwPolyline.Vertex(new XY(sp.X + supH * 0.7, sp.Y - supH)));
                Emit(tri, lyrNode);
                Emit(new Line(new XYZ(sp.X - supH, sp.Y - supH, 0), new XYZ(sp.X + supH, sp.Y - supH, 0)), lyrNode);
                if (!sup.Item2) // roller line underneath
                    Emit(new Line(new XYZ(sp.X - supH, sp.Y - supH - supH * 0.25, 0), new XYZ(sp.X + supH, sp.Y - supH - supH * 0.25, 0)), lyrNode);
            }

            // Center vertical axis
            double midX = origin.X + span * 0.5;
            double maxTopY = topNodes.Max(p => p.Y);
            var symAxis = new Line(
                new XYZ(midX, origin.Y - supH - 4.0 * effScale, 0),
                new XYZ(midX, maxTopY + topH + 8.0 * effScale, 0))
            { LineTypeScale = effScale };
            Emit(symAxis, lyrAxis);

            // 6. SPDS Dimensions (bottom panel chain + overall span + edge & ridge heights)
            double dimOff1 = -(supH + 9.0 * effScale);
            double dimOff2 = -(supH + 17.5 * effScale);
            for (int i = 0; i < panels; i++)
            {
                var pd = PrimitiveBuilder.BuildDimension(doc, new JObject
                {
                    ["kind"] = "linear",
                    ["p1"] = new JArray(botNodes[i].X, origin.Y),
                    ["p2"] = new JArray(botNodes[i + 1].X, origin.Y),
                    ["offset"] = dimOff1
                }, effScale);
                Emit(pd, lyrDim);
            }
            var spanDim = PrimitiveBuilder.BuildDimension(doc, new JObject
            {
                ["kind"] = "linear",
                ["p1"] = new JArray(botNodes[0].X, origin.Y),
                ["p2"] = new JArray(botNodes[panels].X, origin.Y),
                ["offset"] = dimOff2
            }, effScale);
            Emit(spanDim, lyrDim);

            var leftHDim = PrimitiveBuilder.BuildDimension(doc, new JObject
            {
                ["kind"] = "linear",
                ["p1"] = new JArray(origin.X, origin.Y),
                ["p2"] = new JArray(origin.X, topNodes[0].Y),
                ["offset"] = 10.0 * effScale
            }, effScale);
            Emit(leftHDim, lyrDim);

            if (Math.Abs(maxTopY - topNodes[0].Y) > 50.0)
            {
                var ridgeHDim = PrimitiveBuilder.BuildDimension(doc, new JObject
                {
                    ["kind"] = "linear",
                    ["p1"] = new JArray(origin.X + span, origin.Y),
                    ["p2"] = new JArray(origin.X + span, maxTopY),
                    ["offset"] = -10.0 * effScale
                }, effScale);
                Emit(ridgeHDim, lyrDim);
            }

            // 7. Profile Callout Leaders (cleanly above top chord and below right bottom chord)
            int q1 = Math.Max(1, panels / 4);
            int q3 = Math.Min(panels - 1, (3 * panels) / 4);
            XY topCallTgt = new XY((topNodes[q1 - 1].X + topNodes[q1].X) * 0.5, (topNodes[q1 - 1].Y + topNodes[q1].Y) * 0.5);
            foreach (var le in PrimitiveBuilder.BuildGostLeader(doc, new JObject
            {
                ["target"] = new JArray(topCallTgt.X, topCallTgt.Y),
                ["landing"] = new JArray(topCallTgt.X - 6.0 * effScale, maxTopY + 12.0 * effScale),
                ["text"] = $"1 — {topProfile}",
                ["under_text"] = $"Верхний пояс ({steelGrade})"
            }, effScale)) Emit(le, lyrText);

            XY webCallTgt = new XY((botNodes[q3].X + topNodes[q3].X) * 0.5, (botNodes[q3].Y + topNodes[q3].Y) * 0.5);
            foreach (var le in PrimitiveBuilder.BuildGostLeader(doc, new JObject
            {
                ["target"] = new JArray(webCallTgt.X, webCallTgt.Y),
                ["landing"] = new JArray(webCallTgt.X + 8.0 * effScale, maxTopY + 12.0 * effScale),
                ["text"] = $"3 — {webProfile}",
                ["under_text"] = $"Решётка ({steelGrade})"
            }, effScale)) Emit(le, lyrText);

            // Title above truss
            var ts = GostStandards.EnsureGostTextStyle(doc);
            Emit(new TextEntity($"Ферма {mark} (L={Math.Round(span)} мм, сталь {steelGrade})")
            {
                InsertPoint = new XYZ(midX, maxTopY + 23.0 * effScale, 0),
                AlignmentPoint = new XYZ(midX, maxTopY + 23.0 * effScale, 0),
                Height = 4.2 * effScale,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = ts
            }, lyrText);

            // 8. Automatic Steel Mass Specification & ВРС Table (Paper Space)
            if ((spec.Value<bool?>("build_spec_table") ?? true) && outPaperTables != null)
            {
                double topM = totalTopLenMm / 1000.0;
                double botM = totalBotLenMm / 1000.0;
                double diagM = totalDiagLenMm / 1000.0;
                double vertM = totalVertLenMm / 1000.0;

                double topMass = topM * topKgM;
                double botMass = botM * botKgM;
                double diagMass = diagM * webKgM;
                double vertMass = vertM * webKgM;
                double gussetMass = (topMass + botMass + diagMass + vertMass) * 0.06; // 6% gussets + welds
                double totalMass = topMass + botMass + diagMass + vertMass + gussetMass;

                var rows = new JArray
                {
                    new JArray("1", "Верхний пояс", topProfile, string.Format(CultureInfo.InvariantCulture, "{0:0.0} м", topM), string.Format(CultureInfo.InvariantCulture, "{0:0.0}", topMass)),
                    new JArray("2", "Нижний пояс", botProfile, string.Format(CultureInfo.InvariantCulture, "{0:0.0} м", botM), string.Format(CultureInfo.InvariantCulture, "{0:0.0}", botMass)),
                    new JArray("3", "Раскосы решётки", webProfile, string.Format(CultureInfo.InvariantCulture, "{0:0.0} м", diagM), string.Format(CultureInfo.InvariantCulture, "{0:0.0}", diagMass)),
                    new JArray("4", "Стойки решётки", webProfile, string.Format(CultureInfo.InvariantCulture, "{0:0.0} м", vertM), string.Format(CultureInfo.InvariantCulture, "{0:0.0}", vertMass)),
                    new JArray("5", "Фасонки и швы (6%)", $"Лист t=10 ({steelGrade})", "компл.", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", gussetMass)),
                    new JArray("", $"Итого на 1 ферму {mark}", steelGrade, "", string.Format(CultureInfo.InvariantCulture, "{0:0.0}", totalMass))
                };

                outPaperTables.Add(new JObject
                {
                    ["title"] = $"Спецификация металла (ВРС) — {mark}",
                    ["dock"] = spec.Value<string>("table_dock") ?? "top_right",
                    ["headers"] = new JArray("Поз.", "Наименование", "Профиль", "Длина", "Масса, кг"),
                    ["col_widths"] = new JArray(10, 38, 34, 18, 20),
                    ["rows"] = rows
                });
            }

            return created;
        }

        private static double ParseProfileHeightMm(string profile, double fallback)
        {
            if (string.IsNullOrWhiteSpace(profile)) return fallback;
            var m = Regex.Match(profile, @"(\d{2,3})");
            if (m.Success && double.TryParse(m.Groups[1].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out double h) && h >= 20 && h <= 1000)
                return h;
            return fallback;
        }

        private static double EstimateProfileKgPerM(string profile, double fallback)
        {
            if (string.IsNullOrWhiteSpace(profile)) return fallback;
            // Parse square/rectangular hollow tube "140x140x5" or "140х100х4" -> exact steel cross-section * 7.85 t/m3!
            var m = Regex.Match(profile, @"(\d{2,3})\s*[xXхХ\*]\s*(\d{2,3})\s*[xXхХ\*]\s*(\d+(?:[\.,]\d+)?)");
            if (m.Success &&
                double.TryParse(m.Groups[1].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out double a) &&
                double.TryParse(m.Groups[2].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out double b) &&
                double.TryParse(m.Groups[3].Value.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double t))
            {
                double areaMm2 = 2.0 * (a + b - 2.0 * t) * t;
                if (areaMm2 > 10.0)
                    return Math.Round(areaMm2 * 0.00785, 2);
            }
            return fallback;
        }
    }
}
