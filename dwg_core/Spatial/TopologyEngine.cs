using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// Topological CAD analyzer:
    /// 1. extract_topology: planar half-edge arrangement of wall segments (+ door/window opening bridges)
    ///    to automatically discover closed room polygons, compute exact net areas/perimeters, bind room tags,
    ///    and classify every equipment block, text, and cable/pipe inside each room for automated BOQ/specifications,
    ///    PLUS connected-graph network tracing (total branch lengths, T-junctions, dangling ends, connected equipment).
    /// 2. detect_clashes: R-tree broad-phase + exact segment/polygon narrow-phase clash & clearance violation detector
    ///    between specified layer groups (e.g. HVAC ducts vs structural columns/beams or electrical trays).
    /// </summary>
    internal static class TopologyEngine
    {
        public sealed class DetectedRoom
        {
            public int Id;
            public string Number;
            public string Name;
            public double AreaM2;
            public double PerimeterM;
            public int IslandsCount;
            public double IslandsAreaM2;
            public XY Centroid;
            public Box2D Bounds;
            public List<XY> Polygon;
        }

        private sealed class HalfEdge
        {
            public int Id;
            public int From;
            public int To;
            public double Angle;
            public HalfEdge Twin;
            public bool Visited;
        }

        public static JObject ExtractTopology(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "").Trim();
            double minRoomAreaM2 = Math.Max(0.2, req.Value<double?>("min_room_area_m2") ?? 1.2);
            double maxRoomAreaM2 = Math.Max(50.0, req.Value<double?>("max_room_area_m2") ?? 50000.0);
            bool traceNetworks = req.Value<bool?>("trace_networks") ?? true;

            var wallLayers = SpatialIndexer.ParseStringSet(req["wall_layers"]);
            var networkLayers = SpatialIndexer.ParseStringSet(req["network_layers"]);

            var warnings = new List<string>();
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            var doc = DwgHelpers.LoadDocument(path, warnings);
            double unitScaleToMeters = req.Value<double?>("unit_to_meters")
                ?? DwgHelpers.GetUnitToMetersFromHeader(doc, 0.001);
            double minSnap = 0.001 / Math.Max(1e-6, unitScaleToMeters);
            double defSnap = 0.018 / Math.Max(1e-6, unitScaleToMeters);
            double snapTol = Math.Max(minSnap, req.Value<double?>("snap_tolerance") ?? defSnap);
            var lay = SpatialIndexer.ResolveLayout(doc, layoutName);

            var tree = SpatialIndexer.BuildIndex(lay, expandBlocks: false, extractSegments: true, out var topItems, expandXrefs: true, warnings: warnings);

            // 1. Collect architectural boundary segments (walls + door/window opening bridges)
            var wallSegments = new List<(XY a, XY b)>();
            var wallSegHandles = new List<string>();
            var wallPolyRects = new List<Box2D>();

            foreach (var it in topItems)
            {
                bool isWallLayer = wallLayers.Count > 0
                    ? wallLayers.Any(wl => it.LayerName.IndexOf(wl, StringComparison.OrdinalIgnoreCase) >= 0)
                    : IsLikelyWallLayer(it.LayerName);

                if (isWallLayer && it.Segments != null && it.Segments.Count > 0)
                {
                    string hStr = DwgHelpers.FormatHandle(it.EntityHandle);
                    // Curved walls: fine chords for the area, but not so short that endpoints merge.
                    bool curved = it.VisiblePieces == null && (it.Entity is Circle || CurveFlattening.PathVertices(it.Entity).Any(v => v.Bulge != 0));
                    foreach (var s in curved ? SpatialIndexer.ExtractEntitySegments(it.Entity, it.WorldTransform, 4 * snapTol) : it.Segments)
                    {
                        wallSegments.Add((s.A, s.B));
                        wallSegHandles.Add(hStr);
                    }
                    if (it.Entity is LwPolyline lwp && lwp.IsClosed && it.WorldBounds.Area > 0)
                    {
                        double minDimM = Math.Min(it.WorldBounds.Width, it.WorldBounds.Height) * unitScaleToMeters;
                        if (minDimM <= 0.65)
                            wallPolyRects.Add(it.WorldBounds);
                    }
                }
                else if (it.Entity is Insert ins)
                {
                    string bn = (ins.Block?.Name ?? "").ToUpperInvariant();
                    bool isOpening = bn.Contains("DOOR") || bn.Contains("WINDOW") || bn.Contains("ДВЕР") || bn.Contains("ОКН") ||
                                     it.LayerName.IndexOf("Двер", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                     it.LayerName.IndexOf("Окн", StringComparison.OrdinalIgnoreCase) >= 0;
                    if (isOpening)
                    {
                        string hStr = DwgHelpers.FormatHandle(it.EntityHandle);
                        // Bridge opening jamb-to-jamb along the host wall axis so rooms with doors/windows close cleanly!
                        double span = Math.Abs(ins.XScale) > 100 ? ins.XScale : it.WorldBounds.Width;
                        double cos = Math.Cos(ins.Rotation), sin = Math.Sin(ins.Rotation);
                        var p0 = new XY(ins.InsertPoint.X, ins.InsertPoint.Y);
                        var p1 = new XY(p0.X + span * cos, p0.Y + span * sin);
                        // Add a pair of offset bridge lines or centerline bridge extended slightly to touch wall jambs
                        double ext = 35.0;
                        double ux = Math.Sign(span) * cos, uy = Math.Sign(span) * sin;
                        var b0 = new XY(p0.X - ux * ext, p0.Y - uy * ext);
                        var b1 = new XY(p1.X + ux * ext, p1.Y + uy * ext);
                        wallSegments.Add((b0, b1));
                        wallSegHandles.Add(hStr);

                        // Also bridge both outer/inner faces of double-line walls (up to +/- 220 mm normal)
                        var nearbyWalls = tree.Query(it.WorldBounds.Inflate(250.0))
                            .Where(e => wallLayers.Count > 0
                                ? wallLayers.Any(wl => e.Value.LayerName.IndexOf(wl, StringComparison.OrdinalIgnoreCase) >= 0)
                                : IsLikelyWallLayer(e.Value.LayerName))
                            .ToList();
                        double nx = -uy, ny = ux;
                        double wallHalfT = 0.0;
                        foreach (var nw in nearbyWalls)
                        {
                            double minDim = Math.Min(nw.Bounds.Width, nw.Bounds.Height);
                            if (minDim >= 80 && minDim <= 600)
                                wallHalfT = Math.Max(wallHalfT, minDim * 0.5);
                        }
                        if (wallHalfT >= 40.0)
                        {
                            wallSegments.Add((new XY(b0.X + nx * wallHalfT, b0.Y + ny * wallHalfT),
                                              new XY(b1.X + nx * wallHalfT, b1.Y + ny * wallHalfT)));
                            wallSegHandles.Add(hStr);
                            wallSegments.Add((new XY(b0.X - nx * wallHalfT, b0.Y - ny * wallHalfT),
                                              new XY(b1.X - nx * wallHalfT, b1.Y - ny * wallHalfT)));
                            wallSegHandles.Add(hStr);
                        }
                    }
                }
            }

            // 2. Planar Graph Half-Edge Face Extraction -> Closed Rooms + small interior islands + open contour gaps
            var rooms = ExtractMinimalFaces(wallSegments, wallSegHandles, snapTol, unitScaleToMeters, minRoomAreaM2, maxRoomAreaM2, warnings, out var smallIslands, out var openGapsJson);

            // Filter out polygons that are actually solid wall strips (very high aspect ratio or exact match to a wall rectangle)
            rooms = rooms.Where(r => !IsWallStripPolygon(r, wallPolyRects, unitScaleToMeters)).ToList();

            // Fallback: if no planar-graph rooms were found, check closed room/zone polylines directly
            if (rooms.Count == 0)
            {
                int idSeq = 1;
                foreach (var it in topItems)
                {
                    if (it.Entity is LwPolyline lwp && lwp.IsClosed)
                    {
                        double areaM2 = GeometryMath2D.ComputeExactLwPolylineArea(lwp) * unitScaleToMeters * unitScaleToMeters;
                        if (areaM2 >= 0.04 && areaM2 <= maxRoomAreaM2)
                        {
                            var pts = GeometryMath2D.SampleLwPolyline(lwp, 12);
                            if (pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) < 1e-4)
                                pts.RemoveAt(pts.Count - 1);
                            var polyRoom = new DetectedRoom
                            {
                                Id = areaM2 >= minRoomAreaM2 ? idSeq++ : 0,
                                AreaM2 = Math.Round(areaM2, 2),
                                PerimeterM = Math.Round(GeometryMath2D.ComputeExactLwPolylineLength(lwp) * unitScaleToMeters, 2),
                                Centroid = GeometryMath2D.ComputePolygonCentroid(pts),
                                Bounds = it.WorldBounds,
                                Polygon = pts
                            };
                            if (areaM2 >= minRoomAreaM2) rooms.Add(polyRoom);
                            else smallIslands.Add(polyRoom);
                        }
                    }
                }
            }

            // Subtract interior islands (columns, vertical shafts, or nested rooms) from their immediate enclosing parent room!
            if (rooms.Count > 0)
            {
                var islandCandidates = new List<DetectedRoom>();
                islandCandidates.AddRange(smallIslands);
                islandCandidates.AddRange(rooms);

                foreach (var isl in islandCandidates)
                {
                    if (isl.Polygon == null || isl.Polygon.Count < 3 || isl.AreaM2 <= 0.01) continue;
                    DetectedRoom bestParent = null;
                    foreach (var parent in rooms)
                    {
                        if (ReferenceEquals(parent, isl)) continue;
                        if (parent.AreaM2 <= isl.AreaM2 * 1.02) continue;
                        if (parent.Bounds.MinX > isl.Bounds.MinX + snapTol || parent.Bounds.MaxX < isl.Bounds.MaxX - snapTol ||
                            parent.Bounds.MinY > isl.Bounds.MinY + snapTol || parent.Bounds.MaxY < isl.Bounds.MaxY - snapTol)
                            continue;
                        if (!GeometryMath2D.PointInPolygon(isl.Centroid, parent.Polygon))
                            continue;
                        int insideVerts = 0;
                        foreach (var v in isl.Polygon)
                        {
                            if (GeometryMath2D.PointInPolygon(v, parent.Polygon)) insideVerts++;
                        }
                        if (insideVerts * 4 < isl.Polygon.Count * 3) continue; // require >= 75% vertices strictly inside

                        if (bestParent == null || parent.AreaM2 < bestParent.AreaM2)
                            bestParent = parent;
                    }
                    if (bestParent != null)
                    {
                        bestParent.IslandsCount++;
                        bestParent.IslandsAreaM2 += isl.AreaM2;
                    }
                }
                foreach (var r in rooms)
                {
                    if (r.IslandsAreaM2 > 0.0)
                    {
                        r.AreaM2 = Math.Round(Math.Max(0.0, r.AreaM2 - r.IslandsAreaM2), 2);
                    }
                }
            }

            // 3. Classify every room tag, equipment block, text, and cable/pipe inside each room!
            var roomsJson = new JArray();
            double totalDetectedAreaM2 = 0.0;

            foreach (var room in rooms.OrderByDescending(r => r.AreaM2))
            {
                var candidates = tree.Query(room.Bounds);
                var blocksInside = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                var equipmentList = new JArray();
                var textsInside = new List<string>();
                var layerLengthsInsideM = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);

                foreach (var hit in candidates)
                {
                    var it = hit.Value;
                    bool isWall = wallLayers.Count > 0
                        ? wallLayers.Any(wl => it.LayerName.IndexOf(wl, StringComparison.OrdinalIgnoreCase) >= 0)
                        : IsLikelyWallLayer(it.LayerName);
                    if (isWall) continue;

                    // Test centroid / anchor containment
                    XY testPt = it.WorldBounds.Center;
                    if (it.Entity is Insert insRef) testPt = new XY(insRef.InsertPoint.X, insRef.InsertPoint.Y);
                    if (!GeometryMath2D.PointInPolygon(testPt, room.Polygon))
                        continue;

                    if (it.Entity is Insert ins && !(it.Entity is TableEntity))
                    {
                        string bn = ins.Block?.Name ?? "";
                        if (bn.IndexOf("ROOM_TAG", StringComparison.OrdinalIgnoreCase) >= 0 && ins.Attributes != null)
                        {
                            foreach (var att in ins.Attributes)
                            {
                                if (att == null) continue;
                                string t = (att.Tag ?? "").ToUpperInvariant();
                                string v = (att.Value ?? "").Trim();
                                if (t == "NUM" && !string.IsNullOrEmpty(v)) room.Number = v;
                                else if (t == "NAME" && !string.IsNullOrEmpty(v)) room.Name = v;
                            }
                            continue;
                        }
                        if (bn.IndexOf("DOOR", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            bn.IndexOf("WINDOW", StringComparison.OrdinalIgnoreCase) >= 0 ||
                            bn.IndexOf("AXIS", StringComparison.OrdinalIgnoreCase) >= 0)
                            continue;

                        string key = $"{bn} | {it.LayerName}";
                        blocksInside[key] = blocksInside.TryGetValue(key, out int bc) ? bc + 1 : 1;
                        if (equipmentList.Count < 80)
                        {
                            equipmentList.Add(new JObject
                            {
                                ["handle"] = DwgHelpers.FormatHandle(ins.Handle),
                                ["block"] = bn,
                                ["layer"] = it.LayerName,
                                ["attributes"] = it.TextValue,
                                ["pos"] = new JArray(Math.Round(ins.InsertPoint.X, 1), Math.Round(ins.InsertPoint.Y, 1))
                            });
                        }
                    }
                    else if ((it.Entity is TextEntity || it.Entity is MText) && !string.IsNullOrWhiteSpace(it.TextValue))
                    {
                        if (textsInside.Count < 20)
                            textsInside.Add(it.TextValue);
                    }
                    else if (it.Entity is Line || it.Entity is LwPolyline)
                    {
                        double lenMm = 0;
                        if (it.Entity is Line ln)
                            lenMm = GeometryMath2D.Distance(new XY(ln.StartPoint.X, ln.StartPoint.Y), new XY(ln.EndPoint.X, ln.EndPoint.Y));
                        else if (it.Entity is LwPolyline lp && !lp.IsClosed)
                            lenMm = GeometryMath2D.ComputeExactLwPolylineLength(lp);

                        if (lenMm > 10.0)
                        {
                            double lenM = lenMm * unitScaleToMeters;
                            layerLengthsInsideM[it.LayerName] = layerLengthsInsideM.TryGetValue(it.LayerName, out double lv) ? lv + lenM : lenM;
                        }
                    }
                }

                if (string.IsNullOrEmpty(room.Number))
                    room.Number = $"R{room.Id}";
                if (string.IsNullOrEmpty(room.Name) && textsInside.Count > 0)
                    room.Name = textsInside[0];

                totalDetectedAreaM2 += room.AreaM2;

                var blockCountsObj = new JObject();
                foreach (var kv in blocksInside.OrderByDescending(k => k.Value))
                    blockCountsObj[kv.Key] = kv.Value;

                var lenObj = new JObject();
                foreach (var kv in layerLengthsInsideM.OrderByDescending(k => k.Value))
                    lenObj[kv.Key] = Math.Round(kv.Value, 2);

                var roomObj = new JObject
                {
                    ["id"] = room.Id,
                    ["number"] = room.Number,
                    ["name"] = room.Name ?? "",
                    ["area_m2"] = Math.Round(room.AreaM2, 2),
                    ["perimeter_m"] = Math.Round(room.PerimeterM, 2),
                    ["centroid"] = new JArray(Math.Round(room.Centroid.X, 1), Math.Round(room.Centroid.Y, 1)),
                    ["bbox"] = new JArray(
                        Math.Round(room.Bounds.MinX, 1), Math.Round(room.Bounds.MinY, 1),
                        Math.Round(room.Bounds.MaxX, 1), Math.Round(room.Bounds.MaxY, 1)),
                    ["block_counts"] = blockCountsObj,
                    ["contained_equipment"] = equipmentList,
                    ["contained_lengths_m"] = lenObj,
                    ["texts"] = new JArray(textsInside)
                };
                if (room.IslandsCount > 0)
                {
                    roomObj["islands_subtracted_count"] = room.IslandsCount;
                    roomObj["islands_subtracted_area_m2"] = Math.Round(room.IslandsAreaM2, 2);
                }
                roomsJson.Add(roomObj);
            }

            // 4. Connected Network Graph Tracing (MEP cables, pipes, ducts)
            var networksJson = new JArray();
            if (traceNetworks)
            {
                networksJson = TraceConnectedNetworks(topItems, tree, networkLayers, snapTol * 1.5, unitScaleToMeters);
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Planar Topology & Network Graph Engine",
                ["layout"] = lay.Name,
                ["rooms_count"] = roomsJson.Count,
                ["total_rooms_area_m2"] = Math.Round(totalDetectedAreaM2, 2),
                ["rooms"] = roomsJson,
                ["networks_count"] = networksJson.Count,
                ["networks"] = networksJson,
                ["open_gaps_count"] = openGapsJson.Count,
                ["open_gaps"] = openGapsJson,
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            }
        }

        public static JObject DetectClashes(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "").Trim();
            double clearanceMm = Math.Max(0.0, req.Value<double?>("clearance_mm") ?? req.Value<double?>("clearance") ?? 0.0);
            int maxClashes = Math.Max(10, Math.Min(500, req.Value<int?>("max_clashes") ?? 100));

            var groupA = SpatialIndexer.ParseStringSet(req["layer_group_a"] ?? req["layers_a"]);
            var groupB = SpatialIndexer.ParseStringSet(req["layer_group_b"] ?? req["layers_b"]);
            string sourceA = (req.Value<string>("source_a") ?? "").Trim(); // "", "host", "xref", or specific xref block name
            string sourceB = (req.Value<string>("source_b") ?? "").Trim();

            var warnings = new List<string>();
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
            var doc = DwgHelpers.LoadDocument(path, warnings);
            var lay = SpatialIndexer.ResolveLayout(doc, layoutName);

            var tree = SpatialIndexer.BuildIndex(lay, expandBlocks: true, extractSegments: true, out var allItems, expandXrefs: true, warnings: warnings);

            // Build discipline pairs to check
            var pairs = new List<(HashSet<string> a, HashSet<string> b, string label)>();
            if (groupA.Count > 0 && groupB.Count > 0)
            {
                pairs.Add((groupA, groupB, $"{string.Join("/", groupA)} vs {string.Join("/", groupB)}"));
            }
            else if (!string.IsNullOrEmpty(sourceA) || !string.IsNullOrEmpty(sourceB))
            {
                // Cross-source clash check (e.g., host drawing vs XRef geobase/AR/KR!)
                pairs.Add((groupA, groupB, $"{(string.IsNullOrEmpty(sourceA) ? "Все" : sourceA)} vs {(string.IsNullOrEmpty(sourceB) ? "Все" : sourceB)}"));
            }
            else
            {
                // Auto cross-discipline clash matrix (HVAC / Plumbing / Electrical vs Structural)
                pairs.Add((new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ОВ_Сети", "ОВ_Воздуховоды", "HVAC", "DUCT" },
                           new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "КР_Колонны", "КЖ_Колонны", "КР_Балки", "АР_Стены", "STRUCT" },
                           "ОВ vs Конструкции"));
                pairs.Add((new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ВК_Сети", "ВК_Трубы", "PIPE" },
                           new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "КР_Колонны", "КЖ_Колонны", "КР_Балки", "ЭОМ_Сети", "ЭОМ_Кабели" },
                           "ВК vs Конструкции/ЭОМ"));
                pairs.Add((new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ЭОМ_Сети", "ЭОМ_Кабели", "CABLE" },
                           new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "КР_Колонны", "КЖ_Колонны", "ОВ_Сети" },
                           "ЭОМ vs Конструкции/ОВ"));
            }

            bool MatchesSource(SpatialItem it, string srcFilter)
            {
                if (string.IsNullOrEmpty(srcFilter)) return true;
                if (srcFilter.Equals("host", StringComparison.OrdinalIgnoreCase))
                    return string.IsNullOrEmpty(it.XrefName);
                if (srcFilter.Equals("xref", StringComparison.OrdinalIgnoreCase))
                    return !string.IsNullOrEmpty(it.XrefName);
                return !string.IsNullOrEmpty(it.XrefName) &&
                       it.XrefName.IndexOf(srcFilter, StringComparison.OrdinalIgnoreCase) >= 0;
            }

            bool MatchesGroup(SpatialItem it, HashSet<string> patterns)
            {
                if (patterns == null || patterns.Count == 0) return true;
                return patterns.Any(p =>
                    it.LayerName.IndexOf(p, StringComparison.OrdinalIgnoreCase) >= 0 ||
                    (!string.IsNullOrEmpty(it.RawLayerName) && it.RawLayerName.IndexOf(p, StringComparison.OrdinalIgnoreCase) >= 0));
            }

            var clashes = new JArray();
            var seenPairs = new HashSet<string>();

            foreach (var (patA, patB, pairLabel) in pairs)
            {
                var itemsA = allItems.Where(it => it.Segments != null && it.Segments.Count > 0 &&
                                                  MatchesSource(it, sourceA) && MatchesGroup(it, patA)).ToList();
                if (itemsA.Count == 0) continue;

                foreach (var a in itemsA)
                {
                    if (clashes.Count >= maxClashes) break;

                    var searchBox = a.WorldBounds.Inflate(clearanceMm + 1.0);
                    foreach (var cand in tree.Query(searchBox))
                    {
                        var b = cand.Value;
                        if (ReferenceEquals(a, b)) continue;
                        if (string.IsNullOrEmpty(a.XrefName) && string.IsNullOrEmpty(b.XrefName) && b.RootHandle == a.RootHandle)
                            continue;
                        if (b.Segments == null || b.Segments.Count == 0) continue;
                        if (!MatchesSource(b, sourceB) || !MatchesGroup(b, patB)) continue;

                        string idA = $"{a.XrefName}#{a.InsertPath}#{a.EntityHandle}";
                        string idB = $"{b.XrefName}#{b.InsertPath}#{b.EntityHandle}";
                        string pairKey = string.CompareOrdinal(idA, idB) <= 0 ? (idA + "|" + idB) : (idB + "|" + idA);
                        if (seenPairs.Contains(pairKey)) continue;

                        if (CurveIntersections2D.TryClash(a, b, clearanceMm, out XY clashPt, out double minDist, out bool isHard, warnings))
                        {
                            seenPairs.Add(pairKey);
                            double zoomPad = Math.Max(800.0, Math.Max(a.WorldBounds.Width, b.WorldBounds.Width) * 0.4);
                            clashes.Add(new JObject
                            {
                                ["id"] = clashes.Count + 1,
                                ["category"] = pairLabel,
                                ["kind"] = isHard ? "hard_intersection" : "clearance_violation",
                                ["distance_mm"] = Math.Round(minDist, 2),
                                ["point"] = new JArray(Math.Round(clashPt.X, 1), Math.Round(clashPt.Y, 1)),
                                ["zoom_bbox"] = new JArray(
                                    Math.Round(clashPt.X - zoomPad, 1), Math.Round(clashPt.Y - zoomPad, 1),
                                    Math.Round(clashPt.X + zoomPad, 1), Math.Round(clashPt.Y + zoomPad, 1)),
                                ["entity_a"] = new JObject
                                {
                                    ["handle"] = DwgHelpers.FormatHandle(a.EntityHandle),
                                    ["xref"] = a.XrefName ?? "",
                                    ["layer"] = a.LayerName,
                                    ["type"] = a.EntityType,
                                    ["block"] = a.BlockName
                                },
                                ["entity_b"] = new JObject
                                {
                                    ["handle"] = DwgHelpers.FormatHandle(b.EntityHandle),
                                    ["xref"] = b.XrefName ?? "",
                                    ["layer"] = b.LayerName,
                                    ["type"] = b.EntityType,
                                    ["block"] = b.BlockName
                                }
                            });
                            if (clashes.Count >= maxClashes) break;
                        }
                    }
                }
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Clash Detection Engine",
                ["layout"] = lay.Name,
                ["clearance_mm"] = clearanceMm,
                ["clashes_count"] = clashes.Count,
                ["hard_clashes_count"] = clashes.Count(c => c.Value<string>("kind") == "hard_intersection"),
                ["clashes"] = clashes,
                ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                ["parser_warnings"] = new JArray(warnings)
            };
            }
        }

        internal static List<DetectedRoom> ExtractMinimalFaces(
            List<(XY a, XY b)> rawSegments,
            double snapTol,
            double unitToM,
            double minAreaM2,
            double maxAreaM2,
            List<string> warnings,
            out List<DetectedRoom> smallIslands)
        {
            return ExtractMinimalFaces(rawSegments, null, snapTol, unitToM, minAreaM2, maxAreaM2, warnings, out smallIslands, out _);
        }

        internal static List<DetectedRoom> ExtractMinimalFaces(
            List<(XY a, XY b)> rawSegments,
            List<string> rawHandles,
            double snapTol,
            double unitToM,
            double minAreaM2,
            double maxAreaM2,
            List<string> warnings,
            out List<DetectedRoom> smallIslands,
            out JArray openGaps)
        {
            var rooms = new List<DetectedRoom>();
            smallIslands = new List<DetectedRoom>();
            openGaps = new JArray();
            if (rawSegments == null || rawSegments.Count < 3) return rooms;

            // 1. Split segments at all pairwise intersections & T-junctions via R-tree (no short-wall truncation!)
            var splitSegs = SplitAllIntersections(rawSegments, rawHandles, snapTol, warnings, out var splitHandles);
            if (splitSegs.Count < 3) return rooms;

            // 2. Cluster endpoints within snapTol into unique graph vertices (using R-tree for large plans)
            var vertices = new List<XY>();
            var vertexHandles = new List<HashSet<string>>();
            var vertexTree = new RTree2D<int>();
            int GetOrAddVertex(XY p, string hdl)
            {
                var qBox = new Box2D(p.X - snapTol, p.Y - snapTol, p.X + snapTol, p.Y + snapTol);
                foreach (var hit in vertexTree.Query(qBox))
                {
                    if (GeometryMath2D.Distance(vertices[hit.Value], p) <= snapTol)
                    {
                        if (!string.IsNullOrEmpty(hdl) && hdl != "0")
                            vertexHandles[hit.Value].Add(hdl);
                        return hit.Value;
                    }
                }
                int idx = vertices.Count;
                vertices.Add(p);
                var hs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                if (!string.IsNullOrEmpty(hdl) && hdl != "0") hs.Add(hdl);
                vertexHandles.Add(hs);
                vertexTree.Insert(new Box2D(p.X, p.Y, p.X, p.Y), idx);
                return idx;
            }

            var edgeSet = new HashSet<(int, int)>();
            var outEdges = new Dictionary<int, List<HalfEdge>>();
            var allHalfEdges = new List<HalfEdge>();
            var splitSegOwners = new List<(int u, int v, XY a, XY b, string hdl)>();
            int heId = 0;

            for (int si = 0; si < splitSegs.Count; si++)
            {
                var (a, b) = splitSegs[si];
                string hdl = (splitHandles != null && si < splitHandles.Count) ? splitHandles[si] : "";
                int u = GetOrAddVertex(a, hdl);
                int v = GetOrAddVertex(b, hdl);
                if (u == v) continue;
                var key = u < v ? (u, v) : (v, u);
                if (!edgeSet.Add(key)) continue;

                var pu = vertices[u];
                var pv = vertices[v];
                var e1 = new HalfEdge { Id = heId++, From = u, To = v, Angle = Math.Atan2(pv.Y - pu.Y, pv.X - pu.X) };
                var e2 = new HalfEdge { Id = heId++, From = v, To = u, Angle = Math.Atan2(pu.Y - pv.Y, pu.X - pv.X) };
                e1.Twin = e2;
                e2.Twin = e1;

                if (!outEdges.ContainsKey(u)) outEdges[u] = new List<HalfEdge>();
                if (!outEdges.ContainsKey(v)) outEdges[v] = new List<HalfEdge>();
                outEdges[u].Add(e1);
                outEdges[v].Add(e2);
                allHalfEdges.Add(e1);
                allHalfEdges.Add(e2);
                splitSegOwners.Add((u, v, pu, pv, hdl));
            }

            // 2b. Collect dangling degree-1 vertices and report exact open_gaps coordinates & handles
            var dangling = outEdges.Where(kv => kv.Value.Count == 1).Select(kv => kv.Key).ToList();
            if (dangling.Count > 0)
            {
                double maxReportGapMm = Math.Max(1500.0, snapTol * unitToM * 1000.0 * 10.0);
                double maxReportGapRaw = maxReportGapMm / Math.Max(1e-6, unitToM * 1000.0);
                var paired = new HashSet<int>();
                var segEntries = new List<RTreeEntry<int>>(splitSegOwners.Count);
                for (int si = 0; si < splitSegOwners.Count; si++)
                {
                    var sb = Box2D.Empty;
                    sb.Include(splitSegOwners[si].a);
                    sb.Include(splitSegOwners[si].b);
                    segEntries.Add(new RTreeEntry<int>(sb, si));
                }
                var segTree = segEntries.Count > 0 ? RTree2D<int>.BuildFrom(segEntries) : null;

                foreach (int v in dangling)
                {
                    if (paired.Contains(v) || openGaps.Count >= 100) continue;
                    var p1 = vertices[v];
                    double bestD = double.PositiveInfinity;
                    XY bestP2 = p1;
                    int bestOtherV = -1;
                    var gapHandles = new HashSet<string>(vertexHandles[v], StringComparer.OrdinalIgnoreCase);

                    // Pair against nearest other dangling endpoint first
                    foreach (int u in dangling)
                    {
                        if (u == v || paired.Contains(u)) continue;
                        double d = GeometryMath2D.Distance(p1, vertices[u]);
                        if (d > snapTol * 0.5 && d <= maxReportGapRaw && d < bestD)
                        {
                            bestD = d;
                            bestP2 = vertices[u];
                            bestOtherV = u;
                        }
                    }

                    // Also check nearest non-incident edge (for near-miss T-junction gaps)
                    string bestEdgeHdl = "";
                    if (segTree != null)
                    {
                        double searchR = Math.Min(maxReportGapRaw, double.IsInfinity(bestD) ? maxReportGapRaw : bestD);
                        var qBox = new Box2D(p1.X - searchR, p1.Y - searchR, p1.X + searchR, p1.Y + searchR);
                        foreach (var hit in segTree.Query(qBox))
                        {
                            var seg = splitSegOwners[hit.Value];
                            if (seg.u == v || seg.v == v) continue;
                            double d = GeometryMath2D.DistancePointToSegment(p1, seg.a, seg.b, out XY closest);
                            if (d > snapTol * 0.5 && d < bestD)
                            {
                                bestD = d;
                                bestP2 = closest;
                                bestOtherV = -1;
                                bestEdgeHdl = seg.hdl ?? "";
                            }
                        }
                    }

                    if (!double.IsInfinity(bestD))
                    {
                        paired.Add(v);
                        if (bestOtherV >= 0)
                        {
                            paired.Add(bestOtherV);
                            foreach (var h in vertexHandles[bestOtherV]) gapHandles.Add(h);
                        }
                        else if (!string.IsNullOrEmpty(bestEdgeHdl) && bestEdgeHdl != "0")
                        {
                            gapHandles.Add(bestEdgeHdl);
                        }
                        double gapMm = bestD * unitToM * 1000.0;
                        openGaps.Add(new JObject
                        {
                            ["p1"] = new JArray(Math.Round(p1.X, 2), Math.Round(p1.Y, 2)),
                            ["p2"] = new JArray(Math.Round(bestP2.X, 2), Math.Round(bestP2.Y, 2)),
                            ["gap_mm"] = Math.Round(gapMm, 2),
                            ["handles"] = new JArray(gapHandles.OrderBy(h => h, StringComparer.OrdinalIgnoreCase))
                        });
                    }
                }
            }

            // Sort outgoing half-edges CCW at each vertex
            foreach (var list in outEdges.Values)
                list.Sort((x, y) => x.Angle.CompareTo(y.Angle));

            // Walk minimal interior faces (CCW positive signed area)
            int roomId = 1;
            foreach (var start in allHalfEdges)
            {
                if (start.Visited) continue;
                var facePts = new List<XY>();
                var cur = start;
                int guard = 0;
                bool closed = false;

                while (guard++ < 4000)
                {
                    if (cur.Visited)
                    {
                        if (cur == start) closed = true;
                        break;
                    }
                    cur.Visited = true;
                    facePts.Add(vertices[cur.From]);

                    // Next half-edge around interior face: find cur.Twin in outEdges[cur.To], step one CW (index - 1)
                    var adj = outEdges[cur.To];
                    int idx = adj.IndexOf(cur.Twin);
                    if (idx < 0) break;
                    cur = adj[(idx - 1 + adj.Count) % adj.Count];
                }

                if (!closed || facePts.Count < 3) continue;

                double signedAreaRaw = GeometryMath2D.ComputePolygonSignedArea(facePts);
                if (signedAreaRaw <= 1e-3) continue; // skip outer unbounded CW face or degenerate slivers

                double areaM2 = signedAreaRaw * unitToM * unitToM;
                if (areaM2 > maxAreaM2) continue;
                if (areaM2 < 0.04) continue; // ignore microscopic slivers (< 20x20 cm)

                double perimRaw = 0.0;
                var box = Box2D.Empty;
                for (int i = 0; i < facePts.Count; i++)
                {
                    box.Include(facePts[i]);
                    perimRaw += GeometryMath2D.Distance(facePts[i], facePts[(i + 1) % facePts.Count]);
                }

                var detected = new DetectedRoom
                {
                    Id = areaM2 >= minAreaM2 ? roomId++ : 0,
                    AreaM2 = Math.Round(areaM2, 2),
                    PerimeterM = Math.Round(perimRaw * unitToM, 2),
                    Centroid = GeometryMath2D.ComputePolygonCentroid(facePts),
                    Bounds = box,
                    Polygon = facePts
                };
                if (areaM2 < minAreaM2)
                {
                    smallIslands.Add(detected);
                }
                else
                {
                    rooms.Add(detected);
                }
            }

            return rooms;
        }

        private static List<(XY a, XY b)> SplitAllIntersections(
            List<(XY a, XY b)> segs,
            List<string> segHandles,
            double tol,
            List<string> warnings,
            out List<string> outHandles)
        {
            const int PathologicalCap = 25000;
            List<(XY a, XY b)> workSegs = segs;
            List<string> workHandles = segHandles;
            if (segs.Count > PathologicalCap)
            {
                warnings?.Add($"Топология: обнаружено {segs.Count} сегментов стен — превышен защитный лимит {PathologicalCap}; часть сегментов ограничена без выборочного удаления коротких простенков.");
                workSegs = segs.Take(PathologicalCap).ToList();
                workHandles = segHandles != null ? segHandles.Take(PathologicalCap).ToList() : null;
            }
            int n = workSegs.Count;
            var cuts = new List<double>[n];
            var boxes = new Box2D[n];
            var entries = new List<RTreeEntry<int>>(n);
            for (int i = 0; i < n; i++)
            {
                cuts[i] = new List<double> { 0.0, 1.0 };
                var (p1, p2) = workSegs[i];
                var b = new Box2D(Math.Min(p1.X, p2.X), Math.Min(p1.Y, p2.Y), Math.Max(p1.X, p2.X), Math.Max(p1.Y, p2.Y)).Inflate(tol);
                boxes[i] = b;
                entries.Add(new RTreeEntry<int>(b, i));
            }
            var rtree = RTree2D<int>.BuildFrom(entries);

            for (int i = 0; i < n; i++)
            {
                var (a1, a2) = workSegs[i];
                double lenA = GeometryMath2D.Distance(a1, a2);
                if (lenA < tol * 0.25) continue;

                foreach (var hit in rtree.Query(boxes[i]))
                {
                    int j = hit.Value;
                    if (j <= i) continue;
                    var (b1, b2) = workSegs[j];
                    double lenB = GeometryMath2D.Distance(b1, b2);
                    if (lenB < tol * 0.25) continue;
                    if (!boxes[i].Intersects(boxes[j])) continue;

                    if (GeometryMath2D.SegmentsIntersect(a1, a2, b1, b2, out XY ip, 1e-4))
                    {
                        double ta = GeometryMath2D.Distance(a1, ip) / lenA;
                        double tb = GeometryMath2D.Distance(b1, ip) / lenB;
                        if (ta > 1e-4 && ta < 1.0 - 1e-4) cuts[i].Add(ta);
                        if (tb > 1e-4 && tb < 1.0 - 1e-4) cuts[j].Add(tb);
                    }
                    else
                    {
                        // T-junction endpoint snapping within tol
                        void CheckSnap(XY pt, XY s1, XY s2, double sLen, List<double> targetCuts)
                        {
                            double d = GeometryMath2D.DistancePointToSegment(pt, s1, s2, out XY cl);
                            if (d <= tol)
                            {
                                double t = GeometryMath2D.Distance(s1, cl) / sLen;
                                if (t > 1e-3 && t < 1.0 - 1e-3) targetCuts.Add(t);
                            }
                        }
                        CheckSnap(b1, a1, a2, lenA, cuts[i]);
                        CheckSnap(b2, a1, a2, lenA, cuts[i]);
                        CheckSnap(a1, b1, b2, lenB, cuts[j]);
                        CheckSnap(a2, b1, b2, lenB, cuts[j]);
                    }
                }
            }

            var outSegs = new List<(XY a, XY b)>();
            outHandles = new List<string>();
            for (int i = 0; i < n; i++)
            {
                var (p1, p2) = workSegs[i];
                string hdl = (workHandles != null && i < workHandles.Count) ? workHandles[i] : "";
                var ts = cuts[i];
                ts.Sort();
                double prev = 0.0;
                for (int k = 1; k < ts.Count; k++)
                {
                    if (ts[k] - prev < 1e-4) continue;
                    var qa = new XY(p1.X + (p2.X - p1.X) * prev, p1.Y + (p2.Y - p1.Y) * prev);
                    var qb = new XY(p1.X + (p2.X - p1.X) * ts[k], p1.Y + (p2.Y - p1.Y) * ts[k]);
                    if (GeometryMath2D.Distance(qa, qb) > tol * 0.25)
                    {
                        outSegs.Add((qa, qb));
                        outHandles.Add(hdl);
                    }
                    prev = ts[k];
                }
            }
            return outSegs;
        }

        private static bool IsWallStripPolygon(DetectedRoom r, List<Box2D> wallPolyRects, double unitToM)
        {
            double minSide = Math.Min(r.Bounds.Width, r.Bounds.Height);
            double minSideM = minSide * unitToM;
            if (minSideM < 0.65) return true; // Narrower than 650 mm -> wall thickness strip, not a room

            // Hydraulic thickness check (4 * Area / Perimeter): catches L-shaped/U-shaped double-line wall rings
            // whose bounding box is large (e.g. 6m x 6m) even though the strip itself is only ~250 mm thick!
            if (r.PerimeterM > 1e-3 && (4.0 * r.AreaM2 / r.PerimeterM) < 0.60)
                return true;

            foreach (var wb in wallPolyRects)
            {
                if (wb.Area > 1e-3 && r.Bounds.OverlapArea(wb) > r.Bounds.Area * 0.85)
                    return true;
            }
            return false;
        }

        private static JArray TraceConnectedNetworks(
            List<SpatialItem> topItems,
            RTree2D<SpatialItem> tree,
            HashSet<string> requestedNetworkLayers,
            double snapTol,
            double unitToM)
        {
            var result = new JArray();

            var netItems = topItems.Where(it =>
                (it.Entity is Line || (it.Entity is LwPolyline lp && !lp.IsClosed) || it.Entity is Arc) &&
                it.Segments != null && it.Segments.Count > 0 &&
                (requestedNetworkLayers.Count > 0
                    ? requestedNetworkLayers.Any(nl => it.LayerName.IndexOf(nl, StringComparison.OrdinalIgnoreCase) >= 0)
                    : IsLikelyNetworkLayer(it.LayerName)))
                .ToList();

            foreach (var group in netItems.GroupBy(i => i.LayerName, StringComparer.OrdinalIgnoreCase))
            {
                var layerItems = group.ToList();
                var nodes = new List<XY>();
                var nodeDegree = new List<int>();
                var adj = new Dictionary<int, List<(int to, double lenMm, ulong handle)>>();

                int GetNode(XY p)
                {
                    for (int i = 0; i < nodes.Count; i++)
                        if (GeometryMath2D.Distance(nodes[i], p) <= snapTol) return i;
                    nodes.Add(p);
                    nodeDegree.Add(0);
                    adj[nodes.Count - 1] = new List<(int, double, ulong)>();
                    return nodes.Count - 1;
                }

                foreach (var it in layerItems)
                {
                    foreach (var seg in it.Segments)
                    {
                        int u = GetNode(seg.A);
                        int v = GetNode(seg.B);
                        if (u == v) continue;
                        double d = GeometryMath2D.Distance(seg.A, seg.B);
                        adj[u].Add((v, d, it.RootHandle));
                        adj[v].Add((u, d, it.RootHandle));
                        nodeDegree[u]++;
                        nodeDegree[v]++;
                    }
                }

                // Connected components BFS
                var visited = new bool[nodes.Count];
                int compIdx = 1;
                for (int start = 0; start < nodes.Count; start++)
                {
                    if (visited[start] || nodeDegree[start] == 0) continue;
                    var q = new Queue<int>();
                    q.Enqueue(start);
                    visited[start] = true;

                    double totalLenMm = 0;
                    int junctions = 0;
                    int terminals = 0;
                    var compHandles = new HashSet<ulong>();
                    var compBox = Box2D.Empty;

                    while (q.Count > 0)
                    {
                        int u = q.Dequeue();
                        compBox.Include(nodes[u]);
                        if (nodeDegree[u] >= 3) junctions++;
                        else if (nodeDegree[u] == 1) terminals++;

                        foreach (var (v, lenMm, h) in adj[u])
                        {
                            totalLenMm += lenMm * 0.5; // counted once from each direction
                            compHandles.Add(h);
                            if (!visited[v])
                            {
                                visited[v] = true;
                                q.Enqueue(v);
                            }
                        }
                    }

                    // Find equipment blocks touching this network component
                    var attachedEquip = new JArray();
                    if (compBox.IsValid)
                    {
                        foreach (var hit in tree.Query(compBox.Inflate(snapTol * 4.0)))
                        {
                            if (hit.Value.Entity is Insert ins && !(hit.Value.Entity is TableEntity) && attachedEquip.Count < 40)
                            {
                                string bn = ins.Block?.Name ?? "";
                                if (bn.StartsWith("SPDS_", StringComparison.OrdinalIgnoreCase) || bn.StartsWith("AR_", StringComparison.OrdinalIgnoreCase))
                                    continue;
                                attachedEquip.Add($"{bn}{(string.IsNullOrEmpty(hit.Value.TextValue) ? "" : " [" + hit.Value.TextValue + "]")}");
                            }
                        }
                    }

                    result.Add(new JObject
                    {
                        ["layer"] = group.Key,
                        ["branch_id"] = compIdx++,
                        ["total_length_m"] = Math.Round(totalLenMm * unitToM, 2),
                        ["segment_entities_count"] = compHandles.Count,
                        ["junction_nodes"] = junctions,
                        ["terminal_nodes"] = terminals,
                        ["attached_equipment"] = attachedEquip
                    });
                }
            }

            return result;
        }

        private static bool IsLikelyWallLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            string s = layerName.ToUpperInvariant();
            return s.Contains("СТЕН") || s.Contains("ПЕРЕГОРОД") || s.Contains("WALL") || s.Contains("ПОМЕЩЕН_КОНТУР");
        }

        private static bool IsLikelyNetworkLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            string s = layerName.ToUpperInvariant();
            return s.Contains("СЕТИ") || s.Contains("КАБЕЛ") || s.Contains("ТРУБ") || s.Contains("ВОЗДУХ") ||
                   s.Contains("ЭОМ_") || s.Contains("ОВ_") || s.Contains("ВК_") ||
                   s.Contains("PIPE") || s.Contains("DUCT") || s.Contains("CABLE");
        }
    }
}
