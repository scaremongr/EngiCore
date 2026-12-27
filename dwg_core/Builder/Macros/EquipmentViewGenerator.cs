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
    /// Parametric ESKD / GOST Orthographic Equipment & Electrical Cabinet General-View Generator
    /// (macro: "equipment_view" / "cabinet_view"):
    /// Generates crisp Front View (Вид спереди), Side View (Вид сбоку), and optional Top View (Вид сверху)
    /// of electrical cabinets (ШР / ВРУ / ГРЩ / ЩА), HVAC AHUs, or industrial skids with:
    /// - Outer enclosure + door bezel + plinth (цоколь) + hinges/handle + centerlines;
    /// - Internal DIN-rails / compartments / breakers / meters / terminal blocks / busbars;
    /// - Clean GOST 2.307 overall + plinth + compartment dimensions;
    /// - Underlined ESKD view captions ("Вид спереди", "Вид сбоку", "Вид сверху");
    /// - Optional auto-populated BOM rows array for docked Paper Space specification tables!
    /// </summary>
    internal static class EquipmentViewGenerator
    {
        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlk,
            JObject spec,
            double modelScale = 20.0,
            JArray autoSpecRowsOut = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlk == null || spec == null) return created;

            var origin = PrimitiveBuilder.ParseXY(spec["origin"] ?? spec["pos"]);
            double W = Math.Max(200.0, PrimitiveBuilder.ToDouble(spec["width_mm"] ?? spec["width"], 800.0));
            double H = Math.Max(300.0, PrimitiveBuilder.ToDouble(spec["height_mm"] ?? spec["height"], 2000.0));
            double D = Math.Max(150.0, PrimitiveBuilder.ToDouble(spec["depth_mm"] ?? spec["depth"], 400.0));
            double plinthH = Math.Max(0.0, PrimitiveBuilder.ToDouble(spec["plinth_mm"] ?? spec["plinth_height"] ?? spec["plinth"], H >= 1400 ? 100.0 : 0.0));
            string ipRating = (spec.Value<string>("ip_rating") ?? spec.Value<string>("ip") ?? "").Trim();
            bool includeSide = spec.Value<bool?>("include_side_view") ?? true;
            bool includeTop = spec.Value<bool?>("include_top_view") ?? false;
            bool showInternal = spec.Value<bool?>("show_internal") ?? true;
            string name = (spec.Value<string>("name") ?? spec.Value<string>("tag") ?? "").Trim();
            if (name.Length == 0) BuildNotes.Assume("Обозначение шкафа в запросе не задано и на чертеже не указано");
            if (ipRating.Length == 0) BuildNotes.Assume("Степень защиты (IP) в запросе не задана и на чертеже не указана");

            var lyrMain = GostStandards.EnsureLayer(doc, "КМ_Основная", 7, 0.50);
            var lyrThin = GostStandards.EnsureLayer(doc, "СПДС_Тонкие", 8, 0.18);
            var lyrAxis = GostStandards.EnsureLayer(doc, "СПДС_Оси", 1, 0.18, "DASHDOT");
            var lyrDim = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 2, 0.18);
            var lyrText = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
            var lyrCallout = GostStandards.EnsureLayer(doc, "СПДС_Выноски", 8, 0.18);
            var lyrEquip = GostStandards.EnsureLayer(doc, "ЭОМ_Оборудование", 5, 0.30);
            var dimStyle = GostStandards.EnsureGostDimStyle(doc, modelScale);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void Add(Entity e) { targetBlk.Entities.Add(e); created.Add(e); }

            LwPolyline Rect(double x, double y, double rw, double rh, Layer lyr)
            {
                var pl = new LwPolyline { IsClosed = true, Layer = lyr };
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + rw, y)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + rw, y + rh)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y + rh)));
                return pl;
            }

            void ViewCaption(string cap, double cx, double yBottom)
            {
                double capH = 3.5 * modelScale;
                Add(new TextEntity(cap)
                {
                    InsertPoint = new XYZ(cx, yBottom, 0),
                    AlignmentPoint = new XYZ(cx, yBottom, 0),
                    Height = capH,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = ts,
                    Layer = lyrText
                });
                double tw = TextMetrics.MeasureLineWidth(cap, capH, 0.85);
                Add(new Line(new XYZ(cx - tw * 0.52, yBottom - 0.8 * modelScale, 0),
                             new XYZ(cx + tw * 0.52, yBottom - 0.8 * modelScale, 0))
                { Layer = lyrThin });
            }

            void AddDim(XY a, XY b, double coord, bool horizontal)
            {
                var d = new DimensionLinear
                {
                    FirstPoint = new XYZ(a.X, a.Y, 0),
                    SecondPoint = new XYZ(b.X, b.Y, 0),
                    DefinitionPoint = horizontal ? new XYZ(b.X, coord, 0) : new XYZ(coord, b.Y, 0),
                    Rotation = horizontal ? 0.0 : Math.PI * 0.5,
                    Layer = lyrDim,
                    Style = dimStyle
                };
                PrimitiveBuilder.FinalizeDimension(doc, d, modelScale, lyrDim);
                Add(d);
            }

            // ==================== 1. FRONT VIEW (ВИД СПЕРЕДИ) ====================
            double fx = origin.X, fy = origin.Y;
            double bodyY = fy + plinthH;
            double bodyH = H - plinthH;
            double bezel = Math.Min(35.0, Math.Min(W, bodyH) * 0.05);

            // Outer contour + plinth + inner door frame (strictly ByLayer lineweights!)
            Add(Rect(fx, fy, W, H, lyrMain));
            if (plinthH > 1.0)
            {
                Add(new Line(new XYZ(fx, bodyY, 0), new XYZ(fx + W, bodyY, 0)) { Layer = lyrMain });
                var plHatch = PrimitiveBuilder.BuildHatchFromRings(
                    new[] { new XY(fx, fy), new XY(fx + W, fy), new XY(fx + W, bodyY), new XY(fx, bodyY) },
                    null, "ANSI31", Math.Max(1.0, modelScale * 0.5));
                if (plHatch != null) { plHatch.Layer = lyrThin; Add(plHatch); }
            }

            // Door frame + hinges (left) + lock handle (right)
            Add(Rect(fx + bezel, bodyY + bezel, W - 2 * bezel, bodyH - 2 * bezel, lyrThin));
            double hingeW = 14.0, hingeH = 42.0;
            Add(Rect(fx + 4.0, bodyY + bodyH * 0.20, hingeW, hingeH, lyrThin));
            Add(Rect(fx + 4.0, bodyY + bodyH * 0.78, hingeW, hingeH, lyrThin));
            Add(Rect(fx + W - bezel * 0.75 - 12.0, bodyY + bodyH * 0.48, 22.0, 95.0, lyrMain));

            // Vertical centerline with explicit LineTypeScale so dashes render cleanly at cabinet scale!
            double axisOver = Math.Max(40.0, 5.0 * modelScale);
            Add(new Line(new XYZ(fx + W * 0.5, fy - axisOver, 0), new XYZ(fx + W * 0.5, fy + H + axisOver, 0))
            { Layer = lyrAxis, LineTypeScale = modelScale });

            // Internal compartments / DIN rails / equipment modules
            var comps = spec["compartments"] as JArray ?? spec["rails"] as JArray;
            int posSeq = 1;
            int enclosurePos = posSeq++;
            autoSpecRowsOut?.Add(new JArray(
                enclosurePos.ToString(CultureInfo.InvariantCulture),
                $"Корпус шкафа{(name.Length > 0 ? " " + name : "")} ({Math.Round(W)}×{Math.Round(H)}×{Math.Round(D)} мм{(ipRating.Length > 0 ? ", " + ipRating : "")})",
                (spec.Value<string>("model") ?? spec.Value<string>("mark") ?? "").Trim(), "1"));

            // ESKD position callout leader column right of the Front View (GOST 2.109-73)
            bool useEskdLeaders = comps != null && comps.Count > 0;
            double leaderShelfX = fx + W + Math.Max(90.0, 8.0 * modelScale);
            double leaderShelfW = Math.Max(70.0, 8.0 * modelScale);

            if (showInternal)
            {
                double innerX = fx + bezel + 25.0;
                double innerW = Math.Max(80.0, W - 2 * (bezel + 25.0));

                if (comps != null && comps.Count > 0)
                {
                    int n = comps.Count;
                    double usableH = bodyH - 2 * bezel - 80.0;
                    double slotH = usableH / n;
                    double minInlineGap = 4.2 * modelScale;
                    bool denseMode = n >= 6 || slotH < 120.0 + minInlineGap;

                    // Position 1 callout pointing to top-right cabinet shell
                    double encY = bodyY + bodyH - bezel * 0.5;
                    var encLdr = PrimitiveBuilder.BuildGostLeader(doc, new JObject
                    {
                        ["target"] = new JArray(fx + W - bezel * 0.4, encY),
                        ["landing"] = new JArray(leaderShelfX, encY + 3.0 * modelScale),
                        ["text"] = $"Поз. {enclosurePos}",
                        ["arrow"] = "dot",
                        ["height"] = 2.5 * modelScale
                    }, modelScale);
                    foreach (var le in encLdr) { le.Layer = lyrCallout; Add(le); }

                    for (int i = 0; i < n; i++)
                    {
                        var co = comps[i] as JObject;
                        string cLbl = co?.Value<string>("label") ?? co?.Value<string>("name") ?? $"Рейка {i + 1}";
                        string cType = co?.Value<string>("model") ?? co?.Value<string>("mark") ?? co?.Value<string>("type") ?? "";
                        // A kind of the scheme ("breaker", "din_rail") is not a type mark of a product.
                        if (cType.All(ch => (ch >= 'a' && ch <= 'z') || ch == '_')) cType = "";
                        int qty = Math.Max(1, co?.Value<int?>("qty") ?? co?.Value<int?>("count") ?? 1);
                        int curPos = posSeq++;
                        double slotTop = bodyY + bodyH - bezel - 40.0 - i * slotH;
                        double railY = slotTop - slotH * 0.5;

                        // DIN rail bar
                        Add(Rect(innerX, railY - 14.0, innerW, 28.0, lyrThin));
                        // Equipment modules along the rail
                        int modVis = Math.Min(qty, 8);
                        double modW = Math.Min(90.0, (innerW - 20.0) / Math.Max(1, modVis) - 10.0);
                        double modH = Math.Min(slotH * 0.54, 110.0);
                        double startMx = innerX + 12.0;
                        double lastModRightX = startMx + modW;
                        for (int m = 0; m < modVis; m++)
                        {
                            double mx = startMx + m * (modW + 8.0);
                            Add(Rect(mx, railY - modH * 0.5, modW, modH, lyrEquip));
                            lastModRightX = mx + modW;
                        }

                        // Always emit crisp ESKD position callout leader ("2", "3"...) aligned cleanly outside right cabinet edge!
                        // For sparse cabinets (<= 5 rails with generous vertical headroom), also show compact inline label;
                        // for dense cabinets (6..15 rails), keep interior 100% uncluttered — full text lives in Spec Table!
                        var posLdr = PrimitiveBuilder.BuildGostLeader(doc, new JObject
                        {
                            ["target"] = new JArray(Math.Min(fx + W - bezel - 15.0, lastModRightX - modW * 0.25), railY),
                            ["landing"] = new JArray(leaderShelfX, railY),
                            ["text"] = curPos.ToString(CultureInfo.InvariantCulture),
                            ["arrow"] = "dot",
                            ["height"] = 2.5 * modelScale
                        }, modelScale);
                        foreach (var le in posLdr) { le.Layer = lyrCallout; Add(le); }

                        if (!denseMode)
                        {
                            double lblH = 2.5 * modelScale;
                            double lblWf = 0.85;
                            string shown = cLbl;
                            double maxLblW = Math.Max(40.0, innerW - 24.0);
                            double estW = TextMetrics.MeasureLineWidth(cLbl, lblH, lblWf);
                            if (estW > maxLblW && estW > 1e-4)
                            {
                                // The full name is in the specification under the same position.
                                lblWf = Math.Max(0.62, lblWf * maxLblW / estW);
                                int cut = cLbl.Length;
                                while (cut > 1 && TextMetrics.MeasureLineWidth(shown, lblH, lblWf) > maxLblW)
                                {
                                    cut--;
                                    shown = cLbl.Substring(0, cut).TrimEnd() + "…";
                                }
                            }
                            Add(new TextEntity(shown)
                            {
                                InsertPoint = new XYZ(fx + W * 0.5, railY + modH * 0.5 + 1.2 * modelScale, 0),
                                AlignmentPoint = new XYZ(fx + W * 0.5, railY + modH * 0.5 + 1.2 * modelScale, 0),
                                Height = lblH,
                                WidthFactor = lblWf,
                                HorizontalAlignment = TextHorizontalAlignment.Center,
                                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                                Style = ts,
                                Layer = lyrText
                            });
                        }

                        autoSpecRowsOut?.Add(new JArray(
                            curPos.ToString(CultureInfo.InvariantCulture),
                            cLbl,
                            cType,
                            qty.ToString(CultureInfo.InvariantCulture)));
                    }
                }
                else
                {
                    double z1Y = bodyY + bodyH * 0.78;
                    double z2Y = bodyY + bodyH * 0.52;
                    double z3Y = bodyY + bodyH * 0.26;
                    Add(Rect(innerX + innerW * 0.15, z1Y - 65, innerW * 0.70, 130, lyrEquip));
                    Add(Rect(innerX, z2Y - 17.5, innerW, 35, lyrThin));
                    Add(Rect(innerX + 20, z2Y - 55, Math.Min(140, innerW * 0.25), 110, lyrEquip));
                    Add(Rect(innerX, z3Y - 17.5, innerW, 35, lyrThin));
                    double mw = Math.Min(55, (innerW - 40) / 6.0 - 8);
                    for (int k = 0; k < 6; k++)
                        Add(Rect(innerX + 20 + k * (mw + 8), z3Y - 45, mw, 90, lyrEquip));
                }
            }

            // Front view GOST dimensions: bottom width W, left total height H (+ plinth height)
            double dimOff = Math.Max(90.0, 10.0 * modelScale);
            AddDim(new XY(fx, fy), new XY(fx + W, fy), fy - dimOff, horizontal: true);
            if (plinthH > 1.0)
            {
                AddDim(new XY(fx, fy), new XY(fx, bodyY), fx - dimOff, horizontal: false);
                AddDim(new XY(fx, bodyY), new XY(fx, fy + H), fx - dimOff, horizontal: false);
                AddDim(new XY(fx, fy), new XY(fx, fy + H), fx - dimOff - 8.5 * modelScale, horizontal: false);
            }
            else
            {
                AddDim(new XY(fx, fy), new XY(fx, fy + H), fx - dimOff, horizontal: false);
            }
            ViewCaption("Вид спереди" + (name.Length + ipRating.Length > 0 ? $" ({string.Join(", ", new[] { name, ipRating }.Where(t => t.Length > 0))})" : ""), fx + W * 0.5, fy + H + Math.Max(80.0, 8.0 * modelScale));

            // ==================== 2. SIDE VIEW (ВИД СБОКУ) ====================
            double viewGap = useEskdLeaders
                ? Math.Max(420.0, 28.0 * modelScale + leaderShelfW)
                : Math.Max(320.0, 22.0 * modelScale);
            if (includeSide)
            {
                double sx = fx + W + viewGap;
                Add(Rect(sx, fy, D, H, lyrMain));
                if (plinthH > 1.0)
                    Add(new Line(new XYZ(sx, bodyY, 0), new XYZ(sx + D, bodyY, 0)) { Layer = lyrMain });
                Add(new Line(new XYZ(sx + 22.0, bodyY, 0), new XYZ(sx + 22.0, fy + H, 0)) { Layer = lyrThin });
                for (int lv = 0; lv < 5; lv++)
                {
                    double ly = bodyY + bodyH * 0.72 + lv * 22.0;
                    Add(new Line(new XYZ(sx + D * 0.30, ly, 0), new XYZ(sx + D * 0.75, ly, 0)) { Layer = lyrThin });
                }
                AddDim(new XY(sx, fy), new XY(sx + D, fy), fy - dimOff, horizontal: true);
                ViewCaption("Вид сбоку", sx + D * 0.5, fy + H + Math.Max(80.0, 8.0 * modelScale));
            }

            // ==================== 3. OPTIONAL TOP VIEW (ВИД СВЕРХУ) ====================
            if (includeTop)
            {
                double ty = fy - dimOff - viewGap * 0.75 - D;
                Add(Rect(fx, ty, W, D, lyrMain));
                Add(new Line(new XYZ(fx, ty + 22.0, 0), new XYZ(fx + W, ty + 22.0, 0)) { Layer = lyrThin });
                for (int g = 0; g < 3; g++)
                    Add(new Circle { Center = new XYZ(fx + W * (0.25 + g * 0.25), ty + D * 0.65, 0), Radius = Math.Min(28.0, D * 0.08), Layer = lyrThin });
                AddDim(new XY(fx, ty), new XY(fx, ty + D), fx - dimOff, horizontal: false);
                ViewCaption("Вид сверху", fx + W * 0.5, ty + D + Math.Max(50.0, 5.0 * modelScale));
            }

            return created;
        }
    }
}
