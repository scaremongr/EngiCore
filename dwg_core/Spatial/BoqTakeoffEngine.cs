using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// Milestone 12: Automated Engineering Quantity Takeoff (ВОР / Спецификация ГОСТ 21.110-2013)
    /// directly from DWG geometry, block attributes, hatched/closed areas, and planar room topology
    /// (including XRef underlays). Supports single or multi-sheet DWG sets and optional generation
    /// of a native GOST 21.110-2013 Form 1 Specification Sheet DWG.
    /// </summary>
    internal static class BoqTakeoffEngine
    {
        private sealed class EquipBucket
        {
            public string Key;
            public string BlockName;
            public string Layer;
            public string Name;
            public string Mark;
            public string Code;
            public string Supplier;
            public string MassKg;
            public int Count;
            public HashSet<string> InstanceMarks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public HashSet<string> Rooms = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            public HashSet<string> Sources = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        }

        private sealed class LinearBucket
        {
            public string Layer;
            public string Category;
            public double RawLengthM;
            public double ReserveFactor;
            public int SegmentsCount;
        }

        private sealed class AreaBucket
        {
            public string Layer;
            public string Pattern;
            public double RawAreaM2;
            public double ReserveFactor;
            public int RegionsCount;
        }

        private static readonly string[] IgnoredMetaKeywords =
        {
            "Оси", "Axis", "Размеры", "Dim", "Штамп", "Stamp", "Рамка", "Frame", "Формат",
            "Таблиц", "Table", "Текст", "Text", "Выноск", "Leader", "Помещен", "Room",
            "Defpoints", "Сетка", "Grid", "Изменен", "RevCloud", "Viewport", "Видов"
        };

        private static readonly string[] IgnoredBlockKeywords =
        {
            "SPDS_AXIS", "SPDS_ROOM", "SPDS_REV", "GOST_STAMP", "GOST_SIDE", "STAMP", "TITLE", "ШТАМП", "ОСНОВН"
        };

        public static JObject ExtractBoqTakeoff(JObject req)
        {
            var paths = new List<string>();
            string single = (req.Value<string>("file_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(single)) paths.Add(single);
            if (req["files"] is JArray fArr)
            {
                foreach (var t in fArr)
                {
                    string p = t.Type == JTokenType.String ? t.ToString().Trim() : (t as JObject)?.Value<string>("file_path")?.Trim();
                    if (!string.IsNullOrEmpty(p) && !paths.Contains(p, StringComparer.OrdinalIgnoreCase))
                        paths.Add(p);
                }
            }
            if (paths.Count == 0)
                throw new ArgumentException("Укажите file_path или files[] для extract_boq_takeoff.");

            string layoutName = (req.Value<string>("layout") ?? "Model").Trim();
            double? requestedUnitToM = req.Value<double?>("unit_to_meters") ?? ParseUnitToMeters(req.Value<string>("units"));
            double ceilingHeightM = Math.Max(2.0, Math.Min(15.0, req.Value<double?>("ceiling_height_m") ?? 3.0));
            double resCable = Math.Max(1.0, req.Value<double?>("reserve_cable") ?? 1.10);
            double resPipe = Math.Max(1.0, req.Value<double?>("reserve_pipe") ?? 1.05);
            double resArea = Math.Max(1.0, req.Value<double?>("reserve_area") ?? 1.07);
            bool includeXrefGeometry = req.Value<bool?>("include_xref_geometry") ?? false;
            string outSpecDwg = (req.Value<string>("output_spec_dwg") ?? req.Value<string>("output_path") ?? "").Trim();

            var equipMap = new Dictionary<string, EquipBucket>(StringComparer.OrdinalIgnoreCase);
            var linearMap = new Dictionary<string, LinearBucket>(StringComparer.OrdinalIgnoreCase);
            var areaMap = new Dictionary<string, AreaBucket>(StringComparer.OrdinalIgnoreCase);
            var roomsJson = new JArray();
            var warnings = new List<string>();
            var unitsJson = new JArray();
            var notCounted = new Dictionary<string, (string reason, string name, double lengthM, int objects)>(StringComparer.OrdinalIgnoreCase);
            void NotCounted(string reason, string name, double lengthM, int objects = 1)
            {
                string key = reason + "|" + name;
                notCounted.TryGetValue(key, out var was);
                notCounted[key] = (reason, name, was.lengthM + lengthM, was.objects + objects);
            }
            int drawingsProcessed = 0;

            foreach (var fPath in paths)
            {
                if (!File.Exists(fPath))
                {
                    warnings.Add($"Файл не найден: {fPath}");
                    continue;
                }
                drawingsProcessed++;
                string srcLabel = Path.GetFileNameWithoutExtension(fPath);

                using (var xrefCtx = XrefResolver.BeginScope(fPath, req))
                {
                    var doc = DwgHelpers.LoadDocument(fPath, warnings);
                    var lay = SpatialIndexer.ResolveLayout(doc, layoutName);

                    // Each drawing is measured in its own $INSUNITS unless the caller overrides them.
                    double headerUnitToM = DwgHelpers.GetUnitToMetersFromHeader(doc, double.NaN);
                    double unitToM = requestedUnitToM ?? (double.IsNaN(headerUnitToM) ? 0.001 : headerUnitToM);
                    double unitToM2 = unitToM * unitToM;
                    unitsJson.Add(new JObject
                    {
                        ["source"] = srcLabel,
                        ["unit_to_meters"] = unitToM,
                        ["units_source"] = requestedUnitToM.HasValue ? "request" : double.IsNaN(headerUnitToM) ? "assumed_mm" : "drawing"
                    });
                    if (requestedUnitToM.HasValue && !double.IsNaN(headerUnitToM) && Math.Abs(unitToM / headerUnitToM - 1) > 1e-6)
                        warnings.Add($"{srcLabel}: заданные единицы (1 ед. = {unitToM} м) не совпадают с единицами чертежа {doc.Header.InsUnits}.");
                    else if (!requestedUnitToM.HasValue && double.IsNaN(headerUnitToM))
                        warnings.Add($"{srcLabel}: единицы чертежа не заданы, приняты миллиметры. При необходимости укажите units.");

                    // 1. Extract rooms via TopologyEngine (including AR XRef walls!) for spatial classification
                    var roomBoxes = new List<(string label, double areaM2, double perimM, Box2D bbox)>();
                    try
                    {
                        var topoReq = new JObject
                        {
                            ["file_path"] = fPath,
                            ["layout"] = lay.Name,
                            ["trace_networks"] = false,
                            ["unit_to_meters"] = unitToM
                        };
                        if (req["xref_map"] != null) topoReq["xref_map"] = req["xref_map"];
                        if (req["wall_layers"] != null) topoReq["wall_layers"] = req["wall_layers"];

                        var topoRes = TopologyEngine.ExtractTopology(topoReq);
                        if (topoRes["rooms"] is JArray rArr)
                        {
                            foreach (var rt in rArr.OfType<JObject>())
                            {
                                string rNum = (rt.Value<string>("number") ?? "").Trim();
                                string rName = (rt.Value<string>("name") ?? "").Trim();
                                string rLabel = string.IsNullOrEmpty(rNum) ? rName : (string.IsNullOrEmpty(rName) ? $"Пом.{rNum}" : $"{rNum} {rName}");
                                double areaM2 = rt.Value<double?>("area_m2") ?? 0.0;
                                double perimM = rt.Value<double?>("perimeter_m") ?? 0.0;
                                var rb = Box2D.Empty;
                                if (rt["bbox"] is JArray bArr && bArr.Count >= 4)
                                {
                                    rb = new Box2D(bArr[0].Value<double>(), bArr[1].Value<double>(),
                                                   bArr[2].Value<double>(), bArr[3].Value<double>());
                                }
                                roomBoxes.Add((rLabel, areaM2, perimM, rb));
                                roomsJson.Add(new JObject
                                {
                                    ["source"] = srcLabel,
                                    ["number"] = rNum,
                                    ["name"] = rName,
                                    ["floor_area_m2"] = Math.Round(areaM2, 2),
                                    ["perimeter_m"] = Math.Round(perimM, 2),
                                    ["wall_finish_area_m2"] = Math.Round(perimM * ceilingHeightM, 2),
                                    ["ceiling_area_m2"] = Math.Round(areaM2, 2),
                                    ["equipment_inside"] = rt["contained_equipment"] ?? new JArray()
                                });
                            }
                        }
                    }
                    catch (Exception ex)
                    {
                        warnings.Add($"Топология помещений ({srcLabel}): {ex.Message}");
                    }

                    // 2. Build spatial items for equipment, linear traces, and hatches
                    SpatialIndexer.BuildIndex(lay, expandBlocks: false, extractSegments: true, out var items, expandXrefs: includeXrefGeometry);
                    CollectNotCounted(lay, unitToM, NotCounted, warnings);
                    var hatches = new List<(string layer, Box2D box, List<List<XY>> rings)>();

                    foreach (var it in items)
                    {
                        if (!includeXrefGeometry && !string.IsNullOrEmpty(it.XrefName)) continue;
                        string lyr = it.LayerName ?? "0";
                        if (IsMetaLayer(lyr)) continue;

                        if (it.Entity is Insert ins)
                        {
                            string bName = DwgHelpers.ResolveEffectiveBlockName(ins);
                            if (string.IsNullOrWhiteSpace(bName)) bName = it.BlockName ?? "";
                            if (string.IsNullOrWhiteSpace(bName) || bName.StartsWith("*") || IsMetaBlock(bName))
                                continue;
                            if (XrefResolver.IsXrefBlock(ins.Block)) continue;

                            var attrDict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                            if (ins.Attributes != null)
                            {
                                foreach (var a in ins.Attributes)
                                    if (!string.IsNullOrWhiteSpace(a.Tag) && !string.IsNullOrWhiteSpace(a.Value))
                                        attrDict[a.Tag.Trim()] = a.Value.Trim();
                            }

                            string mark = FirstAttr(attrDict, "MARK", "TAG", "МАРКА", "ОБОЗНАЧЕНИЕ", "TYPE", "ТИП");
                            string eName = FirstAttr(attrDict, "NAME", "НАИМЕНОВАНИЕ", "DESC", "DESCRIPTION");
                            if (string.IsNullOrEmpty(eName)) eName = HumanizeBlockName(bName);
                            string code = FirstAttr(attrDict, "CODE", "КОД", "ARTICLE", "АРТИКУЛ");
                            string supplier = FirstAttr(attrDict, "SUPPLIER", "MANUFACTURER", "ПОСТАВЩИК", "ЗАВОД");
                            string mass = FirstAttr(attrDict, "MASS", "WEIGHT", "МАССА");

                            // Group identical equipment types cleanly when tags are sequential instance labels (e.g. Р1, Р2, Р3 or С1, С2)
                            bool groupByType = req.Value<bool?>("group_by_type") ?? true;
                            string groupMarkKey = mark;
                            if (groupByType && !string.IsNullOrEmpty(mark) && string.IsNullOrEmpty(code))
                            {
                                string prefix = System.Text.RegularExpressions.Regex.Replace(mark, @"[\-\.\s]*\d+$", "").Trim();
                                if (!string.IsNullOrEmpty(prefix) && prefix.Length < mark.Length)
                                    groupMarkKey = prefix + "#";
                            }

                            string bucketKey = $"{bName}|{groupMarkKey}|{code}|{lyr}";
                            if (!equipMap.TryGetValue(bucketKey, out var eb))
                            {
                                eb = new EquipBucket
                                {
                                    Key = bucketKey,
                                    BlockName = bName,
                                    Layer = lyr,
                                    Name = eName,
                                    Mark = string.IsNullOrEmpty(mark) ? bName : mark,
                                    Code = code,
                                    Supplier = supplier,
                                    MassKg = mass
                                };
                                equipMap[bucketKey] = eb;
                            }
                            if (!string.IsNullOrEmpty(mark))
                                eb.InstanceMarks.Add(mark);
                            var grid = new InsertGrid(ins);
                            eb.Count += grid.Rows * grid.Columns;
                            eb.Sources.Add(srcLabel);

                            // Locate which rooms contain the block, cell by cell for arrays
                            var pt = it.WorldBounds.IsValid ? it.WorldBounds.Center : new XY(ins.InsertPoint.X, ins.InsertPoint.Y);
                            var last = grid.CellParent(Xform2D.Identity, grid.Rows - 1, grid.Columns - 1);
                            if (roomBoxes.Count > 0)
                                for (int row = 0; row < grid.Rows; row++)
                                for (int col = 0; col < grid.Columns; col++)
                                {
                                    var cell = grid.CellParent(Xform2D.Identity, row, col);
                                    double x = pt.X + cell.Dx - last.Dx / 2, y = pt.Y + cell.Dy - last.Dy / 2;
                                    foreach (var rb in roomBoxes)
                                    {
                                        if (!rb.bbox.IsValid || x < rb.bbox.MinX || x > rb.bbox.MaxX || y < rb.bbox.MinY || y > rb.bbox.MaxY)
                                            continue;
                                        eb.Rooms.Add(rb.label);
                                        break;
                                    }
                                }
                        }
                        else if (it.Entity is Hatch hatch)
                        {
                            double areaRaw = ComputeHatchArea(hatch);
                            if (areaRaw > 1e-4)
                            {
                                string pat = hatch.Pattern?.Name ?? "SOLID";
                                string aKey = $"{lyr}|{pat}";
                                if (!areaMap.TryGetValue(aKey, out var ab))
                                {
                                    ab = new AreaBucket { Layer = lyr, Pattern = pat, ReserveFactor = resArea };
                                    areaMap[aKey] = ab;
                                }
                                ab.RawAreaM2 += areaRaw * unitToM2;
                                ab.RegionsCount++;
                                hatches.Add((lyr, it.WorldBounds, hatch.Paths.Where(p => p != null)
                                    .SelectMany(p => DwgRenderer.ExtractHatchPathRings(p, 0)).Select(r => r.Points.ToList()).ToList()));
                            }
                        }
                        else if ((it.Segments != null && it.Segments.Count > 0 || SpaceLength(it) > 0) &&
                                 !(it.Entity is TextEntity) && !(it.Entity is MText) &&
                                 !(it.Entity is Dimension) && !(it.Entity is MultiLeader))
                        {
                            double len = Math.Max(it.CurveLength(), SpaceLength(it));
                            double lenM = len * unitToM;
                            if (lenM > 0)
                            {
                                if (!linearMap.TryGetValue(lyr, out var lb))
                                {
                                    ClassifyLinearLayer(lyr, resCable, resPipe, out string cat, out double rf);
                                    lb = new LinearBucket { Layer = lyr, Category = cat, ReserveFactor = rf };
                                    linearMap[lyr] = lb;
                                }
                                lb.RawLengthM += lenM;
                                lb.SegmentsCount += Math.Max(1, it.Segments?.Count ?? 0);
                            }
                        }
                    }
                    WarnAboutOverlaps(hatches, unitToM2, srcLabel, warnings);
                }
            }

            // 3. Assemble standardized GOST 21.110-2013 9-column Specification rows
            var gostRows = new JArray();
            var equipJson = new JArray();
            var linearJson = new JArray();
            var areasJson = new JArray();
            int posNum = 1;

            if (equipMap.Count > 0)
            {
                foreach (var eb in equipMap.Values.OrderBy(e => e.Layer).ThenBy(e => e.Name).ThenBy(e => e.Mark))
                {
                    string displayMark = eb.Mark;
                    if (eb.InstanceMarks.Count > 1)
                    {
                        var sortedMarks = eb.InstanceMarks.OrderBy(m => m, StringComparer.OrdinalIgnoreCase).ToList();
                        displayMark = sortedMarks.Count <= 4
                            ? string.Join(", ", sortedMarks)
                            : $"{sortedMarks.First()}–{sortedMarks.Last()} ({sortedMarks.Count} поз.)";
                    }
                    string note = eb.Rooms.Count > 0
                        ? "Пом.: " + string.Join(", ", eb.Rooms.Take(4)) + (eb.Rooms.Count > 4 ? " и др." : "")
                        : eb.Layer;

                    equipJson.Add(new JObject
                    {
                        ["pos"] = posNum,
                        ["block_name"] = eb.BlockName,
                        ["layer"] = eb.Layer,
                        ["name"] = eb.Name,
                        ["mark"] = displayMark,
                        ["unit"] = "шт.",
                        ["quantity"] = eb.Count,
                        ["rooms"] = new JArray(eb.Rooms.OrderBy(r => r)),
                        ["sources"] = new JArray(eb.Sources.OrderBy(s => s))
                    });

                    gostRows.Add(new JObject
                    {
                        ["section"] = "Оборудование и изделия",
                        ["pos"] = posNum.ToString(CultureInfo.InvariantCulture),
                        ["name"] = eb.Name,
                        ["type_mark"] = displayMark,
                        ["product_code"] = eb.Code,
                        ["supplier"] = eb.Supplier,
                        ["unit"] = "шт.",
                        ["quantity"] = eb.Count,
                        ["unit_mass_kg"] = eb.MassKg,
                        ["note"] = note
                    });
                    posNum++;
                }
            }

            if (linearMap.Count > 0)
            {
                foreach (var lb in linearMap.Values.OrderBy(l => l.Category).ThenBy(l => l.Layer))
                {
                    double designM = RoundUp(lb.RawLengthM * lb.ReserveFactor);
                    linearJson.Add(new JObject
                    {
                        ["pos"] = posNum,
                        ["layer"] = lb.Layer,
                        ["category"] = lb.Category,
                        ["raw_length_m"] = Math.Round(lb.RawLengthM, 2),
                        ["reserve_factor"] = lb.ReserveFactor,
                        ["design_length_m"] = designM,
                        ["segments_count"] = lb.SegmentsCount,
                        ["unit"] = "м"
                    });

                    gostRows.Add(new JObject
                    {
                        ["section"] = "Материалы и линейные трассы",
                        ["pos"] = posNum.ToString(CultureInfo.InvariantCulture),
                        ["name"] = $"{lb.Category} (слой «{lb.Layer}»)",
                        ["type_mark"] = lb.Layer,
                        ["product_code"] = "",
                        ["supplier"] = "",
                        ["unit"] = "м",
                        ["quantity"] = designM,
                        ["unit_mass_kg"] = "",
                        ["note"] = FormattableString.Invariant($"Lфакт={lb.RawLengthM:0.0}м, к={lb.ReserveFactor:0.00}")
                    });
                    posNum++;
                }
            }

            if (areaMap.Count > 0)
            {
                foreach (var ab in areaMap.Values.OrderBy(a => a.Layer))
                {
                    double designM2 = RoundUp(ab.RawAreaM2 * ab.ReserveFactor);
                    areasJson.Add(new JObject
                    {
                        ["pos"] = posNum,
                        ["layer"] = ab.Layer,
                        ["hatch_pattern"] = ab.Pattern,
                        ["raw_area_m2"] = Math.Round(ab.RawAreaM2, 2),
                        ["reserve_factor"] = ab.ReserveFactor,
                        ["design_area_m2"] = designM2,
                        ["regions_count"] = ab.RegionsCount,
                        ["unit"] = "м²"
                    });

                    gostRows.Add(new JObject
                    {
                        ["section"] = "Площади и покрытия",
                        ["pos"] = posNum.ToString(CultureInfo.InvariantCulture),
                        ["name"] = $"Покрытие / штриховка {ab.Pattern} (слой «{ab.Layer}»)",
                        ["type_mark"] = ab.Pattern,
                        ["product_code"] = "",
                        ["supplier"] = "",
                        ["unit"] = "м²",
                        ["quantity"] = designM2,
                        ["unit_mass_kg"] = "",
                        ["note"] = FormattableString.Invariant($"Sфакт={ab.RawAreaM2:0.0}м², к={ab.ReserveFactor:0.00}")
                    });
                    posNum++;
                }
            }

            foreach (var g in notCounted.Values.GroupBy(n => n.reason))
            {
                var all = g.OrderByDescending(n => n.lengthM).ThenByDescending(n => n.objects).ToList();
                string list = string.Join(", ", all.Take(6).Select(n => g.Key == NestedBlock
                    ? $"{n.name} × {n.objects}"
                    : FormattableString.Invariant($"{n.name} ({n.lengthM:0.##} м)")));
                warnings.Add($"Не вошло в ведомость, {ReasonText[g.Key]}: {list}{(all.Count > 6 ? $" и ещё {all.Count - 6}" : "")}.");
            }

            // 4. Optional native multi-sheet GOST 21.110-2013 Form 1 Specification DWG (Sheet 1 Form 5 -> Sheets 2+ Form 6)
            string savedSpecDwg = "";
            int specSheetsCount = 0;
            if (!string.IsNullOrEmpty(outSpecDwg) && gostRows.Count > 0)
            {
                specSheetsCount = BuildGostSpecSheetDwg(outSpecDwg, req, gostRows);
                savedSpecDwg = outSpecDwg;
            }

            double totalFloorArea = roomsJson.Sum(r => r.Value<double?>("floor_area_m2") ?? 0.0);

            return new JObject
            {
                ["engine"] = "AiDwgCore GOST 21.110-2013 BOQ & Takeoff Engine",
                ["drawings_processed"] = drawingsProcessed,
                ["units"] = unitsJson,
                ["total_spec_positions"] = gostRows.Count,
                ["equipment_types_count"] = equipJson.Count,
                ["equipment_total_units"] = equipMap.Values.Sum(e => e.Count),
                ["linear_layers_count"] = linearJson.Count,
                ["total_linear_length_m"] = Math.Round(linearMap.Values.Sum(l => l.RawLengthM * l.ReserveFactor), 2),
                ["rooms_count"] = roomsJson.Count,
                ["total_rooms_area_m2"] = Math.Round(totalFloorArea, 2),
                ["gost_21_110_rows"] = gostRows,
                ["equipment"] = equipJson,
                ["linear_networks"] = linearJson,
                ["areas"] = areasJson,
                ["rooms_finishing"] = roomsJson,
                ["spec_dwg_path"] = savedSpecDwg,
                ["spec_sheets_count"] = specSheetsCount,
                ["not_counted"] = new JArray(notCounted.Values.Select(n => new JObject
                {
                    ["reason"] = n.reason,
                    [n.reason == NestedBlock ? "block_name" : "layer"] = n.name,
                    ["length_m"] = Math.Round(n.lengthM, 2),
                    ["objects"] = n.objects
                })),
                ["warnings"] = new JArray(warnings),
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        private const string HiddenLayer = "hidden_layer", InsideBlock = "inside_block", NestedBlock = "nested_block";
        private static readonly Dictionary<string, string> ReasonText = new Dictionary<string, string>
        {
            [HiddenLayer] = "слой выключен или заморожен",
            [InsideBlock] = "линии внутри блоков",
            [NestedBlock] = "блоки внутри других блоков (считается только внешний блок)"
        };

        /// <summary>Up to one decimal, without a step up caused by binary fractions.</summary>
        private static double RoundUp(double v) => Math.Ceiling(v * 10.0 - 1e-6) / 10.0;

        /// <summary>Length in space of a line or a 3D polyline that is not level, in drawing units; otherwise 0.</summary>
        private static double SpaceLength(SpatialItem it)
        {
            double Between(XYZ a, XYZ b)
            {
                var p = it.WorldTransform.Apply3(a.X, a.Y, a.Z);
                var q = it.WorldTransform.Apply3(b.X, b.Y, b.Z);
                return Math.Sqrt((p.X - q.X) * (p.X - q.X) + (p.Y - q.Y) * (p.Y - q.Y) + (p.Z - q.Z) * (p.Z - q.Z));
            }
            if (it.Clip != null) return 0;
            if (it.Entity is Line ln) return ln.StartPoint.Z == ln.EndPoint.Z ? 0 : Between(ln.StartPoint, ln.EndPoint);
            if (!(it.Entity is Polyline3D pl)) return 0;
            var pts = pl.Vertices.Select(v => v.Location).ToList();
            double len = pl.IsClosed && pts.Count > 2 ? Between(pts[pts.Count - 1], pts[0]) : 0;
            for (int i = 1; i < pts.Count; i++) len += Between(pts[i - 1], pts[i]);
            return len;
        }

        private static bool IsAnnotation(Entity e) =>
            e is Hatch || e is TextEntity || e is MText || e is Dimension || e is MultiLeader || e is Leader;

        private static void CollectNotCounted(LayoutSlice lay, double unitToM, Action<string, string, double, int> add, List<string> warnings)
        {
            foreach (var ent in lay.Block.Entities)
            {
                var layer = ent?.Layer;
                if (layer == null || (layer.IsOn && !layer.Flags.HasFlag(LayerFlags.Frozen)) || IsMetaLayer(layer.Name)) continue;
                double len = 0;
                if (!(ent is Insert) && !IsAnnotation(ent))
                {
                    var item = new SpatialItem { Entity = ent, WorldTransform = Xform2D.Identity, Segments = SpatialIndexer.ExtractEntitySegments(ent, Xform2D.Identity) };
                    len = Math.Max(item.CurveLength(), SpaceLength(item));
                }
                add(HiddenLayer, layer.Name, len * unitToM, 1);
            }
            try
            {
                SpatialIndexer.BuildIndex(lay, expandBlocks: true, extractSegments: true, out var inner, expandXrefs: false);
                foreach (var it in inner)
                {
                    // Layer 0 inside a block is the symbol itself.
                    if (string.IsNullOrEmpty(it.InsertPath) || IsMetaLayer(it.LayerName ?? "0") || it.RootInsert == null ||
                        IsMetaBlock(it.RootInsert.Block?.Name ?? "")) continue;
                    if (it.Entity is Insert nested)
                    {
                        string name = DwgHelpers.ResolveEffectiveBlockName(nested);
                        var grid = new InsertGrid(nested);
                        if (!string.IsNullOrWhiteSpace(name) && !name.StartsWith("*") && !IsMetaBlock(name)) add(NestedBlock, name, 0, grid.Rows * grid.Columns);
                        continue;
                    }
                    if ((it.Entity.Layer?.Name ?? "0") == "0" || IsAnnotation(it.Entity)) continue;
                    double len = Math.Max(it.CurveLength(), SpaceLength(it));
                    if (len > 0) add(InsideBlock, it.LayerName, len * unitToM, 1);
                }
            }
            catch (InvalidOperationException ex)
            {
                warnings.Add("Содержимое блоков не проверено: " + ex.Message);
            }
        }

        private static void WarnAboutOverlaps(List<(string layer, Box2D box, List<List<XY>> rings)> hatches, double unitToM2, string source, List<string> warnings)
        {
            const int MaxPairs = 3000;
            int pairs = 0;
            foreach (var g in hatches.GroupBy(h => h.layer))
            {
                double twice = 0;
                var list = g.ToList();
                for (int i = 0; i < list.Count; i++)
                    for (int j = i + 1; j < list.Count; j++)
                    {
                        if (!list[i].box.Intersects(list[j].box, 0) || list[i].rings.Count == 0 || list[j].rings.Count == 0) continue;
                        if (++pairs > MaxPairs)
                        {
                            warnings.Add($"{source}: перекрытие штриховок проверено не полностью, их слишком много.");
                            return;
                        }
                        twice += PolygonBoolean2D.Execute(list[i].rings, list[j].rings, PolyBoolOp.Intersect).TotalArea * unitToM2;
                    }
                if (twice > 0.005)
                    warnings.Add(FormattableString.Invariant($"{source}: штриховки на слое «{g.Key}» перекрываются, {twice:0.##} м² учтено дважды."));
            }
        }

        private static int BuildGostSpecSheetDwg(string outPath, JObject req, JArray gostRows)
        {
            var doc = new CadDocument();
            doc.Header.Version = ACadVersion.AC1027;
            doc.Header.InsUnits = UnitsType.Millimeters;

            int startSheet = 1;
            int.TryParse((req.Value<string>("sheet") ?? "1").Trim(), out startSheet);
            if (startSheet < 1) startSheet = 1;

            var sheetSpec = new JObject
            {
                ["name"] = "Спецификация ГОСТ 21.110",
                ["format"] = (req.Value<string>("format") ?? "A3").Trim().ToUpperInvariant(),
                ["landscape"] = req.Value<bool?>("landscape") ?? true,
                ["first_form"] = 5, // GOST 21.110-2013: Sheet 1 uses Form 5 (40 mm), Sheets 2+ auto-use Form 6 (15 mm)
                ["code"] = (req.Value<string>("code") ?? "000-Р-СО").Trim(),
                ["project_name"] = (req.Value<string>("project_name") ?? "Спецификация оборудования, изделий и материалов").Trim(),
                ["drawing_title"] = (req.Value<string>("drawing_title") ?? "Спецификация оборудования, изделий и материалов (ГОСТ 21.110-2013)").Trim(),
                ["stage"] = (req.Value<string>("stage") ?? "Р").Trim(),
                ["organization"] = (req.Value<string>("organization") ?? "").Trim(),
                ["gip"] = (req.Value<string>("gip") ?? "").Trim(),
                ["include_viewport"] = false
            };

            // Emit ALL specification rows with automatic GOST section subheaders (zero silent truncation!)
            var rows = new JArray();
            string lastSection = "";
            foreach (var r in gostRows.OfType<JObject>())
            {
                string sec = (r.Value<string>("section") ?? "").Trim();
                if (!string.IsNullOrEmpty(sec) && !sec.Equals(lastSection, StringComparison.OrdinalIgnoreCase))
                {
                    rows.Add(new JArray("", sec.ToUpperInvariant(), "", "", "", "", "", "", ""));
                    lastSection = sec;
                }
                rows.Add(new JArray(
                    r.Value<string>("pos") ?? "",
                    r.Value<string>("name") ?? "",
                    r.Value<string>("type_mark") ?? "",
                    r.Value<string>("product_code") ?? "",
                    r.Value<string>("supplier") ?? "",
                    r.Value<string>("unit") ?? "",
                    r["quantity"]?.ToString() ?? "",
                    r.Value<string>("unit_mass_kg") ?? "",
                    r.Value<string>("note") ?? ""
                ));
            }

            // Exact GOST 21.110-2013 Form 1 column widths summing to 395 mm (A3 420-20-5 = 395 mm!)
            var tblSpec = new JObject
            {
                ["title"] = "Спецификация оборудования, изделий и материалов (ГОСТ 21.110-2013, Форма 1)",
                ["headers"] = new JArray("Поз.", "Наименование и техническая характеристика", "Тип, марка", "Код продукции", "Поставщик", "Ед. изм.", "Кол.", "Масса ед., кг", "Примечание"),
                ["col_widths"] = new JArray(20, 120, 60, 40, 45, 20, 22, 23, 45),
                ["rows"] = rows,
                ["layer"] = "СПДС_Таблицы"
            };
            var layouts = GostTableGenerator.BuildPaginatedGostSpecSheets(doc, tblSpec, sheetSpec, startSheet);

            var dir = Path.GetDirectoryName(Path.GetFullPath(outPath));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            DwgHelpers.SaveDocument(doc, outPath);
            return layouts.Count;
        }

        private static bool IsMetaLayer(string layer)
        {
            foreach (var kw in IgnoredMetaKeywords)
                if (layer.IndexOf(kw, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }

        private static bool IsMetaBlock(string name)
        {
            foreach (var kw in IgnoredBlockKeywords)
                if (name.IndexOf(kw, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }

        private static string FirstAttr(Dictionary<string, string> d, params string[] keys)
        {
            foreach (var k in keys)
                if (d.TryGetValue(k, out string v) && !string.IsNullOrWhiteSpace(v)) return v;
            return "";
        }

        private static string HumanizeBlockName(string b)
        {
            string u = (b ?? "").ToUpperInvariant();
            if (u.Contains("PANEL_PPKP") || u.Contains("PPKP")) return "Прибор приёмно-контрольный (ППКП)";
            if (u.Contains("PANEL")) return "Щит распределительный";
            if (u.Contains("LUMINAIRE_EM")) return "Светильник аварийного освещения";
            if (u.Contains("LUMINAIRE") || u.Contains("LAMP")) return "Светильник";
            if (u.Contains("SOCKET")) return "Розетка электрическая";
            if (u.Contains("SWITCH")) return "Выключатель освещения";
            if (u.Contains("DIFF_BREAKER")) return "Дифференциальный автоматический выключатель (АВДТ)";
            if (u.Contains("RCD")) return "Устройство защитного отключения (УЗО)";
            if (u.Contains("BREAKER")) return "Автоматический выключатель";
            if (u.Contains("DISCONNECTOR")) return "Выключатель нагрузки (рубильник)";
            if (u.Contains("CONTACTOR")) return "Контактор модульный / магнитный";
            if (u.Contains("SURGE_ARRESTER")) return "Устройство защиты от импульсных перенапряжений (УЗИП)";
            if (u.Contains("CURRENT_TRANSFORMER")) return "Трансформатор тока измерительный";
            if (u.Contains("TRANSFORMER")) return "Трансформатор силовой";
            if (u.Contains("DIFFUSER")) return "Воздухораспределитель (решётка / диффузор)";
            if (u.Contains("FUSE") && !u.Contains("DIFFUSER")) return "Предохранитель плавкий";
            if (u.Contains("RELAY")) return "Реле контроля / промежуточное";
            if (u.Contains("EOM_METER")) return "Счётчик электроэнергии";
            if (u.Contains("MOTOR")) return "Электродвигатель";
            if (u.Contains("DAMPER")) return "Клапан огнезадерживающий (ОЗК)";
            if (u.Contains("HEAT_EXCHANGER")) return "Теплообменник пластинчатый";
            if (u.Contains("RECUPERATOR")) return "Рекуператор теплоты";
            if (u.Contains("HEATER")) return "Воздухонагреватель (калорифер)";
            if (u.Contains("COOLER")) return "Воздухоохладитель";
            if (u.Contains("VALVE_3WAY")) return "Клапан регулирующий 3-ходовой";
            if (u.Contains("CHECK_VALVE")) return "Клапан обратный";
            if (u.Contains("VALVE")) return "Запорно-регулирующая арматура";
            if (u.Contains("PUMP")) return "Насосный агрегат";
            if (u.Contains("FILTER")) return "Фильтр сетчатый / воздушный";
            if (u.Contains("FAN")) return "Вентилятор";
            if (u.Contains("RADIATOR")) return "Отопительный прибор (радиатор)";
            if (u.Contains("EXPANSION_TANK")) return "Бак расширительный мембранный";
            if (u.Contains("MANOMETER")) return "Манометр технический";
            if (u.Contains("THERMOMETER")) return "Термометр технический";
            if (u.Contains("HYDRANT")) return "Пожарный кран (ПК)";
            if (u.Contains("VK_METER")) return "Водосчётчик крыльчатый / турбинный";
            if (u.Contains("MANHOLE")) return "Колодец смотровой / канализационный";
            if (u.Contains("SINK")) return "Умывальник санитарный";
            if (u.Contains("WC")) return "Унитаз";
            if (u.Contains("SMOKE")) return "Извещатель пожарный дымовой";
            if (u.Contains("HEAT_DETECTOR")) return "Извещатель пожарный тепловой";
            if (u.Contains("MANUAL_CALL")) return "Извещатель пожарный ручной (ИПР)";
            if (u.Contains("SOUNDER")) return "Оповещатель звуковой (СОУЭ)";
            if (u.Contains("EXIT_SIGN")) return "Табло световое «ВЫХОД»";
            if (u.Contains("CAMERA")) return "Видеокамера системы видеонаблюдения";
            if (u.Contains("READER")) return "Считыватель СКУД";
            if (u.Contains("RJ45")) return "Розетка информационная RJ-45 (СКС)";
            if (u.Contains("DOOR_DOUBLE")) return "Дверь двупольная";
            if (u.Contains("DOOR")) return "Дверь однопольная";
            if (u.Contains("WINDOW")) return "Оконный блок";
            return $"Изделие / блок ({b})";
        }

        private static void ClassifyLinearLayer(string layer, double resCable, double resPipe, out string category, out double reserve)
        {
            string u = layer.ToUpperInvariant();
            bool HasToken(params string[] tokens)
            {
                foreach (var t in tokens)
                {
                    if (System.Text.RegularExpressions.Regex.IsMatch(u, $@"(^|[^А-ЯЁA-Z0-9]){System.Text.RegularExpressions.Regex.Escape(t)}($|[^А-ЯЁA-Z0-9])"))
                        return true;
                }
                return false;
            }
            if (u.Contains("КАБЕЛ") || u.Contains("CABLE") || u.Contains("СВЕТ") || HasToken("ЭОМ", "ЭО", "ЭМ", "СС", "НЭС"))
            {
                category = "Кабельная линия / проводка";
                reserve = resCable;
            }
            else if (u.Contains("ВОЗДУХОВОД") || u.Contains("DUCT") || u.Contains("HVAC") || HasToken("ОВ", "ОВИК", "ОВК"))
            {
                category = "Воздуховод вентиляционный";
                reserve = resPipe;
            }
            else if (u.Contains("ТРУБ") || u.Contains("PIPE") || HasToken("ВК", "НВК", "ТС", "ХВС", "ГВС", "К1", "К2"))
            {
                category = "Трубопровод инженерной сети";
                reserve = resPipe;
            }
            else if (u.Contains("СТЕН") || u.Contains("ПЕРЕГОРОД") || u.Contains("WALL"))
            {
                category = "Стены / перегородки (погонная длина)";
                reserve = 1.03;
            }
            else
            {
                category = "Линейный элемент";
                reserve = 1.05;
            }
        }

        internal static double? ParseUnitToMeters(string units)
        {
            switch ((units ?? "").Trim().ToLowerInvariant())
            {
                case "": case "auto": case "drawing": return null;
                case "mm": case "millimeters": case "millimetres": case "мм": return 0.001;
                case "cm": case "centimeters": case "centimetres": case "см": return 0.01;
                case "m": case "meters": case "metres": case "м": return 1.0;
                case "in": case "inch": case "inches": return 0.0254;
                case "ft": case "feet": case "foot": return 0.3048;
                default: throw new ArgumentException($"Неизвестные единицы units: «{units}». Допустимо: mm, cm, m, in, ft.");
            }
        }

        /// <summary>Net area of a hatch in drawing units: arcs are exact, splines within 1e-6 of their size, islands are subtracted.</summary>
        internal static double ComputeHatchArea(Hatch h)
        {
            if (h?.Paths == null || h.Paths.Count == 0) return 0.0;
            var loopPolys = new List<(List<XY> pts, double area, Box2D box)>();
            foreach (var p in h.Paths)
            {
                if (p == null) continue;
                foreach (var ring in DwgRenderer.ExtractHatchPathRings(p, 0))
                {
                    var pts = ring.Points;
                    var box = Box2D.Empty;
                    foreach (var q in pts) box.Include(q);
                    double area = ring.Area;
                    if (area > 1e-6)
                        loopPolys.Add((pts, area, box));
                }
            }
            if (loopPolys.Count == 0) return 0.0;
            if (loopPolys.Count == 1) return loopPolys[0].area;

            // Even-odd nesting depth: outer loops (+area), holes/islands inside outer loops (-area), nested islands (+area)
            double total = 0.0;
            for (int i = 0; i < loopPolys.Count; i++)
            {
                int depth = 0;
                var testPt = loopPolys[i].pts[0];
                for (int j = 0; j < loopPolys.Count; j++)
                {
                    if (i == j || loopPolys[j].area <= loopPolys[i].area) continue;
                    var jb = loopPolys[j].box;
                    if (testPt.X >= jb.MinX && testPt.X <= jb.MaxX &&
                        testPt.Y >= jb.MinY && testPt.Y <= jb.MaxY &&
                        GeometryMath2D.PointInPolygon(testPt, loopPolys[j].pts))
                        depth++;
                }
                total += (depth % 2 == 0) ? loopPolys[i].area : -loopPolys[i].area;
            }
            return Math.Max(0.0, total);
        }
    }
}
