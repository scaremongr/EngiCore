using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Converters
{
    /// <summary>
    /// Pure-C# OpenBIM IFC2x3 / IFC4 STEP (ISO 10303-21) parser, BOQ extractor, and 2D floor-plan slicer.
    /// Zero Revit or native C++ dependencies.
    /// Operations:
    /// - inspect_ifc: extracts schema, project/building/storey hierarchy, rooms (IfcSpace),
    ///   element BOQ (counts, lengths, areas, volumes, PropertySets & BaseQuantities).
    /// - convert_ifc_to_dwg: resolves 3D IfcLocalPlacement chains, slices extruded solids & breps
    ///   at storey cut elevation (+1200 mm default), and builds a clean GOST-layered 2D DWG plan
    ///   with walls, columns, doors, windows, room tags, equipment, and optional GOST sheet.
    /// </summary>
    internal static class IfcStepEngine
    {
        private sealed class StepEntity
        {
            public int Id;
            public string Type;
            public List<object> Args;
        }

        private sealed class StepRef
        {
            public int Id;
            public StepRef(int id) { Id = id; }
        }

        private struct Mat4
        {
            // Row-major 4x4 affine transform (basis vectors in columns 0..2, translation in column 3)
            public double M00, M01, M02, M03;
            public double M10, M11, M12, M13;
            public double M20, M21, M22, M23;

            public static Mat4 Identity => new Mat4 { M00 = 1, M11 = 1, M22 = 1 };

            public XYZ TransformPoint(XYZ p) => new XYZ(
                M00 * p.X + M01 * p.Y + M02 * p.Z + M03,
                M10 * p.X + M11 * p.Y + M12 * p.Z + M13,
                M20 * p.X + M21 * p.Y + M22 * p.Z + M23);

            public XYZ TransformVector(XYZ v) => new XYZ(
                M00 * v.X + M01 * v.Y + M02 * v.Z,
                M10 * v.X + M11 * v.Y + M12 * v.Z,
                M20 * v.X + M21 * v.Y + M22 * v.Z);

            public static Mat4 Multiply(Mat4 a, Mat4 b) => new Mat4
            {
                M00 = a.M00 * b.M00 + a.M01 * b.M10 + a.M02 * b.M20,
                M01 = a.M00 * b.M01 + a.M01 * b.M11 + a.M02 * b.M21,
                M02 = a.M00 * b.M02 + a.M01 * b.M12 + a.M02 * b.M22,
                M03 = a.M00 * b.M03 + a.M01 * b.M13 + a.M02 * b.M23 + a.M03,

                M10 = a.M10 * b.M00 + a.M11 * b.M10 + a.M12 * b.M20,
                M11 = a.M10 * b.M01 + a.M11 * b.M11 + a.M12 * b.M21,
                M12 = a.M10 * b.M02 + a.M11 * b.M12 + a.M12 * b.M22,
                M13 = a.M10 * b.M03 + a.M11 * b.M13 + a.M12 * b.M23 + a.M13,

                M20 = a.M20 * b.M00 + a.M21 * b.M10 + a.M22 * b.M20,
                M21 = a.M20 * b.M01 + a.M21 * b.M11 + a.M22 * b.M21,
                M22 = a.M20 * b.M02 + a.M21 * b.M12 + a.M22 * b.M22,
                M23 = a.M20 * b.M03 + a.M21 * b.M13 + a.M22 * b.M23 + a.M23
            };
        }

        private sealed class IfcModel
        {
            public string Schema = "IFC";
            public double LengthToMm = 1000.0; // default meters -> mm unless MILLI detected
            public Dictionary<int, StepEntity> Entities = new Dictionary<int, StepEntity>();
            public Dictionary<int, List<int>> Aggregates = new Dictionary<int, List<int>>(); // parent -> children
            public Dictionary<int, List<int>> ContainedIn = new Dictionary<int, List<int>>(); // spatial -> elements
            public Dictionary<int, List<int>> ElementPropDefs = new Dictionary<int, List<int>>(); // elem -> pset/qto ids
            public Dictionary<int, Mat4> PlacementCache = new Dictionary<int, Mat4>();
        }

        public static JObject InspectIfc(JObject req)
        {
            string ifcPath = (req.Value<string>("file_path") ?? "").Trim();
            int maxElements = Math.Max(20, Math.Min(2000, req.Value<int?>("max_elements") ?? 250));

            if (string.IsNullOrEmpty(ifcPath) || !File.Exists(ifcPath))
                throw new FileNotFoundException("IFC-файл не найден.", ifcPath);

            var model = ParseIfcFile(ifcPath);

            var project = model.Entities.Values.FirstOrDefault(e => e.Type == "IFCPROJECT");
            var building = model.Entities.Values.FirstOrDefault(e => e.Type == "IFCBUILDING");
            var storeys = model.Entities.Values
                .Where(e => e.Type == "IFCBUILDINGSTOREY")
                .OrderBy(e => GetDoubleArg(e, 9, 0.0))
                .ToList();

            var storeysArr = new JArray();
            var spacesArr = new JArray();
            var boqByType = new Dictionary<string, (int count, double lengthM, double areaM2, double volumeM3)>(StringComparer.OrdinalIgnoreCase);
            var elemSample = new JArray();

            var elemToStoreyName = new Dictionary<int, string>();
            foreach (var st in storeys)
            {
                string stName = GetStrArg(st, 2);
                if (string.IsNullOrWhiteSpace(stName)) stName = $"Этаж #{st.Id}";
                double elevMm = GetDoubleArg(st, 9, 0.0) * model.LengthToMm;

                var contained = GetContainedAndSpaces(model, st.Id, out var stSpaces);
                foreach (var cid in contained) elemToStoreyName[cid] = stName;
                foreach (var sid in stSpaces) elemToStoreyName[sid] = stName;

                storeysArr.Add(new JObject
                {
                    ["id"] = st.Id,
                    ["name"] = stName,
                    ["elevation_mm"] = Math.Round(elevMm, 1),
                    ["elevation_m"] = Math.Round(elevMm * 0.001, 3),
                    ["spaces_count"] = stSpaces.Count,
                    ["elements_count"] = contained.Count
                });
            }

            // Collect all Spaces (rooms)
            foreach (var sp in model.Entities.Values.Where(e => e.Type == "IFCSPACE"))
            {
                string number = GetStrArg(sp, 2);
                string longName = GetStrArg(sp, 7);
                var qto = ExtractQuantities(model, sp.Id);
                var props = ExtractProperties(model, sp.Id);

                double areaM2 = qto.TryGetValue("NetFloorArea", out var a1) ? a1 :
                                qto.TryGetValue("GrossFloorArea", out var a2) ? a2 :
                                qto.TryGetValue("Area", out var a3) ? a3 : 0.0;
                double volM3 = qto.TryGetValue("NetVolume", out var v1) ? v1 :
                               qto.TryGetValue("GrossVolume", out var v2) ? v2 : 0.0;

                // Fallback: compute exact area from 2D footprint if QTO missing
                if (areaM2 <= 1e-4)
                {
                    var polys = ExtractElement2DPolygons(model, sp, cutZMm: double.NaN);
                    if (polys.Count > 0)
                        areaM2 = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(polys[0])) * 1e-6;
                }

                spacesArr.Add(new JObject
                {
                    ["id"] = sp.Id,
                    ["guid"] = GetStrArg(sp, 0),
                    ["number"] = number,
                    ["name"] = !string.IsNullOrWhiteSpace(longName) ? longName : number,
                    ["storey"] = elemToStoreyName.TryGetValue(sp.Id, out var sn) ? sn : "",
                    ["area_m2"] = Math.Round(areaM2, 2),
                    ["volume_m3"] = Math.Round(volM3, 2),
                    ["properties"] = JObject.FromObject(props)
                });
            }

            // Collect building & MEP elements for BOQ
            var usualElements = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            {
                "IFCWALL", "IFCWALLSTANDARDCASE", "IFCSLAB", "IFCCOLUMN", "IFCBEAM",
                "IFCDOOR", "IFCWINDOW", "IFCSTAIR", "IFCROOF", "IFCCURTAINWALL",
                "IFCFLOWSEGMENT", "IFCFLOWTERMINAL", "IFCFLOWFITTING", "IFCDISTRIBUTIONELEMENT",
                "IFCFURNISHINGELEMENT", "IFCBUILDINGELEMENTPROXY", "IFCPLATE", "IFCMEMBER", "IFCFOOTING"
            };
            // By exclusion: every product with a GlobalId that is not a part of the project structure is counted.
            var notElements = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            {
                "IFCPROJECT", "IFCPROJECTLIBRARY", "IFCSITE", "IFCBUILDING", "IFCBUILDINGSTOREY", "IFCSPACE", "IFCSPATIALZONE",
                "IFCFACILITY", "IFCFACILITYPART", "IFCBRIDGE", "IFCBRIDGEPART", "IFCROAD", "IFCROADPART", "IFCRAILWAY", "IFCRAILWAYPART",
                "IFCMARINEFACILITY", "IFCMARINEPART", "IFCEXTERNALSPATIALELEMENT", "IFCEXTERNALSPATIALSTRUCTUREELEMENT",
                "IFCOPENINGELEMENT", "IFCOPENINGSTANDARDCASE", "IFCGRID", "IFCANNOTATION", "IFCPROXY", "IFCPORT", "IFCDISTRIBUTIONPORT",
                "IFCPROPERTYSET", "IFCELEMENTQUANTITY", "IFCDOORLININGPROPERTIES", "IFCDOORPANELPROPERTIES", "IFCWINDOWLININGPROPERTIES", "IFCWINDOWPANELPROPERTIES",
                "IFCDOORSTYLE", "IFCWINDOWSTYLE", "IFCGROUP", "IFCZONE", "IFCSYSTEM", "IFCDISTRIBUTIONSYSTEM", "IFCDISTRIBUTIONCIRCUIT", "IFCBUILDINGSYSTEM", "IFCBUILTSYSTEM",
                "IFCASSET", "IFCINVENTORY", "IFCSTRUCTURALANALYSISMODEL", "IFCSTRUCTURALLOADGROUP", "IFCSTRUCTURALLOADCASE", "IFCSTRUCTURALRESULTGROUP",
                "IFCACTOR", "IFCOCCUPANT", "IFCTASK", "IFCEVENT", "IFCPROCEDURE", "IFCWORKPLAN", "IFCWORKSCHEDULE", "IFCWORKCALENDAR",
                "IFCCOSTITEM", "IFCCOSTSCHEDULE", "IFCPERMIT", "IFCPROJECTORDER", "IFCACTIONREQUEST"
            };
            bool IsElement(string type) => !notElements.Contains(type) &&
                !type.StartsWith("IFCREL", StringComparison.OrdinalIgnoreCase) &&
                !type.StartsWith("IFCSTRUCTURALC", StringComparison.OrdinalIgnoreCase) && !type.StartsWith("IFCSTRUCTURALS", StringComparison.OrdinalIgnoreCase) &&
                !type.StartsWith("IFCSTRUCTURALP", StringComparison.OrdinalIgnoreCase) && !type.StartsWith("IFCSTRUCTURALLINEAR", StringComparison.OrdinalIgnoreCase) &&
                !type.EndsWith("TYPE", StringComparison.OrdinalIgnoreCase) && !type.EndsWith("RESOURCE", StringComparison.OrdinalIgnoreCase) &&
                !type.EndsWith("TEMPLATE", StringComparison.OrdinalIgnoreCase);

            int totalElements = 0;
            foreach (var ent in model.Entities.Values)
            {
                if (!usualElements.Contains(ent.Type) && ((ent.Args?.Count ?? 0) < 8 || GetStrArg(ent, 0).Length != 22 || !IsElement(ent.Type))) continue;
                totalElements++;

                var qto = ExtractQuantities(model, ent.Id);
                double lenM = qto.TryGetValue("Length", out var l) ? l : 0;
                double areaM2 = qto.TryGetValue("NetArea", out var na) ? na :
                                qto.TryGetValue("NetSideArea", out var nsa) ? nsa :
                                qto.TryGetValue("Area", out var aa) ? aa : 0;
                double volM3 = qto.TryGetValue("NetVolume", out var nv) ? nv :
                               qto.TryGetValue("GrossVolume", out var gv) ? gv :
                               qto.TryGetValue("Volume", out var vv) ? vv : 0;

                boqByType.TryGetValue(ent.Type, out var cur);
                boqByType[ent.Type] = (cur.count + 1, cur.lengthM + lenM, cur.areaM2 + areaM2, cur.volumeM3 + volM3);

                if (elemSample.Count < maxElements)
                {
                    var props = ExtractProperties(model, ent.Id);
                    elemSample.Add(new JObject
                    {
                        ["id"] = ent.Id,
                        ["guid"] = GetStrArg(ent, 0),
                        ["ifc_type"] = ent.Type,
                        ["name"] = GetStrArg(ent, 2),
                        ["object_type"] = GetStrArg(ent, 4),
                        ["tag"] = GetStrArg(ent, 7),
                        ["storey"] = elemToStoreyName.TryGetValue(ent.Id, out var sn) ? sn : "",
                        ["length_m"] = Math.Round(lenM, 3),
                        ["area_m2"] = Math.Round(areaM2, 2),
                        ["volume_m3"] = Math.Round(volM3, 3),
                        ["properties"] = JObject.FromObject(props.Take(12).ToDictionary(k => k.Key, v => v.Value))
                    });
                }
            }

            var boqArr = new JArray();
            foreach (var kv in boqByType.OrderByDescending(k => k.Value.count))
            {
                boqArr.Add(new JObject
                {
                    ["ifc_type"] = kv.Key,
                    ["count"] = kv.Value.count,
                    ["total_length_m"] = Math.Round(kv.Value.lengthM, 2),
                    ["total_area_m2"] = Math.Round(kv.Value.areaM2, 2),
                    ["total_volume_m3"] = Math.Round(kv.Value.volumeM3, 3)
                });
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore Pure-C# OpenBIM IFC STEP Engine",
                ["file_path"] = ifcPath,
                ["ifc_schema"] = model.Schema,
                ["length_unit"] = Math.Abs(model.LengthToMm - 1.0) < 0.01 ? "mm" : "m",
                ["total_step_entities"] = model.Entities.Count,
                ["project_name"] = project != null ? GetStrArg(project, 2) : "",
                ["building_name"] = building != null ? GetStrArg(building, 2) : "",
                ["storeys_count"] = storeysArr.Count,
                ["storeys"] = storeysArr,
                ["spaces_count"] = spacesArr.Count,
                ["total_spaces_area_m2"] = Math.Round(spacesArr.Sum(s => s.Value<double>("area_m2")), 2),
                ["spaces"] = spacesArr,
                ["total_building_elements"] = totalElements,
                ["boq_summary"] = boqArr,
                ["elements"] = elemSample
            };
        }

        public static JObject ConvertIfcToDwg(JObject req)
        {
            string ifcPath = (req.Value<string>("file_path") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            string requestedStorey = (req.Value<string>("storey") ?? "").Trim();
            double cutOffsetMm = req.Value<double?>("cut_offset_mm") ?? 1200.0;
            bool addSheet = req.Value<bool?>("add_gost_sheet") ?? true;
            string sheetFormat = (req.Value<string>("sheet_format") ?? "A3").Trim();
            double scaleDenom = Math.Max(1.0, req.Value<double?>("scale_denominator") ?? 100.0);

            if (string.IsNullOrEmpty(ifcPath) || !File.Exists(ifcPath))
                throw new FileNotFoundException("IFC-файл не найден.", ifcPath);
            if (string.IsNullOrEmpty(outputPath))
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(ifcPath)) ?? Path.GetTempPath();
                outputPath = Path.Combine(dir, Path.GetFileNameWithoutExtension(ifcPath) + "_from_ifc.dwg");
            }

            var model = ParseIfcFile(ifcPath);
            var storeys = model.Entities.Values
                .Where(e => e.Type == "IFCBUILDINGSTOREY")
                .OrderBy(e => GetDoubleArg(e, 9, 0.0))
                .ToList();

            StepEntity targetStorey = null;
            if (!string.IsNullOrEmpty(requestedStorey))
            {
                targetStorey = storeys.FirstOrDefault(s =>
                    GetStrArg(s, 2).IndexOf(requestedStorey, StringComparison.OrdinalIgnoreCase) >= 0);
            }
            if (targetStorey == null && storeys.Count > 0)
                targetStorey = storeys[0];

            string storeyName = targetStorey != null ? GetStrArg(targetStorey, 2) : "Этаж 1";
            if (string.IsNullOrWhiteSpace(storeyName)) storeyName = "Этаж 1";
            double storeyElevMm = targetStorey != null ? GetDoubleArg(targetStorey, 9, 0.0) * model.LengthToMm : 0.0;
            double cutZMm = storeyElevMm + cutOffsetMm;

            HashSet<int> storeyElemIds = null;
            List<int> storeySpaceIds = new List<int>();
            if (targetStorey != null)
            {
                var contained = GetContainedAndSpaces(model, targetStorey.Id, out storeySpaceIds);
                storeyElemIds = new HashSet<int>(contained);
            }

            var doc = new CadDocument { Header = { Version = ACadVersion.AC1032 } };
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            GostStandards.EnsureStandardSpdsLayers(doc);
            GostStandards.EnsureGostDimStyle(doc, scaleDenom);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            var lyrWalls = GostStandards.EnsureLayer(doc, "АР_Стены");
            var lyrHatch = GostStandards.EnsureLayer(doc, "АР_Штриховка");
            var lyrCols = GostStandards.EnsureLayer(doc, "КЖ_Колонны");
            var lyrDoors = GostStandards.EnsureLayer(doc, "АР_Двери");
            var lyrWindows = GostStandards.EnsureLayer(doc, "АР_Окна");
            var lyrSpaces = GostStandards.EnsureLayer(doc, "АР_Помещения");
            var lyrMep = GostStandards.EnsureLayer(doc, "ОВ_Оборудование");
            var lyrSlab = GostStandards.EnsureLayer(doc, "КЖ_Перекрытия");
            var lyrAxes = GostStandards.EnsureLayer(doc, "СПДС_Оси");
            var lyrDims = GostStandards.EnsureLayer(doc, "СПДС_Размеры");

            lyrWalls.LineWeight = LineWeightType.W50;
            lyrCols.LineWeight = LineWeightType.W50;
            lyrCols.Color = new Color(5);
            lyrDoors.Color = new Color(30);
            lyrWindows.Color = new Color(4);
            lyrMep.Color = new Color(1);
            lyrSlab.Color = new Color(8);
            lyrAxes.Color = new Color(1);

            int wallsDrawn = 0, colsDrawn = 0, openingsDrawn = 0, spacesDrawn = 0, mepDrawn = 0, axesDrawn = 0;
            var modelBounds = Box2D.Empty;
            var roomTableRows = new List<string[]>();

            void AddPolyAndHatch(List<XY> ring, Layer outlineLyr, string hatchMat)
            {
                if (ring == null || ring.Count < 3) return;
                var pl = new LwPolyline { IsClosed = true, Layer = outlineLyr };
                foreach (var p in ring)
                {
                    pl.Vertices.Add(new LwPolyline.Vertex(p));
                    modelBounds.Include(p);
                }
                doc.Entities.Add(pl);

                if (!string.IsNullOrEmpty(hatchMat))
                {
                    var h = PrimitiveBuilder.BuildHatchFromRings(ring, null, hatchMat, scaleDenom);
                    if (h != null)
                    {
                        h.Layer = lyrHatch;
                        doc.Entities.Add(h);
                    }
                }
            }

            // 1. Slice & draw structural / architectural / MEP elements
            foreach (var ent in model.Entities.Values)
            {
                if (storeyElemIds != null && storeyElemIds.Count > 0 && !storeyElemIds.Contains(ent.Id))
                    continue;

                bool isWall = ent.Type == "IFCWALL" || ent.Type == "IFCWALLSTANDARDCASE" || ent.Type == "IFCCURTAINWALL";
                bool isCol = ent.Type == "IFCCOLUMN" || ent.Type == "IFCBEAM" || ent.Type == "IFCMEMBER";
                bool isDoor = ent.Type == "IFCDOOR";
                bool isWin = ent.Type == "IFCWINDOW";
                bool isSlab = ent.Type == "IFCSLAB" || ent.Type == "IFCSTAIR" || ent.Type == "IFCSTAIRFLIGHT" || ent.Type == "IFCRAMP";
                bool isMep = ent.Type == "IFCFLOWSEGMENT" || ent.Type == "IFCFLOWTERMINAL" ||
                             ent.Type == "IFCFLOWFITTING" || ent.Type == "IFCDISTRIBUTIONELEMENT" ||
                             ent.Type == "IFCFURNISHINGELEMENT" ||
                             ent.Type == "IFCDUCTSEGMENT" || ent.Type == "IFCDUCTFITTING" ||
                             ent.Type == "IFCPIPESEGMENT" || ent.Type == "IFCPIPEFITTING" ||
                             ent.Type == "IFCCABLESEGMENT" || ent.Type == "IFCCABLECARRIERSEGMENT" ||
                             ent.Type == "IFCCABLECARRIERFITTING" || ent.Type == "IFCAIRTERMINAL" ||
                             ent.Type == "IFCSANITARYTERMINAL" || ent.Type == "IFCLIGHTFIXTURE" ||
                             ent.Type == "IFCELECTRICDISTRIBUTIONBOARD" || ent.Type == "IFCPUMP" ||
                             ent.Type == "IFCFAN" || ent.Type == "IFCVALVE";

                if (!isWall && !isCol && !isDoor && !isWin && !isSlab && !isMep)
                    continue;

                // Slabs lie at floor elevation; don't filter them out by cut plane
                double elemCutZ = (isSlab || isMep || isDoor || isWin) ? double.NaN : cutZMm;
                var polys = ExtractElement2DPolygons(model, ent, elemCutZ);
                if (polys.Count == 0) continue;

                if (isWall)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrWalls, "кирпич");
                    wallsDrawn++;
                }
                else if (isCol)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrCols, "железобетон");
                    colsDrawn++;
                }
                else if (isDoor)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrDoors, null);
                    // Also draw architectural door swing indicator
                    var b = Box2D.Empty;
                    foreach (var p in polys[0]) b.Include(p);
                    double leaf = Math.Max(b.Width, b.Height);
                    if (leaf >= 400 && leaf <= 2500)
                    {
                        doc.Entities.Add(new Arc
                        {
                            Center = new XYZ(b.MinX, b.MinY, 0),
                            Radius = leaf,
                            StartAngle = 0,
                            EndAngle = Math.PI * 0.5,
                            Layer = lyrDoors
                        });
                    }
                    openingsDrawn++;
                }
                else if (isWin)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrWindows, null);
                    openingsDrawn++;
                }
                else if (isSlab)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrSlab, null);
                }
                else if (isMep)
                {
                    foreach (var ring in polys) AddPolyAndHatch(ring, lyrMep, null);
                    var b = Box2D.Empty;
                    foreach (var p in polys[0]) b.Include(p);
                    string lbl = GetStrArg(ent, 2);
                    if (!string.IsNullOrWhiteSpace(lbl))
                    {
                        doc.Entities.Add(new TextEntity
                        {
                            Value = lbl.Length > 16 ? lbl.Substring(0, 16) : lbl,
                            InsertPoint = new XYZ(b.Center.X, b.Center.Y, 0),
                            AlignmentPoint = new XYZ(b.Center.X, b.Center.Y, 0),
                            Height = 2.0 * scaleDenom,
                            HorizontalAlignment = TextHorizontalAlignment.Center,
                            VerticalAlignment = TextVerticalAlignmentType.Middle,
                            Style = textStyle,
                            Layer = lyrMep
                        });
                    }
                    mepDrawn++;
                }
            }

            // 2. Draw IfcSpace room polygons & SPDS room tags
            var spaceEntities = storeySpaceIds.Count > 0
                ? storeySpaceIds.Where(id => model.Entities.ContainsKey(id)).Select(id => model.Entities[id]).ToList()
                : model.Entities.Values.Where(e => e.Type == "IFCSPACE").ToList();

            var roomTagBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_ROOM_TAG");
            int rmIdx = 1;
            foreach (var sp in spaceEntities)
            {
                var polys = ExtractElement2DPolygons(model, sp, cutZMm: double.NaN);
                if (polys.Count == 0) continue;

                var ring = polys[0];
                var b = Box2D.Empty;
                foreach (var p in ring) { b.Include(p); modelBounds.Include(p); }

                double areaM2 = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(ring)) * 1e-6;
                var qto = ExtractQuantities(model, sp.Id);
                if (qto.TryGetValue("NetFloorArea", out var qArea) && qArea > 0.1) areaM2 = qArea;

                string num = GetStrArg(sp, 2);
                if (string.IsNullOrWhiteSpace(num)) num = rmIdx.ToString(CultureInfo.InvariantCulture);
                string longName = GetStrArg(sp, 7);
                if (string.IsNullOrWhiteSpace(longName)) longName = $"Помещение {num}";

                var c = b.Center;
                if (roomTagBlk != null)
                {
                    var ins = GostSymbols.CreateBlockInsert(
                        roomTagBlk,
                        new XYZ(c.X, c.Y, 0),
                        lyrSpaces,
                        scaleDenom,
                        scaleDenom,
                        0.0,
                        new Dictionary<string, string>
                        {
                            ["NUM"] = num,
                            ["NAME"] = longName,
                            ["AREA"] = areaM2.ToString("0.00", CultureInfo.InvariantCulture)
                        });
                    doc.Entities.Add(ins);
                }

                roomTableRows.Add(new[] { num, longName, areaM2.ToString("0.00", CultureInfo.InvariantCulture) });
                spacesDrawn++;
                rmIdx++;
            }

            // 3. Extract IFCGRID axes if present
            foreach (var ga in model.Entities.Values.Where(e => e.Type == "IFCGRIDAXIS"))
            {
                string tag = GetStrArg(ga, 0);
                var curveRef = ga.Args.Count > 1 ? ga.Args[1] as StepRef : null;
                if (curveRef != null && model.Entities.TryGetValue(curveRef.Id, out var curveEnt))
                {
                    var pts = ExtractCurve2DPoints(model, curveEnt, Mat4.Identity);
                    if (pts.Count >= 2)
                    {
                        var ln = new Line(new XYZ(pts[0].X, pts[0].Y, 0), new XYZ(pts[pts.Count - 1].X, pts[pts.Count - 1].Y, 0))
                        {
                            Layer = lyrAxes
                        };
                        doc.Entities.Add(ln);
                        modelBounds.Include(pts[0]);
                        modelBounds.Include(pts[pts.Count - 1]);
                        if (!string.IsNullOrWhiteSpace(tag))
                        {
                            var p0 = pts[0];
                            doc.Entities.Add(new Circle { Center = new XYZ(p0.X, p0.Y, 0), Radius = 4.0 * scaleDenom, Layer = lyrAxes });
                            doc.Entities.Add(new TextEntity
                            {
                                Value = tag,
                                InsertPoint = new XYZ(p0.X, p0.Y, 0),
                                AlignmentPoint = new XYZ(p0.X, p0.Y, 0),
                                Height = 3.5 * scaleDenom,
                                HorizontalAlignment = TextHorizontalAlignment.Center,
                                VerticalAlignment = TextVerticalAlignmentType.Middle,
                                Style = textStyle,
                                Layer = lyrAxes
                            });
                        }
                        axesDrawn++;
                    }
                }
            }

            // 4. Overall exterior dimensions + room explication table
            if (modelBounds.IsValid)
            {
                double dimOff = 14.0 * scaleDenom;
                var hDimSpec = new JObject
                {
                    ["type"] = "dim_linear",
                    ["p1"] = new JArray(modelBounds.MinX, modelBounds.MinY),
                    ["p2"] = new JArray(modelBounds.MaxX, modelBounds.MinY),
                    ["offset"] = -dimOff,
                    ["layer"] = lyrDims.Name
                };
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, hDimSpec, scaleDenom);

                var vDimSpec = new JObject
                {
                    ["type"] = "dim_linear",
                    ["p1"] = new JArray(modelBounds.MinX, modelBounds.MinY),
                    ["p2"] = new JArray(modelBounds.MinX, modelBounds.MaxY),
                    ["offset"] = dimOff,
                    ["orientation"] = "vertical",
                    ["layer"] = lyrDims.Name
                };
                PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, vDimSpec, scaleDenom);

                if (roomTableRows.Count > 0)
                {
                    double totalArea = roomTableRows.Sum(r => double.TryParse(r[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var v) ? v : 0);
                    roomTableRows.Add(new[] { "", "Итого", totalArea.ToString("0.00", CultureInfo.InvariantCulture) });

                    var tblSpec = new JObject
                    {
                        ["title"] = $"Экспликация помещений ({storeyName})",
                        ["origin"] = new JArray(modelBounds.MaxX + 18.0 * scaleDenom, modelBounds.MaxY),
                        ["headers"] = new JArray("№", "Наименование помещения", "Площадь, м²"),
                        ["col_widths"] = new JArray(14, 58, 26),
                        ["rows"] = new JArray(roomTableRows.Select(r => new JArray(r))),
                        ["layer"] = "СПДС_Таблицы"
                    };
                    var tbl = GostTableGenerator.BuildTable(doc, tblSpec, scaleDenom);
                    if (tbl != null) doc.ModelSpace.Entities.Add(tbl);
                }
            }

            // 5. Optional GOST Paper Space sheet with Viewport
            if (addSheet && modelBounds.IsValid)
            {
                var proj = model.Entities.Values.FirstOrDefault(e => e.Type == "IFCPROJECT");
                string projName = proj != null ? GetStrArg(proj, 2) : Path.GetFileNameWithoutExtension(ifcPath);
                if (string.IsNullOrWhiteSpace(projName)) projName = "BIM-модель IFC";

                var sheetSpec = new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = sheetFormat,
                    ["orientation"] = "landscape",
                    ["form"] = 3,
                    ["scale"] = $"1:{(int)Math.Round(scaleDenom)}",
                    ["code"] = "BIM-АР-01",
                    ["project_name"] = projName,
                    ["drawing_title"] = $"План этажа «{storeyName}» (из IFC, сечение +{Math.Round(cutOffsetMm)} мм)",
                    ["stage"] = "Р",
                    ["sheet"] = "1",
                    ["total_sheets"] = "1",
                    ["organization"] = "AiDwgCore OpenBIM"
                };
                GostSheetGenerator.GenerateSheet(doc, sheetSpec, 1, scaleDenom);
            }

            DwgHelpers.SaveDocument(doc, outputPath);

            return new JObject
            {
                ["saved"] = true,
                ["engine"] = "AiDwgCore OpenBIM IFC -> 2D DWG",
                ["source_ifc"] = ifcPath,
                ["output_path"] = outputPath,
                ["ifc_schema"] = model.Schema,
                ["storey_converted"] = storeyName,
                ["storey_elevation_mm"] = Math.Round(storeyElevMm, 1),
                ["cut_elevation_mm"] = Math.Round(cutZMm, 1),
                ["walls_drawn"] = wallsDrawn,
                ["columns_drawn"] = colsDrawn,
                ["openings_drawn"] = openingsDrawn,
                ["spaces_drawn"] = spacesDrawn,
                ["mep_elements_drawn"] = mepDrawn,
                ["axes_drawn"] = axesDrawn,
                ["gost_sheet_added"] = addSheet
            };
        }

        // ==================== STEP ISO 10303-21 Parser ====================

        private static IfcModel ParseIfcFile(string path)
        {
            var model = new IfcModel();
            string content = File.ReadAllText(path, Encoding.UTF8);

            // Detect schema from HEADER
            var sm = Regex.Match(content, @"FILE_SCHEMA\s*\(\s*\(\s*'([^']+)'", RegexOptions.IgnoreCase);
            if (sm.Success) model.Schema = sm.Groups[1].Value.Trim();

            string schemaUpper = (model.Schema ?? "").Trim().ToUpperInvariant();
            if (schemaUpper.Contains("AUTOMOTIVE_DESIGN") ||
                schemaUpper.Contains("CONFIG_CONTROL_DESIGN") ||
                schemaUpper.StartsWith("AP242", StringComparison.Ordinal) ||
                schemaUpper.StartsWith("AP214", StringComparison.Ordinal) ||
                schemaUpper.StartsWith("AP203", StringComparison.Ordinal))
            {
                throw new NotSupportedException(
                    $"mechanical_step_not_supported: схема '{model.Schema}' относится к машиностроительному STEP, а не OpenBIM IFC.");
            }

            int dataIdx = content.IndexOf("DATA;", StringComparison.OrdinalIgnoreCase);
            if (dataIdx < 0)
                throw new InvalidDataException("Файл не содержит секцию DATA; формата IFC STEP (ISO 10303-21).");

            int pos = dataIdx + 5;
            int len = content.Length;

            while (pos < len)
            {
                // Skip whitespace and /* ... */ comments
                while (pos < len && char.IsWhiteSpace(content[pos])) pos++;
                if (pos >= len) break;

                if (pos + 1 < len && content[pos] == '/' && content[pos + 1] == '*')
                {
                    int endC = content.IndexOf("*/", pos + 2, StringComparison.Ordinal);
                    pos = endC >= 0 ? endC + 2 : len;
                    continue;
                }

                if (content[pos] != '#')
                {
                    // Could be ENDSEC;
                    if (content.IndexOf("ENDSEC", pos, Math.Min(10, len - pos), StringComparison.OrdinalIgnoreCase) == pos)
                        break;
                    pos++;
                    continue;
                }

                // Parse entity id: #123 = TYPE(...);
                int idStart = ++pos;
                while (pos < len && char.IsDigit(content[pos])) pos++;
                if (!int.TryParse(content.Substring(idStart, pos - idStart), out int id))
                    continue;

                while (pos < len && (char.IsWhiteSpace(content[pos]) || content[pos] == '=')) pos++;

                int typeStart = pos;
                while (pos < len && (char.IsLetterOrDigit(content[pos]) || content[pos] == '_')) pos++;
                string typeName = content.Substring(typeStart, pos - typeStart).ToUpperInvariant();

                while (pos < len && char.IsWhiteSpace(content[pos])) pos++;
                if (pos >= len || content[pos] != '(')
                {
                    int semi = content.IndexOf(';', pos);
                    pos = semi >= 0 ? semi + 1 : len;
                    continue;
                }

                // Parse argument list (...)
                var args = ParseStepList(content, ref pos);
                while (pos < len && content[pos] != ';') pos++;
                if (pos < len && content[pos] == ';') pos++;

                model.Entities[id] = new StepEntity { Id = id, Type = typeName, Args = args };
            }

            // Detect length unit (MILLI METRE -> 1.0, METRE -> 1000.0)
            foreach (var u in model.Entities.Values.Where(e => e.Type == "IFCSIUNIT"))
            {
                string unitType = GetStrArg(u, 1);
                string prefix = GetStrArg(u, 2);
                string unitName = GetStrArg(u, 3);
                if (unitType.Equals("LENGTHUNIT", StringComparison.OrdinalIgnoreCase) &&
                    unitName.Equals("METRE", StringComparison.OrdinalIgnoreCase))
                {
                    if (prefix.Equals("MILLI", StringComparison.OrdinalIgnoreCase))
                        model.LengthToMm = 1.0;
                    else if (prefix.Equals("CENTI", StringComparison.OrdinalIgnoreCase))
                        model.LengthToMm = 10.0;
                    else
                        model.LengthToMm = 1000.0;
                    break;
                }
            }

            // Index relationships
            foreach (var ent in model.Entities.Values)
            {
                if (ent.Type == "IFCRELAGGREGATES" && ent.Args.Count >= 6)
                {
                    if (ent.Args[4] is StepRef parentRef && ent.Args[5] is List<object> children)
                    {
                        if (!model.Aggregates.TryGetValue(parentRef.Id, out var lst))
                            model.Aggregates[parentRef.Id] = lst = new List<int>();
                        foreach (var c in children.OfType<StepRef>()) lst.Add(c.Id);
                    }
                }
                else if (ent.Type == "IFCRELCONTAINEDINSPATIALSTRUCTURE" && ent.Args.Count >= 6)
                {
                    if (ent.Args[4] is List<object> elems && ent.Args[5] is StepRef spatialRef)
                    {
                        if (!model.ContainedIn.TryGetValue(spatialRef.Id, out var lst))
                            model.ContainedIn[spatialRef.Id] = lst = new List<int>();
                        foreach (var e in elems.OfType<StepRef>()) lst.Add(e.Id);
                    }
                }
                else if (ent.Type == "IFCRELDEFINESBYPROPERTIES" && ent.Args.Count >= 6)
                {
                    if (ent.Args[4] is List<object> related && ent.Args[5] is StepRef pdefRef)
                    {
                        foreach (var r in related.OfType<StepRef>())
                        {
                            if (!model.ElementPropDefs.TryGetValue(r.Id, out var lst))
                                model.ElementPropDefs[r.Id] = lst = new List<int>();
                            lst.Add(pdefRef.Id);
                        }
                    }
                }
            }

            return model;
        }

        private static List<object> ParseStepList(string s, ref int pos)
        {
            var list = new List<object>();
            if (pos >= s.Length || s[pos] != '(') return list;
            pos++; // skip '('

            while (pos < s.Length)
            {
                while (pos < s.Length && char.IsWhiteSpace(s[pos])) pos++;
                if (pos >= s.Length) break;
                if (s[pos] == ')') { pos++; break; }
                if (s[pos] == ',') { pos++; continue; }

                list.Add(ParseStepValue(s, ref pos));
            }
            return list;
        }

        private static object ParseStepValue(string s, ref int pos)
        {
            while (pos < s.Length && char.IsWhiteSpace(s[pos])) pos++;
            if (pos >= s.Length) return null;

            char c = s[pos];
            if (c == '(') return ParseStepList(s, ref pos);
            if (c == '$') { pos++; return null; }
            if (c == '*') { pos++; return "*"; }

            if (c == '#')
            {
                pos++;
                int st = pos;
                while (pos < s.Length && char.IsDigit(s[pos])) pos++;
                return int.TryParse(s.Substring(st, pos - st), out int id) ? new StepRef(id) : null;
            }

            if (c == '\'')
            {
                pos++;
                var sb = new StringBuilder();
                while (pos < s.Length)
                {
                    if (s[pos] == '\'')
                    {
                        if (pos + 1 < s.Length && s[pos + 1] == '\'')
                        {
                            sb.Append('\'');
                            pos += 2;
                            continue;
                        }
                        pos++;
                        break;
                    }
                    sb.Append(s[pos++]);
                }
                return DecodeStepString(sb.ToString());
            }

            if (c == '.')
            {
                pos++;
                int st = pos;
                while (pos < s.Length && s[pos] != '.') pos++;
                string en = s.Substring(st, pos - st);
                if (pos < s.Length) pos++;
                return en;
            }

            // Number or typed wrapper e.g. IFCLABEL('text'), IFCREAL(2.5)
            int start = pos;
            while (pos < s.Length && s[pos] != ',' && s[pos] != ')' && s[pos] != '(' && !char.IsWhiteSpace(s[pos]))
                pos++;
            string token = s.Substring(start, pos - start);

            if (pos < s.Length && s[pos] == '(')
            {
                var inner = ParseStepList(s, ref pos);
                return inner.Count == 1 ? inner[0] : (object)inner;
            }

            if (double.TryParse(token, NumberStyles.Float, CultureInfo.InvariantCulture, out double d))
                return d;
            return token;
        }

        internal static string DecodeStepString(string raw)
        {
            if (string.IsNullOrEmpty(raw) || raw.IndexOf('\\') < 0) return raw ?? "";
            var sb = new StringBuilder(raw.Length);
            int i = 0;
            while (i < raw.Length)
            {
                if (raw[i] == '\\' && i + 2 < raw.Length)
                {
                    // \X2\HHHH...\X0\ (UTF-16BE Cyrillic/Unicode)
                    if ((raw[i + 1] == 'X' || raw[i + 1] == 'x') && raw[i + 2] == '2' && i + 3 < raw.Length && raw[i + 3] == '\\')
                    {
                        int end = raw.IndexOf("\\X0\\", i + 4, StringComparison.OrdinalIgnoreCase);
                        if (end > i + 4)
                        {
                            string hex = raw.Substring(i + 4, end - (i + 4));
                            for (int h = 0; h + 3 < hex.Length; h += 4)
                            {
                                if (ushort.TryParse(hex.Substring(h, 4), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ushort code))
                                    sb.Append((char)code);
                            }
                            i = end + 4;
                            continue;
                        }
                    }
                    // \X\HH
                    if ((raw[i + 1] == 'X' || raw[i + 1] == 'x') && raw[i + 2] == '\\' && i + 4 < raw.Length)
                    {
                        if (byte.TryParse(raw.Substring(i + 3, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte b))
                        {
                            sb.Append((char)b);
                            i += 5;
                            continue;
                        }
                    }
                    // \S\c
                    if ((raw[i + 1] == 'S' || raw[i + 1] == 's') && raw[i + 2] == '\\' && i + 3 < raw.Length)
                    {
                        sb.Append((char)(raw[i + 3] + 128));
                        i += 4;
                        continue;
                    }
                }
                sb.Append(raw[i++]);
            }
            return sb.ToString();
        }

        // ==================== Geometry & Placement Resolution ====================

        private static List<int> GetContainedAndSpaces(IfcModel model, int storeyId, out List<int> spaces)
        {
            spaces = new List<int>();
            var elems = new List<int>();

            if (model.ContainedIn.TryGetValue(storeyId, out var direct))
                elems.AddRange(direct);

            if (model.Aggregates.TryGetValue(storeyId, out var agg))
            {
                foreach (var cid in agg)
                {
                    if (model.Entities.TryGetValue(cid, out var ce) && ce.Type == "IFCSPACE")
                    {
                        spaces.Add(cid);
                        if (model.ContainedIn.TryGetValue(cid, out var inSpace))
                            elems.AddRange(inSpace);
                    }
                }
            }
            return elems;
        }

        private static Dictionary<string, double> ExtractQuantities(IfcModel model, int elemId)
        {
            var res = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
            if (!model.ElementPropDefs.TryGetValue(elemId, out var defIds)) return res;

            foreach (var defId in defIds)
            {
                if (!model.Entities.TryGetValue(defId, out var def) || def.Type != "IFCELEMENTQUANTITY") continue;
                if (def.Args.Count < 6 || !(def.Args[5] is List<object> qList)) continue;
                foreach (var qr in qList.OfType<StepRef>())
                {
                    if (!model.Entities.TryGetValue(qr.Id, out var q)) continue;
                    string qName = GetStrArg(q, 0);
                    double qVal = GetDoubleArg(q, 3, double.NaN);
                    if (!string.IsNullOrWhiteSpace(qName) && !double.IsNaN(qVal))
                    {
                        if (q.Type == "IFCQUANTITYLENGTH" && Math.Abs(model.LengthToMm - 1.0) < 0.01 && qVal > 50)
                            qVal *= 0.001; // normalize mm lengths to meters if QTO stored in mm
                        res[qName] = qVal;
                    }
                }
            }
            return res;
        }

        private static Dictionary<string, string> ExtractProperties(IfcModel model, int elemId)
        {
            var res = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (!model.ElementPropDefs.TryGetValue(elemId, out var defIds)) return res;

            foreach (var defId in defIds)
            {
                if (!model.Entities.TryGetValue(defId, out var def) || def.Type != "IFCPROPERTYSET") continue;
                if (def.Args.Count < 5 || !(def.Args[4] is List<object> pList)) continue;
                foreach (var pr in pList.OfType<StepRef>())
                {
                    if (!model.Entities.TryGetValue(pr.Id, out var p) || p.Type != "IFCPROPERTYSINGLEVALUE") continue;
                    string pName = GetStrArg(p, 0);
                    string pVal = p.Args.Count > 2 && p.Args[2] != null ? Convert.ToString(p.Args[2], CultureInfo.InvariantCulture) : "";
                    if (!string.IsNullOrWhiteSpace(pName) && !string.IsNullOrWhiteSpace(pVal))
                        res[pName] = pVal;
                }
            }
            return res;
        }

        private static Mat4 ResolvePlacement(IfcModel model, int placementId, HashSet<int> visiting = null)
        {
            if (model.PlacementCache.TryGetValue(placementId, out var cached))
                return cached;
            if (!model.Entities.TryGetValue(placementId, out var ent) || ent.Type != "IFCLOCALPLACEMENT")
                return Mat4.Identity;

            if (visiting == null) visiting = new HashSet<int>();
            if (!visiting.Add(placementId) || visiting.Count > 64)
                return Mat4.Identity; // break cyclic/runaway placement chains

            Mat4 parentMat = Mat4.Identity;
            if (ent.Args.Count > 0 && ent.Args[0] is StepRef parentRef)
                parentMat = ResolvePlacement(model, parentRef.Id, visiting);

            Mat4 relMat = Mat4.Identity;
            if (ent.Args.Count > 1 && ent.Args[1] is StepRef relRef)
                relMat = ResolveAxis2Placement(model, relRef.Id);

            visiting.Remove(placementId);
            var combined = Mat4.Multiply(parentMat, relMat);
            model.PlacementCache[placementId] = combined;
            return combined;
        }

        private static Mat4 ResolveAxis2Placement(IfcModel model, int axId)
        {
            if (!model.Entities.TryGetValue(axId, out var ax)) return Mat4.Identity;

            if (ax.Type == "IFCAXIS2PLACEMENT3D")
            {
                var loc = ax.Args.Count > 0 && ax.Args[0] is StepRef lr ? ReadPoint3D(model, lr.Id) : new XYZ(0, 0, 0);
                var zAxis = ax.Args.Count > 1 && ax.Args[1] is StepRef zr ? Normalize(ReadDirection(model, zr.Id, new XYZ(0, 0, 1))) : new XYZ(0, 0, 1);
                var xRef = ax.Args.Count > 2 && ax.Args[2] is StepRef xr ? Normalize(ReadDirection(model, xr.Id, new XYZ(1, 0, 0))) : new XYZ(1, 0, 0);

                // Orthogonalize X against Z
                double dot = xRef.X * zAxis.X + xRef.Y * zAxis.Y + xRef.Z * zAxis.Z;
                var xAxis = Normalize(new XYZ(xRef.X - dot * zAxis.X, xRef.Y - dot * zAxis.Y, xRef.Z - dot * zAxis.Z));
                if (xAxis.X * xAxis.X + xAxis.Y * xAxis.Y + xAxis.Z * xAxis.Z < 1e-6)
                    xAxis = Math.Abs(zAxis.Z) < 0.9 ? Normalize(Cross(new XYZ(0, 0, 1), zAxis)) : new XYZ(1, 0, 0);
                var yAxis = Normalize(Cross(zAxis, xAxis));

                return new Mat4
                {
                    M00 = xAxis.X, M01 = yAxis.X, M02 = zAxis.X, M03 = loc.X,
                    M10 = xAxis.Y, M11 = yAxis.Y, M12 = zAxis.Y, M13 = loc.Y,
                    M20 = xAxis.Z, M21 = yAxis.Z, M22 = zAxis.Z, M23 = loc.Z
                };
            }

            if (ax.Type == "IFCAXIS2PLACEMENT2D")
            {
                var loc = ax.Args.Count > 0 && ax.Args[0] is StepRef lr ? ReadPoint3D(model, lr.Id) : new XYZ(0, 0, 0);
                var dir = ax.Args.Count > 1 && ax.Args[1] is StepRef dr ? Normalize(ReadDirection(model, dr.Id, new XYZ(1, 0, 0))) : new XYZ(1, 0, 0);
                return new Mat4
                {
                    M00 = dir.X, M01 = -dir.Y, M02 = 0, M03 = loc.X,
                    M10 = dir.Y, M11 = dir.X,  M12 = 0, M13 = loc.Y,
                    M20 = 0,     M21 = 0,      M22 = 1, M23 = 0
                };
            }

            return Mat4.Identity;
        }

        private static List<List<XY>> ExtractElement2DPolygons(IfcModel model, StepEntity elem, double cutZMm)
        {
            var result = new List<List<XY>>();
            // ObjectPlacement is Arg[5], Representation is Arg[6] on IfcProduct
            Mat4 elemMat = (elem.Args.Count > 5 && elem.Args[5] is StepRef plRef)
                ? ResolvePlacement(model, plRef.Id)
                : Mat4.Identity;

            if (elem.Args.Count <= 6 || !(elem.Args[6] is StepRef repRef))
                return result;

            if (!model.Entities.TryGetValue(repRef.Id, out var prodRep) || prodRep.Type != "IFCPRODUCTDEFINITIONSHAPE")
                return result;

            if (prodRep.Args.Count < 3 || !(prodRep.Args[2] is List<object> reps))
                return result;

            foreach (var sr in reps.OfType<StepRef>())
            {
                if (!model.Entities.TryGetValue(sr.Id, out var shapeRep)) continue;
                string repId = GetStrArg(shapeRep, 1);
                if (repId.Equals("Axis", StringComparison.OrdinalIgnoreCase)) continue; // prefer solid/footprint

                if (shapeRep.Args.Count < 4 || !(shapeRep.Args[3] is List<object> items)) continue;
                foreach (var ir in items.OfType<StepRef>())
                {
                    if (!model.Entities.TryGetValue(ir.Id, out var item)) continue;
                    CollectRepresentationItem2D(model, item, elemMat, cutZMm, result);
                }
            }

            return result;
        }

        private static void CollectRepresentationItem2D(IfcModel model, StepEntity item, Mat4 parentMat, double cutZMm, List<List<XY>> result, int depth = 0)
        {
            if (item == null || depth > 24) return;

            if (item.Type == "IFCEXTRUDEDAREASOLID")
            {
                // Args: 0=SweptArea, 1=Position, 2=ExtrudedDirection, 3=Depth
                Mat4 localMat = (item.Args.Count > 1 && item.Args[1] is StepRef posRef)
                    ? ResolveAxis2Placement(model, posRef.Id)
                    : Mat4.Identity;
                Mat4 worldMat = Mat4.Multiply(parentMat, localMat);

                var dir = (item.Args.Count > 2 && item.Args[2] is StepRef dirRef)
                    ? Normalize(ReadDirection(model, dirRef.Id, new XYZ(0, 0, 1)))
                    : new XYZ(0, 0, 1);
                double depthVal = GetDoubleArg(item, 3, 0.0);

                // Check Z cut plane intersection if cutZMm is specified
                var worldExtVec = worldMat.TransformVector(new XYZ(dir.X * depthVal, dir.Y * depthVal, dir.Z * depthVal));
                if (!double.IsNaN(cutZMm) && depthVal > 0)
                {
                    var pBase = worldMat.TransformPoint(new XYZ(0, 0, 0));
                    var pTop = worldMat.TransformPoint(new XYZ(dir.X * depthVal, dir.Y * depthVal, dir.Z * depthVal));
                    double zMin = Math.Min(pBase.Z, pTop.Z) * model.LengthToMm;
                    double zMax = Math.Max(pBase.Z, pTop.Z) * model.LengthToMm;
                    if (cutZMm < zMin - 50.0 || cutZMm > zMax + 50.0)
                        return;
                }

                if (item.Args.Count > 0 && item.Args[0] is StepRef profRef && model.Entities.TryGetValue(profRef.Id, out var prof))
                {
                    var localPts = ExtractProfile2D(model, prof);
                    if (localPts.Count >= 3)
                    {
                        double horizRunMm = Math.Sqrt(worldExtVec.X * worldExtVec.X + worldExtVec.Y * worldExtVec.Y) * model.LengthToMm;
                        if (horizRunMm > 50.0 && Math.Abs(worldExtVec.Z) * model.LengthToMm < horizRunMm * 0.5)
                        {
                            // Horizontal extruded element (beam, duct, pipe): project the swept 2D footprint along XY run!
                            var allPts = new List<XY>(localPts.Count * 2);
                            foreach (var lp in localPts)
                            {
                                var wb = worldMat.TransformPoint(new XYZ(lp.X, lp.Y, 0));
                                var wt = worldMat.TransformPoint(new XYZ(lp.X + dir.X * depthVal, lp.Y + dir.Y * depthVal, dir.Z * depthVal));
                                allPts.Add(new XY(wb.X * model.LengthToMm, wb.Y * model.LengthToMm));
                                allPts.Add(new XY(wt.X * model.LengthToMm, wt.Y * model.LengthToMm));
                            }
                            // Build tight oriented bounding rectangle along extrusion XY axis
                            double ux = worldExtVec.X * model.LengthToMm / horizRunMm;
                            double uy = worldExtVec.Y * model.LengthToMm / horizRunMm;
                            double nx = -uy, ny = ux;
                            double minU = double.PositiveInfinity, maxU = double.NegativeInfinity;
                            double minV = double.PositiveInfinity, maxV = double.NegativeInfinity;
                            foreach (var pt in allPts)
                            {
                                double u = pt.X * ux + pt.Y * uy;
                                double v = pt.X * nx + pt.Y * ny;
                                if (u < minU) minU = u; if (u > maxU) maxU = u;
                                if (v < minV) minV = v; if (v > maxV) maxV = v;
                            }
                            if (maxU > minU + 1.0 && maxV > minV + 1.0)
                            {
                                XY ToWorld(double u, double v) => new XY(u * ux + v * nx, u * uy + v * ny);
                                result.Add(new List<XY>
                                {
                                    ToWorld(minU, minV), ToWorld(maxU, minV),
                                    ToWorld(maxU, maxV), ToWorld(minU, maxV)
                                });
                            }
                        }
                        else
                        {
                            var world2D = new List<XY>(localPts.Count);
                            foreach (var lp in localPts)
                            {
                                var wp = worldMat.TransformPoint(new XYZ(lp.X, lp.Y, 0));
                                world2D.Add(new XY(wp.X * model.LengthToMm, wp.Y * model.LengthToMm));
                            }
                            result.Add(world2D);
                        }
                    }
                }
            }
            else if (item.Type == "IFCBOOLEANCLIPPINGRESULT" || item.Type == "IFCBOOLEANRESULT")
            {
                if (item.Args.Count > 1 && item.Args[1] is StepRef firstOp && model.Entities.TryGetValue(firstOp.Id, out var sub))
                    CollectRepresentationItem2D(model, sub, parentMat, cutZMm, result, depth + 1);
            }
            else if (item.Type == "IFCMAPPEDITEM")
            {
                // Arg 0 = MappingSource (IFCREPRESENTATIONMAP), Arg 1 = MappingTarget
                if (item.Args.Count > 0 && item.Args[0] is StepRef mapRef && model.Entities.TryGetValue(mapRef.Id, out var rmap))
                {
                    Mat4 mapOrig = rmap.Args.Count > 0 && rmap.Args[0] is StepRef moRef ? ResolveAxis2Placement(model, moRef.Id) : Mat4.Identity;
                    var combined = Mat4.Multiply(parentMat, mapOrig);
                    if (rmap.Args.Count > 1 && rmap.Args[1] is StepRef mRepRef && model.Entities.TryGetValue(mRepRef.Id, out var mRep))
                    {
                        if (mRep.Args.Count >= 4 && mRep.Args[3] is List<object> mItems)
                        {
                            foreach (var mr in mItems.OfType<StepRef>())
                                if (model.Entities.TryGetValue(mr.Id, out var mi))
                                    CollectRepresentationItem2D(model, mi, combined, cutZMm, result, depth + 1);
                        }
                    }
                }
            }
            else if (item.Type == "IFCFACETEDBREP" || item.Type == "IFCTRIANGULATEDFACESET")
            {
                // Project bounding XY convex/box footprint from vertices
                var pts = new List<XY>();
                CollectBrepVertices2D(model, item, parentMat, pts);
                if (pts.Count >= 3)
                {
                    var b = Box2D.Empty;
                    foreach (var p in pts) b.Include(p);
                    if (b.IsValid && b.Width > 1 && b.Height > 1)
                    {
                        result.Add(new List<XY>
                        {
                            new XY(b.MinX, b.MinY), new XY(b.MaxX, b.MinY),
                            new XY(b.MaxX, b.MaxY), new XY(b.MinX, b.MaxY)
                        });
                    }
                }
            }
            else if (item.Type == "IFCPOLYLINE" || item.Type == "IFCINDEXEDPOLYCURVE")
            {
                var pts = ExtractCurve2DPoints(model, item, parentMat);
                if (pts.Count >= 3) result.Add(pts);
            }
        }

        private static List<XY> ExtractProfile2D(IfcModel model, StepEntity prof)
        {
            var pts = new List<XY>();
            if (prof == null) return pts;

            if (prof.Type == "IFCRECTANGLEPROFILEDEF")
            {
                // Args: 0=Type, 1=Name, 2=Position, 3=XDim, 4=YDim
                Mat4 pm = (prof.Args.Count > 2 && prof.Args[2] is StepRef pr) ? ResolveAxis2Placement(model, pr.Id) : Mat4.Identity;
                double hx = GetDoubleArg(prof, 3, 0.0) * 0.5;
                double hy = GetDoubleArg(prof, 4, 0.0) * 0.5;
                if (hx > 1e-6 && hy > 1e-6)
                {
                    var corners = new[] { new XYZ(-hx, -hy, 0), new XYZ(hx, -hy, 0), new XYZ(hx, hy, 0), new XYZ(-hx, hy, 0) };
                    foreach (var c in corners)
                    {
                        var tc = pm.TransformPoint(c);
                        pts.Add(new XY(tc.X, tc.Y));
                    }
                }
            }
            else if (prof.Type == "IFCCIRCLEPROFILEDEF" || prof.Type == "IFCCIRCLEHOLLOWPROFILEDEF")
            {
                Mat4 pm = (prof.Args.Count > 2 && prof.Args[2] is StepRef pr) ? ResolveAxis2Placement(model, pr.Id) : Mat4.Identity;
                double r = GetDoubleArg(prof, 3, 0.0);
                if (r > 1e-6)
                {
                    const int segs = 24;
                    for (int i = 0; i < segs; i++)
                    {
                        double a = 2.0 * Math.PI * i / segs;
                        var tc = pm.TransformPoint(new XYZ(r * Math.Cos(a), r * Math.Sin(a), 0));
                        pts.Add(new XY(tc.X, tc.Y));
                    }
                }
            }
            else if (prof.Type == "IFCARBITRARYCLOSEDPROFILEDEF" || prof.Type == "IFCARBITRARYPROFILEDEFWITHVOIDS")
            {
                if (prof.Args.Count > 2 && prof.Args[2] is StepRef cRef && model.Entities.TryGetValue(cRef.Id, out var curve))
                {
                    var raw = ExtractCurveRawPoints(model, curve);
                    pts.AddRange(raw);
                }
            }
            return pts;
        }

        private static List<XY> ExtractCurve2DPoints(IfcModel model, StepEntity curve, Mat4 mat)
        {
            var raw = ExtractCurveRawPoints(model, curve);
            var outPts = new List<XY>(raw.Count);
            foreach (var p in raw)
            {
                var wp = mat.TransformPoint(new XYZ(p.X, p.Y, 0));
                outPts.Add(new XY(wp.X * model.LengthToMm, wp.Y * model.LengthToMm));
            }
            return outPts;
        }

        private static List<XY> ExtractCurveRawPoints(IfcModel model, StepEntity curve)
        {
            var pts = new List<XY>();
            if (curve == null) return pts;

            if (curve.Type == "IFCPOLYLINE" && curve.Args.Count > 0 && curve.Args[0] is List<object> ptRefs)
            {
                foreach (var pr in ptRefs.OfType<StepRef>())
                {
                    var p = ReadPoint3D(model, pr.Id);
                    pts.Add(new XY(p.X, p.Y));
                }
            }
            else if (curve.Type == "IFCINDEXEDPOLYCURVE" && curve.Args.Count > 0 && curve.Args[0] is StepRef ptsListRef)
            {
                if (model.Entities.TryGetValue(ptsListRef.Id, out var ptsList) &&
                    ptsList.Args.Count > 0 && ptsList.Args[0] is List<object> coordRows)
                {
                    foreach (var row in coordRows.OfType<List<object>>())
                    {
                        if (row.Count >= 2)
                            pts.Add(new XY(ToDouble(row[0]), ToDouble(row[1])));
                    }
                }
            }
            if (pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) < 1e-6)
                pts.RemoveAt(pts.Count - 1);
            return pts;
        }

        private static void CollectBrepVertices2D(IfcModel model, StepEntity item, Mat4 mat, List<XY> acc)
        {
            if (item.Type == "IFCTRIANGULATEDFACESET" && item.Args.Count > 0 && item.Args[0] is StepRef plRef)
            {
                if (model.Entities.TryGetValue(plRef.Id, out var pl) && pl.Args.Count > 0 && pl.Args[0] is List<object> rows)
                {
                    foreach (var r in rows.OfType<List<object>>())
                    {
                        if (r.Count >= 3)
                        {
                            var wp = mat.TransformPoint(new XYZ(ToDouble(r[0]), ToDouble(r[1]), ToDouble(r[2])));
                            acc.Add(new XY(wp.X * model.LengthToMm, wp.Y * model.LengthToMm));
                        }
                    }
                }
            }
            else if (item.Type == "IFCFACETEDBREP" && item.Args.Count > 0 && item.Args[0] is StepRef shellRef)
            {
                if (!model.Entities.TryGetValue(shellRef.Id, out var shell) || shell.Args.Count == 0 || !(shell.Args[0] is List<object> faces))
                    return;
                foreach (var fr in faces.OfType<StepRef>())
                {
                    if (!model.Entities.TryGetValue(fr.Id, out var face) || face.Args.Count == 0 || !(face.Args[0] is List<object> bounds))
                        continue;
                    foreach (var br in bounds.OfType<StepRef>())
                    {
                        if (!model.Entities.TryGetValue(br.Id, out var bnd) || bnd.Args.Count == 0 || !(bnd.Args[0] is StepRef loopRef))
                            continue;
                        if (!model.Entities.TryGetValue(loopRef.Id, out var loop) || loop.Args.Count == 0 || !(loop.Args[0] is List<object> vRefs))
                            continue;
                        foreach (var vr in vRefs.OfType<StepRef>())
                        {
                            var wp = mat.TransformPoint(ReadPoint3D(model, vr.Id));
                            acc.Add(new XY(wp.X * model.LengthToMm, wp.Y * model.LengthToMm));
                        }
                    }
                }
            }
        }

        private static XYZ ReadPoint3D(IfcModel model, int id)
        {
            if (!model.Entities.TryGetValue(id, out var pt) || pt.Args.Count == 0 || !(pt.Args[0] is List<object> coords))
                return new XYZ(0, 0, 0);
            double x = coords.Count > 0 ? ToDouble(coords[0]) : 0;
            double y = coords.Count > 1 ? ToDouble(coords[1]) : 0;
            double z = coords.Count > 2 ? ToDouble(coords[2]) : 0;
            return new XYZ(x, y, z);
        }

        private static XYZ ReadDirection(IfcModel model, int id, XYZ fallback)
        {
            if (!model.Entities.TryGetValue(id, out var d) || d.Args.Count == 0 || !(d.Args[0] is List<object> coords))
                return fallback;
            double x = coords.Count > 0 ? ToDouble(coords[0]) : fallback.X;
            double y = coords.Count > 1 ? ToDouble(coords[1]) : fallback.Y;
            double z = coords.Count > 2 ? ToDouble(coords[2]) : 0;
            return new XYZ(x, y, z);
        }

        private static XYZ Normalize(XYZ v)
        {
            double l = Math.Sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
            return l > 1e-12 ? new XYZ(v.X / l, v.Y / l, v.Z / l) : new XYZ(0, 0, 0);
        }

        private static XYZ Cross(XYZ a, XYZ b) => new XYZ(
            a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X);

        private static string GetStrArg(StepEntity e, int idx)
        {
            if (e?.Args == null || idx >= e.Args.Count || e.Args[idx] == null) return "";
            return Convert.ToString(e.Args[idx], CultureInfo.InvariantCulture)?.Trim() ?? "";
        }

        private static double GetDoubleArg(StepEntity e, int idx, double def)
        {
            if (e?.Args == null || idx >= e.Args.Count || e.Args[idx] == null) return def;
            return ToDouble(e.Args[idx], def);
        }

        private static double ToDouble(object o, double def = 0.0)
        {
            if (o is double d) return d;
            if (o is int i) return i;
            if (o != null && double.TryParse(Convert.ToString(o, CultureInfo.InvariantCulture), NumberStyles.Float, CultureInfo.InvariantCulture, out double parsed))
                return parsed;
            return def;
        }
    }
}
