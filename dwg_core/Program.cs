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

            // 2b. Visual & text PDF regression comparator (AiDwgCore --compare-pdf <actual.pdf> <reference.pdf> [...])
            if (args != null && args.Any(a => string.Equals(a, "--compare-pdf", StringComparison.OrdinalIgnoreCase)))
            {
                try
                {
                    var req = ParseComparePdfArgs(args, out string outJsonPath);
                    var res = PdfVisualComparer.Compare(req);
                    string json = new JObject { ["ok"] = true, ["result"] = res }.ToString(Formatting.Indented);
                    if (!string.IsNullOrWhiteSpace(outJsonPath))
                    {
                        var dir = Path.GetDirectoryName(Path.GetFullPath(outJsonPath));
                        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                        File.WriteAllText(outJsonPath, json, new UTF8Encoding(false));
                    }
                    Console.WriteLine(json);
                    return res.Value<bool>("passed") ? 0 : 2;
                }
                catch (Exception ex)
                {
                    Console.WriteLine(new JObject { ["ok"] = false, ["error"] = ex.Message }.ToString(Formatting.Indented));
                    return 1;
                }
            }

            // 2c. Golden Corpus batch regression runner (AiDwgCore --verify-corpus <corpus-dir> [...])
            if (args != null && args.Any(a => string.Equals(a, "--verify-corpus", StringComparison.OrdinalIgnoreCase)))
            {
                try
                {
                    var req = ParseVerifyCorpusArgs(args);
                    var res = GoldenCorpusRunner.RunCorpus(req);
                    string json = new JObject { ["ok"] = true, ["result"] = res }.ToString(Formatting.Indented);
                    Console.WriteLine(json);
                    bool allPass = res.Value<bool>("all_passed") && res.Value<int>("total_cases") > 0;
                    return allPass ? 0 : 2;
                }
                catch (Exception ex)
                {
                    Console.WriteLine(new JObject { ["ok"] = false, ["error"] = ex.Message }.ToString(Formatting.Indented));
                    return 1;
                }
            }

            // 2d. Extract corporate DWG/DXF template profile (AiDwgCore --extract-template <file1> [<file2> ...] [--out <json>])
            if (args != null && args.Any(a => string.Equals(a, "--extract-template", StringComparison.OrdinalIgnoreCase)))
            {
                try
                {
                    var files = new JArray();
                    string outJsonPath = null;
                    for (int i = 0; i < args.Length; i++)
                    {
                        if (string.Equals(args[i], "--extract-template", StringComparison.OrdinalIgnoreCase)) continue;
                        if ((args[i] == "--out" || args[i] == "--res") && i + 1 < args.Length) { outJsonPath = args[++i]; continue; }
                        if (!args[i].StartsWith("-")) files.Add(args[i]);
                    }
                    var req = new JObject { ["file_paths"] = files };
                    var res = DwgTemplateExtractor.ExtractTemplate(req);
                    string json = new JObject { ["ok"] = true, ["result"] = res }.ToString(Formatting.Indented);
                    if (!string.IsNullOrWhiteSpace(outJsonPath))
                    {
                        var dir = Path.GetDirectoryName(Path.GetFullPath(outJsonPath));
                        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                        File.WriteAllText(outJsonPath, json, new UTF8Encoding(false));
                    }
                    Console.WriteLine(json);
                    return 0;
                }
                catch (Exception ex)
                {
                    Console.WriteLine(new JObject { ["ok"] = false, ["error"] = ex.Message }.ToString(Formatting.Indented));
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

            EngineGuard.WatchMemory(message =>
            {
                string error = new JObject { ["ok"] = false, ["error"] = message }.ToString(Formatting.None);
                if (string.IsNullOrWhiteSpace(resPath)) Console.WriteLine(error);
                else File.WriteAllText(resPath, error, new UTF8Encoding(false));
            });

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
                    ["error"] = EngineGuard.UserMessage(ex)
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
                    if (!string.IsNullOrWhiteSpace(req.Value<string>("session_id")))
                        return DwgEditSessionStore.HandleModifyRequest(req);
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
                case "extract_template":
                    return DwgTemplateExtractor.ExtractTemplate(req);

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
                case "compare_pdf":
                    return PdfVisualComparer.Compare(req);
                case "verify_corpus":
                    return GoldenCorpusRunner.RunCorpus(req);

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
                        // A step has no wider access than the batch.
                        foreach (var key in new[] { "_allowed_read_roots", "_allowed_write_roots", "_workspace_output_root", "_block_network_paths" })
                            if (req[key] != null) st[key] = req[key].DeepClone();
                        try
                        {
                            var r = DispatchSingleOrBatch(st, cache);
                            stepResults.Add(new JObject { ["ok"] = true, ["op"] = st.Value<string>("op"), ["result"] = r });
                        }
                        catch (Exception ex)
                        {
                            stepResults.Add(new JObject { ["ok"] = false, ["op"] = st.Value<string>("op"), ["error"] = EngineGuard.UserMessage(ex) });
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

        private static JObject ParseComparePdfArgs(string[] args, out string outJsonPath)
        {
            outJsonPath = null;
            var req = new JObject();
            string actual = null;
            string reference = null;

            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                if (string.Equals(a, "--compare-pdf", StringComparison.OrdinalIgnoreCase))
                {
                    if (i + 1 < args.Length && !args[i + 1].StartsWith("--"))
                        actual = args[++i];
                    if (i + 1 < args.Length && !args[i + 1].StartsWith("--"))
                        reference = args[++i];
                }
                else if (string.Equals(a, "--actual", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    actual = args[++i];
                else if (string.Equals(a, "--reference", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    reference = args[++i];
                else if (string.Equals(a, "--diff-dir", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["diff_dir"] = args[++i];
                else if (string.Equals(a, "--diff-png", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["diff_png"] = args[++i];
                else if (string.Equals(a, "--rasterizer", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["rasterizer"] = args[++i];
                else if (string.Equals(a, "--out-json", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    outJsonPath = args[++i];
                else if (string.Equals(a, "--dpi", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length && int.TryParse(args[++i], out int dpi))
                    req["dpi"] = dpi;
                else if (string.Equals(a, "--max-px", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length && int.TryParse(args[++i], out int maxPx))
                    req["max_px"] = maxPx;
                else if (string.Equals(a, "--min-ssim", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minSsim))
                    req["min_ssim"] = minSsim;
                else if (string.Equals(a, "--min-ink-ssim", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minInkSsim))
                    req["min_ink_ssim"] = minInkSsim;
                else if (string.Equals(a, "--min-text-recall", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minTextRecall))
                    req["min_text_recall"] = minTextRecall;
                else if (string.Equals(a, "--max-bbox-drift-mm", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double maxDrift))
                    req["max_bbox_drift_mm"] = maxDrift;
            }

            if (!string.IsNullOrEmpty(actual)) req["actual_pdf"] = actual;
            if (!string.IsNullOrEmpty(reference)) req["reference_pdf"] = reference;
            return req;
        }

        private static JObject ParseVerifyCorpusArgs(string[] args)
        {
            var req = new JObject();
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                if (string.Equals(a, "--verify-corpus", StringComparison.OrdinalIgnoreCase))
                {
                    if (i + 1 < args.Length && !args[i + 1].StartsWith("--"))
                        req["corpus_dir"] = args[++i];
                }
                else if (string.Equals(a, "--corpus-dir", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["corpus_dir"] = args[++i];
                else if (string.Equals(a, "--out-dir", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["output_dir"] = args[++i];
                else if (string.Equals(a, "--rasterizer", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                    req["rasterizer"] = args[++i];
                else if (string.Equals(a, "--dpi", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length && int.TryParse(args[++i], out int dpi))
                    req["dpi"] = dpi;
                else if (string.Equals(a, "--max-px", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length && int.TryParse(args[++i], out int maxPx))
                    req["max_px"] = maxPx;
                else if (string.Equals(a, "--min-ssim", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minSsim))
                    req["min_ssim"] = minSsim;
                else if (string.Equals(a, "--min-ink-ssim", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minInkSsim))
                    req["min_ink_ssim"] = minInkSsim;
                else if (string.Equals(a, "--min-text-recall", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double minTextRecall))
                    req["min_text_recall"] = minTextRecall;
                else if (string.Equals(a, "--max-bbox-drift-mm", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length &&
                         double.TryParse(args[++i], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double maxDrift))
                    req["max_bbox_drift_mm"] = maxDrift;
            }
            return req;
        }
    }
}
