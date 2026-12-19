using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using AiDwgCore.Audit;
using AiDwgCore.Builder;
using AiDwgCore.Converters;
using AiDwgCore.Rendering;
using AiDwgCore.Core;
using AiDwgCore.Diff;
using AiDwgCore.Spatial;
using AiDwgCore.Tests;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace AiDwgCore
{
    internal static class Program
    {
        internal static void EnsureEncodingsRegistered()
        {
#if NET8_0_OR_GREATER
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
#endif
        }

        private static int Main(string[] args)
        {
            EnsureEncodingsRegistered();
            Console.InputEncoding = Encoding.UTF8;
            Console.OutputEncoding = Encoding.UTF8;

            // 1. Persistent JSON-Lines server mode (AiDwgCore.exe --server)
            if (args != null && args.Any(a => string.Equals(a, "--server", StringComparison.OrdinalIgnoreCase)))
            {
                return DwgServerHost.RunLoop(DispatchWithCache);
            }

            // 2. Built-in CLI verification suite (AiDwgCore.exe --self-test [--out-dir <dir>])
            if (args != null && args.Any(a => string.Equals(a, "--self-test", StringComparison.OrdinalIgnoreCase)))
            {
                string outDir = null;
                for (int i = 0; i < args.Length; i++)
                {
                    if (args[i] == "--out-dir" && i + 1 < args.Length)
                        outDir = args[++i];
                }
                try
                {
                    var res = DwgCoreSelfTests.RunAll(outDir);
                    Console.WriteLine(new JObject { ["ok"] = true, ["result"] = res }.ToString(Formatting.Indented));
                    return 0;
                }
                catch (Exception ex)
                {
                    Console.WriteLine(new JObject { ["ok"] = false, ["error"] = ex.ToString() }.ToString(Formatting.Indented));
                    return 1;
                }
            }

            // 3. Single-shot CLI mode (--req <file> --res <file> or stdin/stdout) — 100% backward compatible
            string reqPath = null;
            string resPath = null;
            for (int i = 0; i < (args?.Length ?? 0); i++)
            {
                if (args[i] == "--req" && i + 1 < args.Length) reqPath = args[++i];
                else if (args[i] == "--res" && i + 1 < args.Length) resPath = args[++i];
            }

            JObject response;
            try
            {
                string rawJson = !string.IsNullOrWhiteSpace(reqPath)
                    ? File.ReadAllText(reqPath, Encoding.UTF8)
                    : Console.In.ReadToEnd();

                if (string.IsNullOrWhiteSpace(rawJson))
                    throw new ArgumentException("Пустой JSON-запрос для AiDwgCore.");

                var req = JObject.Parse(rawJson);
                var cache = new DocumentSessionCache(6);
                JObject result = DispatchWithCache(req, cache);

                response = new JObject
                {
                    ["ok"] = true,
                    ["result"] = result
                };
            }
            catch (Exception ex)
            {
                response = new JObject
                {
                    ["ok"] = false,
                    ["error"] = ex.Message
                };
            }

            string outJson = response.ToString(Formatting.None);
            if (!string.IsNullOrWhiteSpace(resPath))
            {
                var dir = Path.GetDirectoryName(Path.GetFullPath(resPath));
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.WriteAllText(resPath, outJson, new UTF8Encoding(false));
            }
            else
            {
                Console.WriteLine(outJson);
            }

            return response.Value<bool>("ok") ? 0 : 1;
        }

        internal static JObject DispatchWithCache(JObject req, DocumentSessionCache cache)
        {
            var prev = DwgHelpers.ActiveCache;
            DwgHelpers.ActiveCache = cache;
            try
            {
                return DispatchSingleOrBatch(req, cache);
            }
            finally
            {
                DwgHelpers.ActiveCache = prev;
            }
        }

        private static JObject DispatchSingleOrBatch(JObject req, DocumentSessionCache cache)
        {
            var op = (req.Value<string>("op") ?? "").Trim().ToLowerInvariant();

            switch (op)
            {
                // Original 7 operations (100% backwards compatible)
                case "inspect":
                    return DwgInspector.Inspect(req);
                case "inspect_block_inserts":
                    return DwgInspector.InspectBlockInserts(req);
                case "audit":
                    return DwgAuditor.Audit(req);
                case "render":
                    return DwgRenderer.Render(req);
                case "edit_attributes":
                    return DwgEditor.EditAttributes(req);
                case "replace_text":
                    return DwgEditor.ReplaceText(req);
                case "fix_layers":
                    return DwgEditor.FixLayers(req);
                case "export_layer_state":
                    return DwgLayerState.ExportLayerState(req);
                case "inspect_layer_state":
                    return DwgLayerState.InspectLayerState(req);
                case "apply_layer_state":
                    return DwgLayerState.ApplyLayerState(req);
                case "inspect_plot_style":
                    return DwgPlotStyleTable.Inspect(req);
                case "export_plot_style":
                    return DwgPlotStyleTable.Export(req);
                case "etransmit_package":
                    return DwgEtransmitPackager.Package(req);
                case "manage_tables":
                    return DwgTableManager.Manage(req);
                case "extract_data":
                    return DwgDataExtractor.Extract(req);
                case "wblock_export":
                    return DwgWblockExporter.Export(req);
                case "inspect_cad_pattern":
                    return DwgPatternParser.Inspect(req);
                case "export_cad_pattern":
                    return DwgPatternParser.Export(req);
                case "create_sample":
                    return DwgEditor.CreateSelfTestSample(req);

                // Milestone 1 & 2 operations
                case "render_region":
                    return DwgRenderer.RenderRegion(req);
                case "render_interactive_scene":
                    return InteractiveSceneExporter.RenderInteractiveScene(req);
                case "render_interactive_tile":
                    return InteractiveSceneExporter.RenderInteractiveTile(req);
                case "export_vector":
                    return DwgRenderer.ExportVector(req);
                case "build_drawing":
                    return DwgBuilder.BuildDrawing(req);
                case "modify_geometry":
                    DwgProtocolInfo.ValidateModifyGeometryActions(req);
                    return DwgGeometryModifier.ModifyGeometry(req);
                case "capabilities":
                    return DwgProtocolInfo.BuildCapabilitiesPayload();
                case "convert_units":
                    return UnitCatalog.HandleRequest(req);

                // Milestone 3: Spatial-topological engine
                case "query_spatial":
                    return SpatialIndexer.QuerySpatial(req);
                case "query_snaps":
                    return SnapQueryService.QuerySnaps(req);
                case "extract_topology":
                    return TopologyEngine.ExtractTopology(req);
                case "detect_clashes":
                    return TopologyEngine.DetectClashes(req);

                // Milestone 4: Deep normocontrol & auto-healing
                case "audit_deep":
                    return DwgDeepAuditor.AuditDeep(req);
                case "cleanup_geometry":
                    return DwgGeometryCleaner.CleanupGeometry(req);

                // Milestone 5: Geometric diff & automatic revision clouds
                case "diff_drawings":
                    return DwgDiffer.DiffDrawings(req);
                case "add_revision_clouds":
                    return RevisionCloudGenerator.AddRevisionClouds(req);

                // Milestone 6: Multi-format CAD / OpenBIM IFC / GIS pipeline
                case "import_vector_pdf":
                    return PdfToDwgConverter.ImportVectorPdf(req);
                case "inspect_ifc":
                    return IfcStepEngine.InspectIfc(req);
                case "convert_ifc_to_dwg":
                    return IfcStepEngine.ConvertIfcToDwg(req);
                case "import_gis_to_dwg":
                    return GisToDwgConverter.ImportGisToDwg(req);

                // Milestones 8-10: Multi-discipline Coordinator, MEP Engineering Calculator, & Block Library Catalog
                case "coordinate_drawings":
                    return ProjectCoordinator.CoordinateDrawings(req);
                case "analyze_mep_network":
                    return MepNetworkAnalyzer.AnalyzeMepNetwork(req);
                case "extract_block_catalog":
                    return BlockLibraryImporter.ExtractBlockCatalog(req);

                // Milestones 11-13: Multi-Sheet Vector PDF Album Publisher, GOST 21.110 BOQ Takeoff, & SPDS Auto-Dimensioning
                case "publish_dwg_album":
                    return AlbumPublisher.PublishAlbum(req);
                case "extract_boq_takeoff":
                    return BoqTakeoffEngine.ExtractBoqTakeoff(req);
                case "auto_dimension_drawing":
                    return AutoDimensionEngine.AutoDimensionDrawing(req);
                case "evaluate_drawing_quality":
                    return DrawingQualityScorer.EvaluateFile(req);
                case "extract_twin_from_dwg":
                    return Spatial.TwinDwgExtractor.ExtractFromFile(req);
                case "merge_pdf":
                    return PdfMerger.MergePdf(req);

                case "self_test":
                    return DwgCoreSelfTests.RunAll(req.Value<string>("output_dir"));

                case "batch":
                {
                    var steps = req["steps"] as JArray;
                    if (steps == null || steps.Count == 0)
                        throw new ArgumentException("Параметр steps обязателен для операции batch.");

                    bool stopOnError = req.Value<bool?>("stop_on_error") ?? true;
                    var stepResults = new JArray();
                    var sw = Stopwatch.StartNew();

                    foreach (var st in steps.OfType<JObject>())
                    {
                        try
                        {
                            var r = DispatchSingleOrBatch(st, cache);
                            stepResults.Add(new JObject { ["ok"] = true, ["op"] = st.Value<string>("op"), ["result"] = r });
                        }
                        catch (Exception ex)
                        {
                            stepResults.Add(new JObject { ["ok"] = false, ["op"] = st.Value<string>("op"), ["error"] = ex.Message });
                            if (stopOnError) break;
                        }
                    }
                    sw.Stop();
                    return new JObject
                    {
                        ["steps_executed"] = stepResults.Count,
                        ["elapsed_ms"] = sw.ElapsedMilliseconds,
                        ["cache_hits"] = cache?.CacheHits ?? 0,
                        ["results"] = stepResults
                    };
                }

                default:
                    throw new ArgumentException($"Неизвестная операция AiDwgCore: '{op}'.");
            }
        }
    }
}
