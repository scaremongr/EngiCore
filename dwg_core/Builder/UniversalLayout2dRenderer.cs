using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// SYNC05-CORE: Industry-neutral Layer 1 2D layout renderer for ACadSharp.
    /// Consumes a resolved "layout_scene" payload from AiLayout2dEngine (or direct JSON)
    /// and emits DatumGrid, BoundaryElements, ClearanceEnvelopes, DimensionChains,
    /// Annotations, SpecialElements, and deferred Paper Space tables deterministically.
    /// </summary>
    internal static class UniversalLayout2dRenderer
    {
        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject scene,
            double defaultScale = 100.0,
            IList<JObject> outDeferredPaperTables = null,
            string targetSheetName = "",
            Core.DrawingStandardProfile profile = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || scene == null)
                return created;

            var effProfile = scene["standard_profile"] != null
                ? Core.DrawingStandardProfile.ResolveFromToken(scene["standard_profile"])
                : profile;
            double scale = Math.Max(0.1, scene.Value<double?>("scale_denom") ?? defaultScale);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);
            var dimStyle = GostStandards.EnsureDimStyleForProfile(doc, effProfile, scale);

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // Compute content/dimension envelope to calibrate DatumGrid line extensions
            var contentEnv = ParseRectBox(scene["content_bounds_mm"]);
            var dimMinBottomY = contentEnv.IsValid ? contentEnv.MinY : 0.0;
            var dimMaxTopY = contentEnv.IsValid ? contentEnv.MaxY : 0.0;
            var dimMinLeftX = contentEnv.IsValid ? contentEnv.MinX : 0.0;
            var dimMaxRightX = contentEnv.IsValid ? contentEnv.MaxX : 0.0;
            bool hasBottomDim = false, hasTopDim = false, hasLeftDim = false, hasRightDim = false;

            if (scene["dimension_chains"] is JArray dimScan)
            {
                foreach (var dc in dimScan.OfType<JObject>())
                {
                    string side = (dc.Value<string>("side") ?? "").Trim().ToLowerInvariant();
                    double off = dc.Value<double?>("resolved_offset_coord_mm") ?? 0.0;
                    if (side == "bottom")
                    {
                        hasBottomDim = true;
                        dimMinBottomY = Math.Min(dimMinBottomY, off);
                    }
                    else if (side == "top")
                    {
                        hasTopDim = true;
                        dimMaxTopY = Math.Max(dimMaxTopY, off);
                    }
                    else if (side == "left")
                    {
                        hasLeftDim = true;
                        dimMinLeftX = Math.Min(dimMinLeftX, off);
                    }
                    else if (side == "right")
                    {
                        hasRightDim = true;
                        dimMaxRightX = Math.Max(dimMaxRightX, off);
                    }
                }
            }

            // 1. BoundaryElements (solid contours, hatches, and opening frames)
            var boundaries = scene["boundary_elements"] as JArray;
            if (boundaries != null)
            {
                foreach (var b in boundaries.OfType<JObject>())
                {
                    string bLayerName = (b.Value<string>("layer") ?? "IR_Контуры").Trim();
                    double thk = PrimitiveBuilder.ToDouble(b["thickness_mm"], 200.0);
                    short col = bLayerName.IndexOf("Перегород", StringComparison.OrdinalIgnoreCase) >= 0 ? (short)3 : (short)7;
                    double lw = thk > 160.0 ? 0.50 : 0.35;
                    var bLayer = GostStandards.EnsureLayer(doc, bLayerName, col, lw);

                    string hatchPat = (b.Value<string>("hatch_pattern") ?? "").Trim();
                    string hatchLayerName = (b.Value<string>("hatch_layer") ?? "IR_Штриховка").Trim();
                    bool solidFill = b.Value<bool?>("solid_fill") ?? false;
                    Layer hatchLyr = (!string.IsNullOrEmpty(hatchPat) && !hatchPat.Equals("NONE", StringComparison.OrdinalIgnoreCase)) || solidFill
                        ? GostStandards.EnsureLayer(doc, hatchLayerName, 8, 0.15)
                        : null;

                    var polys = new List<List<XY>>();
                    if (b["resolved_polygons_mm"] is JArray resolvedArr && resolvedArr.Count > 0)
                    {
                        foreach (var pTok in resolvedArr)
                        {
                            var pts = PrimitiveBuilder.ParsePointList(pTok);
                            if (pts.Count >= 3) polys.Add(pts);
                        }
                    }
                    else
                    {
                        string kind = (b.Value<string>("kind") ?? "segment").Trim().ToLowerInvariant();
                        if (kind == "rect")
                        {
                            var r = ParseRectBox(b["bounds_mm"]);
                            if (r.IsValid)
                            {
                                polys.Add(new List<XY>
                                {
                                    new XY(r.MinX, r.MinY),
                                    new XY(r.MaxX, r.MinY),
                                    new XY(r.MaxX, r.MaxY),
                                    new XY(r.MinX, r.MaxY)
                                });
                            }
                        }
                        else if (kind == "polygon")
                        {
                            var pts = PrimitiveBuilder.ParsePointList(b["vertices_mm"]);
                            if (pts.Count >= 3) polys.Add(pts);
                        }
                        else
                        {
                            var p1 = PrimitiveBuilder.ParseXY(b["start_mm"]);
                            var p2 = PrimitiveBuilder.ParseXY(b["end_mm"]);
                            double len = GeometryMath2D.Distance(p1, p2);
                            if (len >= 1.0)
                            {
                                double ux = (p2.X - p1.X) / len, uy = (p2.Y - p1.Y) / len;
                                double nx = -uy, ny = ux;
                                double halfT = thk * 0.5;
                                polys.Add(new List<XY>
                                {
                                    new XY(p1.X + nx * halfT, p1.Y + ny * halfT),
                                    new XY(p2.X + nx * halfT, p2.Y + ny * halfT),
                                    new XY(p2.X - nx * halfT, p2.Y - ny * halfT),
                                    new XY(p1.X - nx * halfT, p1.Y - ny * halfT)
                                });
                            }
                        }
                    }

                    foreach (var pts in polys)
                    {
                        var poly = new LwPolyline { IsClosed = true, Layer = bLayer };
                        foreach (var pt in pts)
                            poly.Vertices.Add(new LwPolyline.Vertex(pt));
                        Emit(poly);

                        var pb = GeometryMath2D.ComputeEntityBounds(poly, Xform2D.Identity);
                        if (pb.IsValid) contentEnv.Include(pb);

                        if (hatchLyr != null)
                        {
                            string effPat = solidFill ? "SOLID" : hatchPat;
                            var h = PrimitiveBuilder.BuildHatchFromPolyline(poly, effPat, scale);
                            if (h != null)
                            {
                                h.Layer = hatchLyr;
                                Emit(h);
                            }
                        }
                    }

                    // Render cutout opening sub-symbols (window glazing lines / door frame jambs)
                    if (b["cutouts"] is JArray cutoutsArr && cutoutsArr.Count > 0)
                    {
                        var p1 = PrimitiveBuilder.ParseXY(b["start_mm"]);
                        var p2 = PrimitiveBuilder.ParseXY(b["end_mm"]);
                        double len = GeometryMath2D.Distance(p1, p2);
                        if (len >= 1.0)
                        {
                            double ux = (p2.X - p1.X) / len, uy = (p2.Y - p1.Y) / len;
                            double nx = -uy, ny = ux;
                            double halfT = thk * 0.5;
                            double ang = Math.Atan2(uy, ux);
                            var lyrWins = GostStandards.EnsureLayer(doc, "IR_Окна", 4, 0.25);
                            var lyrDoors = GostStandards.EnsureLayer(doc, "IR_Двери", 4, 0.25);

                            foreach (var cut in cutoutsArr.OfType<JObject>())
                            {
                                string ck = (cut.Value<string>("kind") ?? "gap").Trim().ToLowerInvariant();
                                double off = PrimitiveBuilder.ToDouble(cut["offset_mm"], 0.0);
                                double cw = PrimitiveBuilder.ToDouble(cut["width_mm"], 0.0);
                                if (cw < 50.0) continue;

                                var cs = new XY(p1.X + ux * off, p1.Y + uy * off);
                                var ce = new XY(p1.X + ux * (off + cw), p1.Y + uy * (off + cw));
                                if (ck == "window")
                                {
                                    Emit(new Line(new XYZ(cs.X + nx * halfT, cs.Y + ny * halfT, 0),
                                                  new XYZ(ce.X + nx * halfT, ce.Y + ny * halfT, 0)) { Layer = lyrWins });
                                    Emit(new Line(new XYZ(cs.X - nx * halfT, cs.Y - ny * halfT, 0),
                                                  new XYZ(ce.X - nx * halfT, ce.Y - ny * halfT, 0)) { Layer = lyrWins });
                                    var winBlk = GostSymbols.EnsureSymbolBlock(doc, "AR_WINDOW");
                                    if (winBlk != null)
                                    {
                                        Emit(GostSymbols.CreateBlockInsert(
                                            winBlk, new XYZ(cs.X, cs.Y, 0), lyrWins, cw, thk * 0.55, ang));
                                    }
                                }
                                else if (ck == "door")
                                {
                                    Emit(new Line(new XYZ(cs.X - nx * halfT, cs.Y - ny * halfT, 0),
                                                  new XYZ(cs.X + nx * halfT, cs.Y + ny * halfT, 0)) { Layer = lyrDoors });
                                    Emit(new Line(new XYZ(ce.X - nx * halfT, ce.Y - ny * halfT, 0),
                                                  new XYZ(ce.X + nx * halfT, ce.Y + ny * halfT, 0)) { Layer = lyrDoors });
                                }
                            }
                        }
                    }
                }
            }

            // 2. SpecialElements (stairs, cross_box shafts/cutouts, generic symbol inserts)
            if (scene["special_elements"] is JArray specials)
            {
                foreach (var sp in specials.OfType<JObject>())
                {
                    string spKind = (sp.Value<string>("kind") ?? "").Trim().ToLowerInvariant();
                    string spLayerName = (sp.Value<string>("layer") ?? "IR_Элементы").Trim();
                    var spLayer = GostStandards.EnsureLayer(doc, spLayerName, 7, 0.25);
                    var spBox = ParseRectBox(sp["bounds_mm"]);
                    var props = sp["props"] as JObject ?? new JObject();

                    if (spKind == "cross_box" && spBox.IsValid)
                    {
                        var poly = new LwPolyline { IsClosed = true, Layer = spLayer };
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(spBox.MinX, spBox.MinY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(spBox.MaxX, spBox.MinY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(spBox.MaxX, spBox.MaxY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(spBox.MinX, spBox.MaxY)));
                        Emit(poly);
                        Emit(new Line(new XYZ(spBox.MinX, spBox.MinY, 0), new XYZ(spBox.MaxX, spBox.MaxY, 0)) { Layer = spLayer });
                        Emit(new Line(new XYZ(spBox.MinX, spBox.MaxY, 0), new XYZ(spBox.MaxX, spBox.MinY, 0)) { Layer = spLayer });
                        contentEnv.Include(spBox);
                    }
                    else if (spKind == "stair" && spBox.IsValid)
                    {
                        EmitStairElement(doc, targetBlock, spBox, props, spLayer, scale, textStyle, created);
                        contentEnv.Include(spBox);
                    }
                    else if (spKind == "level_mark")
                    {
                        var lmBlk = GostSymbols.EnsureProfileSymbolBlock(doc, "LEVEL_MARK", effProfile);
                        if (lmBlk != null)
                        {
                            var pos = props["pos"] != null
                                ? PrimitiveBuilder.ParseXY(props["pos"])
                                : (spBox.IsValid ? spBox.Center : new XY(0, 0));
                            string lvlText = (props.Value<string>("level") ?? props.Value<string>("text") ?? "+0,000").Trim();
                            bool flipX = props.Value<bool?>("flip_x") ?? false;
                            double xSc = flipX ? -scale : scale;
                            Emit(GostSymbols.CreateBlockInsert(
                                lmBlk,
                                new XYZ(pos.X, pos.Y, 0),
                                spLayer,
                                xSc, scale, 0.0,
                                new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { ["LEVEL"] = lvlText }));
                            if (props["leader_to"] != null)
                            {
                                var lTo = PrimitiveBuilder.ParseXY(props["leader_to"]);
                                Emit(new Line(new XYZ(lTo.X, lTo.Y, 0), new XYZ(pos.X, pos.Y, 0))
                                {
                                    Layer = spLayer,
                                    LineWeight = GostStandards.MillimetersToLineWeight(0.18)
                                });
                            }
                            double dirSign = flipX ? -1.0 : 1.0;
                            contentEnv.Include(new Box2D(
                                Math.Min(pos.X, pos.X + dirSign * 14.0 * scale),
                                pos.Y,
                                Math.Max(pos.X, pos.X + dirSign * 14.0 * scale),
                                pos.Y + 8.0 * scale));
                        }
                    }
                    else if (spKind == "polyline")
                    {
                        var pts = PrimitiveBuilder.ParsePointList(props["points"]);
                        if (pts.Count >= 2)
                        {
                            bool closed = props.Value<bool?>("closed") ?? false;
                            double lw = PrimitiveBuilder.ToDouble(props["lineweight_mm"], 0.25);
                            short col = (short)(props.Value<int?>("color") ?? 7);
                            string lt = (props.Value<string>("linetype") ?? "Continuous").Trim();
                            var polyLyr = GostStandards.EnsureLayer(doc, spLayerName, col, lw, lt);
                            var poly = new LwPolyline
                            {
                                IsClosed = closed,
                                Layer = polyLyr,
                                LineWeight = GostStandards.MillimetersToLineWeight(lw),
                                LineTypeScale = scale
                            };
                            foreach (var pt in pts)
                                poly.Vertices.Add(new LwPolyline.Vertex(pt));
                            Emit(poly);

                            string hp = (props.Value<string>("hatch_pattern") ?? "").Trim();
                            if (closed && !string.IsNullOrEmpty(hp) && !hp.Equals("NONE", StringComparison.OrdinalIgnoreCase))
                            {
                                var hl = GostStandards.EnsureLayer(doc, "IR_Штриховка", 8, 0.15);
                                var h = PrimitiveBuilder.BuildHatchFromPolyline(poly, hp, scale);
                                if (h != null)
                                {
                                    h.Layer = hl;
                                    Emit(h);
                                }
                            }
                            var pb = GeometryMath2D.ComputeEntityBounds(poly, Xform2D.Identity);
                            if (pb.IsValid) contentEnv.Include(pb);
                        }
                    }
                    else if (spKind == "symbol")
                    {
                        string symName = (props.Value<string>("symbol") ?? "").Trim();
                        var blk = GostSymbols.EnsureProfileSymbolBlock(doc, symName, effProfile);
                        if (blk != null)
                        {
                            var pos = props["pos"] != null
                                ? PrimitiveBuilder.ParseXY(props["pos"])
                                : (spBox.IsValid ? spBox.Center : new XY(0, 0));
                            double symScale = PrimitiveBuilder.ToDouble(props["scale"], scale);
                            double xSc = PrimitiveBuilder.ToDouble(props["x_scale"], symScale);
                            double ySc = PrimitiveBuilder.ToDouble(props["y_scale"], symScale);
                            double rotRad = GeometryMath2D.DegToRad(PrimitiveBuilder.ToDouble(props["angle_deg"], 0.0));
                            var attrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                            if (props["attributes"] is JObject attrObj)
                            {
                                foreach (var kv in attrObj)
                                    attrs[kv.Key] = kv.Value?.ToString() ?? "";
                            }
                            Emit(GostSymbols.CreateBlockInsert(blk, new XYZ(pos.X, pos.Y, 0), spLayer, xSc, ySc, rotRad, attrs));
                            if (spBox.IsValid) contentEnv.Include(spBox);
                        }
                    }
                }
            }

            // 3. ClearanceEnvelopes (arc_sweep / rect_zone)
            if (scene["clearance_envelopes"] is JArray clearances)
            {
                foreach (var cl in clearances.OfType<JObject>())
                {
                    string clLayerName = (cl.Value<string>("layer") ?? "IR_Зазоры").Trim();
                    string kind = (cl.Value<string>("kind") ?? "arc_sweep").Trim().ToLowerInvariant();
                    if (kind == "rect_zone")
                    {
                        var r = ParseRectBox(cl["rect_mm"]);
                        if (!r.IsValid) continue;
                        var lyrZone = GostStandards.EnsureLayer(doc, clLayerName, 3, 0.18, "DASHED");
                        var poly = new LwPolyline { IsClosed = true, Layer = lyrZone, LineTypeScale = scale };
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(r.MinX, r.MinY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(r.MaxX, r.MinY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(r.MaxX, r.MaxY)));
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(r.MinX, r.MaxY)));
                        Emit(poly);
                    }
                    else
                    {
                        var pivot = PrimitiveBuilder.ParseXY(cl["pivot_mm"]);
                        double radius = PrimitiveBuilder.ToDouble(cl["radius_mm"], 0.0);
                        double a0Deg = PrimitiveBuilder.ToDouble(cl["start_angle_deg"], 0.0);
                        double sweepDeg = PrimitiveBuilder.ToDouble(cl["sweep_angle_deg"], 90.0);
                        double leafDeg = cl["leaf_angle_deg"] != null
                            ? PrimitiveBuilder.ToDouble(cl["leaf_angle_deg"], a0Deg + sweepDeg)
                            : (a0Deg + sweepDeg);
                        if (radius <= 1.0 || Math.Abs(sweepDeg) <= 1.0) continue;

                        var lyrArc = GostStandards.EnsureLayer(doc, clLayerName, 4, 0.25, "Continuous");
                        double leafRad = leafDeg * (Math.PI / 180.0);
                        Emit(new Line(
                            new XYZ(pivot.X, pivot.Y, 0),
                            new XYZ(pivot.X + radius * Math.Cos(leafRad), pivot.Y + radius * Math.Sin(leafRad), 0))
                        { Layer = lyrArc });

                        double a0Rad = a0Deg * (Math.PI / 180.0);
                        double a1Rad = (a0Deg + sweepDeg) * (Math.PI / 180.0);
                        double ccwStart = Wrap0To2Pi(sweepDeg >= 0.0 ? a0Rad : a1Rad);
                        double ccwEnd = Wrap0To2Pi(sweepDeg >= 0.0 ? a1Rad : a0Rad);
                        Emit(new Arc
                        {
                            Center = new XYZ(pivot.X, pivot.Y, 0),
                            Radius = radius,
                            StartAngle = ccwStart,
                            EndAngle = ccwEnd,
                            Layer = lyrArc
                        });
                    }
                }
            }

            // 4. DatumGrid (axis lines & SPDS_AXIS_BUBBLE inserts cleanly outside dimension chains)
            if (scene["datum_grid"] is JObject dg)
            {
                var xList = ParseDatumList(dg["x_axes"]);
                var yList = ParseDatumList(dg["y_axes"]);
                if (xList.Count > 0 || yList.Count > 0)
                {
                    string dgLayerName = (dg.Value<string>("layer") ?? "IR_Оси").Trim();
                    bool bothSides = dg.Value<bool?>("bubbles_both_sides") ?? false;
                    double bubbleR = Math.Max(2.0, PrimitiveBuilder.ToDouble(dg["bubble_radius_paper_mm"], 5.0)) * scale;
                    var lyrAxes = GostStandards.EnsureLayer(doc, dgLayerName, 1, 0.18, "CENTER");
                    var bubbleBlk = GostSymbols.EnsureProfileSymbolBlock(doc, "SPDS_AXIS_BUBBLE", effProfile);

                    double gridMinX = xList.Count > 0 ? xList.Min(a => a.coord) : (contentEnv.IsValid ? contentEnv.MinX : 0.0);
                    double gridMaxX = xList.Count > 0 ? xList.Max(a => a.coord) : (contentEnv.IsValid ? contentEnv.MaxX : 4000.0);
                    double gridMinY = yList.Count > 0 ? yList.Min(a => a.coord) : (contentEnv.IsValid ? contentEnv.MinY : 0.0);
                    double gridMaxY = yList.Count > 0 ? yList.Max(a => a.coord) : (contentEnv.IsValid ? contentEnv.MaxY : 4000.0);

                    double geomMinX = contentEnv.IsValid ? Math.Min(contentEnv.MinX, gridMinX) : gridMinX;
                    double geomMaxX = contentEnv.IsValid ? Math.Max(contentEnv.MaxX, gridMaxX) : gridMaxX;
                    double geomMinY = contentEnv.IsValid ? Math.Min(contentEnv.MinY, gridMinY) : gridMinY;
                    double geomMaxY = contentEnv.IsValid ? Math.Max(contentEnv.MaxY, gridMaxY) : gridMaxY;

                    double pad = 8.0 * scale;
                    double yBotEnd = hasBottomDim ? Math.Min(dimMinBottomY - pad, geomMinY - 14.0 * scale) : (geomMinY - 14.0 * scale);
                    double yTopEnd = bothSides
                        ? (hasTopDim ? Math.Max(dimMaxTopY + pad, geomMaxY + 14.0 * scale) : (geomMaxY + 14.0 * scale))
                        : (geomMaxY + 6.0 * scale);
                    double xLeftEnd = hasLeftDim ? Math.Min(dimMinLeftX - pad, geomMinX - 14.0 * scale) : (geomMinX - 14.0 * scale);
                    double xRightEnd = bothSides
                        ? (hasRightDim ? Math.Max(dimMaxRightX + pad, geomMaxX + 14.0 * scale) : (geomMaxX + 14.0 * scale))
                        : (geomMaxX + 6.0 * scale);

                    foreach (var ax in xList)
                    {
                        Emit(new Line(new XYZ(ax.coord, yBotEnd, 0), new XYZ(ax.coord, yTopEnd, 0))
                        {
                            Layer = lyrAxes,
                            LineTypeScale = scale
                        });
                        if (bubbleBlk != null)
                        {
                            Emit(GostSymbols.CreateBlockInsert(
                                bubbleBlk, new XYZ(ax.coord, yBotEnd - bubbleR, 0), lyrAxes, scale, scale, 0.0,
                                new Dictionary<string, string> { ["AXIS"] = ax.label }));
                            if (bothSides)
                            {
                                Emit(GostSymbols.CreateBlockInsert(
                                    bubbleBlk, new XYZ(ax.coord, yTopEnd + bubbleR, 0), lyrAxes, scale, scale, 0.0,
                                    new Dictionary<string, string> { ["AXIS"] = ax.label }));
                            }
                        }
                    }

                    foreach (var ay in yList)
                    {
                        Emit(new Line(new XYZ(xLeftEnd, ay.coord, 0), new XYZ(xRightEnd, ay.coord, 0))
                        {
                            Layer = lyrAxes,
                            LineTypeScale = scale
                        });
                        if (bubbleBlk != null)
                        {
                            Emit(GostSymbols.CreateBlockInsert(
                                bubbleBlk, new XYZ(xLeftEnd - bubbleR, ay.coord, 0), lyrAxes, scale, scale, 0.0,
                                new Dictionary<string, string> { ["AXIS"] = ay.label }));
                            if (bothSides)
                            {
                                Emit(GostSymbols.CreateBlockInsert(
                                    bubbleBlk, new XYZ(xRightEnd + bubbleR, ay.coord, 0), lyrAxes, scale, scale, 0.0,
                                    new Dictionary<string, string> { ["AXIS"] = ay.label }));
                            }
                        }
                    }
                }
            }

            // 5. DimensionChains (multi-tier exterior DimensionLinear chains)
            if (scene["dimension_chains"] is JArray dimChains)
            {
                foreach (var dc in dimChains.OfType<JObject>())
                {
                    var stations = new List<double>();
                    if (dc["stations_mm"] is JArray stArr)
                    {
                        foreach (var tok in stArr)
                            stations.Add(PrimitiveBuilder.ToDouble(tok));
                    }
                    if (stations.Count < 2) continue;

                    string dimLayerName = (dc.Value<string>("layer") ?? "IR_Размеры").Trim();
                    var dimLyr = GostStandards.EnsureLayer(doc, dimLayerName, 8, 0.18, "Continuous");
                    string orient = (dc.Value<string>("orientation") ?? "horizontal").Trim().ToLowerInvariant();
                    double anchorCoord = PrimitiveBuilder.ToDouble(dc["anchor_coord_mm"], 0.0);
                    double offsetCoord = PrimitiveBuilder.ToDouble(dc["resolved_offset_coord_mm"], 0.0);
                    bool isVert = orient == "vertical";

                    for (int i = 0; i < stations.Count - 1; i++)
                    {
                        double s0 = stations[i];
                        double s1 = stations[i + 1];
                        if (Math.Abs(s1 - s0) < 1.0) continue;

                        var dl = new DimensionLinear
                        {
                            FirstPoint = isVert ? new XYZ(anchorCoord, s0, 0) : new XYZ(s0, anchorCoord, 0),
                            SecondPoint = isVert ? new XYZ(anchorCoord, s1, 0) : new XYZ(s1, anchorCoord, 0),
                            DefinitionPoint = isVert ? new XYZ(offsetCoord, s1, 0) : new XYZ(s1, offsetCoord, 0),
                            Rotation = isVert ? Math.PI * 0.5 : 0.0,
                            Style = dimStyle,
                            Layer = dimLyr
                        };
                        PrimitiveBuilder.FinalizeDimension(doc, dl, scale, dimLyr);
                        Emit(dl);
                    }
                }
            }

            // 6. Annotations (room_tag / text / callout)
            if (scene["annotations"] is JArray annArr)
            {
                var roomTagBlk = GostSymbols.EnsureProfileSymbolBlock(doc, "SPDS_ROOM_TAG", effProfile);
                foreach (var an in annArr.OfType<JObject>())
                {
                    if (an.Value<bool?>("hidden") ?? false) continue;

                    string style = (an.Value<string>("style") ?? "text").Trim().ToLowerInvariant();
                    string layerName = (an.Value<string>("layer") ?? (style == "room_tag" ? "IR_Помещения" : "IR_Аннотации")).Trim();
                    var anLyr = GostStandards.EnsureLayer(doc, layerName, 7, 0.25);
                    var pos = PrimitiveBuilder.ParseXY(an["placed_pos_mm"] ?? an["preferred_pos_mm"]);
                    var prefPos = PrimitiveBuilder.ParseXY(an["preferred_pos_mm"] ?? an["placed_pos_mm"]);
                    var meta = an["meta"] as JObject ?? new JObject();

                    if (style == "room_tag" && roomTagBlk != null)
                    {
                        string num = (meta.Value<string>("number") ?? "").Trim();
                        string name = (meta.Value<string>("name") ?? an.Value<string>("text") ?? "").Trim();
                        string areaStr = (meta.Value<string>("area_str") ?? "").Trim();
                        if (string.IsNullOrEmpty(areaStr) && meta["area_m2"] != null)
                        {
                            double areaM2 = PrimitiveBuilder.ToDouble(meta["area_m2"], 0.0);
                            areaStr = areaM2.ToString("0.0", CultureInfo.InvariantCulture).Replace('.', ',');
                        }
                        Emit(GostSymbols.CreateBlockInsert(
                            roomTagBlk,
                            new XYZ(pos.X, pos.Y, 0),
                            anLyr,
                            scale, scale, 0.0,
                            new Dictionary<string, string>
                            {
                                ["NUM"] = num,
                                ["NAME"] = name,
                                ["AREA"] = areaStr
                            }));
                        continue;
                    }

                    string txt = (an.Value<string>("text") ?? "").Trim();
                    if (string.IsNullOrEmpty(txt)) continue;

                    double thPaper = Math.Max(1.8, PrimitiveBuilder.ToDouble(an["text_height_paper_mm"], 2.5));
                    var mt = new MText
                    {
                        Value = txt,
                        InsertPoint = new XYZ(pos.X, pos.Y, 0),
                        Height = thPaper * scale,
                        AttachmentPoint = AttachmentPointType.MiddleCenter,
                        Style = textStyle,
                        Layer = anLyr
                    };
                    if (meta.Value<bool?>("background_mask") ?? false)
                    {
                        mt.BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor;
                        mt.BackgroundScale = 1.15;
                    }
                    Emit(mt);

                    bool moved = an.Value<bool?>("moved") ?? false;
                    bool useLeader = an.Value<bool?>("use_leader_if_moved") ?? false;
                    if (moved && useLeader && GeometryMath2D.Distance(prefPos, pos) > 2.0 * scale)
                    {
                        var lyrLeader = GostStandards.EnsureLayer(doc, "IR_Выноски", 8, 0.18);
                        Emit(new Line(new XYZ(prefPos.X, prefPos.Y, 0), new XYZ(pos.X, pos.Y, 0)) { Layer = lyrLeader });
                    }
                }
            }

            // 7. Forward docked Paper Space tables
            if (outDeferredPaperTables != null && scene["tables"] is JArray tblArr)
            {
                foreach (var tbl in tblArr.OfType<JObject>())
                {
                    var clone = (JObject)tbl.DeepClone();
                    if (string.IsNullOrWhiteSpace(clone.Value<string>("layout")) && !string.IsNullOrWhiteSpace(targetSheetName))
                        clone["layout"] = targetSheetName;
                    if (string.IsNullOrWhiteSpace(clone.Value<string>("dock")))
                        clone["dock"] = "top_right";
                    outDeferredPaperTables.Add(clone);
                }
            }

            return created;
        }

        private static void EmitStairElement(
            CadDocument doc,
            BlockRecord targetBlock,
            Box2D spBox,
            JObject props,
            Layer lyrStair,
            double scale,
            TextStyle textStyle,
            List<Entity> created)
        {
            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            var lyrThin = GostStandards.EnsureLayer(doc, "IR_Лестницы_Тонкие", 8, 0.18);
            double x0 = spBox.MinX, y0 = spBox.MinY;
            double totalL = spBox.Width;
            double totalW = spBox.Height;
            bool verticalSpan = totalW > totalL * 1.05;
            int flights = Math.Max(1, Math.Min(2, props.Value<int?>("flights") ?? 2));
            int risers = Math.Max(4, props.Value<int?>("risers") ?? 18);
            int treadsPerFlight = Math.Max(3, risers / flights);
            string mark = (props.Value<string>("mark") ?? "ЛК-1").Trim();

            var box = new LwPolyline { IsClosed = true, Layer = lyrStair };
            box.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0)));
            box.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + totalL, y0)));
            box.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + totalL, y0 + totalW)));
            box.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0 + totalW)));
            Emit(box);

            if (!verticalSpan)
            {
                // Run along +X, width along Y
                double wellGap = Math.Min(140.0, totalW * 0.08);
                double flightW = flights == 2 ? (totalW - wellGap) * 0.5 : totalW;
                double landingD = flights == 2 ? Math.Min(totalL * 0.35, Math.Max(900.0, flightW)) : 0.0;
                double flightLen = Math.Max(400.0, totalL - landingD);
                double stepDx = flightLen / treadsPerFlight;

                for (int t = 1; t < treadsPerFlight; t++)
                {
                    double x = x0 + t * stepDx;
                    Emit(new Line(new XYZ(x, y0, 0), new XYZ(x, y0 + flightW, 0)) { Layer = lyrThin });
                    if (flights == 2)
                        Emit(new Line(new XYZ(x, y0 + flightW + wellGap, 0), new XYZ(x, y0 + totalW, 0)) { Layer = lyrThin });
                }
                if (flights == 2)
                {
                    Emit(new Line(new XYZ(x0 + flightLen, y0, 0), new XYZ(x0 + flightLen, y0 + totalW, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0, y0 + flightW, 0), new XYZ(x0 + flightLen, y0 + flightW, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0, y0 + flightW + wellGap, 0), new XYZ(x0 + flightLen, y0 + flightW + wellGap, 0)) { Layer = lyrStair });
                }
                double wlY1 = y0 + flightW * 0.5;
                double turnX = x0 + flightLen + (flights == 2 ? landingD * 0.5 : -stepDx * 0.4);
                Emit(new Line(new XYZ(x0 + stepDx * 0.4, wlY1, 0), new XYZ(turnX, wlY1, 0)) { Layer = lyrStair });
                Emit(new Circle { Center = new XYZ(x0 + stepDx * 0.4, wlY1, 0), Radius = 1.4 * scale, Layer = lyrStair });
                if (flights == 2)
                {
                    double wlY2 = y0 + flightW + wellGap + flightW * 0.5;
                    Emit(new Line(new XYZ(turnX, wlY1, 0), new XYZ(turnX, wlY2, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(turnX, wlY2, 0), new XYZ(x0 + stepDx * 0.5, wlY2, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0 + stepDx * 0.5, wlY2, 0), new XYZ(x0 + stepDx * 0.5 + 3.0 * scale, wlY2 + 1.4 * scale, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0 + stepDx * 0.5, wlY2, 0), new XYZ(x0 + stepDx * 0.5 + 3.0 * scale, wlY2 - 1.4 * scale, 0)) { Layer = lyrStair });
                }
            }
            else
            {
                // Run along +Y, width along X (typical vertical stairwell bay)
                double wellGap = Math.Min(140.0, totalL * 0.08);
                double flightW = flights == 2 ? (totalL - wellGap) * 0.5 : totalL;
                double landingD = flights == 2 ? Math.Min(totalW * 0.35, Math.Max(900.0, flightW)) : 0.0;
                double flightLen = Math.Max(400.0, totalW - landingD);
                double stepDy = flightLen / treadsPerFlight;

                for (int t = 1; t < treadsPerFlight; t++)
                {
                    double y = y0 + t * stepDy;
                    Emit(new Line(new XYZ(x0, y, 0), new XYZ(x0 + flightW, y, 0)) { Layer = lyrThin });
                    if (flights == 2)
                        Emit(new Line(new XYZ(x0 + flightW + wellGap, y, 0), new XYZ(x0 + totalL, y, 0)) { Layer = lyrThin });
                }
                if (flights == 2)
                {
                    Emit(new Line(new XYZ(x0, y0 + flightLen, 0), new XYZ(x0 + totalL, y0 + flightLen, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0 + flightW, y0, 0), new XYZ(x0 + flightW, y0 + flightLen, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(x0 + flightW + wellGap, y0, 0), new XYZ(x0 + flightW + wellGap, y0 + flightLen, 0)) { Layer = lyrStair });
                }
                double wlX1 = x0 + flightW * 0.5;
                double turnY = y0 + flightLen + (flights == 2 ? landingD * 0.5 : -stepDy * 0.4);
                Emit(new Line(new XYZ(wlX1, y0 + stepDy * 0.4, 0), new XYZ(wlX1, turnY, 0)) { Layer = lyrStair });
                Emit(new Circle { Center = new XYZ(wlX1, y0 + stepDy * 0.4, 0), Radius = 1.4 * scale, Layer = lyrStair });
                if (flights == 2)
                {
                    double wlX2 = x0 + flightW + wellGap + flightW * 0.5;
                    Emit(new Line(new XYZ(wlX1, turnY, 0), new XYZ(wlX2, turnY, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(wlX2, turnY, 0), new XYZ(wlX2, y0 + stepDy * 0.5, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(wlX2, y0 + stepDy * 0.5, 0), new XYZ(wlX2 + 1.4 * scale, y0 + stepDy * 0.5 + 3.0 * scale, 0)) { Layer = lyrStair });
                    Emit(new Line(new XYZ(wlX2, y0 + stepDy * 0.5, 0), new XYZ(wlX2 - 1.4 * scale, y0 + stepDy * 0.5 + 3.0 * scale, 0)) { Layer = lyrStair });
                }
            }

            if (!string.IsNullOrEmpty(mark))
            {
                var lyrTxt = GostStandards.EnsureLayer(doc, "IR_Лестницы_Текст", 7, 0.25);
                Emit(new MText
                {
                    Value = mark,
                    InsertPoint = new XYZ(spBox.Center.X, spBox.Center.Y, 0),
                    Height = 2.5 * scale,
                    AttachmentPoint = AttachmentPointType.MiddleCenter,
                    BackgroundFillFlags = BackgroundFillFlags.UseDrawingWindowColor,
                    BackgroundScale = 1.15,
                    Style = textStyle,
                    Layer = lyrTxt
                });
            }
        }

        private static Box2D ParseRectBox(JToken tok)
        {
            if (tok is JArray arr && arr.Count >= 4)
            {
                double x1 = PrimitiveBuilder.ToDouble(arr[0]);
                double y1 = PrimitiveBuilder.ToDouble(arr[1]);
                double x2 = PrimitiveBuilder.ToDouble(arr[2]);
                double y2 = PrimitiveBuilder.ToDouble(arr[3]);
                double minX = Math.Min(x1, x2), maxX = Math.Max(x1, x2);
                double minY = Math.Min(y1, y2), maxY = Math.Max(y1, y2);
                if (maxX - minX > 1e-3 && maxY - minY > 1e-3)
                    return new Box2D(minX, minY, maxX, maxY);
            }
            return Box2D.Empty;
        }

        private static List<(string label, double coord)> ParseDatumList(JToken tok)
        {
            var res = new List<(string label, double coord)>();
            if (!(tok is JArray arr)) return res;
            foreach (var item in arr.OfType<JObject>())
            {
                string id = (item.Value<string>("label") ?? item.Value<string>("id") ?? "").Trim();
                double coord = PrimitiveBuilder.ToDouble(item["coord_mm"], 0.0);
                if (!string.IsNullOrEmpty(id))
                    res.Add((id, coord));
            }
            return res;
        }

        private static double Wrap0To2Pi(double rad)
        {
            double twoPi = 2.0 * Math.PI;
            double a = rad % twoPi;
            if (a < 0.0) a += twoPi;
            return a;
        }
    }
}
