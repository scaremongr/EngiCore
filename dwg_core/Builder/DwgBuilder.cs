using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Builder.Scripting;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Declarative AI-first DWG/DXF drawing builder (op: "build_drawing").
    /// Converts high-level engineering intent JSON (GOST/SPDS grids, floor plans, schematics,
    /// longitudinal profiles, GOST tables, Paper Space sheets Forms 3-6, and arbitrary primitives)
    /// into deterministic, audited binary DWG / DXF drawings, with optional instant PNG + Vector PDF output.
    /// </summary>
    internal static class DwgBuilder
    {
        public static JObject BuildDrawing(JObject req)
        {
            var current = (JObject)req.DeepClone();
            double asked = GostStandards.ParseScaleDenominator(req["scale"], 0.0);
            double scale = StartScale(current, ref asked);
            if (scale > 0.0 && (req["scale"] == null || Math.Abs(scale - asked) > 1e-9)) current["scale"] = GostStandards.FormatScaleLabel(scale);
            current["_user_scale"] = asked > 0.0;

            // Texts, dimensions and marks are sized for the scale of the drawing. When a sheet needs another scale,
            // the drawing is made again for it, so the annotations keep their size on paper.
            var seen = new HashSet<double> { scale };
            string fitFormat = null;
            const int maxPasses = 8;
            for (int pass = 1; ; pass++)
            {
                var notes = new List<string>();
                var assumptions = new List<string>();
                var outerFit = BuildNotes.Fit;
                BuildNotes.Fit = scale > 0.0 && pass < maxPasses ? new BuildNotes.SheetFit() : null;
                try
                {
                    using (BuildNotes.Scope(notes, assumptions))
                    {
                        var result = BuildDrawing(current, notes);
                        var fit = BuildNotes.Fit;
                        if (result["_rebuild"] != null)
                        {
                            fitFormat = fitFormat ?? fit.Format;
                            if (fit.ChangeFormat)
                            {
                                foreach (var sheet in SheetsOf(current)) if (sheet["paper_format"] == null) sheet["format"] = sheet["format"] ?? fit.Format;
                                continue;
                            }
                            // Two scales asking for each other: the coarser one holds the whole drawing.
                            if (!seen.Add(fit.Scale)) { fit.Scale = Math.Max(fit.Scale, scale); pass = maxPasses - 1; }
                            scale = fit.Scale;
                            current["scale"] = GostStandards.FormatScaleLabel(scale);
                            foreach (var key in ScaledGenerators) (current[key] as JObject)?.Remove("scale");
                            continue;
                        }
                        string made = GostStandards.FormatScaleLabel(scale);
                        if (asked > 0.0 && scale > 0.0 && Math.Abs(scale - asked) > 1e-6)
                            BuildNotes.Warn($"В масштабе {GostStandards.FormatScaleLabel(asked)} чертёж не помещается на листе и выполнен в масштабе {made}. Размеры и обозначения сделаны для {made}; тексты с высотой, заданной в запросе, не пересчитаны." +
                                            (fitFormat != null ? $" Для {GostStandards.FormatScaleLabel(asked)} подойдёт формат {fitFormat}." : ""));
                        else if (asked <= 0.0 && scale > 0.0 && !IsPaperSized(current) && (result.Value<int?>("model_entities_count") ?? 1) > 0)
                            BuildNotes.Assume($"Масштаб чертежа {made} подобран по листу, в запросе не задан");
                        if (assumptions.Count > 0) result["assumptions"] = new JArray(assumptions);
                        if (notes.Count > 0) result["builder_warnings"] = new JArray(notes);
                        return result;
                    }
                }
                finally { BuildNotes.Fit = outerFit; }
            }
        }

        private static readonly string[] ScaledGenerators =
        {
            "plan_elements", "plan", "axonometric", "detail_assembly", "reinforcement", "equipment_view", "cabinet_view",
            "road_corridor", "road", "steel_truss", "truss"
        };

        /// <summary>Schemes and profiles are drawn in mm of paper: another scale would only shrink their texts.</summary>
        private static bool IsPaperSized(JObject req) =>
            (req["schematic"] is JObject || req["profile"] is JObject) && !ScaledGenerators.Any(k => req[k] is JObject);

        private static List<JObject> SheetsOf(JObject req)
        {
            var sheets = new List<JObject>();
            if ((req["gost_sheet"] ?? req["sheet"]) is JObject one) sheets.Add(one);
            if (req["sheets"] is JArray many) sheets.AddRange(many.OfType<JObject>());
            return sheets;
        }

        /// <summary>The scale of the first pass, 0 when there is no sheet to fit.</summary>
        private static double StartScale(JObject req, ref double asked)
        {
            var sheets = SheetsOf(req);
            if (sheets.Count == 0 && !(req.Value<bool?>("auto_sheet") ?? false)) return 0.0;
            bool hasScale = !string.IsNullOrWhiteSpace(req["scale"]?.ToString());
            if (hasScale && asked <= 0.0) return 0.0; // unreadable, reported by the build
            if (IsPaperSized(req))
            {
                if (!(req["profile"] is JObject profile)) return asked > 0.0 ? asked : 1.0;
                if (asked > 0.0 && profile["h_scale"] == null) profile["h_scale"] = GostStandards.FormatScaleLabel(asked);
                asked = 0.0;
                return 1.0;
            }
            if (hasScale) return asked;

            // A scale named only on the sheet or in the generator is the scale of the drawing.
            var named = new HashSet<double>();
            foreach (var o in sheets.Concat(sheets.SelectMany(s => (s["viewports"] as JArray)?.OfType<JObject>() ?? Enumerable.Empty<JObject>()))
                                    .Concat(ScaledGenerators.Select(k => req[k]).OfType<JObject>()))
            {
                double d = GostStandards.ParseScaleDenominator(o["scale"], 0.0);
                if (d > 0.0) named.Add(d);
            }
            if (named.Count == 1) return asked = named.First();
            if (req["steel_truss"] is JObject || req["truss"] is JObject) return 50.0;
            if (req["road_corridor"] is JObject || req["road"] is JObject) return 500.0;
            if (req["detail_assembly"] is JObject || req["reinforcement"] is JObject || req["equipment_view"] is JObject || req["cabinet_view"] is JObject) return 20.0;
            return 100.0;
        }

        private static JObject BuildDrawing(JObject req, List<string> builderWarnings)
        {
            var activeProfile = DrawingStandardProfile.ResolveFromToken(req["standard_profile"], strictString: true);

            string outPath = (req.Value<string>("output_path") ?? "").Trim();
            if (string.IsNullOrEmpty(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"ai_built_{Guid.NewGuid():N}.dwg");

            string templatePath = (req.Value<string>("template_path") ?? req.Value<string>("base_file_path") ?? "").Trim();
            var boundaryGuard = FileBoundaryGuard.FromRequest(req);
            if (!string.IsNullOrEmpty(templatePath) && !boundaryGuard.IsReadAllowed(templatePath, "", out string tplBoundaryErr))
                throw new UnauthorizedAccessException(tplBoundaryErr);
            double modelScale = GostStandards.ParseScaleDenominator(req["scale"], 0.0);
            if (modelScale <= 0.0)
            {
                if (!string.IsNullOrWhiteSpace(req["scale"]?.ToString()))
                    throw new ArgumentException($"Масштаб «{req["scale"]}» не распознан. Примеры: 1:100, 2:1.");
                modelScale = 100.0;
            }
            bool autoResolveOverlaps = req.Value<bool?>("auto_resolve_overlaps") ?? true;

            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            bool replaceIrLayersOnly = req.Value<bool?>("replace_ir_layers_only") ?? false;
            int removedIrEntities = 0;
            int preservedUserEntities = 0;
            var preservedUserLayers = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var warnings = new List<string>();
            bool loadedFromTemplate = false;
            CadDocument doc;
            if (!string.IsNullOrEmpty(templatePath) && File.Exists(templatePath))
            {
                // Guard against silently overwriting the corporate template in place
                if (string.Equals(Path.GetFullPath(outPath), Path.GetFullPath(templatePath), StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("output_path не может совпадать с template_path (защита шаблона от перезаписи).");

                doc = DwgHelpers.LoadDocument(templatePath, warnings, forMutation: true);
                var tplProxies = DwgHelpers.DetectProxies(doc);
                if (tplProxies.HasProxies && !allowProxySave)
                {
                    return new JObject
                    {
                        ["created"] = false,
                        ["needs_autocad_backend"] = true,
                        ["has_proxies"] = true,
                        ["proxy_entity_count"] = tplProxies.ProxyEntityCount,
                        ["unknown_entity_count"] = tplProxies.UnknownEntityCount,
                        ["complex_table_count"] = tplProxies.ComplexTableCount,
                        ["proxy_classes"] = new JArray(tplProxies.ProxyClasses),
                        ["reason"] = $"В шаблоне «{Path.GetFileName(templatePath)}» обнаружены прокси-объекты/классы СПДС/Civil3D ({tplProxies.ProxyEntityCount + tplProxies.UnknownEntityCount + tplProxies.CustomProxyClassCount} шт.), которые ACadSharp не сохраняет при записи. Используйте чистый шаблон, AutoCAD Core Console или явно укажите allow_proxy_save=true."
                    };
                }
                loadedFromTemplate = true;
                if (replaceIrLayersOnly)
                {
                    foreach (var oldEnt in doc.ModelSpace.Entities.ToList())
                    {
                        string oldLyr = (oldEnt.Layer?.Name ?? "0").Trim();
                        if (oldLyr.StartsWith("IR_", StringComparison.OrdinalIgnoreCase))
                        {
                            doc.ModelSpace.Entities.Remove(oldEnt);
                            removedIrEntities++;
                        }
                        else
                        {
                            preservedUserEntities++;
                            if (!string.IsNullOrEmpty(oldLyr))
                                preservedUserLayers.Add(oldLyr);
                        }
                    }
                    foreach (var psLay in DwgHelpers.GetLayouts(doc))
                    {
                        if (!psLay.IsPaperSpace || psLay.Block?.Entities == null) continue;
                        foreach (var pe in psLay.Block.Entities)
                        {
                            if (pe is Viewport vp && vp.RepresentsPaper) continue;
                            if (pe is Viewport || pe is TableEntity) continue;
                            if (pe is Insert peIns)
                            {
                                string bn = peIns.Block?.Name ?? "";
                                if (DrawingStandardProfile.IsTitleBlockName(bn))
                                    continue;
                            }
                            string pLyr = (pe.Layer?.Name ?? "0").Trim();
                            if (!pLyr.StartsWith("IR_", StringComparison.OrdinalIgnoreCase) &&
                                !DrawingStandardProfile.IsStampOrFrameLayer(pLyr) &&
                                !pLyr.StartsWith("СПДС_", StringComparison.OrdinalIgnoreCase) &&
                                !pLyr.StartsWith("SPDS_", StringComparison.OrdinalIgnoreCase) &&
                                !pLyr.StartsWith("ГОСТ_", StringComparison.OrdinalIgnoreCase) &&
                                !pLyr.StartsWith("GOST_", StringComparison.OrdinalIgnoreCase) &&
                                !pLyr.Equals("Видовые_Экраны", StringComparison.OrdinalIgnoreCase) &&
                                !pLyr.Equals("VIEWPORT", StringComparison.OrdinalIgnoreCase))
                            {
                                preservedUserEntities++;
                                if (!string.IsNullOrEmpty(pLyr))
                                    preservedUserLayers.Add(pLyr);
                            }
                        }
                    }
                }
            }
            else
            {
                doc = new CadDocument(ACadVersion.AC1032);
            }

            string rawUnits = (req.Value<string>("units") ?? "").Trim();
            var units = string.IsNullOrEmpty(rawUnits) &&
                        activeProfile.UnitSystem.StartsWith("imperial", StringComparison.OrdinalIgnoreCase)
                ? ACadSharp.Types.Units.UnitsType.Inches
                : ParseInsUnits(rawUnits);
            // Objects of an existing drawing are not converted, so its units and line type scale stay.
            var oldUnits = doc.Header.InsUnits;
            if (!loadedFromTemplate || oldUnits == ACadSharp.Types.Units.UnitsType.Unitless)
                doc.Header.InsUnits = units;
            else if (!string.IsNullOrEmpty(rawUnits) && units != oldUnits)
                builderWarnings.Add($"Единицы исходного чертежа {oldUnits} оставлены, units={rawUnits} не применены: координаты считаются в {oldUnits}.");
            if (!loadedFromTemplate || req["lt_scale"] != null)
                doc.Header.LineTypeScale = req.Value<double?>("lt_scale") ?? 1.0;
            // Strokes are given in model units for the scale of the drawing. With PSLTSCALE 1 a sheet would multiply them
            // by the scale once more: an axis with a stroke of 1.4 m on paper is a solid line.
            if (!loadedFromTemplate)
                doc.Header.PaperSpaceLineTypeScaling = ACadSharp.Header.SpaceLineTypeScaling.Viewport;
            if (!string.IsNullOrEmpty(templatePath) && !loadedFromTemplate)
                builderWarnings.Add($"Исходный чертёж «{Path.GetFileName(templatePath)}» не найден, построен новый файл.");

            // Objects that were in the file before: layout and line type corrections must not touch them.
            var foreign = new HashSet<Entity>();
            if (loadedFromTemplate)
                foreach (var br in doc.BlockRecords)
                    foreach (var e in br.Entities) foreign.Add(e);

            if (doc.Header.InsUnits != ACadSharp.Types.Units.UnitsType.Millimeters && doc.Header.InsUnits != ACadSharp.Types.Units.UnitsType.Unitless)
            {
                var inMm = new[] { "layout_scene", "layout_scenes", "spds_grid", "grid", "plan_elements", "plan", "axonometric", "detail_assembly",
                    "reinforcement", "equipment_view", "cabinet_view", "road_corridor", "road", "steel_truss", "truss" }.Where(k => req[k] is JContainer).ToList();
                if (inMm.Count > 0)
                    builderWarnings.Add($"{string.Join(", ", inMm)}: генератор строит в миллиметрах, а единицы чертежа {doc.Header.InsUnits}. Размеры на чертеже будут неверны, задайте units=mm.");
            }

            GostStandards.EnsureStandardSpdsLayers(doc);
            GostStandards.EnsureGostTextStyle(doc);
            GostStandards.EnsureDimStyleForProfile(doc, activeProfile, modelScale);

            var explicitUserLayers = new HashSet<string>(preservedUserLayers, StringComparer.OrdinalIgnoreCase);
            // 1. Custom layers
            if (req["layers"] is JArray layersArr)
            {
                foreach (var lt in layersArr.OfType<JObject>())
                {
                    string name = lt.Value<string>("name");
                    if (string.IsNullOrWhiteSpace(name)) continue;
                    explicitUserLayers.Add(name.Trim());
                    int parsedCol = 7;
                    var colTok = lt["color"] ?? lt["color_index"];
                    if (colTok != null && (colTok.Type == JTokenType.Integer || int.TryParse(colTok.ToString(), out _)))
                        int.TryParse(colTok.ToString(), out parsedCol);
                    short col = (short)Math.Max(1, Math.Min(255, parsedCol));
                    double lw = lt.Value<double?>("lineweight_mm") ?? 0.25;
                    string ltype = lt.Value<string>("linetype") ?? "Continuous";
                    bool plot = lt.Value<bool?>("plottable") ?? true;
                    var layer = GostStandards.EnsureLayer(doc, name, col, lw, ltype, plot);
                    if (lt["color"] != null)
                        layer.Color = GostStandards.SanitizeLayerColor(PrimitiveBuilder.ParseNamedColor(lt["color"].ToString()), col);
                    layer.LineWeight = GostStandards.MillimetersToLineWeight(lw);
                    layer.LineType = GostStandards.ResolveLineType(doc, ltype);
                    layer.PlotFlag = plot;
                }
            }

            // 2. Corporate DWG/DWT block library import + custom block definitions
            int importedLibBlocks = 0;
            string libPath = (req.Value<string>("library_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(libPath))
            {
                if (!boundaryGuard.IsReadAllowed(libPath, "", out string libErr))
                    throw new UnauthorizedAccessException(libErr);
                if (File.Exists(libPath))
                    importedLibBlocks += BlockLibraryImporter.ImportBlocksFromLibrary(doc, libPath);
            }
            if (req["library_paths"] is JArray libPaths)
            {
                foreach (var lp in libPaths)
                {
                    string p = lp?.ToString()?.Trim();
                    if (!string.IsNullOrEmpty(p))
                    {
                        if (!boundaryGuard.IsReadAllowed(p, "", out string libsErr))
                            throw new UnauthorizedAccessException(libsErr);
                        if (File.Exists(p))
                            importedLibBlocks += BlockLibraryImporter.ImportBlocksFromLibrary(doc, p);
                    }
                }
            }

            if (req["blocks"] is JArray blocksArr)
            {
                foreach (var bd in blocksArr.OfType<JObject>())
                    PrimitiveBuilder.BuildCustomBlockDefinition(doc, bd, modelScale, builderWarnings);
            }

            int createdModelEntities = 0;
            var roomsSummary = new JArray();
            var xAxesMap = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
            var yAxesMap = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
            var attachedXrefMap = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var anchorResolver = new CoordinateAnchorResolver();
            if (req["datums"] != null)
                anchorResolver.RegisterFromDatumsSpec(req["datums"]);
            anchorResolver.IndexDocument(doc, doc.ModelSpace);
            CadScriptResult scriptRes = null;
            int overlapsResolved = 0;
            var unresolvedOverlapsJson = new JArray();
            var createdSheets = new JArray();
            JObject schematicGraphSummary = null;
            using (CoordinateAnchorResolver.PushScope(anchorResolver))
            {

            // 2b. External references (geodetic topobases / AR/KR XRef underlays)
            if (req["xrefs"] is JArray xrefsArr)
            {
                foreach (var xrSpec in xrefsArr.OfType<JObject>())
                {
                    var targetBlk = ResolveTargetBlock(doc, xrSpec.Value<string>("layout"));
                    var xrIns = XrefManager.AttachXref(doc, targetBlk, xrSpec, outPath, attachedXrefMap, boundaryGuard);
                    if (xrIns != null) createdModelEntities++;
                }
            }

            var deferredPaperTables = new List<JObject>();
            var deferredPaperEntities = new List<JObject>();
            var autoEquipSpecRows = new JArray();

            string defFirstSheet = $"{activeProfile.DefaultSheetNamePrefix ?? "Лист"} 1";
            string firstSheetName = (req["gost_sheet"] as JObject)?.Value<string>("name")
                                    ?? (req["sheet"] as JObject)?.Value<string>("name")
                                    ?? (req["sheets"] as JArray)?.OfType<JObject>().FirstOrDefault()?.Value<string>("name")
                                    ?? ((req["gost_sheet"] != null || req["sheet"] != null || req["sheets"] != null || (req.Value<bool?>("auto_sheet") ?? false)) ? defFirstSheet : "");

            // A table without a place in the model belongs to the sheet: over the plan it hides the drawing.
            bool ToFirstSheet(JObject t)
            {
                if (string.IsNullOrEmpty(firstSheetName) || !string.IsNullOrWhiteSpace(t.Value<string>("layout"))) return false;
                if (string.IsNullOrWhiteSpace(t.Value<string>("dock")) && (t["pos"] ?? t["origin"] ?? t["insert_point"]) != null) return false;
                var onSheet = (JObject)t.DeepClone();
                onSheet["layout"] = firstSheetName;
                deferredPaperTables.Add(onSheet);
                return true;
            }

            // 3. Top-level high-level GOST/SPDS & Universal Layer 1 generators in ModelSpace
            if (req["layout_scene"] is JObject layoutSceneObj)
            {
                createdModelEntities += UniversalLayout2dRenderer.Generate(
                    doc, doc.ModelSpace, layoutSceneObj, modelScale,
                    !string.IsNullOrEmpty(firstSheetName) ? deferredPaperTables : null,
                    firstSheetName, activeProfile).Count;
            }
            if (req["layout_scenes"] is JArray layoutScenesArr)
            {
                foreach (var lsObj in layoutScenesArr.OfType<JObject>())
                {
                    string lsSheet = (lsObj.Value<string>("sheet_name") ?? firstSheetName).Trim();
                    // Several views of one sheet: their tables belong to it, not to the model.
                    bool ownSheet = firstSheetName.Length == 0 || SheetsOf(req).Any(s => lsSheet.Equals((s.Value<string>("name") ?? "").Trim(), StringComparison.OrdinalIgnoreCase));
                    if (!ownSheet) lsSheet = firstSheetName;
                    int tablesBefore = deferredPaperTables.Count;
                    createdModelEntities += UniversalLayout2dRenderer.Generate(
                        doc, doc.ModelSpace, lsObj, modelScale,
                        !string.IsNullOrEmpty(lsSheet) ? deferredPaperTables : null,
                        lsSheet, activeProfile).Count;
                    if (!ownSheet) foreach (var t in deferredPaperTables.Skip(tablesBefore)) t["layout"] = firstSheetName;
                }
            }

            if (req["spds_grid"] is JObject gridObj || (req["grid"] is JObject g2 && (gridObj = g2) != null))
            {
                createdModelEntities += SpdsGridGenerator.Generate(doc, doc.ModelSpace, gridObj, modelScale, xAxesMap, yAxesMap).Count;
                anchorResolver.RegisterAxes(xAxesMap, yAxesMap);
            }

            if (req["plan_elements"] is JObject planObj || (req["plan"] is JObject p2 && (planObj = p2) != null))
            {
                var planPaperExpl = new List<JObject>();
                createdModelEntities += PlanElementsGenerator.Generate(
                    doc, doc.ModelSpace, planObj, modelScale, roomsSummary,
                    !string.IsNullOrEmpty(firstSheetName) ? planPaperExpl : null).Count;
                foreach (var exTbl in planPaperExpl)
                {
                    exTbl["layout"] = firstSheetName;
                    deferredPaperTables.Add(exTbl);
                }
            }

            if (req["schematic"] is JObject schemObj)
            {
                var schemPaperTables = new List<JObject>();
                createdModelEntities += SchematicGenerator.Generate(
                    doc, doc.ModelSpace, schemObj, req["scale"] != null ? modelScale : 1.0,
                    !string.IsNullOrEmpty(firstSheetName) ? schemPaperTables : null, builderWarnings).Count;
                foreach (var st in schemPaperTables)
                {
                    st["layout"] = firstSheetName;
                    deferredPaperTables.Add(st);
                }
            }

            if (req["schematic_graph"] is JObject schemGraphObj)
            {
                var sgPaperTables = new List<JObject>();
                createdModelEntities += PortSchematicEngine.Generate(
                    doc, doc.ModelSpace, schemGraphObj, activeProfile,
                    req["scale"] != null ? modelScale : 1.0,
                    !string.IsNullOrEmpty(firstSheetName) ? sgPaperTables : null,
                    boundaryGuard).Count;
                schematicGraphSummary = schemGraphObj["_last_summary"] as JObject;
                schemGraphObj.Remove("_last_summary");
                foreach (var st in sgPaperTables)
                {
                    st["layout"] = firstSheetName;
                    deferredPaperTables.Add(st);
                }
            }

            if (req["profile"] is JObject profObj)
            {
                createdModelEntities += ProfileGenerator.Generate(doc, doc.ModelSpace, profObj).Count;
            }

            if (req["axonometric"] is JObject axoObj)
            {
                var axoPaperTables = new List<JObject>();
                createdModelEntities += AxonometricGenerator.Generate(
                    doc, doc.ModelSpace, axoObj, modelScale,
                    !string.IsNullOrEmpty(firstSheetName) ? axoPaperTables : null).Count;
                foreach (var at in axoPaperTables)
                {
                    at["layout"] = firstSheetName;
                    deferredPaperTables.Add(at);
                }
            }

            if (req["detail_assembly"] is JObject detObj)
            {
                double detScale = req["scale"] != null ? modelScale : 20.0;
                createdModelEntities += DetailAndStructuralGenerator.GenerateDetailAssembly(doc, doc.ModelSpace, detObj, detScale).Count;
            }

            if (req["reinforcement"] is JObject rebObj)
            {
                var rebPaperTables = new List<JObject>();
                var rebEffective = (JObject)rebObj.DeepClone();
                // The element may be named at the top level. The building of the title block is not its name.
                if (new[] { "name", "mark", "element_name" }.All(k => string.IsNullOrWhiteSpace(rebEffective.Value<string>(k))))
                {
                    string topName = (req.Value<string>("name_top") ?? "").Trim();
                    if (topName.Length > 0 && topName.Length <= 32) rebEffective["name"] = topName;
                }
                double rebScale = req["scale"] != null ? modelScale : 20.0;
                createdModelEntities += DetailAndStructuralGenerator.GenerateReinforcement(
                    doc, doc.ModelSpace, rebEffective, rebScale,
                    !string.IsNullOrEmpty(firstSheetName) ? rebPaperTables : null).Count;
                foreach (var rt in rebPaperTables)
                {
                    rt["layout"] = firstSheetName;
                    deferredPaperTables.Add(rt);
                }
            }

            if (req["equipment_view"] is JObject equipObj || (req["cabinet_view"] is JObject cabObj && (equipObj = cabObj) != null))
            {
                double eqScale = req["scale"] != null ? modelScale : 20.0;
                createdModelEntities += EquipmentViewGenerator.Generate(doc, doc.ModelSpace, equipObj, eqScale, autoEquipSpecRows).Count;
                if (autoEquipSpecRows.Count > 0 && (equipObj.Value<bool?>("build_spec_table") ?? true) &&
                    req["tables"] == null && req["gost_table"] == null)
                {
                    string targetSheet = firstSheetName;
                    var autoTbl = new JObject
                    {
                        ["title"] = string.IsNullOrWhiteSpace(equipObj.Value<string>("name")) ? "Спецификация" : $"Спецификация ({equipObj.Value<string>("name").Trim()})",
                        ["dock"] = "top_right",
                        ["headers"] = new JArray("Поз.", "Наименование", "Тип, марка", "Кол."),
                        ["col_widths"] = new JArray(12, 72, 42, 14),
                        ["rows"] = autoEquipSpecRows
                    };
                    if (!string.IsNullOrEmpty(targetSheet))
                    {
                        autoTbl["layout"] = targetSheet;
                        deferredPaperTables.Add(autoTbl);
                    }
                }
            }

            if (req["road_corridor"] is JObject roadObj || (req["road"] is JObject r2 && (roadObj = r2) != null))
            {
                var roadTables = new List<JObject>();
                double roadScale = req["scale"] != null ? modelScale : 500.0;
                createdModelEntities += RoadAndTrussGenerator.GenerateRoadCorridor(
                    doc, doc.ModelSpace, roadObj, roadScale,
                    !string.IsNullOrEmpty(firstSheetName) ? roadTables : null).Count;
                foreach (var rt in roadTables)
                {
                    rt["layout"] = firstSheetName;
                    deferredPaperTables.Add(rt);
                }
            }

            if (req["steel_truss"] is JObject trussObj || (req["truss"] is JObject t2 && (trussObj = t2) != null))
            {
                var trussTables = new List<JObject>();
                double trussScale = req["scale"] != null ? modelScale : 50.0;
                createdModelEntities += RoadAndTrussGenerator.GenerateSteelTruss(
                    doc, doc.ModelSpace, trussObj, trussScale,
                    !string.IsNullOrEmpty(firstSheetName) ? trussTables : null).Count;
                foreach (var tt in trussTables)
                {
                    tt["layout"] = firstSheetName;
                    deferredPaperTables.Add(tt);
                }
            }

            // 3b. Sandboxed Procedural CAD Script Engine (cad_script / script)
            scriptRes = null;
            JToken scriptTok = req["cad_script"] ?? req["script"];
            if (scriptTok != null && scriptTok.Type != JTokenType.Null)
            {
                string code = null;
                JObject scriptParams = null;
                string scriptLayout = null;
                if (scriptTok.Type == JTokenType.String)
                {
                    code = scriptTok.Value<string>();
                }
                else if (scriptTok is JObject so)
                {
                    code = so.Value<string>("code") ?? so.Value<string>("source") ?? so.Value<string>("script");
                    scriptParams = so["params"] as JObject;
                    scriptLayout = so.Value<string>("layout");
                }
                if (!string.IsNullOrWhiteSpace(code))
                {
                    var targetBlk = ResolveTargetBlock(doc, scriptLayout);
                    scriptRes = CadScriptEngine.Execute(
                        doc, targetBlk, code, modelScale, scriptParams,
                        !string.IsNullOrEmpty(firstSheetName) ? deferredPaperTables : null,
                        firstSheetName, builderWarnings);
                    if (!scriptRes.Success)
                    {
                        var errObj = new JObject
                        {
                            ["engine"] = "AiDwgCore Parametric Builder v3 (ACadSharp)",
                            ["created"] = false,
                            ["script_error"] = scriptRes.Error,
                            ["script_error_line"] = scriptRes.ErrorLine,
                            ["hint"] = "Исправьте указанную ошибку в cad_script и повторите вызов build_dwg_drawing."
                        };
                        if (scriptRes.Logs.Count > 0)
                            errObj["script_log"] = new JArray(scriptRes.Logs);
                        return errObj;
                    }
                    createdModelEntities += scriptRes.EntitiesCreated;
                }
            }

            var paginatedSpecTables = new List<JObject>();
            if (req["tables"] is JArray tblsArr)
            {
                foreach (var tSpec in tblsArr.OfType<JObject>())
                {
                    if (tSpec.Value<bool?>("paginate") ?? false)
                    {
                        paginatedSpecTables.Add(tSpec);
                        continue;
                    }
                    string layHint = (tSpec.Value<string>("layout") ?? "").Trim();
                    if (!string.IsNullOrEmpty(layHint) && !layHint.Equals("Model", StringComparison.OrdinalIgnoreCase))
                    {
                        deferredPaperTables.Add(tSpec);
                        continue;
                    }
                    if (ToFirstSheet(tSpec)) continue;
                    var tbl = GostTableGenerator.BuildTable(doc, tSpec, modelScale);
                    if (tbl != null)
                    {
                        doc.ModelSpace.Entities.Add(tbl);
                        createdModelEntities++;
                    }
                }
            }
            else if (req["gost_table"] is JObject singleTbl)
            {
                if (singleTbl.Value<bool?>("paginate") ?? false)
                {
                    paginatedSpecTables.Add(singleTbl);
                }
                else
                {
                    string layHint = (singleTbl.Value<string>("layout") ?? "").Trim();
                    if (!string.IsNullOrEmpty(layHint) && !layHint.Equals("Model", StringComparison.OrdinalIgnoreCase))
                    {
                        deferredPaperTables.Add(singleTbl);
                    }
                    else if (!ToFirstSheet(singleTbl))
                    {
                        var tbl = GostTableGenerator.BuildTable(doc, singleTbl, modelScale);
                        if (tbl != null)
                        {
                            doc.ModelSpace.Entities.Add(tbl);
                            createdModelEntities++;
                        }
                    }
                }
            }

            // 4. Ordered macros array (allows multiple grids, schematics, profiles, or plans in one drawing!)
            if (req["macros"] is JArray macrosArr)
            {
                foreach (var mSpec in macrosArr.OfType<JObject>())
                {
                    string mType = (mSpec.Value<string>("macro") ?? mSpec.Value<string>("type") ?? "").Trim().ToLowerInvariant();
                    var targetBlk = ResolveTargetBlock(doc, mSpec.Value<string>("layout"));
                    createdModelEntities += ExecuteMacro(doc, targetBlk, mType, mSpec, modelScale, roomsSummary, builderWarnings);
                }
            }

            // 5. Low-level & compound primitives array
            if (req["entities"] is JArray entsArr)
            {
                int eIdx = 0;
                foreach (var eSpec in entsArr.OfType<JObject>())
                {
                    string layHint = (eSpec.Value<string>("layout") ?? "").Trim();
                    string eType = (eSpec.Value<string>("type") ?? "").Trim().ToLowerInvariant();
                    if (!string.IsNullOrEmpty(layHint) && !layHint.Equals("Model", StringComparison.OrdinalIgnoreCase))
                    {
                        // Route Paper Space tables placed via entities[] into deferredPaperTables
                        // so GostSheetGenerator reserves their zone and NEVER overlaps them with Viewports!
                        if (eType == "table" || eType == "gost_table")
                            deferredPaperTables.Add(eSpec);
                        else
                            deferredPaperEntities.Add(eSpec);
                        eIdx++;
                        continue;
                    }
                    if ((eType == "table" || eType == "gost_table") && !string.IsNullOrWhiteSpace(eSpec.Value<string>("dock")) && ToFirstSheet(eSpec)) { eIdx++; continue; }
                    int beforeW = builderWarnings.Count;
                    createdModelEntities += PrimitiveBuilder.BuildAndAddPrimitive(doc, doc.ModelSpace, eSpec, modelScale, builderWarnings, activeProfile).Count;
                    for (int wi = beforeW; wi < builderWarnings.Count; wi++)
                        builderWarnings[wi] = $"entities[{eIdx}]: " + builderWarnings[wi];
                    eIdx++;
                }
            }

            // 6. Optional SPDS Auto-Dimensioning & Annotation anti-collision in ModelSpace
            if (req.Value<bool?>("auto_dimension") ?? false)
            {
                var adReq = new JObject
                {
                    ["add_dimensions"] = true,
                    ["auto_sheet"] = false,
                    ["scale"] = GostStandards.FormatScaleLabel(modelScale),
                    ["both_sides"] = req.Value<bool?>("auto_dimension_both_sides") ?? false
                };
                AutoDimensionEngine.ApplyToDocument(doc, adReq);
            }

            overlapsResolved = 0;
            if (autoResolveOverlaps)
            {
                var modelOvRep = AnnotationLayoutSolver.ResolveOverlapsDetailed(doc.ModelSpace, foreign);
                overlapsResolved += modelOvRep.MovedCount;
                foreach (var u in modelOvRep.ToUnresolvedJson())
                {
                    u["layout"] = "Model";
                    unresolvedOverlapsJson.Add(u);
                }
            }

            // 7. Paper Space GOST Sheets (general_data / paginated GOST 21.110 spec / gost_sheet / sheets / auto_sheet)
            createdSheets = new JArray();

            if (req["general_data"] is JObject gdObj)
            {
                var gdLay = GostSheetGenerator.GenerateGeneralDataSheet(doc, gdObj, createdSheets.Count + 1);
                if (gdLay != null) createdSheets.Add(gdLay.Name);
            }

            if (paginatedSpecTables.Count > 0)
            {
                var baseSheetSpec = (req["gost_sheet"] as JObject) ?? (req["sheet"] as JObject) ?? new JObject();
                foreach (var pt in paginatedSpecTables)
                {
                    var pLays = GostTableGenerator.BuildPaginatedGostSpecSheets(doc, pt, baseSheetSpec, createdSheets.Count + 1);
                    foreach (var pl in pLays) createdSheets.Add(pl.Name);
                }
            }

            var placedDeferredTables = new HashSet<JObject>();
            var sheetSpecs = new List<JObject>();
            if (paginatedSpecTables.Count == 0)
            {
                if (req["gost_sheet"] is JObject singleSheet)
                    sheetSpecs.Add(singleSheet);
                if (req["sheet"] is JObject altSheet && req["gost_sheet"] == null)
                    sheetSpecs.Add(altSheet);
            }
            if (req["sheets"] is JArray sheetsArr)
                sheetSpecs.AddRange(sheetsArr.OfType<JObject>());

            if (sheetSpecs.Count == 0 && (req.Value<bool?>("auto_sheet") ?? false))
            {
                var asReq = (JObject)req.DeepClone();
                asReq["add_dimensions"] = false;
                asReq["auto_sheet"] = true;
                bool userScale = req.Value<bool?>("_user_scale") ?? false;
                if (!userScale && !IsPaperSized(req)) asReq.Remove("scale");
                // Tables of the generators go on the sheet with the drawing, beside the title block and the view.
                var autoSheet = asReq["gost_sheet"] as JObject ?? asReq["sheet"] as JObject ?? new JObject();
                autoSheet["name"] = autoSheet["name"] ?? firstSheetName;
                foreach (var dt in deferredPaperTables.Where(t => (t.Value<string>("layout") ?? "") == firstSheetName))
                {
                    if (!(autoSheet["tables"] is JArray)) autoSheet["tables"] = new JArray();
                    ((JArray)autoSheet["tables"]).Add(dt.DeepClone());
                    placedDeferredTables.Add(dt);
                }
                if (asReq["gost_sheet"] == null && asReq["sheet"] == null) asReq["gost_sheet"] = autoSheet;
                var asRes = AutoDimensionEngine.ApplyToDocument(doc, asReq);
                string sn = asRes.Value<string>("sheet_name");
                if (!string.IsNullOrEmpty(sn)) createdSheets.Add(sn);
                if (!userScale && !IsPaperSized(req) && BuildNotes.Fit != null)
                    BuildNotes.Fit.Scale = asRes.Value<double?>("scale_denominator") ?? 0.0;
            }

            var generatedSheetLayouts = new List<ACadSharp.Objects.Layout>();
            if (createdSheets.Count > 0)
            {
                foreach (var cs in createdSheets)
                {
                    var exLay = doc.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.Name.Equals(cs.ToString(), StringComparison.OrdinalIgnoreCase));
                    if (exLay != null) generatedSheetLayouts.Add(exLay);
                }
            }
            for (int i = 0; i < sheetSpecs.Count; i++)
            {
                int seqNum = createdSheets.Count + 1;
                string sName = (sheetSpecs[i].Value<string>("name") ?? sheetSpecs[i].Value<string>("layout") ?? $"{activeProfile.DefaultSheetNamePrefix ?? "Лист"} {seqNum}").Trim();
                var matchingTables = deferredPaperTables
                    .Where(t => (t.Value<string>("layout") ?? "").Trim().Equals(sName, StringComparison.OrdinalIgnoreCase))
                    .ToList();
                foreach (var mt in matchingTables) placedDeferredTables.Add(mt);

                var sheetSpecEff = (JObject)sheetSpecs[i].DeepClone();
                if (sheetSpecEff["standard_profile"] == null && req["standard_profile"] != null)
                    sheetSpecEff["standard_profile"] = req["standard_profile"].DeepClone();
                void PropSheetField(string dst, string src)
                {
                    if (string.IsNullOrWhiteSpace(sheetSpecEff.Value<string>(dst)) &&
                        !string.IsNullOrWhiteSpace(req.Value<string>(src)))
                        sheetSpecEff[dst] = req.Value<string>(src).Trim();
                }
                PropSheetField("code", "code");
                PropSheetField("project_name", "project_name");
                PropSheetField("building_name", "building_name");
                PropSheetField("building_name", "name_top");
                PropSheetField("drawing_title", "drawing_title");
                PropSheetField("drawing_title", "name");
                PropSheetField("drawing_title", "title");
                PropSheetField("organization", "organization");
                PropSheetField("developer", "developer");
                PropSheetField("checker", "checker");
                PropSheetField("gip", "gip");
                PropSheetField("stage", "stage");
                if (loadedFromTemplate && replaceIrLayersOnly)
                {
                    sheetSpecEff["overwrite_layout"] = true;
                    sheetSpecEff["preserve_user_layers"] = true;
                }
                sheetSpecEff["_drawing_scale_given"] = req.Value<bool?>("_user_scale") ?? false;
                sheetSpecEff["_paper_sized"] = IsPaperSized(req);
                var lay = GostSheetGenerator.GenerateSheet(doc, sheetSpecEff, seqNum, modelScale, matchingTables);
                if (lay != null)
                {
                    if (autoResolveOverlaps)
                    {
                        var sheetOvRep = AnnotationLayoutSolver.ResolveOverlapsDetailed(lay.AssociatedBlock, foreign);
                        overlapsResolved += sheetOvRep.MovedCount;
                        foreach (var u in sheetOvRep.ToUnresolvedJson())
                        {
                            u["layout"] = lay.Name;
                            unresolvedOverlapsJson.Add(u);
                        }
                    }
                    createdSheets.Add(lay.Name);
                    generatedSheetLayouts.Add(lay);
                }
            }

            if (BuildNotes.Fit != null && (BuildNotes.Fit.ChangeFormat || (BuildNotes.Fit.Scale > 0.0 && Math.Abs(BuildNotes.Fit.Scale - modelScale) > 1e-6)))
                return new JObject { ["_rebuild"] = true };

            // Harmonize sequential sheet numbers when multiple sheets are generated together
            if (generatedSheetLayouts.Count > 1)
            {
                string totStr = generatedSheetLayouts.Count.ToString(System.Globalization.CultureInfo.InvariantCulture);
                var seenSheetNums = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                for (int si = 0; si < generatedSheetLayouts.Count; si++)
                {
                    var pBlk = generatedSheetLayouts[si]?.AssociatedBlock;
                    if (pBlk == null) continue;
                    foreach (var stIns in pBlk.Entities.OfType<Insert>())
                    {
                        if (!DrawingStandardProfile.IsTitleBlockName(stIns.Block?.Name) || stIns.Attributes == null)
                            continue;
                        var aList = stIns.Attributes.FirstOrDefault(a => DrawingStandardProfile.IsSheetNumberTag(a.Tag));
                        var aTot = stIns.Attributes.FirstOrDefault(a => DrawingStandardProfile.IsTotalSheetsTag(a.Tag));
                        if (aList != null)
                        {
                            string cur = (aList.Value ?? "").Trim();
                            if (string.IsNullOrEmpty(cur) || !seenSheetNums.Add(cur))
                            {
                                aList.Value = (si + 1).ToString(System.Globalization.CultureInfo.InvariantCulture);
                                seenSheetNums.Add(aList.Value);
                            }
                        }
                        // GOST R 21.101, column 8: the number of sheets is given on the first sheet only.
                        if (aTot != null && (string.IsNullOrWhiteSpace(aTot.Value) || aTot.Value.Trim() == "1"))
                            aTot.Value = si == 0 && (aList?.Value ?? "1").Trim() == "1" ? totStr : "";
                    }
                }
            }

            // 7b. Place any remaining deferred Paper Space tables & entities (targeting pre-existing template layouts)
            foreach (var tSpec in deferredPaperTables)
            {
                if (placedDeferredTables.Contains(tSpec)) continue;
                string reqLay = (tSpec.Value<string>("layout") ?? "").Trim();
                var targetBlk = ResolveTargetBlock(doc, reqLay);
                bool isPaper = targetBlk != doc.ModelSpace;
                if (!isPaper && !string.IsNullOrEmpty(reqLay) && !reqLay.Equals("Model", StringComparison.OrdinalIgnoreCase))
                {
                    builderWarnings.Add($"Таблица с layout='{reqLay}' не нашла соответствующий лист (созданные листы: {string.Join(", ", createdSheets)}) и была перенесена в ModelSpace.");
                }
                var tbl = GostTableGenerator.BuildTable(doc, tSpec, isPaper ? 1.0 : modelScale);
                if (tbl != null) targetBlk.Entities.Add(tbl);
            }
            foreach (var eSpec in deferredPaperEntities)
            {
                var targetBlk = ResolveTargetBlock(doc, eSpec.Value<string>("layout"));
                bool isPaper = targetBlk != doc.ModelSpace;
                PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlk, eSpec, isPaper ? 1.0 : modelScale, builderWarnings, activeProfile);
            }

            // 7c. Diagnostic hint if a ModelSpace table dwarfs the actual drawing geometry (e.g. cabinet 0.8x2m + 1:100 table)
            var modelTables = doc.ModelSpace.Entities.OfType<TableEntity>().ToList();
            if (modelTables.Count > 0 && doc.ModelSpace.Entities.Count > modelTables.Count)
            {
                var nonTblBounds = Spatial.Box2D.Empty;
                var tblBounds = Spatial.Box2D.Empty;
                foreach (var ent in doc.ModelSpace.Entities)
                {
                    var eb = Spatial.GeometryMath2D.ComputeEntityBounds(ent, Spatial.Xform2D.Identity);
                    if (!eb.IsValid) continue;
                    if (ent is TableEntity) tblBounds.Include(eb);
                    else nonTblBounds.Include(eb);
                }
                if (nonTblBounds.IsValid && tblBounds.IsValid)
                {
                    double drawSpan = Math.Max(nonTblBounds.Width, nonTblBounds.Height);
                    double tblSpan = Math.Max(tblBounds.Width, tblBounds.Height);
                    if (drawSpan > 1e-3 && tblSpan > drawSpan * 3.0)
                    {
                        builderWarnings.Add(
                            $"Таблица в ModelSpace ({Math.Round(tblBounds.Width)}x{Math.Round(tblBounds.Height)}) намного крупнее чертежа ({Math.Round(nonTblBounds.Width)}x{Math.Round(nonTblBounds.Height)}) и сжимает масштаб видового экрана. " +
                            "Для спецификаций/таблиц на листе задайте layout='<имя листа>' (Paper Space) и col_widths в мм листа (напр. [15, 65, 35, 15]).");
                    }
                }
            }

            } // using CoordinateAnchorResolver.PushScope

            if (anchorResolver.UnresolvedErrors.Count > 0)
            {
                foreach (var ue in anchorResolver.UnresolvedErrors)
                    builderWarnings.Add(ue);
                if (req.Value<bool?>("strict_anchors") ?? false)
                    throw new ArgumentException("Ошибка координатных привязок: " + string.Join("; ", anchorResolver.UnresolvedErrors));
            }

            // 7d. Deterministic Auto-Heal Pass before Quality Gate & Save:
            // (1) Scale dashed/centerline LineTypeScale in ModelSpace to modelScale so AutoCAD/PNG/PDF show clean dashes;
            // (2) Prune unused auto-created standard SPDS layers (on fresh docs) to eliminate unused_layers noise.
            RunAutoHealPass(doc, modelScale / (DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0),
                loadedFromTemplate, createdSheets.Count > 0 && doc.Header.PaperSpaceLineTypeScaling == ACadSharp.Header.SpaceLineTypeScaling.Normal, explicitUserLayers, foreign);

            // 8. Evaluate built-in Geometric Quality Gate & Save binary DWG or ASCII DXF
            var qualityReport = Audit.DrawingQualityScorer.EvaluateDocument(doc, activeProfile);
            DwgHelpers.SaveDocument(doc, outPath, warnings);

            var result = new JObject
            {
                ["engine"] = "AiDwgCore Parametric Builder v3 (ACadSharp)",
                ["created"] = true,
                ["output_path"] = outPath,
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["scale"] = GostStandards.FormatScaleLabel(modelScale),
                ["standard_profile"] = activeProfile.ToSummaryJson(),
                ["model_entities_count"] = doc.ModelSpace.Entities.Count,
                ["created_entities_count"] = createdModelEntities,
                ["sheets_created"] = createdSheets,
                ["library_blocks_imported"] = importedLibBlocks,
                ["overlaps_auto_resolved"] = overlapsResolved,
                ["quality_report"] = qualityReport,
                ["parser_warnings"] = new JArray(warnings)
            };
            if (unresolvedOverlapsJson.Count > 0)
                result["unresolved_overlaps"] = unresolvedOverlapsJson;
            if (anchorResolver.XAxisCount > 0 || anchorResolver.YAxisCount > 0 || anchorResolver.DatumPointCount > 0)
                result["anchor_summary"] = anchorResolver.BuildSummaryJson();

            if (replaceIrLayersOnly)
            {
                result["ir_merge_applied"] = loadedFromTemplate;
                result["removed_ir_entities"] = removedIrEntities;
                result["preserved_user_entities"] = preservedUserEntities;
                result["preserved_user_layers"] = new JArray(preservedUserLayers.OrderBy(s => s, StringComparer.OrdinalIgnoreCase));
            }

            if (builderWarnings.Count > 0)
                result["builder_warnings"] = new JArray(builderWarnings);

            if (roomsSummary.Count > 0)
                result["rooms_explication"] = roomsSummary;

            if (schematicGraphSummary != null)
                result["schematic_graph_summary"] = schematicGraphSummary;

            if (scriptRes != null)
            {
                int dimCount = doc.ModelSpace.Entities.OfType<Dimension>().Count();
                int labelCount = doc.ModelSpace.Entities.OfType<TextEntity>().Count() + doc.ModelSpace.Entities.OfType<MText>().Count();
                result["script_stats"] = new JObject
                {
                    ["entities_created"] = scriptRes.EntitiesCreated,
                    ["entities_removed"] = scriptRes.EntitiesRemoved,
                    ["entities_modified"] = scriptRes.EntitiesModified,
                    ["ops_executed"] = scriptRes.OpsExecuted,
                    ["elapsed_ms"] = scriptRes.ElapsedMs,
                    ["dimensions_count"] = dimCount,
                    ["labels_count"] = labelCount
                };
                if (scriptRes.Logs.Count > 0)
                    result["script_log"] = new JArray(scriptRes.Logs);

                var refineHints = new List<string>();
                if (scriptRes.EntitiesCreated < 22)
                    refineHints.Add($"скрипт создал мало примитивов ({scriptRes.EntitiesCreated} шт.) — добавь внутреннюю детализацию (решётки cad.truss, двойные контуры cad.doubleLine, вырезы cad.subtract, массивы cad.arrayGrid/arrayPolar, оконные ряды cad.windowRow, штриховки)");
                if (dimCount == 0 && createdSheets.Count > 0)
                    refineHints.Add("на чертеже отсутствуют размеры (добавь cad.dim / cad.dimChain / cad.levelMark)");
                if (refineHints.Count > 0)
                    result["script_refinement_hint"] = "Оцени Vision PNG: " + string.Join("; ", refineHints) + ". При необходимости доработай чертёж через modify_dwg_geometry(cad_script=...) с cad.query/cad.clearLayer.";
            }

            // Merge any incoming xref_map with newly attached XRefs so instant PNG/PDF renders the underlay!
            JObject renderXrefMap = req["xref_map"] is JObject xm0 ? (JObject)xm0.DeepClone() : new JObject();
            foreach (var kv in attachedXrefMap)
                renderXrefMap[kv.Key] = kv.Value;

            // 9. Optional immediate Vector PDF / SVG & Vision PNG render in one shot!
            bool alsoPdf = req.Value<bool?>("also_export_pdf") ?? !string.IsNullOrWhiteSpace(req.Value<string>("pdf_output_path"));
            bool alsoSvg = req.Value<bool?>("also_export_svg") ?? !string.IsNullOrWhiteSpace(req.Value<string>("svg_output_path"));
            if (alsoPdf || alsoSvg)
            {
                string fmt = (alsoPdf && alsoSvg) ? "both" : (alsoPdf ? "pdf" : "svg");
                string vecOut = req.Value<string>("pdf_output_path") ?? req.Value<string>("svg_output_path") ?? "";
                if (string.IsNullOrEmpty(vecOut) && alsoPdf)
                    vecOut = Path.ChangeExtension(outPath, ".pdf");

                var vecReq = new JObject
                {
                    ["file_path"] = outPath,
                    ["format"] = fmt,
                    ["output_path"] = vecOut,
                    ["scale"] = modelScale.ToString(System.Globalization.CultureInfo.InvariantCulture)
                };
                if (renderXrefMap.Count > 0) vecReq["xref_map"] = renderXrefMap;
                if (req["xref_fade"] != null) vecReq["xref_fade"] = req["xref_fade"];
                if (req["plot_style"] != null) vecReq["plot_style"] = req["plot_style"];

                var vecRes = DwgRenderer.ExportVector(vecReq);
                if (vecRes["pdf_path"] != null && vecRes["pdf_path"].Type != JTokenType.Null)
                    result["pdf_path"] = vecRes["pdf_path"];
                if (vecRes["svg_paths"] != null)
                    result["svg_paths"] = vecRes["svg_paths"];
            }

            if (req.Value<bool?>("also_render_png") ?? false)
            {
                string renderDir = req.Value<string>("render_output_dir")
                                   ?? Path.GetDirectoryName(Path.GetFullPath(outPath))
                                   ?? Path.GetTempPath();
                var renReq = new JObject
                {
                    ["file_path"] = outPath,
                    ["output_dir"] = renderDir,
                    ["max_px"] = req.Value<int?>("render_max_px") ?? 1600,
                    ["max_layouts"] = req.Value<int?>("render_max_layouts") ?? 24
                };
                if (renderXrefMap.Count > 0) renReq["xref_map"] = renderXrefMap;
                if (req["xref_fade"] != null) renReq["xref_fade"] = req["xref_fade"];
                if (req["plot_style"] != null) renReq["plot_style"] = req["plot_style"];

                var renRes = DwgRenderer.Render(renReq);
                result["rendered_images"] = renRes["images"];
                if (renRes["resolved_xrefs"] != null)
                    result["resolved_xrefs"] = renRes["resolved_xrefs"];
            }

            return result;
        }

        internal static int ExecuteMacro(
            CadDocument doc,
            BlockRecord targetBlk,
            string mType,
            JObject mSpec,
            double modelScale,
            JArray roomsSummary = null,
            IList<string> warnings = null)
        {
            switch (mType)
            {
                case "spds_grid":
                case "grid":
                {
                    var xMap = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
                    var yMap = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
                    int cnt = SpdsGridGenerator.Generate(doc, targetBlk, mSpec, modelScale, xMap, yMap).Count;
                    CoordinateAnchorResolver.Current?.RegisterAxes(xMap, yMap);
                    return cnt;
                }
                case "plan_elements":
                case "plan":
                    return PlanElementsGenerator.Generate(doc, targetBlk, mSpec, modelScale, roomsSummary).Count;
                case "schematic":
                    return SchematicGenerator.Generate(doc, targetBlk, mSpec, 1.0, null, warnings).Count;
                case "profile":
                    return ProfileGenerator.Generate(doc, targetBlk, mSpec).Count;
                case "axonometric":
                case "iso":
                    return AxonometricGenerator.Generate(doc, targetBlk, mSpec, modelScale).Count;
                case "detail_assembly":
                case "assembly":
                case "facade":
                    return DetailAndStructuralGenerator.GenerateDetailAssembly(doc, targetBlk, mSpec, modelScale).Count;
                case "reinforcement":
                case "rebar":
                case "steel_joint":
                    return DetailAndStructuralGenerator.GenerateReinforcement(doc, targetBlk, mSpec, modelScale).Count;
                case "equipment_view":
                case "cabinet_view":
                    return EquipmentViewGenerator.Generate(doc, targetBlk, mSpec, modelScale).Count;
                case "road_corridor":
                case "road":
                    return RoadAndTrussGenerator.GenerateRoadCorridor(doc, targetBlk, mSpec, modelScale).Count;
                case "steel_truss":
                case "truss":
                    return RoadAndTrussGenerator.GenerateSteelTruss(doc, targetBlk, mSpec, modelScale).Count;
                case "cad_script":
                case "script":
                {
                    string scCode = mSpec.Value<string>("code") ?? mSpec.Value<string>("source") ?? mSpec.Value<string>("script") ?? "";
                    var sr = CadScriptEngine.Execute(doc, targetBlk, scCode, modelScale, mSpec["params"] as JObject);
                    if (!sr.Success) throw new ArgumentException("cad_script macro error: " + sr.Error);
                    return sr.EntitiesCreated;
                }
                case "gost_table":
                case "table":
                {
                    var tbl = GostTableGenerator.BuildTable(doc, mSpec, targetBlk == doc.ModelSpace ? modelScale : 1.0);
                    if (tbl != null) { targetBlk.Entities.Add(tbl); return 1; }
                    return 0;
                }
                default:
                    return PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlk, mSpec, modelScale, warnings as List<string>).Count;
            }
        }

        internal static BlockRecord ResolveTargetBlock(CadDocument doc, string layoutName)
        {
            if (string.IsNullOrWhiteSpace(layoutName) ||
                layoutName.Equals("Model", StringComparison.OrdinalIgnoreCase))
                return doc.ModelSpace;

            var lay = doc.Layouts?.FirstOrDefault(l => l.Name.Equals(layoutName.Trim(), StringComparison.OrdinalIgnoreCase));
            if (lay?.AssociatedBlock != null) return lay.AssociatedBlock;
            BuildNotes.Warn($"Лист «{layoutName.Trim()}» не найден, объект построен в модели. Листы чертежа: {string.Join(", ", doc.Layouts.Where(l => l.IsPaperSpace).Select(l => l.Name))}.");
            return doc.ModelSpace;
        }

        private static ACadSharp.Types.Units.UnitsType ParseInsUnits(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return ACadSharp.Types.Units.UnitsType.Millimeters;
            switch (raw.Trim().ToLowerInvariant())
            {
                case "m": case "meter": case "meters": case "metre": case "metres": case "м": case "мет": case "метр": case "метры":
                    return ACadSharp.Types.Units.UnitsType.Meters;
                case "cm": case "centimeter": case "centimeters": case "см":
                    return ACadSharp.Types.Units.UnitsType.Centimeters;
                case "in": case "inch": case "inches":
                    return ACadSharp.Types.Units.UnitsType.Inches;
                case "ft": case "foot": case "feet":
                    return ACadSharp.Types.Units.UnitsType.Feet;
                case "dm": case "decimeter": case "decimeters": case "дм":
                    return ACadSharp.Types.Units.UnitsType.Decimeters;
                case "km": case "kilometer": case "kilometers": case "км":
                    return ACadSharp.Types.Units.UnitsType.Kilometers;
                case "unitless": case "none":
                    return ACadSharp.Types.Units.UnitsType.Unitless;
                case "mm": case "millimeter": case "millimeters": case "millimetre": case "millimetres": case "мм": case "миллиметры":
                    return ACadSharp.Types.Units.UnitsType.Millimeters;
                default:
                    throw new ArgumentException($"Единицы «{raw}» не поддерживаются. Допустимы mm, cm, dm, m, km, in, ft.");
            }
        }

        private static void RunAutoHealPass(
            CadDocument doc,
            double modelScale,
            bool loadedFromTemplate,
            bool dashesKeptOnPaper,
            HashSet<string> explicitUserLayers,
            HashSet<Entity> foreign)
        {
            if (doc == null) return;

            // 1. Auto-scale non-Continuous linetypes in ModelSpace so CENTER/DASHED/PHANTOM lines never render solid
            if (!dashesKeptOnPaper && Math.Abs(modelScale - 1.0) > 1e-9 && doc.ModelSpace?.Entities != null)
            {
                foreach (var ent in doc.ModelSpace.Entities)
                {
                    if (ent == null || foreign.Contains(ent) || ent is Insert || ent is TextEntity || ent is MText || ent is Hatch) continue;
                    var lt = ent.LineType;
                    if (lt == null || lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                        lt = ent.Layer?.LineType;
                    if (lt != null && !lt.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase) &&
                        !lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase) &&
                        !lt.Name.Equals("ByBlock", StringComparison.OrdinalIgnoreCase))
                    {
                        if (Math.Abs(ent.LineTypeScale - 1.0) <= 0.01)
                            ent.LineTypeScale = modelScale;
                    }
                }
            }

            // 2. Prune empty auto-created SPDS layers on fresh drawings (keep 0, Defpoints, and user-declared layers)
            if (!loadedFromTemplate)
            {
                var used = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "0", "Defpoints" };
                if (!string.IsNullOrWhiteSpace(doc.Header?.CurrentLayerName))
                    used.Add(doc.Header.CurrentLayerName);
                if (explicitUserLayers != null)
                    foreach (var ul in explicitUserLayers) used.Add(ul);

                foreach (var br in doc.BlockRecords)
                {
                    if (br?.Entities == null) continue;
                    foreach (var e in br.Entities)
                    {
                        if (e == null) continue;
                        if (e.Layer?.Name != null) used.Add(e.Layer.Name);
                        if (e is Insert ins && ins.Attributes != null)
                            foreach (var att in ins.Attributes)
                                if (att?.Layer?.Name != null) used.Add(att.Layer.Name);
                        if (e is Viewport vp && vp.FrozenLayers != null)
                            foreach (var fl in vp.FrozenLayers)
                                if (fl?.Name != null) used.Add(fl.Name);
                    }
                }

                var toRemove = doc.Layers
                    .Where(l => l != null && !used.Contains(l.Name))
                    .Select(l => l.Name)
                    .ToList();
                foreach (var lname in toRemove)
                {
                    try { doc.Layers.Remove(lname); } catch { }
                }
            }
        }
    }
}
