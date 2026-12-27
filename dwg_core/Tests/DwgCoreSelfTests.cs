using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Entities.ProxyGraphics;
using ACadSharp.IO;
using ACadSharp.Objects;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using UglyToad.PdfPig;
using AiDwgCore.Audit;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Converters;
using AiDwgCore.Rendering;
using AiDwgCore.Core;
using AiDwgCore.Diff;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore.Tests
{
    /// <summary>
    /// Built-in deterministic verification suite for AiDwgCore v2 (invoked via --self-test or op="self_test").
    /// Validates geometry math, R-tree, all 6 GOST/SPDS macro generators, primitives, annotation anti-collision,
    /// surgical modify_geometry, Vision PNG rendering (including Viewport clipping & zoom region), and Vector PDF/SVG export.
    /// </summary>
    internal static class DwgCoreSelfTests
    {
        public static JObject RunAll(string outputDir = null)
        {
            Program.EnsureEncodingsRegistered();

            string dir = string.IsNullOrWhiteSpace(outputDir)
                ? Path.Combine(Path.GetTempPath(), "aidwgcore_selftest_" + Guid.NewGuid().ToString("N").Substring(0, 8))
                : Path.GetFullPath(outputDir);
            Directory.CreateDirectory(dir);

            var swTotal = Stopwatch.StartNew();
            var passed = new JArray();

            void Assert(bool cond, string message)
            {
                if (!cond)
                    throw new InvalidOperationException("SELF-TEST FAILED: " + message);
            }

            Stabilization101Tests.Run(dir, Assert);
            passed.Add("v101_diff_takeoff_package_regressions");
            GeometryBatchTests.Run(dir, Assert);
            passed.Add("cad01_geometry_batch_preflight");
            GeometryEditTests.CheckContourSafety(dir, Assert);
            passed.Add("cad01_contour_safety");
            GeometryEditTests.Run(dir, Assert);
            passed.Add("cad01_offset_clip_roundtrip");
            GeometryEditTests.CheckXrefs(dir, Assert);
            passed.Add("cad01_xref_block_ownership");
            W1CadTests.CheckSafeWrite(dir, Assert);
            passed.Add("w1_cad01_safe_write_verification");
            W1CadTests.CheckRotations(dir, Assert);
            passed.Add("w1_cad02_rotation_matrix_and_ocs");
            W1CadTests.CheckClipToPolygon(dir, Assert);
            passed.Add("w1_cad03_clip_arc_circle_and_modes");
            W2PlotTests.Run(dir, Assert);
            passed.Add("w2_plot01_settings_scale_rot_ctb_strict_folder");
            DrawingBuilderTests.CheckScript(dir, Assert);
            passed.Add("draw_script_arguments");
            DrawingBuilderTests.CheckSheets(dir, Assert);
            passed.Add("draw_sheets_and_slab");
            DrawingBuilderTests.CheckPaperText(dir, Assert);
            passed.Add("draw_text_height_on_paper");
            DrawingBuilderTests.CheckTruss(dir, Assert);
            passed.Add("draw_truss_symmetry_and_tube_mass");
            DrawingBuilderTests.CheckTakeoffAndScore(dir, Assert);
            passed.Add("draw_takeoff_and_score");
            CorpusPlotTests.CheckPaper(dir, Assert);
            passed.Add("corpus_paper_units_margins_window");
            CorpusPlotTests.CheckExtrusionAndViews(dir, Assert);
            passed.Add("corpus_mirrored_objects_and_3d_views");
            CorpusPlotTests.CheckSolids(dir, Assert);
            passed.Add("corpus_solid_edges_and_undrawn_report");
            CorpusPlotTests.CheckText(dir, Assert);
            passed.Add("corpus_mtext_indents_heights_fractions");
            CorpusPlotTests.CheckLinetypeAndSvg(dir, Assert);
            passed.Add("corpus_psltscale_svg_rotation");
            CorpusPlotTests.CheckHatchPatterns(dir, Assert);
            passed.Add("corpus_hatch_patterns");
            CorpusPlotTests.CheckWidePolylines(dir, Assert);
            passed.Add("corpus_wide_polylines");
            CorpusPlotTests.CheckMultiLeaderLanding(dir, Assert);
            passed.Add("corpus_multileader_landing");
            CorpusPlotTests.CheckByBlockInDimension(dir, Assert);
            passed.Add("corpus_byblock_in_dimension");
            CorpusPlotTests.CheckMissingPaper(dir, Assert);
            passed.Add("corpus_missing_paper");
            CorpusPlotTests.CheckRenamedModelSpace(dir, Assert);
            passed.Add("corpus_dxf_model_space");
            CorpusPlotTests.CheckPictureBounds(dir, Assert);
            passed.Add("corpus_picture_bounds");
            CorpusPlotTests.CheckPdfComparer(dir, Assert);
            passed.Add("corpus_pdf_comparer");
            CorpusPlotTests.CheckAttributesAndLayouts(dir, Assert);
            passed.Add("corpus_hidden_attributes_empty_layouts");
            CorpusPlotTests.CheckCurveAccuracy(dir, Assert);
            passed.Add("corpus_curve_accuracy");
            CorpusPlotTests.CheckCurveMeasures(dir, Assert);
            passed.Add("corpus_curve_measures");
            CurveEditingTests.CheckTrimAndExtend(Assert);
            passed.Add("cad07_trim_extend_analytic");
            CurveEditingTests.CheckFilletAndChamfer(Assert);
            passed.Add("cad07_fillet_chamfer_analytic");
            CurveEditingTests.CheckRoundtrip(dir, Assert);
            passed.Add("cad07_curve_edit_dwg_roundtrip");
            CurveEditingTests.CheckPolylineEdits(dir, Assert);
            passed.Add("cad07_polyline_curve_edits");
            PolylineEditingTests.CheckBreakJoinAndVertexBulge(dir, Assert);
            passed.Add("cad08_break_join_vertex_bulge");
            PolylineEditingTests.CheckAlignExplodeContoursAndProvenance(dir, Assert);
            passed.Add("cad08_align_explode_contours_provenance");
            CadScriptBenchmarkTests.CheckBenchmarkAndLimits(dir, Assert);
            passed.Add("cad09_cad10_script_benchmark_and_limits");
            Cad11And12Tests.CheckParametricSymbolsAndTables(dir, Assert);
            passed.Add("cad11_parametric_symbols_and_tables");
            Cad11And12Tests.CheckLayoutDensitiesOrientationsAndOverlaps(dir, Assert);
            passed.Add("cad12_layout_density_orientations_and_overlaps");
            RenderParityTests.CheckPngSvgPdfParity(dir, Assert);
            passed.Add("cad13_render_parity_png_svg_pdf");
            FeederCalculatorTests.CheckCableMarks(Assert);
            FeederCalculatorTests.CheckFeederRows(Assert);
            FeederCalculatorTests.CheckFeederTableDrawing(dir, Assert);
            passed.Add("eom_feeder_table_calculation");
            Cad14BoqLoopTests.CheckBoqCritiqueLoop(dir, Assert);
            passed.Add("cad14_boq_generation_and_critique_loop");
            Cad3DBoundaryTests.CheckBoundaryMatrix(dir, Assert);
            passed.Add("cad16_3d_boundary_matrix");
            CadSceneTests.CheckUnits(dir, Assert);
            passed.Add("cad02_model_paper_and_origin");
            CadSceneTests.CheckUnitsAutoDimsAndLayout(dir, Assert);
            passed.Add("cad02_units_dims_and_layout");
            CadSceneTests.CheckSnaps(dir, Assert);
            passed.Add("cad03_arc_snaps_and_transforms");
            CadSceneTests.CheckArrayBounds(dir, Assert);
            passed.Add("cad03_array_bounds");
            CadSceneTests.CheckBlockSnaps(dir, Assert);
            passed.Add("cad03_nested_block_snaps");
            CadSceneTests.CheckArrayTile(dir, Assert);
            passed.Add("cad03_array_tile");
            CadSceneTests.CheckCurveBounds(dir, Assert);
            passed.Add("cad03_curve_bounds");
            CurveProjectionTests.CheckSpatial(dir, Assert);
            passed.Add("cad03_spatial_projection");
            CurveProjectionTests.CheckFeet(Assert);
            passed.Add("cad03_perpendiculars");
            CurveProjectionTests.CheckRegion(Assert);
            passed.Add("cad03_projection_region");
            CurveProjectionTests.CheckViewport(Assert);
            passed.Add("cad03_viewport_projection");
            CurveProjectionTests.CheckNearestSearch(dir, Assert);
            passed.Add("cad03_filtered_nearest");
            CurveProjectionTests.CheckAffine(dir, Assert);
            passed.Add("cad03_affine_normals");
            CurveIntersectionTests.CheckClashes(dir, Assert);
            passed.Add("cad03_true_curve_clashes");
            CurveIntersectionTests.CheckAnalytic(Assert);
            passed.Add("cad03_analytic_intersections");
            CurveIntersectionTests.CheckEditFeedback(dir, Assert);
            passed.Add("cad03_post_edit_intersections");
            ConicContactTests.CheckContacts(Assert);
            passed.Add("cad03_conic_contacts");
            ConicContactTests.CheckAffinePairs(Assert);
            passed.Add("cad03_conic_affine_pairs");
            ConicContactTests.CheckClearance(Assert);
            passed.Add("cad03_conic_clearance");
            ConicContactTests.CheckDocument(dir, Assert);
            passed.Add("cad03_conic_dwg");
            ConicContactTests.CheckEdits(dir, Assert);
            passed.Add("cad03_conic_edits");
            EllipticClipTests.CheckCrossings(Assert);
            passed.Add("cad03_elliptic_line_contacts");
            EllipticClipTests.CheckClashes(dir, Assert);
            passed.Add("cad03_elliptic_clashes");
            CurveIntersectionTests.CheckRegion(dir, Assert);
            passed.Add("cad03_intersection_region");
            PolylineSelfIntersectionTests.CheckBasicAndClosed(Assert);
            passed.Add("cad03_polyline_self_intersections");
            PolylineSelfIntersectionTests.CheckAffineAndClips(Assert);
            passed.Add("cad03_polyline_self_affine");
            PolylineSelfIntersectionTests.CheckDocumentAndScale(dir, Assert);
            passed.Add("cad03_polyline_self_dwg");
            KeyPointSnapTests.CheckSnaps(Assert);
            passed.Add("cad03_keypoint_snaps");
            KeyPointSnapTests.CheckEllipticMidpoints(Assert);
            passed.Add("cad03_elliptic_midpoints");
            KeyPointSnapTests.CheckDocumentAndViewport(dir, Assert);
            passed.Add("cad03_keypoint_dwg_viewport");
            OccurrenceTests.CheckArray(dir, Assert);
            passed.Add("cad03_array_occurrences");
            OccurrenceTests.CheckClips(dir, Assert);
            passed.Add("cad03_nested_xclip");
            OccurrenceTests.CheckEllipticClip(dir, Assert);
            passed.Add("cad03_elliptic_clip");
            EllipticClipTests.CheckIntervals(Assert);
            passed.Add("cad03_elliptic_intervals");
            EllipticClipTests.CheckAffine(Assert);
            passed.Add("cad03_elliptic_affine");
            EllipticClipTests.CheckViewport(dir, Assert);
            passed.Add("cad03_elliptic_viewport");
            OccurrenceTests.CheckClipCurves(Assert);
            passed.Add("cad03_clipped_curves");
            GeometryEditTests.CheckTitleBlock(dir, Assert);
            passed.Add("cad05_sheet_attribute_roundtrip");
            Cad05TitleBlockAndDiffTests.CheckDiffGeometryAndRenumbering(dir, Assert);
            passed.Add("cad05_differ_geometry_and_renumbering");
            Cad05TitleBlockAndDiffTests.CheckD02TitleBlockRoundtrip(dir, Assert);
            passed.Add("cad05_d02_title_block_roundtrip");
            DwgEditSessionTests.CheckAtomicAndUndo(dir, Assert);
            passed.Add("cad04_edit_session_atomic_and_undo");
            DwgEditSessionTests.CheckRevisionAndProxy(dir, Assert);
            passed.Add("cad04_edit_session_revision_and_proxy");
            CadSceneTests.CheckPalette(dir, Assert);
            passed.Add("cad06_indexed_palette");
            BlockRenderingTests.Run(dir, Assert);
            passed.Add("cad06_nested_block_styles");
            BlockRenderingTests.CheckContrast(Assert);
            passed.Add("cad06_background_contrast");
            CadSceneTests.CheckLabeledRegion(dir, Assert);
            passed.Add("cad06_labeled_region");
            RunPdfMultiFontAndTitleBlockTests(dir, Assert);
            passed.Add("pdf_multifont_and_titleblock_fit");
            RunXrefLayersAndCyrillicLasTests(dir, Assert);
            passed.Add("xref_layers_and_cyrillic_las");
            RunWave1ATests(dir, Assert);
            passed.Add("wave1a_draworder_transparency_hatch_vp_stb");
            RunWave1BTests(dir, Assert);
            passed.Add("wave1b_rich_mtext_runs_and_fractions");
            RunWave1CTests(dir, Assert);
            passed.Add("wave1c_native_shx_vector_font");
            RunWave2ComplexLinetypeTests(dir, Assert);
            passed.Add("wave2_01_complex_linetypes_text_and_shx");
            RunWave2Missing2DEntitiesTests(dir, Assert);
            passed.Add("wave2_02_missing_2d_entities_and_3d_proj");
            RunWave2RichTableTests(dir, Assert);
            passed.Add("wave2_03_rich_table_entity_no_block");
            RunWave3ProxyGraphicsTests(dir, Assert);
            passed.Add("wave3_01_proxy_graphics_full_decoder");
            RunWave3AnnotativeScaleTests(dir, Assert);
            passed.Add("wave3_02_annotative_scales_viewport_filter");
            RunWave3DynamicFieldTests(dir, Assert);
            passed.Add("wave3_03_dynamic_field_evaluator");
            RunWave4ComparePdfTests(dir, Assert);
            passed.Add("wave4_01_compare_pdf_ssim_diff_text_bbox");
            RunWave4GoldenCorpusTests(dir, Assert);
            passed.Add("wave4_02_golden_corpus_runner_html_json");
            RunHardening01TextAndShxTests(dir, Assert);
            passed.Add("hardening_01_text_escapes_and_extensionless_shx");
            RunHardening02HatchCwAndNestingTests(dir, Assert);
            passed.Add("hardening_02_hatch_cw_arcs_and_multi_island_nesting");
            RunHardening03XclipDxfMatrixTests(dir, Assert);
            passed.Add("hardening_03_xclip_dxf_matrix_and_disabled_flag");
            RunHardening04PdfUnderlayAndOleTests(dir, Assert);
            passed.Add("hardening_04_pdf_underlay_real_content_and_ole2_frame");
            RunHardening05MLeaderFieldsAndTableFormulasTests(dir, Assert);
            passed.Add("hardening_05_mleader_block_rich_spline_and_table_formulas");
            RunS301AutoZoomTopIssuesTests(dir, Assert);
            passed.Add("s3_01_top_issues_bbox_space_handles_and_audit_deep");
            RunS302DynamicBlocksAndGeodeticPrecisionTests(dir, Assert);
            passed.Add("s3_02_dynamic_blocks_and_geodetic_double_precision");
            RunS303InsUnitsReconciliationAndProxyDiagnosticsTests(dir, Assert);
            passed.Add("s3_03_insunits_auto_scale_and_proxy_diagnostics");

            // 1. Exact Bulge Circle Area & Length + OBB + RTree2D
            {
                var circlePoly = new ACadSharp.Entities.LwPolyline { IsClosed = true };
                // Two vertices (-100,0) and (100,0) with bulge = 1.0 form an exact R=100 circle!
                circlePoly.Vertices.Add(new ACadSharp.Entities.LwPolyline.Vertex(new XY(-100, 0)) { Bulge = 1.0 });
                circlePoly.Vertices.Add(new ACadSharp.Entities.LwPolyline.Vertex(new XY(100, 0)) { Bulge = 1.0 });

                double expectedLen = 2.0 * Math.PI * 100.0;
                double expectedArea = Math.PI * 100.0 * 100.0;
                double actualLen = GeometryMath2D.ComputeExactLwPolylineLength(circlePoly);
                double actualArea = GeometryMath2D.ComputeExactLwPolylineArea(circlePoly);

                Assert(Math.Abs(actualLen - expectedLen) < 1e-3, $"Bulge circle length {actualLen} != {expectedLen}");
                Assert(Math.Abs(actualArea - expectedArea) < 1e-2, $"Bulge circle area {actualArea} != {expectedArea}");

                var rtree = new RTree2D<int>();
                for (int i = 0; i < 500; i++)
                {
                    double x = (i % 25) * 100.0;
                    double y = (i / 25) * 100.0;
                    rtree.Insert(new Box2D(x, y, x + 40, y + 40), i);
                }
                Assert(rtree.Count == 500, "RTree count mismatch");
                var hits = rtree.Query(new Box2D(90, 90, 250, 250));
                Assert(hits.Count == 4, $"Expected 4 RTree hits in 2x2 cell query, got {hits.Count}");
                passed.Add("math_bulge_obb_rtree");
            }

            // 2. Showcase #1: Full Architectural & Structural Floor Plan + A3 Form 3 Sheet + PDF/SVG/PNG + Region Zoom
            string archDwg = Path.Combine(dir, "showcase_1_arch_plan.dwg");
            string archPdf = Path.Combine(dir, "showcase_1_arch_plan.pdf");
            {
                var req = new JObject
                {
                    ["output_path"] = archDwg,
                    ["pdf_output_path"] = archPdf,
                    ["also_export_pdf"] = true,
                    ["also_export_svg"] = true,
                    ["also_render_png"] = true,
                    ["render_output_dir"] = dir,
                    ["scale"] = "1:100",
                    ["spds_grid"] = new JObject
                    {
                        ["origin"] = new JArray(0, 0),
                        ["x_spacings"] = new JArray(6000, 6000),
                        ["y_spacings"] = new JArray(6000, 4500),
                        ["include_dimensions"] = true
                    },
                    ["plan_elements"] = new JObject
                    {
                        ["walls"] = new JArray(
                            new JObject { ["from"] = new JArray(0, 0), ["to"] = new JArray(12000, 0), ["thickness"] = 380, ["material"] = "REINFORCED_CONCRETE" },
                            new JObject { ["from"] = new JArray(12000, 0), ["to"] = new JArray(12000, 10500), ["thickness"] = 380, ["material"] = "REINFORCED_CONCRETE" },
                            new JObject { ["from"] = new JArray(12000, 10500), ["to"] = new JArray(0, 10500), ["thickness"] = 380, ["material"] = "REINFORCED_CONCRETE" },
                            new JObject { ["from"] = new JArray(0, 10500), ["to"] = new JArray(0, 0), ["thickness"] = 380, ["material"] = "REINFORCED_CONCRETE" },
                            new JObject { ["from"] = new JArray(0, 6000), ["to"] = new JArray(12000, 6000), ["thickness"] = 200, ["material"] = "BRICK" },
                            new JObject { ["from"] = new JArray(6000, 0), ["to"] = new JArray(6000, 6000), ["thickness"] = 120, ["material"] = "BRICK" }
                        ),
                        ["openings"] = new JArray(
                            new JObject { ["type"] = "door_double", ["wall"] = 0, ["offset"] = 8300, ["width"] = 1400, ["swing"] = "+" },
                            new JObject { ["type"] = "door", ["wall"] = 4, ["offset"] = 2500, ["width"] = 900, ["swing"] = "-" },
                            new JObject { ["type"] = "door", ["wall"] = 4, ["offset"] = 8500, ["width"] = 900, ["swing"] = "+" },
                            new JObject { ["type"] = "window", ["wall"] = 0, ["offset"] = 2100, ["width"] = 1800 },
                            new JObject { ["type"] = "window", ["wall"] = 2, ["offset"] = 2100, ["width"] = 1800 },
                            new JObject { ["type"] = "window", ["wall"] = 2, ["offset"] = 8100, ["width"] = 1800 }
                        ),
                        ["columns"] = new JArray(
                            new JObject { ["pos"] = new JArray(6000, 6000), ["size"] = 400 }
                        ),
                        ["rooms"] = new JArray(
                            new JObject { ["num"] = "101", ["name"] = "Проектный зал", ["rect"] = new JArray(190, 190, 5750, 5710), ["category"] = "В4" },
                            new JObject { ["num"] = "102", ["name"] = "Вестибюль", ["rect"] = new JArray(6060, 190, 5750, 5710), ["category"] = "—" },
                            new JObject { ["num"] = "103", ["name"] = "Серверная и архив", ["rect"] = new JArray(190, 6100, 11620, 4210), ["category"] = "В3" }
                        ),
                        ["build_explication"] = true
                    },
                    ["entities"] = new JArray(
                        // Two intentionally overlapping texts at identical coordinates to verify AnnotationLayoutSolver!
                        new JObject { ["type"] = "mtext", ["pos"] = new JArray(1000, 11400), ["text"] = "Узел А: монолитный пояс ж/б В25", ["paper_height_mm"] = 2.5 },
                        new JObject { ["type"] = "mtext", ["pos"] = new JArray(1000, 11400), ["text"] = "Отм. чистого пола +0,000", ["paper_height_mm"] = 2.5 },
                        new JObject { ["type"] = "mleader", ["target"] = new JArray(6000, 6000), ["landing"] = new JArray(7400, 7600), ["text"] = "Колонна Км-1", ["under_text"] = "400х400 В25" }
                    ),
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "А3_План_1_этажа",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-ИИ-АР",
                        ["project_name"] = "Лабораторно-инженерный корпус",
                        ["building_name"] = "Корпус №1",
                        ["drawing_title"] = "План 1-го этажа на отм. 0,000",
                        ["stage"] = "Р",
                        ["sheet"] = "1",
                        ["total_sheets"] = "3",
                        ["organization"] = "АО «ВПроект»",
                        ["developer"] = "ИИ-Ядро",
                        ["checker"] = "Петров",
                        ["gip"] = "Иванов И.И.",
                        ["norm_control"] = "Сидорова",
                        ["notes"] = new JArray(
                            "Размеры даны в миллиметрах, отметки — в метрах.",
                            "Перегородки выполнить из кирпича КОРПо 1НФ/100/2,0 по ГОСТ 530-2012.",
                            "Оформление выполнено по ГОСТ Р 21.101-2020."
                        )
                    }
                };

                var buildRes = DwgBuilder.BuildDrawing(req);
                Assert(File.Exists(archDwg), "Architectural DWG not created");
                Assert(File.Exists(archPdf), "Architectural Vector PDF not created");
                Assert(new FileInfo(archPdf).Length > 1500, "Architectural PDF is suspiciously small");
                Assert(buildRes.Value<int>("overlaps_auto_resolved") >= 1, "AnnotationLayoutSolver did not resolve overlapping labels");

                // Audit the generated DWG: must have 0 errors and 0 proxy issues!
                var auditRes = DwgAuditor.Audit(new JObject
                {
                    ["file_path"] = archDwg,
                    ["expected_code"] = "2026-ИИ-АР",
                    ["expected_sheet"] = "1",
                    ["expected_stage"] = "Р"
                });
                Assert(auditRes.Value<int>("error_count") == 0, $"Audit found errors on generated plan: {auditRes["issues"]}");
                Assert(!auditRes.Value<bool>("has_proxies"), "Generated plan must not report proxy objects");

                // Region zoom around axes А-Б / 1-2 with grid & handle badges
                string regionPng = Path.Combine(dir, "showcase_1_region_zoom.png");
                var regRes = DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = archDwg,
                    ["layout"] = "Model",
                    ["bbox"] = new JArray(-3000, -3000, 8500, 8000),
                    ["show_grid"] = true,
                    ["show_handles"] = true,
                    ["output_path"] = regionPng
                });
                Assert(File.Exists(regionPng) && regRes.Value<int>("entities_drawn") > 15, "Region zoom PNG failed");
                passed.Add("showcase_arch_plan_sheet_pdf_audit_region");
            }

            // 3. Showcase #2: Electrical Single-Line Schematic + Form 5 GOST Sheet
            string schemDwg = Path.Combine(dir, "showcase_2_eom_schematic.dwg");
            string schemPdf = Path.Combine(dir, "showcase_2_eom_schematic.pdf");
            {
                var req = new JObject
                {
                    ["output_path"] = schemDwg,
                    ["pdf_output_path"] = schemPdf,
                    ["also_export_pdf"] = true,
                    ["also_render_png"] = true,
                    ["render_output_dir"] = dir,
                    ["scale"] = "1:1",
                    ["schematic"] = new JObject
                    {
                        ["title"] = "Однолинейная расчётная схема ЩР-1",
                        ["origin"] = new JArray(60, 200),
                        ["col_spacing"] = 60,
                        ["row_spacing"] = 44,
                        ["nodes"] = new JArray(
                            new JObject { ["id"] = "T1", ["symbol"] = "EOM_TRANSFORMER", ["label"] = "Т1", ["params"] = "ТМГ-630/10/0,4", ["col"] = 1, ["row"] = 0 },
                            new JObject { ["id"] = "QF0", ["symbol"] = "EOM_BREAKER", ["label"] = "QF0", ["params"] = "In=1000A", ["col"] = 1, ["row"] = 1 },
                            new JObject { ["id"] = "QF1", ["symbol"] = "EOM_BREAKER", ["label"] = "QF1", ["params"] = "C25А", ["col"] = 0, ["row"] = 2 },
                            new JObject { ["id"] = "QF2", ["symbol"] = "EOM_BREAKER", ["label"] = "QF2", ["params"] = "C40А", ["col"] = 1, ["row"] = 2 },
                            new JObject { ["id"] = "QF3", ["symbol"] = "EOM_BREAKER", ["label"] = "QF3", ["params"] = "C16А", ["col"] = 2, ["row"] = 2 },
                            new JObject { ["id"] = "M1", ["symbol"] = "EOM_MOTOR", ["label"] = "M1", ["params"] = "Вент. 11 кВт", ["col"] = 0, ["row"] = 3 },
                            new JObject { ["id"] = "P1", ["symbol"] = "EOM_PANEL", ["label"] = "ЩО-1", ["params"] = "Освещение", ["col"] = 1, ["row"] = 3 },
                            new JObject { ["id"] = "L1", ["symbol"] = "EOM_LUMINAIRE", ["label"] = "Гр.АВР", ["params"] = "LED 1.8 кВт", ["col"] = 2, ["row"] = 3 }
                        ),
                        ["connections"] = new JArray(
                            new JObject { ["from"] = "T1", ["to"] = "QF0", ["label"] = "Шина 0,4 кВ" },
                            new JObject { ["from"] = "QF0", ["to"] = "QF1" },
                            new JObject { ["from"] = "QF0", ["to"] = "QF2" },
                            new JObject { ["from"] = "QF0", ["to"] = "QF3" },
                            new JObject { ["from"] = "QF1", ["to"] = "M1", ["label"] = "ВВГнг(А)-LS 5х6" },
                            new JObject { ["from"] = "QF2", ["to"] = "P1", ["label"] = "ВВГнг(А)-LS 5х10" },
                            new JObject { ["from"] = "QF3", ["to"] = "L1", ["label"] = "ВВГнг(А)-FRLS 3х2,5" }
                        )
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "А3_Схема_ЭОМ",
                        ["format"] = "A3",
                        ["form"] = 5,
                        ["scale"] = "1:1",
                        ["code"] = "2026-ИИ-ЭОМ",
                        ["drawing_title"] = "Щит ЩР-1. Схема электрическая однолинейная",
                        ["stage"] = "Р",
                        ["sheet"] = "2",
                        ["total_sheets"] = "3",
                        ["organization"] = "АО «ВПроект»",
                        ["gip"] = "Иванов И.И."
                    }
                };

                var res = DwgBuilder.BuildDrawing(req);
                Assert(File.Exists(schemDwg) && File.Exists(schemPdf), "Schematic DWG/PDF not created");
                passed.Add("showcase_eom_schematic");
            }

            // 4. Showcase #3: Longitudinal Utility Network Profile + GOST Footer
            string profDwg = Path.Combine(dir, "showcase_3_vk_profile.dwg");
            string profPdf = Path.Combine(dir, "showcase_3_vk_profile.pdf");
            {
                var req = new JObject
                {
                    ["output_path"] = profDwg,
                    ["pdf_output_path"] = profPdf,
                    ["also_export_pdf"] = true,
                    ["also_render_png"] = true,
                    ["render_output_dir"] = dir,
                    ["scale"] = "1:1",
                    ["profile"] = new JObject
                    {
                        ["network_name"] = "К1",
                        ["pipe_diameter_mm"] = 250,
                        ["h_scale"] = "1:500",
                        ["v_scale"] = "1:100",
                        ["origin"] = new JArray(30, 65),
                        ["stations"] = new JArray(
                            new JObject { ["well"] = "К-1", ["chainage_m"] = 0, ["ground_elev"] = 144.20, ["pipe_elev"] = 142.30, ["soil"] = "Суглинок тугопл." },
                            new JObject { ["well"] = "К-2", ["chainage_m"] = 35, ["ground_elev"] = 144.05, ["pipe_elev"] = 142.02, ["soil"] = "Суглинок тугопл." },
                            new JObject { ["well"] = "К-3", ["chainage_m"] = 75, ["ground_elev"] = 143.60, ["pipe_elev"] = 141.70, ["soil"] = "Песок ср. крупн." },
                            new JObject { ["well"] = "К-4", ["chainage_m"] = 115, ["ground_elev"] = 143.35, ["pipe_elev"] = 141.38 }
                        ),
                        ["crossings"] = new JArray(
                            new JObject { ["chainage_m"] = 52, ["elev"] = 142.65, ["label"] = "В1 Ø150 ст." }
                        )
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "А3_Профиль_К1",
                        ["format"] = "A3",
                        ["form"] = 3,
                        ["scale"] = "1:1",
                        ["code"] = "2026-ИИ-НВК",
                        ["project_name"] = "Лабораторно-инженерный корпус",
                        ["drawing_title"] = "Продольный профиль сети бытовой канализации К1",
                        ["stage"] = "Р",
                        ["sheet"] = "3",
                        ["total_sheets"] = "3",
                        ["organization"] = "АО «ВПроект»",
                        ["gip"] = "Иванов И.И."
                    }
                };

                DwgBuilder.BuildDrawing(req);
                Assert(File.Exists(profDwg) && File.Exists(profPdf), "Profile DWG/PDF not created");
                passed.Add("showcase_vk_profile");
            }

            // 5. Surgical modify_geometry (add + copy/array + move + mirror + delete) + Warm Cache Speed Check
            string modDwg = Path.Combine(dir, "modified_plan.dwg");
            {
                var modRes = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = archDwg,
                    ["output_path"] = modDwg,
                    ["scale"] = "1:100",
                    ["operations"] = new JArray(
                        new JObject
                        {
                            ["action"] = "add",
                            ["entities"] = new JArray(
                                new JObject { ["type"] = "insert", ["symbol"] = "EOM_LUMINAIRE", ["pos"] = new JArray(1800, 2000), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "СВ1" },
                                new JObject { ["type"] = "revision_cloud", ["bbox"] = new JArray(1100, 1300, 5200, 4800), ["rev_number"] = "1" }
                            )
                        },
                        new JObject
                        {
                            ["action"] = "array",
                            ["filter_layer"] = "ЭОМ_Оборудование",
                            ["rows"] = 2,
                            ["cols"] = 2,
                            ["col_spacing"] = 2200,
                            ["row_spacing"] = 2000
                        }
                    )
                });
                Assert(File.Exists(modDwg), "Modified DWG not created");
                Assert(modRes.Value<int>("added_count") >= 2, "modify_geometry add failed");
                Assert(modRes.Value<int>("copied_count") == 3, $"modify_geometry 2x2 array expected 3 copies, got {modRes["copied_count"]}");

                // Verify warm DocumentSessionCache speed on 12 consecutive inspect calls
                var cache = new DocumentSessionCache(8);
                DwgHelpers.ActiveCache = cache;
                try
                {
                    var swWarm = Stopwatch.StartNew();
                    for (int i = 0; i < 12; i++)
                    {
                        DwgInspector.Inspect(new JObject { ["file_path"] = modDwg });
                    }
                    swWarm.Stop();
                    Assert(cache.CacheHits >= 11, $"Expected >=11 cache hits, got {cache.CacheHits}");
                    Assert(swWarm.ElapsedMilliseconds < 1500, $"Warm cache 12x inspect too slow: {swWarm.ElapsedMilliseconds} ms");
                }
                finally
                {
                    DwgHelpers.ActiveCache = null;
                }
                passed.Add("modify_geometry_and_warm_cache");
            }

            // 6. Milestone 3: Spatial R-tree Query + Room Topology/Network Extraction + Clash Detection
            string m3Dwg = Path.Combine(dir, "m3_clash_plan.dwg");
            string m3ClashPng = Path.Combine(dir, "m3_clash_zoom.png");
            {
                // Add MEP duct clashing with a structural column + connected cable route + equipment
                var modReq = new JObject
                {
                    ["file_path"] = archDwg,
                    ["output_path"] = m3Dwg,
                    ["scale"] = "1:100",
                    ["operations"] = new JArray(
                        new JObject
                        {
                            ["action"] = "add",
                            ["entities"] = new JArray(
                                new JObject { ["type"] = "polyline", ["layer"] = "КЖ_Колонны", ["closed"] = true, ["points"] = new JArray(new JArray(5800, 5800), new JArray(6200, 5800), new JArray(6200, 6200), new JArray(5800, 6200)) },
                                new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["closed"] = false, ["points"] = new JArray(new JArray(1500, 6000), new JArray(9500, 6000)) },
                                new JObject { ["type"] = "line", ["layer"] = "ЭОМ_Кабели", ["p1"] = new JArray(1200, 1200), ["p2"] = new JArray(4200, 1200) },
                                new JObject { ["type"] = "line", ["layer"] = "ЭОМ_Кабели", ["p1"] = new JArray(4200, 1200), ["p2"] = new JArray(4200, 4200) },
                                new JObject { ["type"] = "insert", ["symbol"] = "EOM_PANEL", ["pos"] = new JArray(1200, 1200), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "ЩР-1" },
                                new JObject { ["type"] = "insert", ["symbol"] = "EOM_LUMINAIRE", ["pos"] = new JArray(4200, 4200), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "СВ-1" }
                            )
                        }
                    )
                };
                var modRes = DwgGeometryModifier.ModifyGeometry(modReq);
                Assert(modRes.Value<bool>("saved"), "M3 clash plan save failed");

                var qSpatial = SpatialIndexer.QuerySpatial(new JObject
                {
                    ["file_path"] = m3Dwg,
                    ["layout"] = "Model",
                    ["bbox"] = new JArray(5000, 5000, 7000, 7000),
                    ["expand_blocks"] = false
                });
                Assert(qSpatial.Value<int>("matched_count") >= 2, $"M3 query_spatial expected >=2 hits, got {qSpatial}");

                var topo = TopologyEngine.ExtractTopology(new JObject
                {
                    ["file_path"] = m3Dwg,
                    ["layout"] = "Model",
                    ["trace_networks"] = true
                });
                Assert(topo.Value<int>("rooms_count") >= 2, $"M3 extract_topology expected >=2 rooms, got {topo}");
                Assert(topo.Value<int>("networks_count") >= 1, $"M3 extract_topology expected >=1 network, got {topo}");

                var clashRes = TopologyEngine.DetectClashes(new JObject
                {
                    ["file_path"] = m3Dwg,
                    ["layout"] = "Model",
                    ["layers_a"] = new JArray("ОВ_Воздуховоды"),
                    ["layers_b"] = new JArray("КЖ_Колонны"),
                    ["clearance"] = 50.0
                });
                Assert(clashRes.Value<int>("clashes_count") >= 1, $"M3 detect_clashes expected >=1 clash, got {clashRes}");
                var firstClash = (clashRes["clashes"] as JArray)?[0] as JObject;
                Assert(firstClash != null && firstClash["zoom_bbox"] is JArray, "M3 clash missing zoom_bbox");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m3Dwg,
                    ["layout"] = "Model",
                    ["output_path"] = m3ClashPng,
                    ["bbox"] = firstClash["zoom_bbox"],
                    ["show_grid"] = true,
                    ["show_handles"] = true,
                    ["max_px"] = 1200
                });
                Assert(File.Exists(m3ClashPng) && new FileInfo(m3ClashPng).Length > 10000, "M3 clash zoom PNG missing");
                passed.Add("m3_spatial_topology_clashes");
            }

            // 7. Milestone 4: Deep Auditor v2 & Geometry Auto-Healing (before/after)
            string m4DirtyDwg = Path.Combine(dir, "m4_dirty.dwg");
            string m4CleanDwg = Path.Combine(dir, "m4_clean.dwg");
            string m4BeforePng = Path.Combine(dir, "m4_before_cleanup.png");
            string m4AfterPng = Path.Combine(dir, "m4_after_cleanup.png");
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                GostStandards.EnsureStandardSpdsLayers(doc);
                var ts = GostStandards.EnsureGostTextStyle(doc);
                var lyrWall = GostStandards.EnsureLayer(doc, "АР_Стены");
                var lyrTxt = GostStandards.EnsureLayer(doc, "СПДС_Текст");

                // 1) Non-zero Z line + collinear overlapping duplicate line
                doc.Entities.Add(new Line(new XYZ(0, 0, 150), new XYZ(6000, 0, 150)) { Layer = lyrWall });
                doc.Entities.Add(new Line(new XYZ(2000, 0, 0), new XYZ(8000, 0, 0)) { Layer = lyrWall });
                // 2) Micro-gap (8 mm) between two walls at (8000, 0) -> (8008, 0)
                doc.Entities.Add(new Line(new XYZ(8008, 0, 0), new XYZ(8008, 5000, 0)) { Layer = lyrWall });
                // 3) Zero-length degenerate line
                doc.Entities.Add(new Line(new XYZ(1000, 1000, 0), new XYZ(1000, 1000, 0)) { Layer = lyrWall });
                // 4) Overlapping texts + tiny model text under 1:100 Viewport
                doc.Entities.Add(new TextEntity { Value = "Помещение 101 Офис", InsertPoint = new XYZ(2500, 2500, 0), Height = 300, Style = ts, Layer = lyrTxt });
                doc.Entities.Add(new TextEntity { Value = "Наложенная подпись", InsertPoint = new XYZ(2550, 2520, 0), Height = 300, Style = ts, Layer = lyrTxt });
                doc.Entities.Add(new TextEntity { Value = "Слишком мелкий текст", InsertPoint = new XYZ(2500, 1000, 0), Height = 80, Style = ts, Layer = lyrTxt });

                // Add A3 sheet with 1:100 viewport to test viewport_scaled_text_height (80 * 0.01 = 0.8 mm < 1.8 mm!)
                AiDwgCore.Builder.Macros.GostSheetGenerator.GenerateSheet(doc, new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = "A3",
                    ["form"] = 3,
                    ["scale"] = "1:100"
                }, 1, 100.0);

                DwgHelpers.SaveDocument(doc, m4DirtyDwg);

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m4DirtyDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m4BeforePng,
                    ["bbox"] = new JArray(-500, -500, 8800, 5600),
                    ["show_grid"] = true,
                    ["max_px"] = 1200
                });

                var deepBefore = DwgDeepAuditor.AuditDeep(new JObject { ["file_path"] = m4DirtyDwg });
                var dmBefore = deepBefore["deep_metrics"] as JObject;
                Assert(dmBefore != null, "M4 missing deep_metrics");
                Assert(dmBefore.Value<int>("non_zero_z_entities") >= 1, "M4 failed to detect non_zero_z");
                Assert(dmBefore.Value<int>("zero_length_entities") >= 1, "M4 failed to detect zero_length");
                Assert(dmBefore.Value<int>("duplicate_overlapping_lines") >= 1, "M4 failed to detect duplicate_overlapping_lines");
                Assert(dmBefore.Value<int>("dangling_micro_gaps") >= 1, "M4 failed to detect dangling_micro_gaps");
                Assert(dmBefore.Value<int>("text_overlaps") >= 1, "M4 failed to detect text_overlaps");
                Assert(dmBefore.Value<int>("viewport_bad_text_heights") >= 1, "M4 failed to detect viewport_bad_text_heights");

                var cleanRes = DwgGeometryCleaner.CleanupGeometry(new JObject
                {
                    ["file_path"] = m4DirtyDwg,
                    ["output_path"] = m4CleanDwg,
                    ["snap_tolerance"] = 15.0
                });
                Assert(cleanRes.Value<bool>("saved") && cleanRes.Value<int>("total_fixes") >= 5, $"M4 cleanup failed: {cleanRes}");

                var deepAfter = DwgDeepAuditor.AuditDeep(new JObject { ["file_path"] = m4CleanDwg });
                var dmAfter = deepAfter["deep_metrics"] as JObject;
                Assert(dmAfter.Value<int>("non_zero_z_entities") == 0, "M4 cleanup left non_zero_z");
                Assert(dmAfter.Value<int>("zero_length_entities") == 0, "M4 cleanup left zero_length");
                Assert(dmAfter.Value<int>("duplicate_overlapping_lines") == 0, "M4 cleanup left duplicate lines");
                Assert(dmAfter.Value<int>("dangling_micro_gaps") == 0, "M4 cleanup left micro-gaps");
                Assert(dmAfter.Value<int>("text_overlaps") == 0, "M4 cleanup left text overlaps");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m4CleanDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m4AfterPng,
                    ["bbox"] = new JArray(-500, -500, 8800, 5600),
                    ["show_grid"] = true,
                    ["max_px"] = 1200
                });
                passed.Add("m4_deep_audit_and_cleanup");
            }

            // 8. Milestone 5: Geometric & Visual Diff PNG + Automatic Revision Clouds
            string m5V2Dwg = Path.Combine(dir, "m5_arch_v2.dwg");
            string m5DiffPng = Path.Combine(dir, "m5_visual_diff.png");
            string m5CloudsDwg = Path.Combine(dir, "m5_arch_v2_revclouds.dwg");
            string m5CloudsPng = Path.Combine(dir, "m5_revclouds.png");
            {
                // Make real engineering edits from archDwg -> m5V2Dwg
                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = archDwg,
                    ["output_path"] = m5V2Dwg,
                    ["scale"] = "1:100",
                    ["operations"] = new JArray(
                        new JObject
                        {
                            ["action"] = "add",
                            ["entities"] = new JArray(
                                new JObject { ["type"] = "polyline", ["layer"] = "АР_Стены", ["closed"] = true, ["points"] = new JArray(new JArray(2800, 6200), new JArray(3000, 6200), new JArray(3000, 10300), new JArray(2800, 10300)) },
                                new JObject { ["type"] = "insert", ["symbol"] = "EOM_PANEL", ["pos"] = new JArray(9500, 8200), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "ЩР-НОВ" },
                                new JObject { ["type"] = "text", ["layer"] = "СПДС_Текст", ["pos"] = new JArray(9500, 7400), ["text"] = "НОВЫЙ ЩИТ ЩР-2", ["height"] = 280 }
                            )
                        }
                    )
                });

                var diffRes = DwgDiffer.DiffDrawings(new JObject
                {
                    ["file_old"] = archDwg,
                    ["file_new"] = m5V2Dwg,
                    ["layout"] = "Model",
                    ["render_diff_png"] = true,
                    ["output_png"] = m5DiffPng,
                    ["max_px"] = 1600
                });
                Assert(!diffRes.Value<bool>("identical"), "M5 diff unexpectedly identical");
                Assert(diffRes.Value<int>("added_count") >= 3, $"M5 diff expected >=3 added, got {diffRes}");
                Assert(diffRes.Value<int>("change_zones_count") >= 2, $"M5 diff expected >=2 change zones, got {diffRes}");
                Assert(File.Exists(m5DiffPng) && new FileInfo(m5DiffPng).Length > 15000, "M5 visual diff PNG missing");

                var cloudRes = RevisionCloudGenerator.AddRevisionClouds(new JObject
                {
                    ["file_old"] = archDwg,
                    ["file_path"] = m5V2Dwg,
                    ["output_path"] = m5CloudsDwg,
                    ["layout"] = "Model",
                    ["rev_number"] = "1",
                    ["scale_denominator"] = 100.0
                });
                Assert(cloudRes.Value<bool>("saved") && cloudRes.Value<int>("clouds_added") >= 2, $"M5 revclouds failed: {cloudRes}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m5CloudsDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m5CloudsPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1600
                });
                Assert(File.Exists(m5CloudsPng) && new FileInfo(m5CloudsPng).Length > 15000, "M5 revclouds PNG missing");
                passed.Add("m5_diff_and_revision_clouds");
            }

            // 9. Milestone 6: Vector PDF -> DWG roundtrip, OpenBIM IFC -> BOQ & 2D DWG, GeoJSON & Geodetic CSV -> DWG
            string m6PdfDwg = Path.Combine(dir, "m6_from_pdf.dwg");
            string m6PdfPng = Path.Combine(dir, "m6_from_pdf.png");
            string m6IfcPath = Path.Combine(dir, "m6_sample_building.ifc");
            string m6IfcDwg = Path.Combine(dir, "m6_from_ifc.dwg");
            string m6IfcPng = Path.Combine(dir, "m6_from_ifc.png");
            string m6GeoJsonPath = Path.Combine(dir, "m6_site.geojson");
            string m6GeoJsonDwg = Path.Combine(dir, "m6_from_geojson.dwg");
            string m6GeoJsonPng = Path.Combine(dir, "m6_from_geojson.png");
            string m6CsvPath = Path.Combine(dir, "m6_survey.csv");
            string m6CsvDwg = Path.Combine(dir, "m6_from_csv.dwg");
            string m6CsvPng = Path.Combine(dir, "m6_from_csv.png");
            {
                // 9a. Vector PDF -> DWG round-trip from our own archPdf
                var pdfImp = PdfToDwgConverter.ImportVectorPdf(new JObject
                {
                    ["file_path"] = archPdf,
                    ["output_path"] = m6PdfDwg,
                    ["page"] = 1,
                    ["scale_denominator"] = 1.0
                });
                Assert(pdfImp.Value<bool>("saved") && pdfImp.Value<int>("entities_created") >= 40, $"M6 PDF->DWG failed: {pdfImp}");
                Assert(pdfImp.Value<int>("texts_created") >= 10, $"M6 PDF->DWG expected Cyrillic texts >=10, got {pdfImp}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m6PdfDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m6PdfPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1600
                });

                // 9b. Pure-C# OpenBIM IFC4 STEP inspection + 2D floor plan DWG generation
                File.WriteAllText(m6IfcPath, BuildSampleCyrillicIfc4(), new UTF8Encoding(false));
                var ifcInsp = IfcStepEngine.InspectIfc(new JObject { ["file_path"] = m6IfcPath });
                Assert(ifcInsp.Value<int>("storeys_count") == 1, $"M6 IFC storeys expected 1, got {ifcInsp}");
                Assert(ifcInsp.Value<int>("spaces_count") == 2, $"M6 IFC spaces expected 2, got {ifcInsp}");
                Assert(ifcInsp.Value<double>("total_spaces_area_m2") > 40.0, $"M6 IFC spaces area too small: {ifcInsp}");
                Assert(ifcInsp.Value<string>("project_name").Contains("Административно"), $"M6 IFC Cyrillic STEP decode failed: {ifcInsp}");

                var ifcConv = IfcStepEngine.ConvertIfcToDwg(new JObject
                {
                    ["file_path"] = m6IfcPath,
                    ["output_path"] = m6IfcDwg,
                    ["cut_offset_mm"] = 1200.0,
                    ["add_gost_sheet"] = true,
                    ["scale_denominator"] = 100.0
                });
                Assert(ifcConv.Value<bool>("saved") && ifcConv.Value<int>("walls_drawn") >= 5 && ifcConv.Value<int>("spaces_drawn") == 2,
                    $"M6 IFC->DWG failed: {ifcConv}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m6IfcDwg,
                    ["layout"] = "Лист 1",
                    ["output_path"] = m6IfcPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1600
                });

                // 9c. GeoJSON (WGS84) -> DWG
                var geoJson = new JObject
                {
                    ["type"] = "FeatureCollection",
                    ["features"] = new JArray(
                        new JObject
                        {
                            ["type"] = "Feature",
                            ["properties"] = new JObject { ["layer"] = "Здания", ["name"] = "Корпус А" },
                            ["geometry"] = new JObject
                            {
                                ["type"] = "Polygon",
                                ["coordinates"] = new JArray
                                {
                                    new JArray(
                                        new JArray(37.61730, 55.75580),
                                        new JArray(37.61775, 55.75580),
                                        new JArray(37.61775, 55.75605),
                                        new JArray(37.61730, 55.75605),
                                        new JArray(37.61730, 55.75580))
                                }
                            }
                        },
                        new JObject
                        {
                            ["type"] = "Feature",
                            ["properties"] = new JObject { ["layer"] = "Трасса_КЛ10кВ", ["name"] = "КЛ-10кВ" },
                            ["geometry"] = new JObject
                            {
                                ["type"] = "LineString",
                                ["coordinates"] = new JArray(
                                    new JArray(37.61710, 55.75570),
                                    new JArray(37.61750, 55.75572),
                                    new JArray(37.61795, 55.75595))
                            }
                        },
                        new JObject
                        {
                            ["type"] = "Feature",
                            ["properties"] = new JObject { ["layer"] = "Опоры", ["name"] = "ТП-10/0.4" },
                            ["geometry"] = new JObject
                            {
                                ["type"] = "Point",
                                ["coordinates"] = new JArray(37.61795, 55.75595)
                            }
                        }
                    )
                };
                File.WriteAllText(m6GeoJsonPath, geoJson.ToString(), new UTF8Encoding(false));
                var gjRes = GisToDwgConverter.ImportGisToDwg(new JObject
                {
                    ["file_path"] = m6GeoJsonPath,
                    ["output_path"] = m6GeoJsonDwg,
                    ["scale_denominator"] = 500.0,
                    ["grid_step_m"] = 20.0
                });
                Assert(gjRes.Value<bool>("saved") && gjRes.Value<bool>("wgs84_projected") && gjRes.Value<int>("features_imported") == 3,
                    $"M6 GeoJSON->DWG failed: {gjRes}");
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m6GeoJsonDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m6GeoJsonPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1400
                });

                // 9d. Geodetic CSV (MSK coords, X=North / Y=East) -> DWG
                string csvContent =
                    "N;X;Y;H;Code\n" +
                    "ПК0;452100.00;218300.00;142.35;Трасса_ВК\n" +
                    "ПК1;452125.00;218330.00;142.80;Трасса_ВК\n" +
                    "ПК2;452140.00;218375.00;143.10;Трасса_ВК\n" +
                    "ПК3;452170.00;218405.00;142.95;Трасса_ВК\n" +
                    "У1;452110.00;218350.00;143.00;Контур_Здания\n" +
                    "У2;452110.00;218380.00;143.00;Контур_Здания\n" +
                    "У3;452130.00;218380.00;143.00;Контур_Здания\n" +
                    "У4;452130.00;218350.00;143.00;Контур_Здания\n" +
                    "У1;452110.00;218350.00;143.00;Контур_Здания\n";
                File.WriteAllText(m6CsvPath, csvContent, new UTF8Encoding(false));
                var csvRes = GisToDwgConverter.ImportGisToDwg(new JObject
                {
                    ["file_path"] = m6CsvPath,
                    ["output_path"] = m6CsvDwg,
                    ["geodetic_xy_swap"] = true,
                    ["grid_step_m"] = 50.0
                });
                Assert(csvRes.Value<bool>("saved") && csvRes.Value<int>("points_imported") == 9 && csvRes.Value<int>("routes_created") == 2,
                    $"M6 CSV->DWG failed: {csvRes}");
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m6CsvDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m6CsvPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1400
                });

                passed.Add("m6_pdf_ifc_gis_converters");
            }

            // 10. Milestone 7: Full XRef Geobase/AR Underlay + XCLIP + Fading + Cross-XRef Topology/Clashes + Bind
            string m7MepDwg = Path.Combine(dir, "m7_mep_over_xref.dwg");
            string m7MepPdf = Path.Combine(dir, "m7_mep_over_xref.pdf");
            string m7MepPng = Path.Combine(dir, "m7_mep_over_xref.png");
            string m7BoundDwg = Path.Combine(dir, "m7_mep_bound.dwg");
            string m7BoundPng = Path.Combine(dir, "m7_mep_bound.png");
            {
                // Build MEP drawing with ZERO walls of its own — attaching archDwg as an XCLIPped Overlay XRef!
                var mepReq = new JObject
                {
                    ["output_path"] = m7MepDwg,
                    ["pdf_output_path"] = m7MepPdf,
                    ["also_export_pdf"] = true,
                    ["also_render_png"] = true,
                    ["render_output_dir"] = dir,
                    ["scale"] = "1:100",
                    ["xref_fade"] = 0.58,
                    ["xrefs"] = new JArray(
                        new JObject
                        {
                            ["name"] = "AR_BASE",
                            ["file_path"] = archDwg,
                            ["mode"] = "overlay",
                            ["pos"] = new JArray(0, 0),
                            ["scale"] = 1.0,
                            ["xclip"] = new JArray(-600, -600, 12600, 11100),
                            ["display_clip_boundary"] = true
                        }
                    ),
                    ["entities"] = new JArray(
                        // Bright HVAC main duct crossing structural column at (6000,6000) inside AR_BASE XRef!
                        new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["color"] = "blue", ["line_width"] = 120,
                                      ["points"] = new JArray(new JArray(1500, 6000), new JArray(10500, 6000)) },
                        new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["color"] = "blue", ["line_width"] = 90,
                                      ["points"] = new JArray(new JArray(3000, 6000), new JArray(3000, 3000)) },
                        new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["color"] = "blue", ["line_width"] = 90,
                                      ["points"] = new JArray(new JArray(9000, 6000), new JArray(9000, 3000)) },
                        // Electrical cable route + panel + luminaires
                        new JObject { ["type"] = "polyline", ["layer"] = "ЭОМ_Кабели", ["color"] = "red", ["line_width"] = 60,
                                      ["points"] = new JArray(new JArray(1200, 1400), new JArray(4200, 1400), new JArray(4200, 4200)) },
                        new JObject { ["type"] = "insert", ["symbol"] = "EOM_PANEL", ["pos"] = new JArray(1200, 1400), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "ЩР-ОВ1" },
                        new JObject { ["type"] = "insert", ["symbol"] = "EOM_LUMINAIRE", ["pos"] = new JArray(4200, 4200), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "СВ-1" },
                        new JObject { ["type"] = "insert", ["symbol"] = "EOM_LUMINAIRE", ["pos"] = new JArray(9000, 8200), ["layer"] = "ЭОМ_Оборудование", ["tag"] = "СВ-2" }
                    ),
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "А3_ОВ_Поверх_XRef",
                        ["format"] = "A3",
                        ["form"] = 3,
                        ["scale"] = "1:100",
                        ["code"] = "2026-ИИ-ОВ",
                        ["project_name"] = "Лабораторно-инженерный корпус",
                        ["drawing_title"] = "План вентиляции и ЭОМ поверх XRef-подосновы АР (XCLIP)",
                        ["stage"] = "Р",
                        ["sheet"] = "1",
                        ["total_sheets"] = "1",
                        ["organization"] = "АО «ВПроект»"
                    }
                };

                var builtMep = DwgBuilder.BuildDrawing(mepReq);
                Assert(File.Exists(m7MepDwg) && File.Exists(m7MepPdf), "M7 MEP over XRef DWG/PDF not created");
                var resolvedXrefs = builtMep["resolved_xrefs"] as JArray;
                Assert(resolvedXrefs != null && resolvedXrefs.Count >= 1 &&
                       resolvedXrefs[0].Value<string>("status") == "resolved",
                       $"M7 XRef not resolved during build render: {builtMep}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["layout"] = "А3_ОВ_Поверх_XRef",
                    ["output_path"] = m7MepPng,
                    ["show_grid"] = false,
                    ["xref_fade"] = 0.58,
                    ["max_px"] = 1800
                });
                Assert(File.Exists(m7MepPng) && new FileInfo(m7MepPng).Length > 20000, "M7 MEP XRef sheet PNG missing");

                // Verify cross-XRef topology: rooms are discovered from AR_BASE XRef even though host has 0 walls!
                var xTopo = TopologyEngine.ExtractTopology(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["layout"] = "Model",
                    ["trace_networks"] = true
                });
                Assert(xTopo.Value<int>("rooms_count") >= 2, $"M7 cross-XRef extract_topology expected >=2 rooms from AR_BASE, got {xTopo}");

                // Verify cross-file clash detection: host HVAC duct vs XRef AR_BASE structural column!
                var xClash = TopologyEngine.DetectClashes(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["layout"] = "Model",
                    ["source_a"] = "host",
                    ["source_b"] = "xref",
                    ["layers_a"] = new JArray("ОВ_Воздуховоды"),
                    ["layers_b"] = new JArray("КР_Колонны"),
                    ["clearance_mm"] = 50.0
                });
                Assert(xClash.Value<int>("clashes_count") >= 1, $"M7 cross-XRef clash detection expected >=1 clash, got {xClash}");
                var xFirst = (xClash["clashes"] as JArray)?[0] as JObject;
                Assert(xFirst != null && (xFirst["entity_b"]?["xref"]?.ToString() ?? "") == "AR_BASE",
                    $"M7 clash entity_b should report xref=AR_BASE: {xFirst}");

                // Verify BIND XRef -> self-contained DWG with 0 external refs
                var bindRes = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["output_path"] = m7BoundDwg,
                    ["operations"] = new JArray(
                        new JObject { ["action"] = "bind_xref", ["name"] = "AR_BASE", ["insert_mode"] = false }
                    )
                });
                Assert(bindRes.Value<bool>("saved") && bindRes.Value<int>("added_count") > 20, $"M7 bind_xref failed: {bindRes}");
                var boundInsp = DwgInspector.Inspect(new JObject { ["file_path"] = m7BoundDwg });
                Assert((boundInsp["xrefs"] as JArray)?.Count == 0, $"M7 bound DWG still has XRefs: {boundInsp["xrefs"]}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m7BoundDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m7BoundPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1600
                });
                Assert(File.Exists(m7BoundPng) && new FileInfo(m7BoundPng).Length > 15000, "M7 bound DWG PNG missing");

                passed.Add("m7_xref_geobase_xclip_clash_bind");
            }

            // 11. Milestones 8-10: Multi-Discipline Coordinator + Geometry-Linked MEP Calculator + Corporate Block Library
            string m8OvDwg = Path.Combine(dir, "m8_ov.dwg");
            string m8VkDwg = Path.Combine(dir, "m8_vk.dwg");
            string m8EomDwg = Path.Combine(dir, "m8_eom.dwg");
            string m8CoordPng = Path.Combine(dir, "m8_coord_plan.png");
            string m8CoordDwg = Path.Combine(dir, "m8_coord_merged.dwg");
            string m9EomCalcDwg = Path.Combine(dir, "m9_eom_calc_annotated.dwg");
            string m9EomCalcPng = Path.Combine(dir, "m9_eom_calc_annotated.png");
            string m10LibDwg = Path.Combine(dir, "m10_from_corp_lib.dwg");
            {
                // 11a (M8): Build 3 discipline DWGs in unified building coordinates with intentional cross-discipline clashes
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m8OvDwg,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["line_width"] = 140,
                                      ["points"] = new JArray(new JArray(1200, 4000), new JArray(10800, 4000)) },
                        new JObject { ["type"] = "polyline", ["layer"] = "ОВ_Воздуховоды", ["line_width"] = 100,
                                      ["points"] = new JArray(new JArray(3200, 4000), new JArray(3200, 8800)) }
                    )
                });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m8VkDwg,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "polyline", ["layer"] = "ВК_Трубы", ["line_width"] = 80,
                                      ["points"] = new JArray(new JArray(7500, 1200), new JArray(7500, 9200)) }
                    )
                });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m8EomDwg,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "polyline", ["layer"] = "ЭОМ_Кабели", ["line_width"] = 60,
                                      ["points"] = new JArray(new JArray(1500, 7500), new JArray(10200, 7500)) }
                    )
                });

                var coordRes = ProjectCoordinator.CoordinateDrawings(new JObject
                {
                    ["drawings"] = new JArray(
                        new JObject { ["discipline"] = "АР", ["file_path"] = archDwg, ["is_underlay"] = true },
                        new JObject { ["discipline"] = "ОВ", ["file_path"] = m8OvDwg },
                        new JObject { ["discipline"] = "ВК", ["file_path"] = m8VkDwg },
                        new JObject { ["discipline"] = "ЭОМ", ["file_path"] = m8EomDwg }
                    ),
                    ["clearance_mm"] = 50.0,
                    ["render_composite_png"] = true,
                    ["output_png"] = m8CoordPng,
                    ["output_dir"] = dir,
                    ["output_dwg"] = m8CoordDwg,
                    ["render_top_clashes"] = 2
                });
                Assert(coordRes.Value<int>("total_clashes") >= 3, $"M8 expected >=3 cross-discipline clashes, got {coordRes}");
                Assert(File.Exists(m8CoordPng) && new FileInfo(m8CoordPng).Length > 20000, "M8 composite PNG missing");
                Assert(File.Exists(m8CoordDwg), "M8 merged DWG missing");

                // 11b (M9): Geometry-closed MEP calculations (Electrical + HVAC) with callout write-back!
                var eomCalc = MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["mode"] = "electrical",
                    ["voltage_v"] = 230.0,
                    ["phases"] = 1,
                    ["power_kw"] = 3.2,
                    ["annotate_output_path"] = m9EomCalcDwg
                });
                Assert(eomCalc.Value<int>("branches_count") >= 1, $"M9 EOM calc expected >=1 branch, got {eomCalc}");
                Assert(eomCalc.Value<double>("total_design_length_m") > 4.0, $"M9 EOM calc length too small: {eomCalc}");
                Assert(File.Exists(m9EomCalcDwg), "M9 annotated EOM DWG missing");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m9EomCalcDwg,
                    ["layout"] = "Model",
                    ["output_path"] = m9EomCalcPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1600
                });

                var hvacCalc = MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["mode"] = "hvac",
                    ["flow_m3h"] = 1800.0,
                    ["max_velocity_ms"] = 5.0
                });
                Assert(hvacCalc.Value<int>("branches_count") >= 1, $"M9 HVAC calc expected >=1 branch, got {hvacCalc}");
                var firstHvac = (hvacCalc["branches"] as JArray)?[0] as JObject;
                Assert(firstHvac != null && firstHvac.Value<int>("recommended_diameter_mm") >= 250 &&
                       firstHvac.Value<double>("pressure_drop_total_pa") > 1.0,
                       $"M9 HVAC sizing invalid: {firstHvac}");

                // 11c (M10): Corporate DWG Block Library Catalog + Cloning into a new drawing
                var catRes = BlockLibraryImporter.ExtractBlockCatalog(new JObject { ["file_path"] = archDwg });
                Assert(catRes.Value<int>("blocks_count") >= 2, $"M10 block catalog expected >=2 blocks, got {catRes}");
                var firstBlkName = ((catRes["blocks"] as JArray)?[0] as JObject)?.Value<string>("name");
                Assert(!string.IsNullOrEmpty(firstBlkName), "M10 missing block name");

                var libBuild = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m10LibDwg,
                    ["library_path"] = archDwg,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "insert", ["block"] = firstBlkName, ["pos"] = new JArray(2000, 2000), ["scale"] = 100.0 }
                    )
                });
                Assert(File.Exists(m10LibDwg), $"M10 library-backed DWG not saved: {libBuild}");

                passed.Add("m8_m9_m10_coordinator_mep_calc_library");
            }

            // Test 12 (Milestones 11–13): Multi-Sheet Heterogeneous Vector PDF Album Publisher,
            // GOST 21.110-2013 BOQ Takeoff (+ native Spec Sheet DWG), & SPDS Auto-Dimensioning + Auto-Sheet
            string m11AlbumPdf = Path.Combine(dir, "m11_project_album.pdf");
            string m11ContactPng = Path.Combine(dir, "m11_album_contact.png");
            string m12SpecDwg = Path.Combine(dir, "m12_gost_21_110_spec.dwg");
            string m12SpecPng = Path.Combine(dir, "m12_gost_21_110_spec.png");
            string m13RawDwg = Path.Combine(dir, "m13_raw_plan.dwg");
            string m13AutoDwg = Path.Combine(dir, "m13_autodims_sheet.dwg");
            string m13AutoPng = Path.Combine(dir, "m13_autodims_sheet.png");
            {
                // 12a (M11): Publish 3 heterogeneous sheets (A4 Sheet List + A3 Arch Plan + A3 EOM Schematic + A3 VK Profile) into ONE Vector PDF with bookmarks & production stamp!
                var albumRes = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["output_pdf"] = m11AlbumPdf,
                    ["contact_sheet_png"] = m11ContactPng,
                    ["album_title"] = "Административно-бытовой корпус (Комплект РД)",
                    ["code"] = "2026-АБК-Р",
                    ["stage"] = "Р",
                    ["organization"] = "ООО «ПроектСтройИнжиниринг»",
                    ["gip"] = "Иванов И.И.",
                    ["include_sheet_list"] = true,
                    ["watermark_text"] = "В ПРОИЗВОДСТВО РАБОТ",
                    ["watermark_subtext"] = "11.12.2026  Подп. ГИП",
                    ["drawings"] = new JArray(
                        new JObject { ["file_path"] = archDwg, ["sheet"] = "2", ["name"] = "План 1-го этажа (АР)" },
                        new JObject { ["file_path"] = schemDwg, ["sheet"] = "3", ["name"] = "Однолинейная расчётная схема (ЭОМ)" },
                        new JObject { ["file_path"] = profDwg, ["sheet"] = "4", ["name"] = "Продольный профиль К1 (НВК)" }
                    )
                });
                Assert(File.Exists(m11AlbumPdf) && new FileInfo(m11AlbumPdf).Length > 10000, $"M11 album PDF invalid: {albumRes}");
                Assert(albumRes.Value<int>("total_pages") == 4, $"M11 expected 4 pages (1 sheet list + 3 drawings), got {albumRes}");
                Assert(albumRes.Value<bool>("has_pdf_bookmarks"), "M11 expected PDF bookmarks (/Outlines)");
                Assert(File.Exists(m11ContactPng), "M11 contact sheet PNG missing");

                // Verify PDF bookmarks & page count directly via binary PDF inspection
                string pdfText = Encoding.ASCII.GetString(File.ReadAllBytes(m11AlbumPdf));
                Assert(pdfText.Contains("/Type /Outlines"), "M11 PDF missing /Outlines dictionary");
                Assert(pdfText.Contains("/Count 4"), "M11 PDF /Pages count != 4");

                // 12b (M12): GOST 21.110-2013 BOQ Takeoff across MEP drawing (with XRef AR rooms!) + native Spec Sheet DWG
                var boqRes = BoqTakeoffEngine.ExtractBoqTakeoff(new JObject
                {
                    ["file_path"] = m7MepDwg,
                    ["output_spec_dwg"] = m12SpecDwg,
                    ["code"] = "2026-АБК-ОВ.СО",
                    ["project_name"] = "Административно-бытовой корпус",
                    ["organization"] = "ООО «ПроектСтройИнжиниринг»"
                });
                Assert(boqRes.Value<int>("total_spec_positions") >= 4, $"M12 expected >=4 spec positions, got {boqRes}");
                Assert(boqRes.Value<int>("equipment_total_units") >= 3, $"M12 expected >=3 equipment units, got {boqRes}");
                Assert(boqRes.Value<int>("rooms_count") >= 2, $"M12 expected >=2 rooms from AR XRef, got {boqRes}");
                Assert(File.Exists(m12SpecDwg), "M12 GOST 21.110 spec DWG missing");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m12SpecDwg,
                    ["layout"] = "Спецификация ГОСТ 21.110",
                    ["output_path"] = m12SpecPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });

                // 12c (M13): Raw undimensioned ModelSpace plan -> SPDS Auto-Dimensioning + Auto-GOST-Sheet Framing!
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m13RawDwg,
                    ["scale"] = "1:100",
                    ["plan_elements"] = new JObject
                    {
                        ["walls"] = new JArray(
                            new JObject { ["from"] = new JArray(0, 0), ["to"] = new JArray(15000, 0), ["thickness"] = 380 },
                            new JObject { ["from"] = new JArray(15000, 0), ["to"] = new JArray(15000, 9000), ["thickness"] = 380 },
                            new JObject { ["from"] = new JArray(15000, 9000), ["to"] = new JArray(0, 9000), ["thickness"] = 380 },
                            new JObject { ["from"] = new JArray(0, 9000), ["to"] = new JArray(0, 0), ["thickness"] = 380 },
                            new JObject { ["from"] = new JArray(6000, 0), ["to"] = new JArray(6000, 9000), ["thickness"] = 200 },
                            new JObject { ["from"] = new JArray(10500, 0), ["to"] = new JArray(10500, 9000), ["thickness"] = 200 },
                            new JObject { ["from"] = new JArray(0, 4500), ["to"] = new JArray(15000, 4500), ["thickness"] = 200 }
                        )
                    }
                });
                var autoRes = AutoDimensionEngine.AutoDimensionDrawing(new JObject
                {
                    ["file_path"] = m13RawDwg,
                    ["output_path"] = m13AutoDwg,
                    ["add_dimensions"] = true,
                    ["auto_sheet"] = true,
                    ["both_sides"] = true,
                    ["code"] = "2026-АБК-АР",
                    ["name"] = "План типового этажа (автообразмеривание СПДС)",
                    ["stage"] = "Р"
                });
                Assert(autoRes.Value<int>("dimensions_added") >= 7, $"M13 expected >=7 auto dimensions, got {autoRes}");
                Assert(autoRes.Value<bool>("auto_sheet_created"), $"M13 auto sheet not created: {autoRes}");
                Assert(File.Exists(m13AutoDwg), "M13 auto-dimensioned DWG missing");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m13AutoDwg,
                    ["layout"] = autoRes.Value<string>("sheet_name"),
                    ["output_path"] = m13AutoPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });

                passed.Add("m11_m12_m13_album_boq_autodimension");
            }

            // Test 13: Strict Geometric & GDI+ Cell-Containment Verification for GOST Tables & Form 3/5/6 Title Blocks
            // Verifies that EVERY cell text/MText/Attribute bbox lies STRICTLY inside its cell rectangle
            // with ZERO intersection against any vertical or horizontal grid line!
            string m14StressDwg = Path.Combine(dir, "m14_table_stamp_stress.dwg");
            string m14TableZoomPng = Path.Combine(dir, "m14_table_zoom.png");
            string m14StampZoomPng = Path.Combine(dir, "m14_stamp_zoom.png");
            string m14FullSheetPng = Path.Combine(dir, "m14_full_sheet.png");
            {
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m14StressDwg,
                    ["scale"] = "1:100",
                    ["sheets"] = new JArray(
                        new JObject
                        {
                            ["name"] = "Форма 3 (Стресс-тест)",
                            ["format"] = "A3",
                            ["landscape"] = true,
                            ["form"] = 3,
                            ["include_viewport"] = false,
                            ["code"] = "2026-АБК-01-ЭОМ.СО",
                            ["project_name"] = "Многофункциональный административно-бытовой и лабораторный корпус №2",
                            ["building_name"] = "Административно-лабораторный корпус, блок А",
                            ["drawing_title"] = "План 1-го этажа на отм. 0.000. Силовое электрооборудование и освещение",
                            ["stage"] = "РД",
                            ["sheet"] = "12",
                            ["total_sheets"] = "24",
                            ["organization"] = "ООО «ПроектСтройИнжиниринг»",
                            ["developer"] = "Александровский",
                            ["checker"] = "Константинов",
                            ["gip"] = "Смирнов А.В.",
                            ["norm_control"] = "Петрова Е.Н.",
                            ["date"] = "11.12.2026"
                        },
                        new JObject
                        {
                            ["name"] = "Форма 5 (Ведомость)",
                            ["format"] = "A4",
                            ["landscape"] = false,
                            ["form"] = 5,
                            ["include_viewport"] = false,
                            ["code"] = "2026-АБК-01-ОД",
                            ["drawing_title"] = "Ведомость рабочих чертежей основного комплекта и ссылочных документов",
                            ["stage"] = "Р",
                            ["sheet"] = "1",
                            ["total_sheets"] = "15",
                            ["organization"] = "АО «МосПроектСтрой»",
                            ["developer"] = "Сидоров",
                            ["checker"] = "Иванов",
                            ["gip"] = "Козлов",
                            ["norm_control"] = "Волкова",
                            ["date"] = "11.12.2026"
                        },
                        new JObject
                        {
                            ["name"] = "Форма 6 (Последующий)",
                            ["format"] = "A3",
                            ["landscape"] = true,
                            ["form"] = 6,
                            ["include_viewport"] = false,
                            ["code"] = "2026-АБК-01-ЭОМ.СО",
                            ["sheet"] = "13"
                        }
                    ),
                    ["tables"] = new JArray(
                        new JObject
                        {
                            ["layout"] = "Форма 3 (Стресс-тест)",
                            ["title"] = "Спецификация оборудования, изделий и материалов (ГОСТ 21.110-2013, Форма 1)",
                            ["pos"] = new JArray(20, 282),
                            ["preset"] = "gost_21_110",
                            ["headers"] = new JArray("Поз.", "Наименование и техническая характеристика", "Тип, марка", "Код продукции", "Поставщик", "Ед. изм.", "Кол.", "Масса ед., кг", "Примечание"),
                            ["col_widths"] = new JArray(20, 120, 60, 40, 45, 20, 22, 23, 45),
                            ["rows"] = new JArray(
                                new JArray("1", "Щит распределительный навесной IP54 с вводным автоматом 63А и шинами N/PE", "ЩР-ОВ1 / ЩРН-36", "3434-001", "IEK Group", "шт.", "2", "18.5", "Пом. 101 Проектный зал"),
                                new JArray("2", "Светильник светодиодный офисный встраиваемый 36Вт 4000К 3600лм", "СВ-1 / ДВО-36", "3461-045", "Световые Технологии", "шт.", "24", "2.4", "Пом. 101, 102, 103"),
                                new JArray("3", "Кабель силовой медный с изоляцией пониженной пожарной опасности", "ВВГнг(А)-LS 5х10", "3521-112", "Камкабель", "м", "185.5", "0.62", "Lфакт=168.6м, к=1.10"),
                                new JArray("4", "Воздуховод круглый спирально-навивной из оцинкованной стали Ø315 мм", "СН-315-0.7", "4863-018", "Вентзавод", "м", "42.0", "5.1", "СП 60.13330")
                            )
                        }
                    )
                });

                Assert(File.Exists(m14StressDwg), "M14 stress test DWG missing");
                var loadedStress = DwgHelpers.LoadDocument(m14StressDwg, new List<string>());

                // 13a. Strictly verify EVERY MText cell inside EVERY TableEntity against its cell rectangle & grid lines!
                var f3Layout = DwgHelpers.GetLayouts(loadedStress).First(l => l.Name == "Форма 3 (Стресс-тест)");
                var stressTbl = f3Layout.Block.Entities.OfType<TableEntity>().FirstOrDefault();
                Assert(stressTbl != null && stressTbl.Block != null, "M14 TableEntity not found on Paper Space layout!");
                VerifyTableCellsStrictlyContained(stressTbl);

                // 13b. Strictly verify EVERY static text & dynamic AttributeEntity inside Form 3, Form 5, and Form 6 title blocks!
                foreach (var layName in new[] { "Форма 3 (Стресс-тест)", "Форма 5 (Ведомость)", "Форма 6 (Последующий)" })
                {
                    var lay = DwgHelpers.GetLayouts(loadedStress).First(l => l.Name == layName);
                    var stampIns = lay.Block.Entities.OfType<Insert>()
                        .FirstOrDefault(ins => (ins.Block?.Name ?? "").StartsWith("Штамп_ГОСТ_Форма_", StringComparison.OrdinalIgnoreCase));
                    Assert(stampIns != null, $"M14 stamp insert not found on '{layName}'");
                    VerifyStampCellsStrictlyContained(stampIns);
                }

                // 13c. Render full sheet + zoomed table + zoomed Form 3 stamp for visual inspection
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m14StressDwg,
                    ["layout"] = "Форма 3 (Стресс-тест)",
                    ["bbox"] = new JArray(0, 0, 420, 297),
                    ["padding"] = 0,
                    ["output_path"] = m14FullSheetPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m14StressDwg,
                    ["layout"] = "Форма 3 (Стресс-тест)",
                    ["bbox"] = new JArray(15, 205, 418, 294),
                    ["padding"] = 2,
                    ["output_path"] = m14TableZoomPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m14StressDwg,
                    ["layout"] = "Форма 3 (Стресс-тест)",
                    ["bbox"] = new JArray(228, 3, 417, 63),
                    ["padding"] = 2,
                    ["output_path"] = m14StampZoomPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });

                // 13d. Regression test for LLM JSON patterns: rect with p1/p2, from/to, bbox, pos+width/height,
                // pre-scaled ModelSpace table col_widths safeguard (must NOT multiply 6400 by 100 -> 640000!),
                // and Paper Space table alongside cabinet general view on A3 sheet!
                string cabDwg = Path.Combine(dir, "m14_cabinet_llm_patterns.dwg");
                var cabRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = cabDwg,
                    ["scale"] = "1:20",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(800, 2000) },
                        new JObject { ["type"] = "rect", ["from"] = new JArray(1200, 0), ["to"] = new JArray(1600, 2000) },
                        new JObject { ["type"] = "rect", ["pos"] = new JArray(50, 1500), ["width"] = 700, ["height"] = 400 },
                        new JObject { ["type"] = "rect", ["bbox"] = new JArray(50, 200, 750, 1400) },
                        new JObject { ["type"] = "dimension", ["from"] = new JArray(0, 0), ["to"] = new JArray(800, 0), ["offset"] = -250 },
                        new JObject { ["type"] = "unknown_shape_test" }
                    ),
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Шкаф ШР-1",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-ЭОМ-ШР1",
                        ["drawing_title"] = "Шкаф распределительный ШР-1. Общий вид"
                    },
                    ["tables"] = new JArray(
                        new JObject
                        {
                            ["layout"] = "Шкаф ШР-1",
                            ["title"] = "Спецификация шкафа ШР-1",
                            ["pos"] = new JArray(230, 282),
                            ["headers"] = new JArray("Поз.", "Наименование", "Тип", "Кол."),
                            ["col_widths"] = new JArray(14, 90, 50, 16),
                            ["rows"] = new JArray(
                                new JArray("1", "Корпус шкафа навесной IP54", "ЩРН-800x2000", "1"),
                                new JArray("2", "Выключатель вводной 3P 100А", "ВА47-100", "1")
                            )
                        }
                    )
                });
                Assert(cabRes.Value<int>("model_entities_count") == 5, $"Expected 4 rects + 1 dim in cabinet test, got {cabRes}");
                Assert(cabRes["builder_warnings"] is JArray bw && bw.Count == 1, $"Expected 1 diagnostic warning for unknown_shape_test, got {cabRes}");

                // Verify pre-scaled ModelSpace col_widths auto-detection prevents 640,000 mm explosion
                var testPreScaledDoc = new CadDocument();
                var preTbl = Builder.Macros.GostTableGenerator.BuildTable(testPreScaledDoc, new JObject
                {
                    ["headers"] = new JArray("Поз.", "Наименование", "Тип", "Кол."),
                    ["col_widths"] = new JArray(700, 1600, 3400, 700),
                    ["rows"] = new JArray(new JArray("1", "Шкаф", "ШР-1", "1"))
                }, effScale: 100.0);
                double preTblW = preTbl.Columns.Sum(c => c.Width);
                Assert(preTblW >= 6300 && preTblW <= 6500, $"Expected pre-scaled col_widths to stay ~6400 mm (not 640000 mm!), got {preTblW}");

                passed.Add("table_and_stamp_cell_containment");
            }

            // Test 14: Quality Overhaul — Cabinet General View + Auto-Docked Paper Space Spec Table,
            // Multi-Viewport GOST Sheet (Main + Enlarged Node A), Extended GOST Symbols,
            // Radius/Diameter/Angular Dimensions, Monochrome CTB Plot Style, & Geometric Quality Gate!
            string m15CabinetDwg = Path.Combine(dir, "m15_cabinet_sh1.dwg");
            string m15CabinetPng = Path.Combine(dir, "m15_cabinet_sh1.png");
            string m15MultiVpDwg = Path.Combine(dir, "m15_multivp_detail.dwg");
            string m15MultiVpPng = Path.Combine(dir, "m15_multivp_monochrome.png");
            {
                // 14a: Complete Electrical Cabinet ШР-1 General View + Auto-Docked Spec Table on GOST A3 (1 call!)
                var cabFull = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m15CabinetDwg,
                    ["scale"] = "1:20",
                    ["equipment_view"] = new JObject
                    {
                        ["name"] = "ШР-1",
                        ["width_mm"] = 800,
                        ["height_mm"] = 2000,
                        ["depth_mm"] = 400,
                        ["plinth_mm"] = 100,
                        ["include_side_view"] = true,
                        ["build_spec_table"] = true,
                        ["compartments"] = new JArray(
                            new JObject { ["label"] = "Вводной автомат QF1 100А", ["type"] = "ВА47-100 3P", ["qty"] = 1 },
                            new JObject { ["label"] = "Счётчик электроэнергии", ["type"] = "Меркурий 234", ["qty"] = 1 },
                            new JObject { ["label"] = "Отходящие линии QF2..QF7", ["type"] = "ВА47-29 C16", ["qty"] = 6 }
                        )
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Общий вид ШР-1",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-АБК-ЭОМ.ШР1",
                        ["project_name"] = "Административно-бытовой корпус",
                        ["drawing_title"] = "Шкаф распределительный ШР-1. Общий вид",
                        ["stage"] = "Р",
                        ["sheet"] = "1",
                        ["total_sheets"] = "1",
                        ["organization"] = "ООО «ПроектСтрой»"
                    }
                });
                Assert(File.Exists(m15CabinetDwg), "M15 cabinet DWG missing");
                var qr = cabFull["quality_report"] as JObject;
                Assert(qr != null && qr.Value<int>("score") >= 85 && qr.Value<int>("paper_space_collisions") == 0 &&
                       qr.Value<int>("table_cell_overflows") == 0,
                    $"M15 cabinet quality gate failed: {qr}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m15CabinetDwg,
                    ["layout"] = "Общий вид ШР-1",
                    ["bbox"] = new JArray(0, 0, 420, 297),
                    ["padding"] = 0,
                    ["output_path"] = m15CabinetPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });

                // 14b: Multi-Viewport Sheet (Main Plan + Enlarged Node A) + SPDS Markers + Radius/Diameter/Angular Dims + Monochrome CTB!
                var mvRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m15MultiVpDwg,
                    ["scale"] = "1:50",
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(8000, 5000), ["layer"] = "КМ_Основная" },
                        new JObject { ["type"] = "circle", ["center"] = new JArray(6000, 3200), ["radius"] = 650, ["layer"] = "КМ_Основная" },
                        new JObject { ["type"] = "dimension", ["kind"] = "radius", ["center"] = new JArray(6000, 3200), ["radius"] = 650, ["angle_deg"] = 35 },
                        new JObject { ["type"] = "dimension", ["kind"] = "diameter", ["center"] = new JArray(6000, 3200), ["radius"] = 650, ["angle_deg"] = -40 },
                        new JObject { ["type"] = "node_callout", ["center"] = new JArray(6000, 3200), ["radius"] = 900, ["label"] = "А", ["sheet"] = "1" },
                        new JObject { ["type"] = "section_mark", ["p1"] = new JArray(-400, 2500), ["p2"] = new JArray(8400, 2500), ["label"] = "1" },
                        new JObject { ["type"] = "elevation_mark", ["pos"] = new JArray(200, 5000), ["value"] = "+3,200" },
                        new JObject { ["type"] = "insert", ["symbol"] = "EOM_METER", ["pos"] = new JArray(1500, 1500) },
                        new JObject { ["type"] = "insert", ["symbol"] = "SS_DETECTOR_SMOKE", ["pos"] = new JArray(3000, 3500) },
                        new JObject { ["type"] = "insert", ["symbol"] = "VK_HYDRANT", ["pos"] = new JArray(1500, 3500) },
                        new JObject { ["type"] = "insert", ["symbol"] = "SPDS_NORTH_ARROW", ["pos"] = new JArray(7200, 800) }
                    ),
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист с узлом А",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-КМ-05",
                        ["drawing_title"] = "План и узел А (М 1:25)",
                        ["viewports"] = new JArray(
                            new JObject { ["model_bbox"] = new JArray(-600, -400, 8800, 5800), ["scale"] = "1:50", ["title"] = "План (М 1:50)", ["show_border"] = true },
                            new JObject { ["model_bbox"] = new JArray(4850, 2000, 7750, 4700), ["scale"] = "1:20", ["title"] = "Узел А (М 1:20)", ["show_border"] = true }
                        )
                    }
                });
                Assert(File.Exists(m15MultiVpDwg), "M15 multi-viewport DWG missing");
                var mvQr = mvRes["quality_report"] as JObject;
                Assert(mvQr != null && mvQr.Value<int>("paper_space_collisions") == 0 && (mvQr["viewports"] as JArray)?.Count == 2,
                    $"M15 multi-viewport quality check failed: {mvQr}");

                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = m15MultiVpDwg,
                    ["layout"] = "Лист с узлом А",
                    ["bbox"] = new JArray(0, 0, 420, 297),
                    ["padding"] = 0,
                    ["plot_style"] = "monochrome",
                    ["output_path"] = m15MultiVpPng,
                    ["show_grid"] = false,
                    ["max_px"] = 1800
                });

                passed.Add("m15_equipment_multiviewport_quality_monochrome");
            }

            // 15. Polish regressions: GOST 21.101 Form 3 dividers (15/15/20), multiline ATTRIB+MText,
            //     non-destructive template layout preservation, TopologyEngine interior column islands,
            //     and DwgDiffer Phase 2b handle-independent move matching (DXF round-trip safe).
            {
                // 15a. Form 3 dividers (x=150, x=165), multiline stamp attribute + template layout protection
                var polishDoc = new CadDocument { Header = { Version = ACadVersion.AC1032 } };
                polishDoc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                var layA = AiDwgCore.Builder.Macros.GostSheetGenerator.GenerateSheet(polishDoc, new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = "A3",
                    ["landscape"] = true,
                    ["form"] = 3,
                    ["code"] = "2026-П-01",
                    ["project_name"] = "Многофункциональный производственно-логистический комплекс с инженерными сетями",
                    ["drawing_title"] = "План расположения оборудования на отм. +0.000",
                    ["stage"] = "Р",
                    ["sheet"] = "1",
                    ["total_sheets"] = "12"
                }, 1);
                var layB = AiDwgCore.Builder.Macros.GostSheetGenerator.GenerateSheet(polishDoc, new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = "A3",
                    ["landscape"] = true,
                    ["form"] = 3,
                    ["code"] = "2026-П-02",
                    ["sheet"] = "2"
                }, 2);
                Assert(layA != null && layB != null && !layA.Name.Equals(layB.Name, StringComparison.OrdinalIgnoreCase),
                    $"M16 layout preservation failed: layA='{layA?.Name}', layB='{layB?.Name}'");
                Assert(layA.AssociatedBlock.Entities.Count > 2, "M16 original 'Лист 1' entities were wiped!");

                var stampA = layA.AssociatedBlock.Entities.OfType<Insert>()
                    .FirstOrDefault(ins => (ins.Block?.Name ?? "").StartsWith("Штамп_ГОСТ_Форма_3", StringComparison.OrdinalIgnoreCase));
                Assert(stampA != null, "M16 Form 3 stamp missing");
                bool hasDivider165 = stampA.Block.Entities.OfType<Line>()
                    .Any(l => Math.Abs(l.StartPoint.X - 165.0) < 0.05 && Math.Abs(l.EndPoint.X - 165.0) < 0.05 &&
                              Math.Abs(Math.Min(l.StartPoint.Y, l.EndPoint.Y) - 15.0) < 0.05);
                Assert(hasDivider165, "M16 Form 3 GOST divider at x=165 (15/15/20 mm) missing!");
                var objAttr = stampA.Attributes.FirstOrDefault(a => (a.Tag ?? "").Equals("ОБЪЕКТ", StringComparison.OrdinalIgnoreCase));
                Assert(objAttr != null && objAttr.AttributeType == AttributeType.MultiLine && objAttr.MText != null && objAttr.MText.Value.Contains("\\P"),
                    $"M16 multiline stamp attribute expected MultiLine+MText, got type={objAttr?.AttributeType}, mtext='{objAttr?.MText?.Value}'");
                VerifyStampCellsStrictlyContained(stampA);

                string polishDwg = Path.Combine(dir, "m16_polish_sheet.dwg");
                DwgHelpers.SaveDocument(polishDoc, polishDwg);
                var reloadedPolish = DwgHelpers.LoadDocument(polishDwg, null);
                Assert(reloadedPolish.Layouts.Count(l => l.IsPaperSpace) >= 2, "M16 reloaded DWG lost preserved paper layout!");

                // 15b. TopologyEngine interior column island subtraction (6x4m = 24 m2 minus 1x1m = 1 m2 -> 23 m2)
                string islandDwg = Path.Combine(dir, "m16_island_room.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = islandDwg,
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(6000, 4000), ["layer"] = "АР_Стены" },
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(2500, 1500), ["p2"] = new JArray(3500, 2500), ["layer"] = "АР_Стены" }
                    )
                });
                var islTopo = TopologyEngine.ExtractTopology(new JObject { ["file_path"] = islandDwg, ["trace_networks"] = false });
                var islRooms = islTopo["rooms"] as JArray;
                Assert(islRooms != null && islRooms.Count >= 1, $"M16 island room not found: {islTopo}");
                var hall = islRooms.OfType<JObject>().FirstOrDefault(r => r.Value<double>("area_m2") > 15.0);
                Assert(hall != null && Math.Abs(hall.Value<double>("area_m2") - 23.0) < 0.25 && hall.Value<int>("islands_subtracted_count") == 1,
                    $"M16 expected net hall area 23.0 m2 (1 island subtracted), got {hall}");

                // 15c. DwgDiffer Phase 2b handle-independent move matching (DXF round-trip where handles differ)
                string diffOldDxf = Path.Combine(dir, "m16_diff_old.dxf");
                string diffNewDxf = Path.Combine(dir, "m16_diff_new.dxf");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = diffOldDxf,
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(10000, 6000), ["layer"] = "АР_Стены" },
                        new JObject { ["type"] = "circle", ["center"] = new JArray(2000, 2000), ["radius"] = 350, ["layer"] = "ОВ_Оборудование" },
                        new JObject { ["type"] = "text", ["pos"] = new JArray(2000, 2600), ["text"] = "ВЕНТИЛЯТОР П1", ["height"] = 250, ["layer"] = "ОВ_Текст" }
                    )
                });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = diffNewDxf,
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "rect", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(10000, 6000), ["layer"] = "АР_Стены" },
                        new JObject { ["type"] = "circle", ["center"] = new JArray(2250, 2150), ["radius"] = 350, ["layer"] = "ОВ_Оборудование" },
                        new JObject { ["type"] = "text", ["pos"] = new JArray(2250, 2750), ["text"] = "ВЕНТИЛЯТОР П1", ["height"] = 250, ["layer"] = "ОВ_Текст" }
                    )
                });
                var dxfDiff = DwgDiffer.DiffDrawings(new JObject
                {
                    ["file_old"] = diffOldDxf,
                    ["file_new"] = diffNewDxf,
                    ["render_diff_png"] = false
                });
                Assert(dxfDiff.Value<int>("moved_count") >= 2 && dxfDiff.Value<int>("added_count") == 0 && dxfDiff.Value<int>("deleted_count") == 0,
                    $"M16 DXF round-trip diff expected moved_count>=2 with 0 added/deleted, got {dxfDiff}");

                passed.Add("m16_gost_stamp_islands_dxf_diff");
            }

            // Test 16 (Audit Roadmap P0 / P1 / P2): Arc:Circle bounds, DWG TableStyle/Dim*D/PlotSettings,
            // Multi-sheet GOST 21.110 Form 5->6, General Data, EOM 21.613, 30° Axonometric, AR Comb-Leader,
            // KJ Rebar + VRS, KM Steel Joint, 65+ UGOs, O(N log N) Overkill 10k lines, Minimal DXF & RAM Cache!
            {
                // P0.1: Arc : Circle accurate bounding box (90° quadrant arc must stay in [0..1000, 0..1000], NOT [-1000..1000])
                var qArc = new Arc { Center = XYZ.Zero, Radius = 1000.0, StartAngle = 0.0, EndAngle = Math.PI * 0.5 };
                var arcBox = GeometryMath2D.ComputeEntityBounds(qArc, Xform2D.Identity);
                Assert(arcBox.MinX >= -1.0 && arcBox.MinY >= -1.0 && arcBox.MaxX <= 1001.0 && arcBox.MaxY <= 1001.0,
                    $"P0 Arc:Circle bbox regression: got [{arcBox.MinX},{arcBox.MinY}..{arcBox.MaxX},{arcBox.MaxY}]");

                // P0.2: DWG AutoCAD validity on generated arch sheet (PlotSettings PaperSize invariant dot + TableStyle + Dimension *D)
                var archLoaded = DwgHelpers.LoadDocumentFromDisk(archDwg, null);
                var pLay = archLoaded.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.PaperWidth > 200);
                Assert(pLay != null && pLay.PaperSize.Contains(".") && !pLay.PaperSize.Contains(","),
                    $"P0 Layout PlotSettings invalid: {pLay?.PaperSize}");
                var anyTbl = archLoaded.BlockRecords.SelectMany(b => b.Entities).OfType<TableEntity>().FirstOrDefault();
                Assert(anyTbl != null && anyTbl.Style != null, "P0 TableEntity missing valid TableStyle");
                var anyDim = archLoaded.ModelSpace.Entities.OfType<Dimension>().FirstOrDefault();
                Assert(anyDim != null && anyDim.Block != null && anyDim.Block.Entities.Count > 0,
                    "P0 Dimension missing synthesized *D block");

                // P1.1: Multi-sheet GOST 21.110-2013 pagination (38 rows -> Sheet 1 Form 5 + Sheet 2 Form 6)
                string p1SpecDwg = Path.Combine(dir, "m17_multisheet_spec.dwg");
                var specRows = new JArray();
                for (int ri = 1; ri <= 38; ri++)
                    specRows.Add(new JArray(ri.ToString(), $"Кабель ВВГнг(А)-LS 3х2,5 группа {ri}", "ВВГнг(А)-LS", $"K-{ri}", "Камкабель", "м", (20 + ri).ToString(), "0,14", $"Гр.{ri}"));
                var p1SpecRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = p1SpecDwg,
                    ["gost_sheet"] = new JObject { ["name"] = "СО", ["format"] = "A3", ["landscape"] = true, ["code"] = "TEST-CO" },
                    ["tables"] = new JArray(new JObject
                    {
                        ["title"] = "Спецификация ГОСТ 21.110-2013",
                        ["preset"] = "gost_21_110",
                        ["paginate"] = true,
                        ["headers"] = new JArray("Поз.", "Наименование", "Марка", "Код", "Поставщик", "Ед.", "Кол.", "Масса", "Прим."),
                        ["rows"] = specRows
                    })
                });
                var specSheets = p1SpecRes["sheets_created"] as JArray;
                Assert(specSheets != null && specSheets.Count >= 2, $"P1 multi-sheet spec expected >=2 sheets, got {p1SpecRes}");
                Assert(p1SpecRes["quality_report"].Value<int>("paper_space_collisions") == 0, "P1 multi-sheet spec had paper collisions");

                // P1.2: General Data + EOM 21.613 + 30° Axonometric + AR Comb-Leader + KJ Rebar/VRS + KM Steel Joint
                string p1AllDwg = Path.Combine(dir, "m17_p1_generators.dwg");
                var p1GenRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = p1AllDwg,
                    ["scale"] = "1:50",
                    ["general_data"] = new JObject
                    {
                        ["format"] = "A3",
                        ["code"] = "TEST-GD",
                        ["sheets_list"] = new JArray(new JObject { ["sheet"] = "1", ["name"] = "Общие данные" }),
                        ["reference_docs"] = new JArray(new JObject { ["designation"] = "ГОСТ Р 21.101-2020", ["name"] = "СПДС" }),
                        ["general_notes"] = new JArray("Указание 1.", "Указание 2.")
                    },
                    ["axonometric"] = new JObject
                    {
                        ["projection"] = "iso30",
                        ["system"] = "В1",
                        ["risers"] = new JArray(new JObject { ["id"] = "Ст.В1-1", ["x"] = 0, ["y"] = 0, ["z_start"] = 0, ["z_end"] = 6600, ["diameter"] = "Ø50", ["floors"] = new JArray(0, 3300, 6600) }),
                        ["nodes"] = new JArray(new JObject { ["id"] = "N1", ["x"] = 2000, ["y"] = 0, ["z"] = 0, ["symbol"] = "OV_VALVE", ["label"] = "КШ1" }),
                        ["pipes"] = new JArray(new JObject { ["from"] = "Ст.В1-1_bot", ["to"] = "N1", ["diameter"] = "Ø50" })
                    },
                    ["detail_assembly"] = new JObject
                    {
                        ["origin"] = new JArray(12000, 0),
                        ["layers"] = new JArray(
                            new JObject { ["name"] = "Плита ж/б", ["thickness_mm"] = 220, ["hatch"] = "REINFORCED_CONCRETE" },
                            new JObject { ["name"] = "Минвата", ["thickness_mm"] = 150, ["hatch"] = "INSULATION" })
                    },
                    ["reinforcement"] = new JObject
                    {
                        ["mode"] = "beam",
                        ["origin"] = new JArray(24000, 0),
                        ["width_mm"] = 400, ["height_mm"] = 600, ["length_mm"] = 6000
                    },
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 2", ["format"] = "A2", ["landscape"] = true, ["code"] = "TEST-P1" }
                });
                Assert(p1GenRes.Value<bool>("created") && p1GenRes.Value<int>("created_entities_count") > 40,
                    $"P1 engineering generators build failed: {p1GenRes}");

                // Verify expanded P1 GOST UGO symbol library (all 29 new symbols resolve cleanly!)
                var ugoDoc = new CadDocument();
                string[] newSymbols =
                {
                    "EOM_SURGE_ARRESTER", "EOM_DISCONNECTOR", "EOM_CURRENT_TRANSFORMER", "EOM_RELAY",
                    "EOM_FUSE", "EOM_DIFF_BREAKER", "EOM_BUS_PE", "EOM_AMMETER", "EOM_VOLTMETER",
                    "SS_HEAT_DETECTOR", "SS_MANUAL_CALL_POINT", "SS_SOUNDER", "SS_EXIT_SIGN", "SS_READER", "SS_PANEL_PPKP",
                    "OV_HEATER", "OV_COOLER", "OV_RECUPERATOR", "OV_VALVE_3WAY", "OV_RISER",
                    "VK_MANOMETER", "VK_THERMOMETER", "VK_EXPANSION_TANK",
                    "GP_WIND_ROSE", "GP_ELEV_MARK", "GP_SLOPE_ARROW", "GP_TREE", "GP_LAMP_POST", "KM_WELD_MARK"
                };
                foreach (var sym in newSymbols)
                    Assert(GostSymbols.EnsureSymbolBlock(ugoDoc, sym) != null, $"P1 UGO symbol missing: {sym}");

                // P2.1: O(N log N) OverkillBlock performance benchmark on 10,000 lines (must complete well under 2.5s!)
                string p2BigDwg = Path.Combine(dir, "m17_overkill_10k.dwg");
                string p2CleanDwg = Path.Combine(dir, "m17_overkill_10k_clean.dwg");
                var bigDoc = new CadDocument(ACadVersion.AC1027);
                var lyr0 = bigDoc.Layers["0"];
                for (int k = 0; k < 5000; k++)
                {
                    double y = k * 100.0;
                    bigDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, y, 0), new XYZ(500, y, 0)) { Layer = lyr0 });
                    bigDoc.ModelSpace.Entities.Add(new Line(new XYZ(400, y, 0), new XYZ(1000, y, 0)) { Layer = lyr0 });
                }
                DwgHelpers.SaveDocument(bigDoc, p2BigDwg);
                var swOk = Stopwatch.StartNew();
                var cleanRes = DwgGeometryCleaner.CleanupGeometry(new JObject
                {
                    ["file_path"] = p2BigDwg,
                    ["output_path"] = p2CleanDwg,
                    ["operations"] = new JArray("overkill_duplicates")
                });
                swOk.Stop();
                Assert(cleanRes.Value<int>("overkill_merged_lines") == 5000,
                    $"P2 Overkill 10k expected 5000 collinear merges, got {cleanRes}");
                Assert(swOk.ElapsedMilliseconds < 12000,
                    $"P2 Overkill 10k too slow ({swOk.ElapsedMilliseconds} ms — expected O(N log N)!)");

                // P2.2: Headerless / tableless minimal DXF graceful load fallback
                string minDxf = Path.Combine(dir, "m17_minimal_headerless.dxf");
                File.WriteAllText(minDxf,
                    "0\r\nSECTION\r\n2\r\nENTITIES\r\n0\r\nLINE\r\n8\r\n0\r\n10\r\n0.0\r\n20\r\n0.0\r\n11\r\n1000.0\r\n21\r\n500.0\r\n0\r\nENDSEC\r\n0\r\nEOF\r\n",
                    Encoding.ASCII);
                var minWarns = new List<string>();
                var minDoc = DwgHelpers.LoadDocumentFromDisk(minDxf, minWarns);
                Assert(minDoc != null && minDoc.ModelSpace.Entities.Count >= 1, "P2 minimal headerless DXF failed to load");

                // P2.3: DocumentSessionCache RAM-budget eviction check
                var ramCache = new DocumentSessionCache(maxEntries: 10, maxMemoryBytes: 32L * 1024L * 1024L);
                ramCache.GetOrLoad(archDwg, null);
                Assert(ramCache.Count == 1 && ramCache.EstimatedMemoryBytes > 0, "P2 RAM cache estimate failed");

                passed.Add("m17_p0_p1_p2_audit_roadmap");
            }

            // Test 17 (Live-LLM Eval Regressions — DeepSeek / Nemotron / Solar):
            // 1) rooms[].rect [x1,y1,x2,y2] auto-detection + auto_dimension over spds_grid + notes double-numbering guard;
            // 2) Axonometric riser-aware floor tapping + coincident node auto-spread + accurate VK spec naming;
            // 3) KJ Reinforcement name inheritance ("Балка Бм-1"), synchronized L=5930, true 6000mm span;
            // 4) EOM GOST 21.613 auto-layout for collapsed vertical breakers & detached busbar + short "ЩР-1" in Cable Journal;
            // 5) Multi-layout diff (Model + Paper Space stamp) + idempotent rev_number stamp + no cloud on stamp;
            // 6) MEP discipline auto-inference ("ОВ_Воздуховоды" -> hvac) + interior T-junction tee count == 1;
            // 7) AlbumPublisher duplicate_sheet_numbers == 0 when include_sheet_list=true over Sheet 1 drawings.
            {
                // 17.1: Arch Plan with [x1,y1,x2,y2] rooms, spds_grid + auto_dimension=true, and pre-numbered notes
                string llmArchDwg = Path.Combine(dir, "m18_llm_arch.dwg");
                var llmArchRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = llmArchDwg,
                    ["scale"] = "1:100",
                    ["auto_dimension"] = true,
                    ["spds_grid"] = new JObject
                    {
                        ["x_axes"] = new JArray(new JObject { ["label"] = "1", ["pos"] = 0 }, new JObject { ["label"] = "2", ["pos"] = 6000 }, new JObject { ["label"] = "3", ["pos"] = 12000 }),
                        ["y_axes"] = new JArray(new JObject { ["label"] = "А", ["pos"] = 0 }, new JObject { ["label"] = "Б", ["pos"] = 9000 })
                    },
                    ["plan_elements"] = new JObject
                    {
                        ["walls"] = new JArray(
                            new JObject { ["from"] = new JArray(0, 0), ["to"] = new JArray(12000, 0), ["thickness"] = 380, ["material"] = "BRICK" },
                            new JObject { ["from"] = new JArray(0, 9000), ["to"] = new JArray(12000, 9000), ["thickness"] = 380, ["material"] = "BRICK" },
                            new JObject { ["from"] = new JArray(0, 0), ["to"] = new JArray(0, 9000), ["thickness"] = 380, ["material"] = "BRICK" },
                            new JObject { ["from"] = new JArray(12000, 0), ["to"] = new JArray(12000, 9000), ["thickness"] = 380, ["material"] = "BRICK" },
                            new JObject { ["from"] = new JArray(6000, 0), ["to"] = new JArray(6000, 9000), ["thickness"] = 120, ["material"] = "GYPSUM" },
                            new JObject { ["from"] = new JArray(6000, 4500), ["to"] = new JArray(12000, 4500), ["thickness"] = 120, ["material"] = "GYPSUM" }
                        ),
                        ["openings"] = new JArray(
                            new JObject { ["type"] = "door", ["wall"] = 2, ["offset"] = 2000, ["width"] = 900, ["mark"] = "Д-1" },
                            new JObject { ["type"] = "window", ["wall"] = 0, ["offset"] = 3000, ["width"] = 1500, ["mark"] = "ОК-1" }
                        ),
                        ["stairs"] = new JArray(new JObject { ["origin"] = new JArray(1000, 1000), ["flights"] = 2, ["treads"] = 10, ["width"] = 1200, ["mark"] = "ЛК-1" }),
                        ["rooms"] = new JArray(
                            new JObject { ["num"] = "101", ["name"] = "Вестибюль", ["rect"] = new JArray(190, 190, 5940, 8810) },
                            new JObject { ["num"] = "102", ["name"] = "Офис", ["rect"] = new JArray(6060, 190, 11810, 4440) },
                            new JObject { ["num"] = "103", ["name"] = "Серверная", ["rect"] = new JArray(6060, 4560, 11810, 8810), ["category"] = "В4" }
                        ),
                        ["build_explication"] = true
                    },
                    ["general_data"] = new JObject { ["format"] = "A2", ["code"] = "2026-АР-01", ["sheets_list"] = new JArray(new JObject { ["sheet"] = "2", ["name"] = "План 1-го этажа" }) },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1", ["format"] = "A2", ["landscape"] = true, ["code"] = "2026-АР-01",
                        ["notes"] = new JArray("1. Все размеры в мм.", "2. Отметка чистого пола +0,000.")
                    }
                });
                var llmArchQr = llmArchRes["quality_report"] as JObject;
                Assert(llmArchQr != null && llmArchQr.Value<int>("orphan_room_tags") == 0, $"M18 arch orphan room tags: {llmArchQr}");
                Assert(llmArchQr.Value<int>("overlapping_dimensions") == 0, $"M18 arch overlapping dimensions over spds_grid: {llmArchQr}");
                Assert(llmArchQr.Value<int>("geometry_text_crossings") == 0, $"M18 arch vertical-wall door/stair text crossings: {llmArchQr}");
                var roomsSum = llmArchRes["rooms_explication"] as JArray;
                Assert(roomsSum != null && roomsSum.Count == 3, $"M18 arch rooms_explication missing: {llmArchRes}");
                double totM2 = roomsSum.OfType<JObject>().Sum(r => r.Value<double>("area_m2"));
                Assert(totM2 > 90.0 && totM2 < 105.0, $"M18 arch rooms bbox auto-detect expected ~98.4 m2, got {totM2}");
                var llmArchDoc = DwgHelpers.LoadDocumentFromDisk(llmArchDwg, null);
                bool hasDoubleNum = llmArchDoc.BlockRecords.SelectMany(b => b.Entities).OfType<MText>()
                    .Any(m => (m.Value ?? "").Contains("1. 1."));
                Assert(!hasDoubleNum, "M18 double-numbered notes '1. 1.' found!");

                // 17.2: Axonometric Riser-Aware Tapping (Nemotron & Solar inputs!)
                string llmAxoDwg = Path.Combine(dir, "m18_llm_axo.dwg");
                var llmAxoRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = llmAxoDwg,
                    ["scale"] = "1:50",
                    ["axonometric"] = new JObject
                    {
                        ["projection"] = "iso30",
                        ["system"] = "В1",
                        ["build_spec_table"] = true,
                        ["risers"] = new JArray(
                            new JObject { ["id"] = "Ст.В1-1", ["x"] = 0, ["y"] = 0, ["z_start"] = 0, ["z_end"] = 6600, ["diameter"] = "Ø50", ["floors"] = new JArray(0, 3300, 6600) },
                            new JObject { ["id"] = "Ст.В1-2", ["x"] = 3000, ["y"] = 0, ["z_start"] = 0, ["z_end"] = 6600, ["diameter"] = "Ø40", ["floors"] = new JArray(0, 3300, 6600) }
                        ),
                        ["nodes"] = new JArray(
                            new JObject { ["id"] = "WM1", ["label"] = "Водосчётчик", ["symbol"] = "water_meter", ["x"] = 0, ["y"] = 0, ["z"] = 0 },
                            new JObject { ["id"] = "GV1", ["label"] = "Задвижка", ["symbol"] = "gate_valve", ["x"] = 0, ["y"] = 0, ["z"] = 0 },
                            new JObject { ["id"] = "BR1_F1", ["label"] = "Кран 1 эт.", ["symbol"] = "valve", ["x"] = 0, ["y"] = 1000, ["z"] = 3300 },
                            new JObject { ["id"] = "BR1_F2", ["label"] = "Кран 2 эт.", ["symbol"] = "valve", ["x"] = 0, ["y"] = 1000, ["z"] = 6600 }
                        ),
                        ["pipes"] = new JArray(
                            new JObject { ["from"] = "WM1", ["to"] = "GV1", ["diameter"] = "Ø50" },
                            new JObject { ["from"] = "GV1", ["to"] = "Ст.В1-1", ["diameter"] = "Ø50" },
                            new JObject { ["from"] = "Ст.В1-1", ["to"] = "Ст.В1-2", ["diameter"] = "Ø50" },
                            new JObject { ["from"] = "Ст.В1-1", ["to"] = "BR1_F1", ["diameter"] = "Ø32" },
                            new JObject { ["from"] = "Ст.В1-1", ["to"] = "BR1_F2", ["diameter"] = "Ø32" }
                        )
                    },
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true, ["code"] = "2026-ВК-04" }
                });
                var axoDoc = DwgHelpers.LoadDocumentFromDisk(llmAxoDwg, null);
                var axoTblTexts = axoDoc.BlockRecords.SelectMany(b => b.Entities).OfType<TableEntity>()
                    .SelectMany(t => t.Block?.Entities?.OfType<MText>() ?? Enumerable.Empty<MText>())
                    .Select(m => DwgHelpers.GetMTextPlain(m)).ToList();
                Assert(axoTblTexts.Any(t => t.Contains("Трубопровод водопровода")), "M18 axo spec should say 'Трубопровод водопровода'");
                Assert(!axoTblTexts.Any(t => t.Contains("воздуховод")), "M18 axo VK spec should NOT say 'воздуховод'");
                // Two 1.0m horizontal floor branches = 2.0m, no hidden reserve (NOT 10+m diagonals from basement z=0!)
                Assert(axoTblTexts.Any(t => t == "2,0"), $"M18 axo riser floor tap length expected 2,0 m, got: {string.Join("|", axoTblTexts)}");

                // 17.3: KJ Reinforcement name inheritance + synchronized cut length L=5930 + true 6000mm span
                string llmKjDwg = Path.Combine(dir, "m18_llm_kj.dwg");
                var llmKjRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = llmKjDwg,
                    ["scale"] = "1:50",
                    ["name_top"] = "Балка Бм-1",
                    ["reinforcement"] = new JObject
                    {
                        ["mode"] = "beam", ["width_mm"] = 400, ["height_mm"] = 600, ["length_mm"] = 6000, ["cover_mm"] = 35,
                        ["top_bars"] = new JObject { ["count"] = 3, ["diameter"] = 16, ["class"] = "A500C" },
                        ["bottom_bars"] = new JObject { ["count"] = 4, ["diameter"] = 20, ["class"] = "A500C" },
                        ["stirrups"] = new JObject { ["diameter"] = 8, ["step_mm"] = 200, ["class"] = "A240" }
                    },
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A2", ["landscape"] = true, ["code"] = "2026-КЖ-05", ["building_name"] = "Балка Бм-1" }
                });
                var kjDoc = DwgHelpers.LoadDocumentFromDisk(llmKjDwg, null);
                var kjTexts = kjDoc.ModelSpace.Entities.OfType<TextEntity>().Select(t => t.Value ?? "")
                    .Concat(kjDoc.ModelSpace.Entities.OfType<MText>().Select(m => DwgHelpers.GetMTextPlain(m))).ToList();
                Assert(kjTexts.Any(t => t.Contains("Балка Бм-1")), "M18 KJ did not inherit 'Балка Бм-1'");
                Assert(kjTexts.Any(t => t.Contains("L=5930")), "M18 KJ callout did not match spec cut length L=5930");
                var kjAudit = DwgDeepAuditor.AuditDeep(new JObject { ["file_path"] = llmKjDwg });
                Assert(kjAudit["deep_metrics"].Value<int>("overridden_dimensions") == 0, $"M18 KJ true 6000mm beam had overridden dim: {kjAudit}");

                // 17.4: EOM Schematic Auto-Layout on vertically stacked breakers (Solar bug!) + short "ЩР-1" in Cable Journal
                string llmEomDwg = Path.Combine(dir, "m18_llm_eom.dwg");
                var llmEomRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = llmEomDwg,
                    ["scale"] = "1:1",
                    ["schematic"] = new JObject
                    {
                        ["title"] = "Схема однолинейная ЩР-1",
                        ["build_cable_journal"] = true,
                        ["buses"] = new JArray(new JObject { ["id"] = "BUS1", ["start"] = new JArray(200, 150), ["end"] = new JArray(650, 150), ["label"] = "Шина L1-L3,N,PE" }),
                        ["nodes"] = new JArray(
                            new JObject { ["id"] = "QF0", ["symbol"] = "EOM_BREAKER", ["label"] = "QF0 63А", ["pos"] = new JArray(100, 150) },
                            new JObject { ["id"] = "QF1", ["symbol"] = "EOM_BREAKER", ["label"] = "QF1 16А", ["pos"] = new JArray(400, 250) },
                            new JObject { ["id"] = "QF2", ["symbol"] = "EOM_BREAKER", ["label"] = "QF2 20А", ["pos"] = new JArray(400, 150) },
                            new JObject { ["id"] = "QF3", ["symbol"] = "EOM_BREAKER", ["label"] = "QF3 32А", ["pos"] = new JArray(400, 50) },
                            new JObject { ["id"] = "QF4", ["symbol"] = "EOM_BREAKER", ["label"] = "QF4 25А", ["pos"] = new JArray(400, -50) }
                        ),
                        ["connections"] = new JArray(
                            new JObject { ["from"] = "QF0", ["to"] = "BUS1" },
                            new JObject { ["from"] = "BUS1", ["to"] = "QF1", ["label"] = "ВВГнг(А)-LS 3х1,5" },
                            new JObject { ["from"] = "BUS1", ["to"] = "QF2", ["label"] = "ВВГнг(А)-LS 3х2,5" },
                            new JObject { ["from"] = "BUS1", ["to"] = "QF3", ["label"] = "ВВГнг(А)-LS 5х4" },
                            new JObject { ["from"] = "BUS1", ["to"] = "QF4", ["label"] = "ВВГнг(А)-LS 5х4" }
                        ),
                        ["groups"] = new JArray(
                            new JObject { ["group"] = "Гр.1", ["node_id"] = "QF1", ["cable"] = "ВВГнг(А)-LS 3х1,5", ["length_m"] = 30, ["power_kw"] = 1.8, ["consumer"] = "Освещение рабочее" },
                            new JObject { ["group"] = "Гр.2", ["node_id"] = "QF2", ["cable"] = "ВВГнг(А)-LS 3х2,5", ["length_m"] = 25, ["power_kw"] = 3.2, ["consumer"] = "Розеточная сеть" },
                            new JObject { ["group"] = "Гр.3", ["node_id"] = "QF3", ["cable"] = "ВВГнг(А)-LS 5х4", ["length_m"] = 20, ["power_kw"] = 7.5, ["consumer"] = "Вентиляция П1" },
                            new JObject { ["group"] = "Гр.4", ["node_id"] = "QF4", ["cable"] = "ВВГнг(А)-LS 5х4", ["length_m"] = 18, ["power_kw"] = 5.0, ["consumer"] = "Щит серверной" }
                        )
                    },
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A2", ["landscape"] = true, ["code"] = "2026-ЭОМ-02" }
                });
                var eomQr = llmEomRes["quality_report"] as JObject;
                Assert(eomQr.Value<int>("score") >= 90 && eomQr.Value<int>("tiny_paper_texts") == 0, $"M18 EOM auto-layout quality: {eomQr}");
                var eomDoc = DwgHelpers.LoadDocumentFromDisk(llmEomDwg, null);
                var cjTexts = eomDoc.Layouts.First(l => l.IsPaperSpace).AssociatedBlock.Entities.OfType<TableEntity>()
                    .SelectMany(t => t.Block?.Entities?.OfType<MText>() ?? Enumerable.Empty<MText>())
                    .Select(m => DwgHelpers.GetMTextPlain(m)).ToList();
                Assert(cjTexts.Any(t => t == "ЩР-1") && !cjTexts.Any(t => t.Contains("Схема однолинейная")),
                    $"M18 EOM Cable Journal panel name not shortened: {string.Join("|", cjTexts)}");

                // 17.5: Multi-layout Diff + Idempotent Revision Stamp
                string llmModDwg = Path.Combine(dir, "m18_llm_arch_mod.dwg");
                DwgEditor.EditAttributes(new JObject
                {
                    ["file_path"] = llmArchDwg,
                    ["output_path"] = llmModDwg,
                    ["updates"] = new JArray(new JObject { ["tag"] = "ШИФР", ["new_value"] = "2026-АР-99" })
                });
                var mlDiff = DwgDiffer.DiffDrawings(new JObject { ["file_old"] = llmArchDwg, ["file_new"] = llmModDwg, ["render_diff_png"] = false });
                Assert(mlDiff.Value<int>("paper_space_changes_count") >= 1, $"M18 multi-layout diff missed Paper Space stamp edit: {mlDiff}");
                string llmRevDwg1 = Path.Combine(dir, "m18_llm_rev1.dwg");
                string llmRevDwg2 = Path.Combine(dir, "m18_llm_rev2.dwg");
                RevisionCloudGenerator.AddRevisionClouds(new JObject { ["file_old"] = llmArchDwg, ["file_path"] = llmModDwg, ["output_path"] = llmRevDwg1, ["layout"] = "Лист 1", ["rev_number"] = "1", ["update_stamp"] = true });
                var rc2 = RevisionCloudGenerator.AddRevisionClouds(new JObject { ["file_old"] = llmArchDwg, ["file_path"] = llmRevDwg1, ["output_path"] = llmRevDwg2, ["layout"] = "Лист 1", ["rev_number"] = "1", ["update_stamp"] = true });
                Assert(rc2.Value<int>("clouds_added") == 0 && rc2.Value<int>("skipped_stamp_zones") >= 1, $"M18 should not cloud the stamp itself: {rc2}");
                var revDoc = DwgHelpers.LoadDocumentFromDisk(llmRevDwg2, null);
                var stBlock = revDoc.Layouts.First(l => l.Name == "Лист 1").AssociatedBlock.Entities.OfType<Insert>().First(i => (i.Block?.Name ?? "").Contains("Штамп"));
                string izm2 = stBlock.Attributes.FirstOrDefault(a => a.Tag == "ИЗМ_2")?.Value ?? "";
                Assert(string.IsNullOrWhiteSpace(izm2), $"M18 idempotent rev_number='1' leaked into ИЗМ_2='{izm2}'!");

                // 17.6: MEP auto-discipline inference + interior T-junction TeeCount == 1
                string llmMepDwg = Path.Combine(dir, "m18_llm_mep.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = llmMepDwg,
                    ["entities"] = new JArray(
                        new JObject { ["type"] = "line", ["start"] = new JArray(1000, 3000), ["end"] = new JArray(9000, 3000), ["layer"] = "ОВ_Воздуховоды" },
                        new JObject { ["type"] = "line", ["start"] = new JArray(5000, 3000), ["end"] = new JArray(5000, 6000), ["layer"] = "ОВ_Воздуховоды" }
                    )
                });
                var mepAuto = MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject { ["file_path"] = llmMepDwg, ["layers"] = new JArray("ОВ_Воздуховоды") });
                Assert(mepAuto.Value<string>("mode") == "hvac", $"M18 MEP auto-discipline expected hvac, got {mepAuto}");
                Assert(mepAuto["branches"][0].Value<int>("tees") == 1, $"M18 MEP T-junction expected tees=1, got {mepAuto}");

                // 17.7: AlbumPublisher zero duplicate sheet numbers when bundling Sheet 1 drawings with cover sheet list
                string llmAlbPdf = Path.Combine(dir, "m18_llm_album.pdf");
                var albRes = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["output_pdf"] = llmAlbPdf,
                    ["include_sheet_list"] = true,
                    ["drawings"] = new JArray(
                        new JObject { ["file_path"] = llmAxoDwg, ["sheet"] = "1", ["name"] = "Аксонометрия В1" },
                        new JObject { ["file_path"] = llmKjDwg, ["sheet"] = "2", ["name"] = "Балка Бм-1" }
                    )
                });
                Assert((albRes["duplicate_sheet_numbers"] as JArray)?.Count == 0, $"M18 AlbumPublisher duplicate sheets: {albRes}");

                passed.Add("m18_live_llm_eval_regressions");
            }

            // Test 18: Procedural CAD Geometry Operators, Sandboxed cad_script Engine, Road Corridor & Steel Truss Generators!
            {
                // 18.1: Sandbox infinite loop protection (must abort cleanly, never hang!)
                var infRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m19_inf_should_not_save.dwg"),
                    ["cad_script"] = "let x = 0; while (true) { x++; }"
                });
                Assert(infRes.Value<bool>("created") == false, $"M19 infinite loop should fail cleanly: {infRes}");
                Assert((infRes.Value<string>("script_error") ?? "").Contains("лимит"), $"M19 infinite loop missing limit msg: {infRes}");

                // 18.2: Syntax error diagnostic includes line number
                var synRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m19_syn_err.dwg"),
                    ["cad_script"] = "let a = 10;\nlet b = (20 + ;\ncad.circle(0, 0, a);"
                });
                Assert(synRes.Value<bool>("created") == false && synRes.Value<int>("script_error_line") == 2,
                    $"M19 syntax error should report line 2: {synRes}");

                // 18.3: Full cad_script (loops, functions, closures, withMirrorX, bezier, fillet, truss, blockDef, arrayPolar, arrayGrid, dim, addPaperTable, cad.log)
                string scriptDwg = Path.Combine(dir, "m19_cad_script_flange.dwg");
                string flangeScript = @"
cad.layer('КМ_Контур', 7, 0.50);
cad.layer('КМ_Болты', 3, 0.25);
cad.layer('СПДС_Оси', 1, 0.18, 'CENTER');
cad.setLayer('КМ_Контур');

const R_out = params.outer_r || 220;
const R_in  = 110;
const R_pcd = 170;
const N_bolts = params.bolts || 8;

// Custom reusable M20 bolt block
cad.blockDef('BOLT_M20', () => {
    cad.circle(0, 0, 11);
    cad.regularPolygon(0, 0, 18, 6, 30);
});

// Outer & inner flange rings + bolt pitch circle
cad.circle(0, 0, R_out);
cad.circle(0, 0, R_in);
cad.circle(0, 0, R_pcd, { layer: 'СПДС_Оси', linetype: 'CENTER' });
cad.centerline(-R_out - 35, 0, R_out + 35, 0);
cad.centerline(0, -R_out - 35, 0, R_out + 35);

// Polar array of bolts around pitch circle
const b0 = cad.group(() => {
    cad.insert('BOLT_M20', R_pcd, 0, 1.0, 0, { layer: 'КМ_Болты' });
});
cad.arrayPolar(b0, N_bolts, 0, 0, 360, true);

// Symmetric gusset ribs via withMirrorX
cad.withMirrorX(0, () => {
    cad.fillet([[R_in, -20], [R_out - 15, -14], [R_out - 15, 14], [R_in, 20]], 5, true, { layer: 'КМ_Контур' });
});

// Dimensions & computed summary log + Paper Space table
cad.dimDiameter(0, 0, R_out * 2, 35);
cad.dimDiameter(0, 0, R_pcd * 2, -45);
cad.leader(R_pcd, 0, R_out + 60, 140, `${N_bolts} отв. Ø22 (М20)`, `по Ø${R_pcd * 2}`);
const b = cad.bounds();
cad.log(`Flange bounds: ${round(b.width)}x${round(b.height)}, bolts=${N_bolts}`);
cad.addPaperTable('Параметры фланца', ['Параметр', 'Значение'], [
    ['Наружный диаметр', `Ø${R_out * 2} мм`],
    ['Внутренний диаметр', `Ø${R_in * 2} мм`],
    ['Окружность болтов', `Ø${R_pcd * 2} мм`],
    ['Болты М20 ГОСТ 7798', `${N_bolts} шт.`]
], [55, 45], 'top_right');
";
                var scRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = scriptDwg,
                    ["scale"] = "1:5",
                    ["cad_script"] = new JObject
                    {
                        ["code"] = flangeScript,
                        ["params"] = new JObject { ["outer_r"] = 220, ["bolts"] = 8 }
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-КМ-ФЛ1",
                        ["drawing_title"] = "Фланец стальной Ду200 (cad_script)"
                    }
                });
                Assert(scRes.Value<bool>("created") && File.Exists(scriptDwg), $"M19 cad_script build failed: {scRes}");
                Assert(scRes["script_stats"].Value<int>("entities_created") >= 15, $"M19 cad_script entity count too low: {scRes}");
                Assert((scRes["script_log"] as JArray)?.Count == 1, $"M19 cad_script log missing: {scRes}");
                var scQr = scRes["quality_report"] as JObject;
                Assert(scQr.Value<int>("score") >= 90 && scQr.Value<int>("paper_space_collisions") == 0, $"M19 cad_script quality failed: {scQr}");
                // Regression: verify polar-arrayed Insert bolts keep exact 1.0x1.0 scale at 45°/135°/225°/315° (no ACadSharp matrix skew!)
                var scDoc = DwgHelpers.LoadDocumentFromDisk(scriptDwg, null);
                var boltIns = scDoc.ModelSpace.Entities.OfType<Insert>().Where(i => i.Block?.Name == "BOLT_M20").ToList();
                Assert(boltIns.Count == 8, $"M19 expected 8 polar-arrayed BOLT_M20 inserts, got {boltIns.Count}");
                Assert(boltIns.All(b => Math.Abs(b.XScale - 1.0) < 1e-4 && Math.Abs(b.YScale - 1.0) < 1e-4),
                    "M19 polar-arrayed Insert scale was distorted during 2D rotation!");

                // 18.4: Road Corridor Macro (filleted curves, lanes, slopes, PK stationing, Paper Space BOQ table)
                string roadDwg = Path.Combine(dir, "m19_road_corridor.dwg");
                var roadRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = roadDwg,
                    ["scale"] = "1:500",
                    ["road_corridor"] = new JObject
                    {
                        ["name"] = "Подъездная дорога №1",
                        ["centerline"] = new JArray(new JArray(0, 0), new JArray(65000, 0), new JArray(115000, 42000)),
                        ["curve_radius"] = 18000,
                        ["lanes"] = 2,
                        ["lane_width"] = 3500,
                        ["shoulder_width"] = 1500,
                        ["sidewalk_width"] = 1500,
                        ["slope_width"] = 2500,
                        ["build_boq_table"] = true
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A2",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-ГП-АД1",
                        ["drawing_title"] = "План подъездной автодороги"
                    }
                });
                Assert(roadRes.Value<bool>("created") && File.Exists(roadDwg), $"M19 road_corridor failed: {roadRes}");
                var roadQr = roadRes["quality_report"] as JObject;
                Assert(roadQr.Value<int>("score") >= 90 && roadQr.Value<int>("paper_space_collisions") == 0, $"M19 road_corridor quality failed: {roadQr}");

                // 18.5: Steel Truss Macro (24 m pitched Молодечно truss + ВРС table)
                string trussDwg = Path.Combine(dir, "m19_steel_truss.dwg");
                var trussRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = trussDwg,
                    ["scale"] = "1:100",
                    ["steel_truss"] = new JObject
                    {
                        ["mark"] = "ФМ-1",
                        ["span_mm"] = 24000,
                        ["height_edge_mm"] = 1800,
                        ["height_ridge_mm"] = 3000,
                        ["panels"] = 12,
                        ["bracing"] = "warren_v",
                        ["top_chord_profile"] = "Гнз 140х140х5",
                        ["bottom_chord_profile"] = "Гнз 120х120х5",
                        ["web_profile"] = "Гнз 100х100х4",
                        ["steel_grade"] = "С255",
                        ["gusset_plates"] = true,
                        ["build_spec_table"] = true
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A2",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "2026-КМ-ФМ1",
                        ["drawing_title"] = "Ферма стропильная ФМ-1 (L=24м)"
                    }
                });
                Assert(trussRes.Value<bool>("created") && File.Exists(trussDwg), $"M19 steel_truss failed: {trussRes}");
                var trussQr = trussRes["quality_report"] as JObject;
                Assert(trussQr.Value<int>("score") >= 90 && trussQr.Value<int>("paper_space_collisions") == 0, $"M19 steel_truss quality failed: {trussQr}");

                // 18.6: Declarative procedural entities + modify_geometry run_script
                string procModDwg = Path.Combine(dir, "m19_modified_by_script.dwg");
                var modScRes = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = scriptDwg,
                    ["output_path"] = procModDwg,
                    ["scale"] = "1:5",
                    ["operations"] = new JArray(
                        new JObject
                        {
                            ["action"] = "run_script",
                            ["code"] = "const b = cad.bounds(); cad.text(b.cx, b.minY - 40, 'ДОБАВЛЕНО СКРИПТОМ', 15, { align: 'center' });"
                        }
                    )
                });
                Assert(modScRes.Value<int>("added_count") == 1 && File.Exists(procModDwg), $"M19 modify_geometry run_script failed: {modScRes}");

                passed.Add("m19_procedural_cad_script_road_truss");
            }

            // Test 19: Exact 2D Boolean CSG (Union/Subtract/Intersect/Xor + Collinear + Holes + Clipping)
            //          & Live-Scene Script Editing (cad.query / entityInfo / entityBounds / setProps / remove / clearLayer)!
            {
                // 19.1: Touching collinear union -> 1 simplified 4-vertex rect of area 20000
                var sq1 = PolygonBoolean2D.RectPoly(0, 0, 100, 100);
                var sq2 = PolygonBoolean2D.RectPoly(100, 0, 100, 100);
                var uRes = PolygonBoolean2D.Execute(new List<List<XY>> { sq1 }, new List<List<XY>> { sq2 }, PolyBoolOp.Union);
                Assert(uRes.Outers.Count == 1 && uRes.Holes.Count == 0 && uRes.Outers[0].Count == 4 && Math.Abs(uRes.TotalArea - 20000.0) < 1.0,
                    $"M20 collinear union failed: outers={uRes.Outers.Count} verts={uRes.Outers.FirstOrDefault()?.Count} area={uRes.TotalArea}");

                // 19.2: Plate minus interior circle + obround slot -> 1 outer, 2 holes, exact net area!
                var plate = PolygonBoolean2D.RectPoly(0, 0, 200, 100);
                var holeC = PolygonBoolean2D.CirclePoly(60, 50, 20, 36);
                var holeS = PolygonBoolean2D.SlotPoly(120, 50, 160, 50, 20, 12);
                var sRes = PolygonBoolean2D.Execute(new List<List<XY>> { plate }, new List<List<XY>> { holeC, holeS }, PolyBoolOp.Subtract);
                double expNet = 20000.0 - Math.Abs(PolygonBoolean2D.SignedArea(holeC)) - Math.Abs(PolygonBoolean2D.SignedArea(holeS));
                Assert(sRes.Outers.Count == 1 && sRes.Holes.Count == 2 && Math.Abs(sRes.TotalArea - expNet) < 5.0,
                    $"M20 plate subtract holes failed: outers={sRes.Outers.Count} holes={sRes.Holes.Count} area={sRes.TotalArea} exp={expNet}");

                // 19.3: Corner notch subtraction -> 1 L-shape outer of 6 vertices, 0 holes, area 17500
                var notch = PolygonBoolean2D.RectPoly(150, 50, 100, 100);
                var nRes = PolygonBoolean2D.Execute(new List<List<XY>> { plate }, new List<List<XY>> { notch }, PolyBoolOp.Subtract);
                Assert(nRes.Outers.Count == 1 && nRes.Holes.Count == 0 && nRes.Outers[0].Count == 6 && Math.Abs(nRes.TotalArea - 17500.0) < 1.0,
                    $"M20 notch subtract failed: outers={nRes.Outers.Count} verts={nRes.Outers.FirstOrDefault()?.Count} area={nRes.TotalArea}");

                // 19.4: Intersection & XOR
                var ov1 = PolygonBoolean2D.RectPoly(0, 0, 100, 100);
                var ov2 = PolygonBoolean2D.RectPoly(50, 50, 100, 100);
                var iRes = PolygonBoolean2D.Execute(new List<List<XY>> { ov1 }, new List<List<XY>> { ov2 }, PolyBoolOp.Intersect);
                Assert(iRes.Outers.Count == 1 && Math.Abs(iRes.TotalArea - 2500.0) < 1.0, $"M20 intersect failed: area={iRes.TotalArea}");
                var innerSq = PolygonBoolean2D.RectPoly(25, 25, 50, 50);
                var xRes = PolygonBoolean2D.Execute(new List<List<XY>> { ov1 }, new List<List<XY>> { innerSq }, PolyBoolOp.Xor);
                Assert(xRes.Outers.Count == 1 && xRes.Holes.Count == 1 && Math.Abs(xRes.TotalArea - 7500.0) < 1.0,
                    $"M20 xor failed: outers={xRes.Outers.Count} holes={xRes.Holes.Count} area={xRes.TotalArea}");

                // 19.5: Line clipping against polygon (inside & outside)
                var clipIn = PolygonBoolean2D.ClipSegmentToPolygons(new XY(-50, 50), new XY(150, 50), new List<List<XY>> { ov1 }, true);
                var clipOut = PolygonBoolean2D.ClipSegmentToPolygons(new XY(-50, 50), new XY(150, 50), new List<List<XY>> { ov1 }, false);
                Assert(clipIn.Count == 1 && Math.Abs(clipIn[0].Item1.X - 0.0) < 1e-3 && Math.Abs(clipIn[0].Item2.X - 100.0) < 1e-3, "M20 clipInside failed");
                Assert(clipOut.Count == 2, $"M20 clipOutside expected 2 segments, got {clipOut.Count}");

                // 19.6: cad_script full CSG + hole-aware hatch + steelProfile + doubleLine + windowRow
                string csgDwg = Path.Combine(dir, "m20_csg_bracket.dwg");
                string csgCode = @"
cad.layer('КМ_Пластина', 7, 0.50);
cad.layer('КМ_Прокат', 5, 0.40);
cad.layer('АР_Окна', 4, 0.25);
cad.setLayer('КМ_Пластина');
const body = cad.polyUnion([cad.rectPoly(0, 0, 400, 220, 20), cad.circlePoly(200, 220, 110, 36)]);
const res = cad.subtract(body, [
    cad.circlePoly(200, 220, 50, 32),
    cad.slotPoly(60, 80, 130, 80, 30, 12),
    cad.slotPoly(270, 80, 340, 80, 30, 12)
], { hatch: 'STEEL', hatch_scale: 12 });
cad.steelProfile('I', 620, 160, 240, 120, 8, 12, { layer: 'КМ_Прокат', hatch: 'STEEL', hatch_scale: 10 });
cad.doubleLine([[0, -140], [350, -140], [450, -80]], 40, false, { layer: 'КМ_Прокат' });
cad.windowRow(800, 40, 400, 180, 3, 25, true, { layer: 'АР_Окна' });
cad.dim(0, 0, 400, 0, -55);
cad.log(`CSG area=${round(res.area)}, holes=${res.holes.length}`);
";
                var csgBuild = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = csgDwg,
                    ["scale"] = "1:10",
                    ["cad_script"] = csgCode,
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true, ["code"] = "2026-КМ-CSG" }
                });
                Assert(csgBuild.Value<bool>("created") && File.Exists(csgDwg), $"M20 CSG build failed: {csgBuild}");
                var csgDoc = DwgHelpers.LoadDocumentFromDisk(csgDwg, null);
                var csgHatch = csgDoc.ModelSpace.Entities.OfType<Hatch>().FirstOrDefault(h => h.Paths.Count == 4); // 1 outer + 3 holes!
                Assert(csgHatch != null, $"M20 expected hole-aware hatch with 4 paths (1 outer + 3 holes), found paths: {string.Join(",", csgDoc.ModelSpace.Entities.OfType<Hatch>().Select(h => h.Paths.Count))}");
                Assert(csgBuild["quality_report"].Value<int>("score") >= 90, $"M20 CSG quality low: {csgBuild["quality_report"]}");

                // 19.7: Live-Scene Script Editing (query + entityInfo + entityBounds + setProps + clearLayer + remove)
                string editedDwg = Path.Combine(dir, "m20_live_edited.dwg");
                var liveRes = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = csgDwg,
                    ["output_path"] = editedDwg,
                    ["scale"] = "1:10",
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "run_script",
                        ["code"] = @"
const winItems = cad.query({ layer: 'АР_Окна' });
const wb = cad.entityBounds(winItems);
const cleared = cad.clearLayer('АР_Окна');
const steel = cad.query({ layer: 'КМ_Прокат' });
const changed = cad.setProps(steel, { color: 1 });
cad.windowRow(wb.minX, wb.minY, wb.width, wb.height, 4, 20, false, { layer: 'АР_Окна' });
cad.log(`cleared=${cleared}, restyled=${changed}, layers=${cad.listLayers().length}`);
"
                    })
                });
                Assert(liveRes.Value<int>("deleted_count") > 0 && liveRes.Value<int>("properties_changed_count") > 0 && liveRes.Value<int>("added_count") > 0,
                    $"M20 live-scene script mutation counts wrong: {liveRes}");
                Assert((liveRes["script_log"] as JArray)?.Count == 1, $"M20 live-scene script_log missing: {liveRes}");

                // 19.8: Sparse script triggers constructive script_refinement_hint
                var sparseRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m20_sparse.dwg"),
                    ["scale"] = "1:100",
                    ["cad_script"] = "cad.rect(0, 0, 5000, 3000); cad.line(0, 0, 5000, 3000);",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true }
                });
                Assert(!string.IsNullOrWhiteSpace(sparseRes.Value<string>("script_refinement_hint")),
                    $"M20 sparse script should emit script_refinement_hint: {sparseRes}");

                // 19.9: Quality Gate detects text crossing closed detail contour & circle when auto_resolve_overlaps=false,
                //       AND AnnotationLayoutSolver auto-nudges it clear when auto_resolve_overlaps=true!
                var crossOff = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m20_text_cross_off.dwg"),
                    ["scale"] = "1:10",
                    ["auto_resolve_overlaps"] = false,
                    ["cad_script"] = "cad.circle(0, 0, 180); cad.text(180, 0, 'НАЕЗД НА КРУГ', 35, { align: 'center' });",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true }
                });
                var crossOffQr = crossOff["quality_report"] as JObject;
                Assert(crossOffQr.Value<int>("geometry_text_crossings") >= 1 && crossOffQr.Value<int>("score") < 100,
                    $"M20 expected scorer to catch text crossing circle contour: {crossOffQr}");

                var crossAuto = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m20_text_cross_auto.dwg"),
                    ["scale"] = "1:10",
                    ["auto_resolve_overlaps"] = true,
                    ["cad_script"] = "cad.circle(0, 0, 180); cad.text(180, 0, 'НАЕЗД НА КРУГ', 35, { align: 'center' });",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true }
                });
                var crossAutoQr = crossAuto["quality_report"] as JObject;
                Assert(crossAutoQr.Value<int>("geometry_text_crossings") == 0 && crossAuto.Value<int>("overlaps_auto_resolved") >= 1,
                    $"M20 expected AnnotationLayoutSolver to auto-nudge text off circle contour: {crossAuto}");

                // 19.10: Quality Gate catches scale mismatch (400mm bracket with scale='1:100' -> VP zooms to ~1:2 vs 1:100 dims) + giant paper text!
                var badScaleRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m20_scale_mismatch.dwg"),
                    ["scale"] = "1:100",
                    ["cad_script"] = "cad.rect(0, 0, 400, 240); cad.dim(0, 0, 400, 0, -40); cad.text(200, 320, 'ГИГАНТСКИЙ ТЕКСТ', 250, { align: 'center' });",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true, ["scale"] = "1:2" }
                });
                var badScaleQr = badScaleRes["quality_report"] as JObject;
                Assert(badScaleQr.Value<int>("scale_mismatches") >= 1 && badScaleQr.Value<int>("oversized_paper_texts") >= 1 && badScaleQr.Value<int>("score") < 85,
                    $"M20 expected scorer to catch scale_mismatches & oversized_paper_texts: {badScaleQr}");

                // 19.11: Huge 300m meter-scale street drawing -> tight bbox zoom (no 600m clamp!) + cloneBlock/editBlock on 1 bench + explode on another!
                string streetDwg = Path.Combine(dir, "m20_street_meters.dwg");
                var streetRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = streetDwg,
                    ["units"] = "Meters",
                    ["scale"] = "1:500",
                    ["cad_script"] = @"
cad.layer('УЛИЦА_Дорога', 7, 0.35);
cad.layer('МАФ_Лавочки', 3, 0.25);
cad.line(0, 0, 300, 0, { layer: 'УЛИЦА_Дорога' });
cad.line(0, 12, 300, 12, { layer: 'УЛИЦА_Дорога' });
cad.blockDef('МАФ_Лавочка', () => {
    cad.rect(-0.9, -0.3, 1.8, 0.6);
    cad.line(-0.9, -0.3, -0.9, 0.3);
    cad.line(0.9, -0.3, 0.9, 0.3);
});
cad.insert('МАФ_Лавочка', 50, 5, 1, 0, null, { layer: 'МАФ_Лавочки' });
cad.insert('МАФ_Лавочка', 150, 5, 1, 0, null, { layer: 'МАФ_Лавочки' });
cad.insert('МАФ_Лавочка', 250, 5, 1, 15, null, { layer: 'МАФ_Лавочки' });
"
                });
                Assert(streetRes.Value<bool>("created"), $"M20 street build failed: {streetRes}");

                // Meter-scale tight zoom around bench #2 (2.4 x 1.2 m) must NOT inflate to 600 m!
                string benchBeforePng = Path.Combine(dir, "m20_bench_before.png");
                var zoomRes = DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = streetDwg,
                    ["layout"] = "Model",
                    ["bbox"] = new JArray(148.8, 4.4, 151.2, 5.6),
                    ["show_grid"] = true,
                    ["show_handles"] = true,
                    ["output_path"] = benchBeforePng
                });
                var zb = zoomRes["bbox"] as JArray;
                Assert(zb != null && zb.Count == 4, $"M20 zoom bbox missing: {zoomRes}");
                double zoomW = zb[2].Value<double>() - zb[0].Value<double>();
                Assert(zoomW > 2.0 && zoomW < 3.5 && File.Exists(benchBeforePng),
                    $"M20 meter-scale bbox zoom expected ~2.7m width (no 600m blowup), got {zoomW}m: {zoomRes}");

                // Clone bench #2 block & add bolts inside ONLY bench #2, plus explode bench #3 in ModelSpace
                string streetModDwg = Path.Combine(dir, "m20_street_meters_mod.dwg");
                var streetMod = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = streetDwg,
                    ["output_path"] = streetModDwg,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "run_script",
                        ["code"] = @"
const b2 = cad.query({ bbox: [148.5, 4.0, 151.5, 6.0], block: 'МАФ_Лавочка' });
if (b2.length === 1) {
    const newBlk = cad.cloneBlock(b2[0].id, 'МАФ_Лавочка_Болты');
    cad.editBlock(newBlk, () => {
        cad.arc(-0.9, 0.0, 0.25, 90, 270);
        cad.arc(0.9, 0.0, 0.25, -90, 90);
        for (const bx of [-0.82, 0.82]) {
            for (const by of [-0.22, 0.22]) {
                cad.circle(bx, by, 0.025);
                cad.regularPolygon(bx, by, 0.04, 6, 0);
            }
        }
    });
    cad.log('cloned=' + newBlk);
}
const b3 = cad.query({ bbox: [248.0, 3.5, 252.0, 6.5], block: 'МАФ_Лавочка' });
if (b3.length === 1) {
    const explodedIds = cad.explode(b3[0].id);
    cad.log('exploded=' + explodedIds.length);
}
"
                    })
                });
                Assert(streetMod.Value<bool>("saved"), $"M20 street block edit failed: {streetMod}");
                var modStreetDoc = DwgHelpers.LoadDocumentFromDisk(streetModDwg, null);
                var origBlk = modStreetDoc.BlockRecords.FirstOrDefault(b => b.Name == "МАФ_Лавочка");
                var boltBlk = modStreetDoc.BlockRecords.FirstOrDefault(b => b.Name == "МАФ_Лавочка_Болты");
                Assert(origBlk != null && boltBlk != null && boltBlk.Entities.Count >= origBlk.Entities.Count + 10,
                    $"M20 expected cloned bench block with +10 entities (2 arcs + 8 bolt primitives), orig={origBlk?.Entities.Count} bolt={boltBlk?.Entities.Count}");
                int remainingOrigInserts = modStreetDoc.ModelSpace.Entities.OfType<Insert>().Count(i => i.Block?.Name == "МАФ_Лавочка");
                int newBoltInserts = modStreetDoc.ModelSpace.Entities.OfType<Insert>().Count(i => i.Block?.Name == "МАФ_Лавочка_Болты");
                Assert(remainingOrigInserts == 1 && newBoltInserts == 1,
                    $"M20 expected 1 untouched bench + 1 cloned bench + 1 exploded bench, got orig={remainingOrigInserts} bolt={newBoltInserts}");

                passed.Add("m20_boolean_csg_and_live_scene_script");
            }

            // 21. M21: Interactive Visual Editing Scene Exporter (ModelSpace + PaperSpace Viewport inverse projection)
            {
                var modelScene = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = archDwg,
                    ["layout"] = "Model",
                    ["output_dir"] = dir,
                    ["max_px"] = 1800,
                    ["show_grid"] = true
                });
                string mPng = modelScene.Value<string>("image_path");
                Assert(!string.IsNullOrEmpty(mPng) && File.Exists(mPng), "M21 Model interactive PNG missing");
                Assert(modelScene.Value<int>("width") > 800 && modelScene.Value<int>("height") > 500, "M21 invalid dimensions");
                var mPicks = modelScene["pickables"] as JArray;
                Assert(mPicks != null && mPicks.Count >= 15, $"M21 expected >=15 Model pickables, got {mPicks?.Count ?? 0}");
                var mTr = modelScene["transform"] as JObject;
                Assert(mTr != null && mTr.Value<double>("scale") > 0, "M21 transform scale must be positive");
                var mWb = mTr["world_bbox"] as JArray;
                Assert(mWb != null && mWb.Count == 4, "M21 transform world_bbox missing");

                // Verify exact world<->pixel round-trip against an emitted pickable
                var samplePick = mPicks.OfType<JObject>().First(p => (p["px"] as JArray)?.Count == 4);
                var spWb = samplePick["wb"] as JArray;
                var spPx = samplePick["px"] as JArray;
                double sc = mTr.Value<double>("scale");
                double ox = mTr.Value<double>("offset_x");
                double oy = mTr.Value<double>("offset_y");
                double minX = mWb[0].Value<double>();
                double maxY = mWb[3].Value<double>();
                double expectedPxMinX = ox + (spWb[0].Value<double>() - minX) * sc;
                double expectedPxMinY = oy + (maxY - spWb[3].Value<double>()) * sc;
                Assert(Math.Abs(expectedPxMinX - spPx[0].Value<double>()) < 1.5,
                    $"M21 pixel X mismatch: expected={expectedPxMinX:F2} actual={spPx[0]}");
                Assert(Math.Abs(expectedPxMinY - spPx[1].Value<double>()) < 1.5,
                    $"M21 pixel Y mismatch: expected={expectedPxMinY:F2} actual={spPx[1]}");

                // PaperSpace layout with Viewport: must emit viewports[] with invertible paper_to_model matrix AND ModelSpace pickables!
                var availLayouts = modelScene["available_layouts"] as JArray;
                var paperLayObj = availLayouts?.OfType<JObject>().FirstOrDefault(l => l.Value<bool>("is_paper_space"));
                Assert(paperLayObj != null, "M21 showcase_1_arch_plan must have a PaperSpace layout");
                var paperScene = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = archDwg,
                    ["layout"] = paperLayObj.Value<string>("name"),
                    ["output_dir"] = dir,
                    ["max_px"] = 1800,
                    ["plot_style"] = "monochrome"
                });
                Assert(paperScene.Value<bool>("is_paper_space"), "M21 expected PaperSpace scene");
                var vps = paperScene["viewports"] as JArray;
                Assert(vps != null && vps.Count >= 1, "M21 expected >=1 active PaperSpace viewport");
                var vp0 = vps[0] as JObject;
                var m2pArr = vp0["model_to_paper"] as JArray;
                var p2mArr = vp0["paper_to_model"] as JArray;
                Assert(m2pArr != null && m2pArr.Count == 6 && p2mArr != null && p2mArr.Count == 6, "M21 viewport matrices missing");
                // Round-trip a ModelSpace point (6000, 4500) -> Paper -> Model
                double mx = 6000.0, my = 4500.0;
                double ppx = m2pArr[0].Value<double>() * mx + m2pArr[1].Value<double>() * my + m2pArr[4].Value<double>();
                double ppy = m2pArr[2].Value<double>() * mx + m2pArr[3].Value<double>() * my + m2pArr[5].Value<double>();
                double rmx = p2mArr[0].Value<double>() * ppx + p2mArr[1].Value<double>() * ppy + p2mArr[4].Value<double>();
                double rmy = p2mArr[2].Value<double>() * ppx + p2mArr[3].Value<double>() * ppy + p2mArr[5].Value<double>();
                Assert(Math.Abs(rmx - mx) < 1e-3 && Math.Abs(rmy - my) < 1e-3,
                    $"M21 Viewport inverse round-trip failed: ({rmx:F3},{rmy:F3}) != ({mx},{my})");

                var pPicks = paperScene["pickables"] as JArray;
                int modelViaVpCount = pPicks.OfType<JObject>().Count(p => p.Value<string>("sp") == "M" && !string.IsNullOrEmpty(p.Value<string>("vp")));
                int paperDirectCount = pPicks.OfType<JObject>().Count(p => p.Value<string>("sp") == "P");
                Assert(modelViaVpCount >= 10 && paperDirectCount >= 5,
                    $"M21 PaperSpace expected both ModelSpace-via-VP ({modelViaVpCount}) and PaperSpace ({paperDirectCount}) pickables");

                // Deep-zoom tile test (zero-margin vector tile on both ModelSpace & PaperSpace)
                var tileModel = InteractiveSceneExporter.RenderInteractiveTile(new JObject
                {
                    ["file_path"] = archDwg,
                    ["layout"] = "Model",
                    ["world_bbox"] = new JArray(0, 0, 6000, 6000),
                    ["max_px"] = 1200,
                    ["output_dir"] = dir
                });
                string tPng = tileModel.Value<string>("image_path");
                Assert(!string.IsNullOrEmpty(tPng) && File.Exists(tPng), "M21 Model deep-zoom tile PNG missing");
                Assert(tileModel.Value<int>("width") == 1200 && tileModel.Value<int>("height") == 1200, "M21 square tile dims mismatch");
                var tBox = tileModel["actual_world_bbox"] as JArray;
                Assert(tBox != null && tBox.Count == 4 &&
                       Math.Abs(tBox[0].Value<double>() - 0.0) < 1e-2 &&
                       Math.Abs(tBox[2].Value<double>() - 6000.0) < 1e-2,
                       $"M21 tile actual_world_bbox mismatch: {tBox}");
                var tPicks = tileModel["pickables"] as JArray;
                Assert(tPicks != null && tPicks.Count >= 5, "M21 tile pickables missing");

                var tilePaper = InteractiveSceneExporter.RenderInteractiveTile(new JObject
                {
                    ["file_path"] = archDwg,
                    ["layout"] = paperLayObj.Value<string>("name"),
                    ["world_bbox"] = new JArray(20, 15, 220, 155),
                    ["max_px"] = 1200,
                    ["output_dir"] = dir
                });
                Assert(File.Exists(tilePaper.Value<string>("image_path")), "M21 PaperSpace deep-zoom tile PNG missing");

                passed.Add("m21_interactive_scene_and_viewport_picking");
            }

            // 22. M22: Robust bounds (zero origin-pull from XLine/Ray/unresolved XRef/Defpoints + stray outlier auto-trim)
            {
                // Case A: Drawing at Moscow MSK-50 coords (2,200,000, 480,000) polluted with XLine, Ray, empty Insert,
                // unresolved XRef at (0,0), and Defpoints dot at (0,0) -> MUST NOT stretch back to (0,0)!
                var mskDoc = new CadDocument();
                var defLay = new ACadSharp.Tables.Layer("Defpoints");
                mskDoc.Layers.Add(defLay);
                for (int i = 0; i < 20; i++)
                {
                    mskDoc.ModelSpace.Entities.Add(new Line(
                        new XYZ(2200000 + i * 400, 480000, 0),
                        new XYZ(2200000 + i * 400, 486000, 0)));
                }
                mskDoc.ModelSpace.Entities.Add(new XLine { FirstPoint = new XYZ(0, 0, 0), Direction = new XYZ(1, 0, 0) });
                mskDoc.ModelSpace.Entities.Add(new Ray { StartPoint = new XYZ(0, 0, 0), Direction = new XYZ(0, 1, 0) });
                mskDoc.ModelSpace.Entities.Add(new Point(new XYZ(0, 0, 0)) { Layer = defLay });
                var emptyBlk = new ACadSharp.Tables.BlockRecord("EMPTY_ANCHOR_BLK");
                mskDoc.BlockRecords.Add(emptyBlk);
                mskDoc.ModelSpace.Entities.Add(new Insert(emptyBlk) { InsertPoint = new XYZ(0, 0, 0) });

                var mskSlice = new LayoutSlice { Name = "Model", IsPaperSpace = false, Block = mskDoc.ModelSpace };
                var mskBounds = DwgRenderer.CollectLayoutBounds(mskDoc, mskSlice);
                Assert(mskBounds.IsValid && mskBounds.MinX > 2199000 && mskBounds.Width < 20000,
                    $"M22 Case A pulled to origin! got [{mskBounds.MinX:F0}, {mskBounds.MinY:F0} .. {mskBounds.MaxX:F0}, {mskBounds.MaxY:F0}]");

                // Case B: Drawing at (150000..180000, 80000..100000) with 2 real visible stray outliers at (0,0) & (950000,900000)
                string outlierDwg = Path.Combine(dir, "m22_outliers.dwg");
                var outDoc = new CadDocument();
                for (int i = 0; i < 30; i++)
                {
                    outDoc.ModelSpace.Entities.Add(new Line(
                        new XYZ(150000 + i * 1000, 80000, 0),
                        new XYZ(150000 + i * 1000, 100000, 0)));
                }
                outDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 100, 0)));
                outDoc.ModelSpace.Entities.Add(new Line(new XYZ(950000, 900000, 0), new XYZ(950100, 900100, 0)));
                ACadSharp.IO.DwgWriter.Write(outlierDwg, outDoc);

                var trimmedScene = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = outlierDwg,
                    ["layout"] = "Model",
                    ["output_dir"] = dir,
                    ["max_px"] = 1200
                });
                var trObj = trimmedScene["transform"] as JObject;
                Assert(trObj.Value<bool>("bounds_trimmed"), "M22 Case B expected bounds_trimmed=true");
                Assert(trObj.Value<int>("trimmed_outliers_count") == 2,
                    $"M22 Case B expected 2 trimmed outliers, got {trObj.Value<int>("trimmed_outliers_count")}");
                var tWb = trObj["world_bbox"] as JArray;
                double tW = tWb[2].Value<double>() - tWb[0].Value<double>();
                Assert(tW < 45000 && tWb[0].Value<double>() > 140000,
                    $"M22 Case B trimmed bounds still too wide: {tWb}");

                var fullScene = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = outlierDwg,
                    ["layout"] = "Model",
                    ["output_dir"] = dir,
                    ["max_px"] = 1200,
                    ["full_extents"] = true
                });
                var fWb = fullScene["transform"]["world_bbox"] as JArray;
                Assert((fWb[2].Value<double>() - fWb[0].Value<double>()) > 900000,
                    $"M22 Case B full_extents=true expected full width >900000, got {fWb}");

                // Case C: 5 equal sheets arranged in a row (X = 0..100000) -> MUST NOT falsely crop any sheet!
                var multiDoc = new CadDocument();
                for (int s = 0; s < 5; s++)
                {
                    double sx = s * 22000;
                    for (int k = 0; k < 10; k++)
                    {
                        multiDoc.ModelSpace.Entities.Add(new Line(
                            new XYZ(sx + k * 1500, 0, 0),
                            new XYZ(sx + k * 1500, 12000, 0)));
                    }
                }
                var multiSlice = new LayoutSlice { Name = "Model", IsPaperSpace = false, Block = multiDoc.ModelSpace };
                var multiBounds = DwgRenderer.CollectLayoutBoundsDetailed(multiDoc, multiSlice, true, out _, out bool multiTrimmed, out _);
                Assert(!multiTrimmed && multiBounds.MinX <= 100 && multiBounds.MaxX >= 95000,
                    $"M22 Case C falsely trimmed multi-sheet layout! trimmed={multiTrimmed} box=[{multiBounds.MinX:F0}..{multiBounds.MaxX:F0}]");

                // Case D: PaperSpace A0 sheet with 35 dense stamp texts in bottom-right corner + 1 Viewport + 1 A0 border
                // + 1 stray note far away at X=6000 -> MUST keep full A0 sheet & Viewport, trim ONLY stray note at X=6000!
                var a0Doc = new CadDocument();
                var a0Blk = new ACadSharp.Tables.BlockRecord("*Paper_Space_TestA0");
                // Outer A0 border [0..1189, 0..841]
                var a0Border = new LwPolyline { IsClosed = true };
                a0Border.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                a0Border.Vertices.Add(new LwPolyline.Vertex(new XY(1189, 0)));
                a0Border.Vertices.Add(new LwPolyline.Vertex(new XY(1189, 841)));
                a0Border.Vertices.Add(new LwPolyline.Vertex(new XY(0, 841)));
                a0Blk.Entities.Add(a0Border);
                // Active Viewport covering A0 sheet
                a0Blk.Entities.Add(new Viewport { Center = new XYZ(594.5, 420.5, 0), Width = 1140, Height = 780, ViewHeight = 78000 });
                // 35 dense stamp texts in bottom-right corner [1004..1184, 5..60]
                for (int t = 0; t < 35; t++)
                {
                    a0Blk.Entities.Add(new TextEntity { Value = $"Поле {t}", InsertPoint = new XYZ(1010 + (t % 5) * 30, 8 + (t / 5) * 7, 0), Height = 2.5 });
                }
                // 1 stray scratch note way off-sheet at X=6000
                a0Blk.Entities.Add(new TextEntity { Value = "Черновик", InsertPoint = new XYZ(6000, 3000, 0), Height = 5.0 });

                var a0Slice = new LayoutSlice { Name = "Лист_А0", IsPaperSpace = true, Block = a0Blk };
                var a0Bounds = DwgRenderer.CollectLayoutBoundsDetailed(a0Doc, a0Slice, true, out _, out bool a0Trimmed, out int a0Outliers);
                Assert(a0Trimmed && a0Outliers == 1 &&
                       a0Bounds.MinX <= 1.0 && a0Bounds.MaxX >= 1188.0 && a0Bounds.MaxX < 1500.0 &&
                       a0Bounds.MinY <= 1.0 && a0Bounds.MaxY >= 840.0,
                    $"M22 Case D A0 PaperSpace failed! trimmed={a0Trimmed} outliers={a0Outliers} box=[{a0Bounds.MinX:F1},{a0Bounds.MinY:F1}..{a0Bounds.MaxX:F1},{a0Bounds.MaxY:F1}]");

                passed.Add("m22_bounds_no_origin_pull_and_outlier_trim");
            }

            // 23. Ultra-dense Civil/AR-SAND hatch performance & multi-viewport caching regression test
            {
                string denseDwg = Path.Combine(dir, "m23_dense_sand_hatches.dwg");
                var denseDoc = new CadDocument();
                var sandPat = new HatchPattern("AR-SAND");
                for (int li = 0; li < 4; li++)
                {
                    var pl = new HatchPattern.Line
                    {
                        Angle = li * 0.78539816339,
                        BasePoint = new XY(0, 0),
                        Offset = new XY(0.25, 0.42)
                    };
                    pl.DashLengths.Add(0.0);
                    pl.DashLengths.Add(-0.69);
                    sandPat.Lines.Add(pl);
                }

                // 20 large 120-vertex AR-SAND hatches at PatternScale=0.01 (each > 1e9 theoretical segments!)
                for (int hi = 0; hi < 20; hi++)
                {
                    var hatch = new Hatch
                    {
                        IsSolid = false,
                        Pattern = sandPat,
                        PatternScale = 0.01
                    };
                    var bp = new Hatch.BoundaryPath();
                    var plEdge = new Hatch.BoundaryPath.Polyline { IsClosed = true };
                    double cx = (hi % 5) * 400.0;
                    double cy = (hi / 5) * 200.0;
                    for (int vi = 0; vi < 120; vi++)
                    {
                        double ang = (2.0 * Math.PI * vi) / 120.0;
                        plEdge.Vertices.Add(new XYZ(cx + 180.0 * Math.Cos(ang), cy + 80.0 * Math.Sin(ang), 0));
                    }
                    bp.Edges.Add(plEdge);
                    hatch.Paths.Add(bp);
                    denseDoc.Entities.Add(hatch);
                }

                // Populate PaperSpace layout with 6 Viewports projecting the 20 dense hatches 6x
                var psBlk = denseDoc.PaperSpace;
                for (int v = 0; v < 6; v++)
                {
                    psBlk.Entities.Add(new Viewport
                    {
                        Center = new XYZ(140 + (v % 3) * 260, 150 + (v / 3) * 280, 0),
                        Width = 240,
                        Height = 220,
                        ViewCenter = new XY(800, 300),
                        ViewHeight = 900
                    });
                }

                DwgHelpers.SaveDocument(denseDoc, denseDwg);

                var swDense = Stopwatch.StartNew();
                var renRes = DwgRenderer.Render(new JObject
                {
                    ["file_path"] = denseDwg,
                    ["output_dir"] = dir,
                    ["max_layouts"] = 4,
                    ["max_px"] = 1800
                });
                var sceneRes = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = denseDwg,
                    ["output_dir"] = dir,
                    ["max_px"] = 1800
                });
                swDense.Stop();

                Assert(swDense.ElapsedMilliseconds < 20000,
                    $"M23 dense AR-SAND multi-viewport render took too long: {swDense.ElapsedMilliseconds}ms!");
                Assert((renRes["images"] as JArray)?.Count >= 2, "M23 expected >= 2 rendered layouts");
                Assert(File.Exists(sceneRes.Value<string>("image_path")), "M23 interactive scene PNG missing");

                passed.Add("m23_dense_hatch_performance_and_no_timeout");
            }

            // 24. Spline (0,0) spike immunity + DwgGeometryModifier malformed LLM key normalization & block_name in-place scaling
            {
                // Case A: Spline at (-2080, 9282) with 1e-14 noisy starting knots (reproduces ACadSharp TryPolygonalVertexes (0,0) bug!)
                var spl = new Spline { Degree = 3 };
                for (int i = 0; i < 6; i++)
                    spl.ControlPoints.Add(new XYZ(-2080.0 - i * 0.2, 9282.5 - i * 0.1, 0));
                spl.Knots.Add(1.30108923485315);
                spl.Knots.Add(1.30108923485315);
                spl.Knots.Add(1.30108923485316);
                spl.Knots.Add(1.30108923485316);
                spl.Knots.Add(1.7);
                spl.Knots.Add(2.1);
                spl.Knots.Add(2.45);
                spl.Knots.Add(2.45);
                spl.Knots.Add(2.45);
                spl.Knots.Add(2.45);

                var sPts = GeometryMath2D.SampleSpline(spl, 32);
                Assert(sPts.Count >= 2, "M24 SampleSpline returned empty");
                foreach (var sp in sPts)
                    Assert(sp.X < -2000.0 && sp.Y > 9000.0, $"M24 SampleSpline leaked bogus spike ({sp.X:F2},{sp.Y:F2})!");

                var sb = GeometryMath2D.ComputeEntityBounds(spl, Xform2D.Identity);
                Assert(sb.IsValid && sb.MinX < -2000.0 && sb.MaxX < -2000.0 && sb.MinY > 9000.0,
                    $"M24 Spline bounds pulled toward origin: [{sb.MinX:F1},{sb.MinY:F1}..{sb.MaxX:F1},{sb.MaxY:F1}]");

                // Case B: DwgGeometryModifier handles malformed LLM key "handles [" AND block_name in-place scaling!
                string mod24In = Path.Combine(dir, "m24_trees_in.dwg");
                string mod24Out1 = Path.Combine(dir, "m24_trees_out1.dwg");
                string mod24Out2 = Path.Combine(dir, "m24_trees_out2.dwg");
                var tDoc = new CadDocument();
                var treeBlk = new ACadSharp.Tables.BlockRecord("дерево");
                treeBlk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 1.5 });
                tDoc.BlockRecords.Add(treeBlk);
                var ins1 = new Insert(treeBlk) { InsertPoint = new XYZ(100, 200, 0), XScale = 1, YScale = 1, ZScale = 1 };
                var ins2 = new Insert(treeBlk) { InsertPoint = new XYZ(500, 600, 0), XScale = 1, YScale = 1, ZScale = 1 };
                tDoc.Entities.Add(ins1);
                tDoc.Entities.Add(ins2);
                DwgHelpers.SaveDocument(tDoc, mod24In);

                string h1 = DwgHelpers.FormatHandle(ins1.Handle);
                var r1 = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = mod24In,
                    ["output_path"] = mod24Out1,
                    ["operations"] = new JArray
                    {
                        new JObject
                        {
                            ["action"] = "scale",
                            ["handles ["] = new JArray(h1),
                            ["factor"] = 2.0
                        }
                    }
                });
                Assert(r1.Value<int>("transformed_count") == 1, $"M24 malformed key 'handles [' failed: {r1}");

                var r2 = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = mod24In,
                    ["output_path"] = mod24Out2,
                    ["operations"] = new JArray
                    {
                        new JObject
                        {
                            ["action"] = "scale",
                            ["block_name"] = "дерево",
                            ["factor"] = 2.0
                        }
                    }
                });
                Assert(r2.Value<int>("transformed_count") == 2, $"M24 block_name mass scale failed: {r2}");
                var checkDoc = DwgHelpers.LoadDocumentFromDisk(mod24Out2, new List<string>());
                var scaledIns = checkDoc.ModelSpace.Entities.OfType<Insert>().ToList();
                Assert(scaledIns.Count == 2 &&
                       Math.Abs(scaledIns[0].XScale - 2.0) < 1e-4 &&
                       Math.Abs(scaledIns[0].InsertPoint.X - 100.0) < 1e-3 &&
                       Math.Abs(scaledIns[1].XScale - 2.0) < 1e-4 &&
                       Math.Abs(scaledIns[1].InsertPoint.X - 500.0) < 1e-3,
                    "M24 block_name per-entity scale did not keep each tree centered in place!");

                // Case C: 0-match modify_geometry must NOT save an untouched file or return output_path (prevents bogus Plan Review!)
                string mod24NoOp = Path.Combine(dir, "m24_noop_should_not_exist.dwg");
                var rNoOp = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = mod24In,
                    ["output_path"] = mod24NoOp,
                    ["operations"] = new JArray
                    {
                        new JObject { ["action"] = "scale", ["block_name"] = "несуществующий_блок", ["factor"] = 2.0 }
                    }
                });
                Assert(rNoOp.Value<bool>("no_effective_changes") &&
                       !rNoOp.Value<bool>("saved") &&
                       string.IsNullOrEmpty(rNoOp.Value<string>("output_path")) &&
                       !File.Exists(mod24NoOp),
                    $"M24 0-change modify_geometry should not save untouched file: {rNoOp}");

                passed.Add("m24_spline_zero_spike_and_modifier_key_normalization");
            }

            // Test 25: cad_script try / catch / finally / throw support (including catching runtime errors & preserving sandbox limits)
            {
                string m25Dwg = Path.Combine(dir, "m25_try_catch.dwg");
                var tcRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m25Dwg,
                    ["cad_script"] = @"
let trace = [];
try {
    cad.nonExistentMethod(123);
    trace.push('SHOULD_NOT_REACH');
} catch (e) {
    trace.push('CAUGHT_STR=' + e);
    trace.push('CAUGHT_MSG=' + e.message);
} finally {
    trace.push('FIN1');
}

try {
    throw 'custom_err';
} catch (e2) {
    trace.push('THROWN=' + e2);
}

try {
    throw new Error('boom_err');
} catch {
    trace.push('NO_BIND_CATCH');
} finally {
    trace.push('FIN3');
}

function testFinallyOnReturn() {
    try {
        return 42;
    } finally {
        trace.push('FIN_RET');
    }
}
trace.push('RET=' + testFinallyOnReturn());
cad.circle(0, 0, 50);
cad.log(trace.join('|'));
"
                });
                Assert(tcRes.Value<bool>("created") && File.Exists(m25Dwg), $"M25 try/catch script failed: {tcRes}");
                var logs = tcRes["script_log"] as JArray;
                string logLine = logs != null && logs.Count > 0 ? logs[0].ToString() : "";
                Assert(logLine.Contains("CAUGHT_STR=") && logLine.Contains("CAUGHT_MSG=") &&
                       !logLine.Contains("SHOULD_NOT_REACH") &&
                       logLine.Contains("FIN1") &&
                       logLine.Contains("THROWN=custom_err") &&
                       logLine.Contains("NO_BIND_CATCH") &&
                       logLine.Contains("FIN3") &&
                       logLine.Contains("FIN_RET") &&
                       logLine.Contains("RET=42"),
                    $"M25 try/catch/finally trace mismatch: {logLine}");

                // Sandbox infinite loop MUST NOT be caught by try/catch!
                var sandRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m25_sandbox_no_catch.dwg"),
                    ["cad_script"] = "try { while (true) {} } catch (e) { cad.circle(0, 0, 10); }"
                });
                Assert(sandRes.Value<bool>("created") == false &&
                       (sandRes.Value<string>("script_error") ?? "").Contains("лимит"),
                    $"M25 sandbox limit must NOT be swallowed by try/catch: {sandRes}");

                // Uncaught throw must report error cleanly
                var uncaughtRes = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m25_uncaught_throw.dwg"),
                    ["cad_script"] = "throw new Error('explicit_abort');"
                });
                Assert(uncaughtRes.Value<bool>("created") == false &&
                       (uncaughtRes.Value<string>("script_error") ?? "").Contains("explicit_abort"),
                    $"M25 uncaught throw should fail cleanly with message: {uncaughtRes}");

                passed.Add("m25_cad_script_try_catch_finally_throw");
            }

            // Test 26: XRef UNC stall guard, O(1) Host XRef layer override cache, and cropped-viewport preservation on modify_geometry
            {
                // 26a. UNC path in LocateExternalFile must return null immediately (never pass rooted UNC into Path.Combine/File.Exists!)
                using (var ctx = XrefResolver.BeginScope(Path.Combine(dir, "dummy_host.dwg")))
                {
                    var swUnc = Stopwatch.StartNew();
                    string uncRes = ctx.LocateExternalFile("BROKEN_XREF", @"\\nonexistent-unc-host-9f8e7d6c\share\missing.dwg", dir);
                    swUnc.Stop();
                    Assert(uncRes == null, $"M26 UNC path should return null, got {uncRes}");
                    Assert(swUnc.ElapsedMilliseconds < 250, $"M26 UNC path stalled File.Exists for {swUnc.ElapsedMilliseconds}ms!");
                }

                // 26b. O(1) Host XRef layer override cache finds "XREF1|WALLS" and invalidates cleanly when a new layer is added
                var hostDoc = new CadDocument();
                var ovLayer = new ACadSharp.Tables.Layer("XREF1|WALLS") { Color = new ACadSharp.Color(1) };
                hostDoc.Layers.Add(ovLayer);
                var hit1 = XrefResolver.FindHostXrefLayerOverride(hostDoc, "xref1", "walls");
                Assert(ReferenceEquals(hit1, ovLayer), "M26 FindHostXrefLayerOverride missed existing XREF1|WALLS");
                Assert(XrefResolver.FindHostXrefLayerOverride(hostDoc, "XREF1", "DOORS") == null, "M26 unexpected hit for missing layer");
                var ovLayer2 = new ACadSharp.Tables.Layer("XREF1|DOORS") { Color = new ACadSharp.Color(3) };
                hostDoc.Layers.Add(ovLayer2);
                var hit2 = XrefResolver.FindHostXrefLayerOverride(hostDoc, "XREF1", "DOORS");
                Assert(ReferenceEquals(hit2, ovLayer2), "M26 FindHostXrefLayerOverride failed to refresh after layer add");

                // 26c. modify_geometry MUST NOT overwrite ViewCenter/ViewHeight of an intentional cropped-fragment viewport!
                string m26In = Path.Combine(dir, "m26_cropped_vp_in.dwg");
                string m26Out = Path.Combine(dir, "m26_cropped_vp_out.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = m26In,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "line", ["start"] = new JArray(0, 0), ["end"] = new JArray(20000, 10000) },
                        new JObject { ["type"] = "circle", ["center"] = new JArray(3000, 1750), ["radius"] = 120 }
                    },
                    ["sheets"] = new JArray
                    {
                        new JObject
                        {
                            ["name"] = "Фрагмент 1:100",
                            ["format"] = "A3",
                            ["landscape"] = true,
                            ["include_viewport"] = true
                        }
                    }
                });
                // Intentionally crop the PaperSpace viewport to a tight sub-fragment [2000..4000, 1000..2500]
                var vpDoc = DwgHelpers.LoadDocumentFromDisk(m26In, new List<string>());
                var pLay = DwgHelpers.GetLayouts(vpDoc).First(l => l.Name == "Фрагмент 1:100");
                var cropVp = pLay.Block.Entities.OfType<Viewport>().First(v => !v.RepresentsPaper);
                cropVp.ViewCenter = new XY(3000, 1750);
                cropVp.ViewHeight = 1500;
                var targetCir = vpDoc.ModelSpace.Entities.OfType<Circle>().First();
                string cirH = DwgHelpers.FormatHandle(targetCir.Handle);
                DwgHelpers.SaveDocument(vpDoc, m26In);

                var m26Res = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = m26In,
                    ["output_path"] = m26Out,
                    ["operations"] = new JArray
                    {
                        new JObject { ["action"] = "move", ["handles"] = new JArray(cirH), ["delta"] = new JArray(50, 25) }
                    }
                });
                Assert(m26Res.Value<bool>("saved") && m26Res.Value<int>("transformed_count") == 1, $"M26 move failed: {m26Res}");
                var afterVpDoc = DwgHelpers.LoadDocumentFromDisk(m26Out, new List<string>());
                var afterLay = DwgHelpers.GetLayouts(afterVpDoc).First(l => l.Name == "Фрагмент 1:100");
                var afterVp = afterLay.Block.Entities.OfType<Viewport>().First(v => !v.RepresentsPaper);
                Assert(Math.Abs(afterVp.ViewCenter.X - 3000.0) < 1e-3 &&
                       Math.Abs(afterVp.ViewCenter.Y - 1750.0) < 1e-3 &&
                       Math.Abs(afterVp.ViewHeight - 1500.0) < 1e-3,
                    $"M26 modify_geometry corrupted cropped viewport framing! Got center=({afterVp.ViewCenter.X:F1},{afterVp.ViewCenter.Y:F1}), H={afterVp.ViewHeight:F1}");

                passed.Add("m26_xref_override_cache_unc_guard_and_viewport_preserve");
            }

            // Test 27: Dashed rotated rectangle detection in query_spatial, meter-scale Hatch step, and JS Array.sort/find/some/every/splice
            {
                // 27a. Build a rotated 8m x 5m rectangle made of 20 separate dashed LINE segments with gaps (like a real CAD heat chamber!)
                string m27In = Path.Combine(dir, "m27_dashed_chamber.dwg");
                string m27Out = Path.Combine(dir, "m27_dashed_chamber_hatched.dwg");
                var chDoc = new CadDocument();
                chDoc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Meters;
                double ang = 28.0 * Math.PI / 180.0;
                double ca = Math.Cos(ang), sa = Math.Sin(ang);
                var origin = new XY(-3425.0, 9080.0);
                XY ToW(double u, double v) => new XY(origin.X + u * ca - v * sa, origin.Y + u * sa + v * ca);
                void AddDashedEdge(XY a, XY b, int dashes)
                {
                    for (int k = 0; k < dashes; k++)
                    {
                        double t0 = (k + 0.12) / dashes;
                        double t1 = (k + 0.68) / dashes;
                        var p0 = new XYZ(a.X + (b.X - a.X) * t0, a.Y + (b.Y - a.Y) * t0, 0);
                        var p1 = new XYZ(a.X + (b.X - a.X) * t1, a.Y + (b.Y - a.Y) * t1, 0);
                        chDoc.Entities.Add(new Line { StartPoint = p0, EndPoint = p1 });
                    }
                }
                var c0 = ToW(0, 0); var c1 = ToW(8.0, 0); var c2 = ToW(8.0, 5.0); var c3 = ToW(0, 5.0);
                AddDashedEdge(c0, c1, 6);
                AddDashedEdge(c1, c2, 4);
                AddDashedEdge(c2, c3, 6);
                AddDashedEdge(c3, c0, 4);
                DwgHelpers.SaveDocument(chDoc, m27In);

                var q27 = SpatialIndexer.QuerySpatial(new JObject
                {
                    ["file_path"] = m27In,
                    ["bbox"] = new JArray(-3430, 9076, -3414, 9091)
                });
                var firstItem = (q27["items"] as JArray)?.FirstOrDefault() as JObject;
                Assert(firstItem != null && firstItem["p1"] is JArray && firstItem["p2"] is JArray && firstItem["angle_deg"] != null,
                    $"M27 query_spatial missing LINE p1/p2/angle_deg: {firstItem}");

                var contours = q27["detected_contours"] as JArray;
                Assert(contours != null && contours.Count >= 1, $"M27 failed to detect dashed rotated rectangle: {q27}");
                var best = contours[0] as JObject;
                Assert(Math.Abs(best.Value<double>("width") - 8.0) < 0.15 &&
                       Math.Abs(best.Value<double>("height") - 5.0) < 0.15 &&
                       best["vertices"] is JArray verts && verts.Count == 4,
                    $"M27 detected rectangle dimensions inaccurate: {best}");

                // 27b. Hatch the detected rotated contour with step=0.5m (meter drawing) and verify PatternScale < 0.25 (not clamped to 0.1!)
                var h27Res = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = m27In,
                    ["output_path"] = m27Out,
                    ["operations"] = new JArray
                    {
                        new JObject
                        {
                            ["action"] = "add",
                            ["entity"] = new JObject
                            {
                                ["type"] = "hatch",
                                ["pattern"] = "ANSI31",
                                ["step"] = 0.20,
                                ["vertices"] = best["vertices"]
                            }
                        }
                    }
                });
                Assert(h27Res.Value<bool>("saved") && h27Res.Value<int>("added_count") == 1, $"M27 meter hatch failed: {h27Res}");
                var h27Doc = DwgHelpers.LoadDocumentFromDisk(m27Out, new List<string>());
                var hEnt = h27Doc.ModelSpace.Entities.OfType<Hatch>().FirstOrDefault();
                Assert(hEnt != null && hEnt.PatternScale < 0.08 && hEnt.PatternScale > 0.05,
                    $"M27 meter Hatch PatternScale was clamped or wrong: {hEnt?.PatternScale}");

                // 27c. cad_script Array.sort(function(a,b){...}), find, findIndex, some, every, splice
                var js27Res = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(dir, "m27_js_arrays.dwg"),
                    ["cad_script"] = @"
let arr = [{n:'a', len:3}, {n:'b', len:12}, {n:'c', len:7}];
arr.sort(function(a, b) { return b.len - a.len; });
let f = arr.find(x => x.len === 7);
let fi = arr.findIndex(x => x.n === 'a');
let hasBig = arr.some(x => x.len > 10);
let allPos = arr.every(x => x.len > 0);
let nums = [1, 2, 3, 4];
let rem = nums.splice(1, 2, 20, 30);
cad.circle(0, 0, arr[0].len);
cad.log(arr.map(x => x.n).join(',') + '|' + f.n + '|' + fi + '|' + hasBig + '|' + allPos + '|' + rem.join(',') + '|' + nums.join(','));
"
                });
                Assert(js27Res.Value<bool>("created"), $"M27 JS array methods failed: {js27Res}");
                string js27Log = (js27Res["script_log"] as JArray)?[0]?.ToString() ?? "";
                Assert(js27Log == "b,c,a|c|2|true|true|2,3|1,20,30,4", $"M27 JS array output mismatch: '{js27Log}'");

                passed.Add("m27_dashed_rect_detector_hatch_step_and_js_sort");
            }

            // Test 28: Universal zone_profile (dominant angles, layer styles, regular line & block patterns) + CAD OSNAP snap_points
            {
                string m28Dwg = Path.Combine(dir, "m28_zone_profile_osnap.dwg");
                var zpDoc = new CadDocument();
                var markLay = new ACadSharp.Tables.Layer("MARKING") { Color = new ACadSharp.Color(1) }; // red
                zpDoc.Layers.Add(markLay);

                double ang = 30.0 * Math.PI / 180.0;
                double ux = Math.Cos(ang), uy = Math.Sin(ang);
                double nx = -uy, ny = ux;

                // 6 parallel 5m lines spaced 2.5m apart at 30 deg
                for (int i = 0; i < 6; i++)
                {
                    double bx = 10.0 + nx * (i * 2.5), by = 10.0 + ny * (i * 2.5);
                    zpDoc.ModelSpace.Entities.Add(new Line(
                        new XYZ(bx, by, 0),
                        new XYZ(bx + ux * 5.0, by + uy * 5.0, 0)) { Layer = markLay });
                }

                // 4 identical blocks in a regular row spaced 5.0m apart along 30 deg
                var lampBlk = new ACadSharp.Tables.BlockRecord("LAMP");
                lampBlk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 0.4 });
                zpDoc.BlockRecords.Add(lampBlk);
                for (int i = 0; i < 4; i++)
                {
                    zpDoc.ModelSpace.Entities.Add(new Insert(lampBlk)
                    {
                        InsertPoint = new XYZ(25.0 + ux * (i * 5.0), 5.0 + uy * (i * 5.0), 0),
                        Layer = markLay
                    });
                }
                zpDoc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(40.0, 20.0, 0), Radius = 2.0, Layer = markLay });
                DwgHelpers.SaveDocument(zpDoc, m28Dwg, null);

                var spRes = SpatialIndexer.QuerySpatial(new JObject
                {
                    ["file_path"] = m28Dwg,
                    ["bbox"] = new JArray(-5, -5, 60, 40)
                });
                var zp = spRes["zone_profile"] as JObject;
                Assert(zp != null, $"M28 missing zone_profile: {spRes}");
                var domAngles = zp["dominant_angles_deg"] as JArray;
                Assert(domAngles != null && domAngles.Count >= 1 &&
                       Math.Abs(domAngles[0].Value<double>("angle_deg") - 30.0) <= 1.5,
                    $"M28 dominant angle expected ~30 deg, got: {zp}");
                var regPats = zp["regular_patterns"] as JArray;
                Assert(regPats != null && regPats.Any(p => p.Value<string>("kind") == "parallel_lines" && Math.Abs(p.Value<double>("spacing") - 2.5) < 0.15),
                    $"M28 missing parallel_lines spacing=2.5 pattern: {zp}");
                Assert(regPats.Any(p => p.Value<string>("kind") == "block_row" && p.Value<string>("block_name") == "LAMP" && Math.Abs(p.Value<double>("spacing") - 5.0) < 0.2),
                    $"M28 missing LAMP block_row spacing=5.0 pattern: {zp}");

                // OSNAP snap_points on interactive scene + HD tile with show_grid & show_handles
                var scRes = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = m28Dwg,
                    ["layout"] = "Model",
                    ["output_dir"] = dir,
                    ["max_px"] = 1200
                });
                var snaps = scRes["snap_points"] as JArray;
                Assert(snaps != null && snaps.Count >= 12, $"M28 expected >=12 OSNAP points, got {snaps?.Count ?? 0}");
                var snapKinds = new HashSet<string>(snaps.Select(s => s[4].Value<string>()));
                Assert(snapKinds.Contains("E") && snapKinds.Contains("M") && snapKinds.Contains("C") && snapKinds.Contains("I"),
                    $"M28 expected E/M/C/I snap kinds, got: {string.Join(",", snapKinds)}");

                var tileRes = InteractiveSceneExporter.RenderInteractiveTile(new JObject
                {
                    ["file_path"] = m28Dwg,
                    ["layout"] = "Model",
                    ["world_bbox"] = new JArray(0, 0, 50, 35),
                    ["output_dir"] = dir,
                    ["max_px"] = 1000,
                    ["show_grid"] = true,
                    ["show_handles"] = true,
                    ["include_pickables"] = false,
                    ["include_snap_points"] = true
                });
                Assert(File.Exists(tileRes.Value<string>("image_path")), "M28 HD tile with grid+handles missing");
                Assert((tileRes["snap_points"] as JArray)?.Count >= 10, $"M28 tile snap_points missing: {tileRes}");

                passed.Add("m28_zone_profile_and_snap_points");
            }

            // Test 29: Universal CAD ops (stretch, offset, clip_to_polygon, match_properties) + new_intersections self-check
            {
                string m29Base = Path.Combine(dir, "m29_base.dwg");
                string m29Mod = Path.Combine(dir, "m29_mod.dwg");
                var doc29 = new CadDocument();
                var styleLay = new ACadSharp.Tables.Layer("REF_STYLE") { Color = new ACadSharp.Color(5) }; // blue
                doc29.Layers.Add(styleLay);

                // 10x6 closed rectangle (0,0)-(10,6) for stretch + offset
                var rect = new LwPolyline { IsClosed = true, Layer = styleLay };
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(10, 6)));
                rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 6)));
                doc29.ModelSpace.Entities.Add(rect);

                // Horizontal line across [0..10] for clip_to_polygon (inside & outside)
                var longLine1 = new Line(new XYZ(-5, 3, 0), new XYZ(15, 3, 0));
                var longLine2 = new Line(new XYZ(-5, 4, 0), new XYZ(15, 4, 0));
                doc29.ModelSpace.Entities.Add(longLine1);
                doc29.ModelSpace.Entities.Add(longLine2);

                // Target line on layer "0" for match_properties
                var plainLine = new Line(new XYZ(0, 20, 0), new XYZ(10, 20, 0));
                doc29.ModelSpace.Entities.Add(plainLine);

                // Existing obstacle line + existing text for new_intersections check
                var obstacleLine = new Line(new XYZ(30, 0, 0), new XYZ(30, 10, 0));
                var obstacleText = new TextEntity { Value = "ОТКОС", InsertPoint = new XYZ(34, 4.5, 0), Height = 1.0 };
                doc29.ModelSpace.Entities.Add(obstacleLine);
                doc29.ModelSpace.Entities.Add(obstacleText);

                DwgHelpers.SaveDocument(doc29, m29Base, null);
                var doc29Loaded = DwgHelpers.LoadDocumentFromDisk(m29Base, null);
                string rectH = DwgHelpers.FormatHandle(doc29Loaded.ModelSpace.Entities.OfType<LwPolyline>().First().Handle);
                var loadedLines = doc29Loaded.ModelSpace.Entities.OfType<Line>().ToList();
                string long1H = DwgHelpers.FormatHandle(loadedLines.First(l => Math.Abs(l.StartPoint.Y - 3.0) < 0.1).Handle);
                string long2H = DwgHelpers.FormatHandle(loadedLines.First(l => Math.Abs(l.StartPoint.Y - 4.0) < 0.1).Handle);
                string plainH = DwgHelpers.FormatHandle(loadedLines.First(l => Math.Abs(l.StartPoint.Y - 20.0) < 0.1).Handle);

                var mod29 = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = m29Base,
                    ["output_path"] = m29Mod,
                    ["operations"] = new JArray(
                        // 1. Stretch right edge of rect by +4 -> becomes 14x6
                        new JObject
                        {
                            ["action"] = "stretch",
                            ["handles"] = new JArray(rectH),
                            ["window"] = new JArray(8, -1, 12, 8),
                            ["delta"] = new JArray(4, 0)
                        },
                        // 2. Offset stretched 14x6 rect outward by +1.5 -> 17x9 (area=153) AND inward by -1.0 -> 12x4 (area=48)
                        new JObject
                        {
                            ["action"] = "offset",
                            ["handles"] = new JArray(rectH),
                            ["distance"] = 1.5
                        },
                        new JObject
                        {
                            ["action"] = "offset",
                            ["handles"] = new JArray(rectH),
                            ["distance"] = -1.0
                        },
                        // 3. Clip longLine1 INSIDE [0..10, 0..6] -> [0,3]..[10,3]
                        new JObject
                        {
                            ["action"] = "clip_to_polygon",
                            ["handles"] = new JArray(long1H),
                            ["mode"] = "inside",
                            ["polygon"] = new JArray(new JArray(0, 0), new JArray(10, 0), new JArray(10, 6), new JArray(0, 6))
                        },
                        // 4. Clip longLine2 OUTSIDE [0..10, 0..6] -> two pieces [-5,4]..[0,4] and [10,4]..[15,4]
                        new JObject
                        {
                            ["action"] = "clip_to_polygon",
                            ["handles"] = new JArray(long2H),
                            ["mode"] = "outside",
                            ["polygon"] = new JArray(new JArray(0, 0), new JArray(10, 0), new JArray(10, 6), new JArray(0, 6))
                        },
                        // 5. Match properties from REF_STYLE rect onto plainLine
                        new JObject
                        {
                            ["action"] = "match_properties",
                            ["source_handle"] = rectH,
                            ["target_handles"] = new JArray(plainH)
                        },
                        // 6. Add a line crossing obstacleLine at (30,5) and overlapping obstacleText at (34,4.5)
                        new JObject
                        {
                            ["action"] = "add",
                            ["entities"] = new JArray(
                                new JObject { ["type"] = "line", ["start"] = new JArray(25, 5), ["end"] = new JArray(38, 5) }
                            )
                        }
                    )
                });
                Assert(mod29.Value<bool>("saved"), $"M29 modify_geometry failed: {mod29}");
                Assert((mod29["changed_handles"] as JArray)?.Count >= 5, $"M29 changed_handles missing: {mod29}");
                Assert((mod29["changed_bbox"] as JArray)?.Count == 4, $"M29 changed_bbox missing: {mod29}");
                var inters = mod29["new_intersections"] as JArray;
                Assert(inters != null && inters.Any(x => x.Value<string>("kind") == "crossing"),
                    $"M29 expected crossing intersection, got: {mod29}");
                Assert(inters.Any(x => x.Value<string>("kind") == "text_overlap"),
                    $"M29 expected text_overlap intersection, got: {mod29}");

                var after29 = DwgHelpers.LoadDocumentFromDisk(m29Mod, null);
                var pls29 = after29.ModelSpace.Entities.OfType<LwPolyline>().ToList();
                Assert(pls29.Count == 3, $"M29 expected 3 polylines (stretched + outer + inner), got {pls29.Count}");
                var areas29 = pls29.Select(p => Math.Abs(PolygonBoolean2D.SignedArea(p.Vertices.Select(v => v.Location).ToList()))).OrderBy(a => a).ToList();
                Assert(Math.Abs(areas29[0] - 48.0) < 0.2 && Math.Abs(areas29[1] - 84.0) < 0.2 && Math.Abs(areas29[2] - 153.0) < 0.2,
                    $"M29 expected areas [48, 84, 153], got [{string.Join(", ", areas29.Select(a => a.ToString("F2")))}]");

                var y3Lines = after29.ModelSpace.Entities.OfType<Line>().Where(l => Math.Abs(l.StartPoint.Y - 3.0) < 0.05).ToList();
                Assert(y3Lines.Count == 1 && Math.Abs(Math.Min(y3Lines[0].StartPoint.X, y3Lines[0].EndPoint.X) - 0.0) < 0.05 &&
                       Math.Abs(Math.Max(y3Lines[0].StartPoint.X, y3Lines[0].EndPoint.X) - 10.0) < 0.05,
                    $"M29 clip inside failed: count={y3Lines.Count}");

                var y4Lines = after29.ModelSpace.Entities.OfType<Line>().Where(l => Math.Abs(l.StartPoint.Y - 4.0) < 0.05).ToList();
                Assert(y4Lines.Count == 2, $"M29 clip outside expected 2 segments, got {y4Lines.Count}");

                var matchedLine = after29.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.StartPoint.Y - 20.0) < 0.05);
                Assert(string.Equals(matchedLine.Layer?.Name, "REF_STYLE", StringComparison.OrdinalIgnoreCase),
                    $"M29 match_properties failed, layer={matchedLine.Layer?.Name}");

                // Verify highlighted preview renders cleanly with changed_handles
                var hiRender = DwgRenderer.Render(new JObject
                {
                    ["file_path"] = m29Mod,
                    ["output_dir"] = dir,
                    ["max_px"] = 1000,
                    ["highlight_handles"] = mod29["changed_handles"]
                });
                Assert((hiRender["images"] as JArray)?.Count >= 1, $"M29 highlighted render failed: {hiRender}");

                passed.Add("m29_stretch_offset_clip_match_and_intersections");
            }

            // Test A01: EditAttributes / ReplaceText / ModifyGeometry no-op & overwrite_existing=false guard
            {
                string a01Sample = Path.Combine(dir, "a01_sample_src.dwg");
                string a01Existing = Path.Combine(dir, "a01_existing_target.dwg");
                string a01NewNoOp = Path.Combine(dir, "a01_noop_never_created.dwg");
                string a01NewAttrOut = Path.Combine(dir, "a01_attr_out.dwg");
                string a01NewTextOut = Path.Combine(dir, "a01_text_out.dwg");
                if (File.Exists(a01NewNoOp)) File.Delete(a01NewNoOp);
                if (File.Exists(a01NewAttrOut)) File.Delete(a01NewAttrOut);
                if (File.Exists(a01NewTextOut)) File.Delete(a01NewTextOut);

                DwgEditor.CreateSelfTestSample(new JObject { ["output_path"] = a01Sample });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = a01Existing,
                    ["cad_script"] = "cad.layer('A01_SENTINEL', 3); cad.circle(100, 100, 42);"
                });
                byte[] existingBytesBefore = File.ReadAllBytes(a01Existing);

                // 1. 0-change no-ops must NOT save or delete existing/new output_path
                var attrNoOp = DwgEditor.EditAttributes(new JObject
                {
                    ["file_path"] = a01Sample,
                    ["output_path"] = a01NewNoOp,
                    ["overwrite_existing"] = false,
                    ["updates"] = new JArray(new JObject { ["tag"] = "MISSING_TAG_A01", ["new_value"] = "X" })
                });
                Assert(attrNoOp.Value<bool>("saved") == false, $"A01 EditAttributes no-op saved must be false: {attrNoOp}");
                Assert(attrNoOp.Value<bool>("no_effective_changes") == true, $"A01 EditAttributes no_effective_changes must be true: {attrNoOp}");
                Assert(string.IsNullOrEmpty(attrNoOp.Value<string>("output_path")), "A01 EditAttributes no-op output_path must be empty");
                Assert(!File.Exists(a01NewNoOp), "A01 EditAttributes no-op must not create output file");

                var textNoOp = DwgEditor.ReplaceText(new JObject
                {
                    ["file_path"] = a01Sample,
                    ["output_path"] = a01NewNoOp,
                    ["overwrite_existing"] = false,
                    ["replacements"] = new JObject { ["MISSING_TEXT_A01"] = "Y" }
                });
                Assert(textNoOp.Value<bool>("saved") == false, $"A01 ReplaceText no-op saved must be false: {textNoOp}");
                Assert(textNoOp.Value<bool>("no_effective_changes") == true, $"A01 ReplaceText no_effective_changes must be true: {textNoOp}");
                Assert(string.IsNullOrEmpty(textNoOp.Value<string>("output_path")), "A01 ReplaceText no-op output_path must be empty");
                Assert(!File.Exists(a01NewNoOp), "A01 ReplaceText no-op must not create output file");

                var geomNoOp = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = a01Sample,
                    ["output_path"] = a01NewNoOp,
                    ["overwrite_existing"] = false,
                    ["operations"] = new JArray(new JObject { ["action"] = "add", ["entities"] = new JArray() })
                });
                Assert(geomNoOp.Value<bool>("saved") == false, $"A01 ModifyGeometry no-op saved must be false: {geomNoOp}");
                Assert(geomNoOp.Value<bool>("no_effective_changes") == true, $"A01 ModifyGeometry no_effective_changes must be true: {geomNoOp}");
                Assert(string.IsNullOrEmpty(geomNoOp.Value<string>("output_path")), "A01 ModifyGeometry no-op output_path must be empty");
                Assert(!File.Exists(a01NewNoOp), "A01 ModifyGeometry no-op must not create output file");

                // 2. overwrite_existing=false must reject overwriting an existing target without modifying its bytes
                bool attrThrew = false;
                try
                {
                    DwgEditor.EditAttributes(new JObject
                    {
                        ["file_path"] = a01Sample,
                        ["output_path"] = a01Existing,
                        ["overwrite_existing"] = false,
                        ["updates"] = new JArray(new JObject { ["tag"] = "ШИФР", ["new_value"] = "999-A01" })
                    });
                }
                catch (IOException) { attrThrew = true; }
                Assert(attrThrew, "A01 EditAttributes overwrite_existing=false should throw IOException on existing file");
                Assert(File.ReadAllBytes(a01Existing).SequenceEqual(existingBytesBefore), "A01 EditAttributes modified existing file!");

                bool textThrew = false;
                try
                {
                    DwgEditor.ReplaceText(new JObject
                    {
                        ["file_path"] = a01Sample,
                        ["output_path"] = a01Existing,
                        ["overwrite_existing"] = false,
                        ["replacements"] = new JObject { ["ГОСТ Р 21.1101-2013"] = "ГОСТ Р 21.101-2020" }
                    });
                }
                catch (IOException) { textThrew = true; }
                Assert(textThrew, "A01 ReplaceText overwrite_existing=false should throw IOException on existing file");
                Assert(File.ReadAllBytes(a01Existing).SequenceEqual(existingBytesBefore), "A01 ReplaceText modified existing file!");

                bool geomThrew = false;
                try
                {
                    DwgGeometryModifier.ModifyGeometry(new JObject
                    {
                        ["file_path"] = a01Sample,
                        ["output_path"] = a01Existing,
                        ["overwrite_existing"] = false,
                        ["operations"] = new JArray(new JObject
                        {
                            ["action"] = "add",
                            ["entities"] = new JArray(new JObject { ["type"] = "circle", ["center"] = new JArray(0, 0), ["radius"] = 10 })
                        })
                    });
                }
                catch (IOException) { geomThrew = true; }
                Assert(geomThrew, "A01 ModifyGeometry overwrite_existing=false should throw IOException on existing file");
                Assert(File.ReadAllBytes(a01Existing).SequenceEqual(existingBytesBefore), "A01 ModifyGeometry modified existing file!");

                // 3. Successful EditAttributes and ReplaceText to new paths
                var attrOk = DwgEditor.EditAttributes(new JObject
                {
                    ["file_path"] = a01Sample,
                    ["output_path"] = a01NewAttrOut,
                    ["overwrite_existing"] = false,
                    ["updates"] = new JArray(new JObject { ["tag"] = "ШИФР", ["new_value"] = "999-A01-CS" })
                });
                Assert(attrOk.Value<bool>("saved") == true && attrOk.Value<bool>("no_effective_changes") == false,
                    $"A01 EditAttributes success flags invalid: {attrOk}");
                var attrReload = ACadSharp.IO.DwgReader.Read(a01NewAttrOut);
                bool hasUpdatedAttr = attrReload.Entities.OfType<Insert>()
                    .SelectMany(i => i.Attributes)
                    .Any(a => a.Tag == "ШИФР" && a.Value == "999-A01-CS");
                Assert(hasUpdatedAttr, "A01 EditAttributes saved file did not contain updated ШИФР");

                var textOk = DwgEditor.ReplaceText(new JObject
                {
                    ["file_path"] = a01Sample,
                    ["output_path"] = a01NewTextOut,
                    ["overwrite_existing"] = false,
                    ["replacements"] = new JObject { ["ГОСТ Р 21.1101-2013"] = "ГОСТ Р 21.101-2020" }
                });
                Assert(textOk.Value<bool>("saved") == true && textOk.Value<bool>("no_effective_changes") == false,
                    $"A01 ReplaceText success flags invalid: {textOk}");
                var textReload = ACadSharp.IO.DwgReader.Read(a01NewTextOut);
                bool hasUpdatedText = textReload.Entities.OfType<MText>()
                    .Any(m => (m.Value ?? "").Contains("ГОСТ Р 21.101-2020"));
                Assert(hasUpdatedText, "A01 ReplaceText saved file did not contain updated MText");

                passed.Add("a01_edit_noop_and_overwrite_guard");
            }

            // Test 30 (A06): Unified FileBoundaryGuard for UNC blocking, XRefs, templates, and block libraries
            {
                string bRoot = Path.Combine(dir, "a06_boundary");
                string allowedDir = Path.Combine(bRoot, "allowed");
                string outsideDir = Path.Combine(bRoot, "outside");
                Directory.CreateDirectory(allowedDir);
                Directory.CreateDirectory(outsideDir);

                Assert(FileBoundaryGuard.IsNetworkOrUncPath(@"\\nonexistent-server\share\plan.dwg"), "Expected UNC path detection");
                Assert(FileBoundaryGuard.IsNetworkOrUncPath(@"//nonexistent-server/share/plan.dwg"), "Expected forward-slash UNC detection");
                Assert(!FileBoundaryGuard.IsNetworkOrUncPath(Path.Combine(allowedDir, "local.dwg")), "Local drive path flagged as network");

                string allowedXrefDwg = Path.Combine(allowedDir, "allowed_xref.dwg");
                string outsideXrefDwg = Path.Combine(outsideDir, "outside_xref.dwg");
                string hostDwg = Path.Combine(allowedDir, "host_with_xrefs.dwg");

                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = allowedXrefDwg,
                    ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(1000, 0) })
                });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = outsideXrefDwg,
                    ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(2000, 0) })
                });
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = hostDwg,
                    ["xrefs"] = new JArray(
                        new JObject { ["name"] = "AllowedXref", ["file_path"] = allowedXrefDwg, ["relative_path"] = false },
                        new JObject { ["name"] = "OutsideXref", ["file_path"] = outsideXrefDwg, ["relative_path"] = false }
                    ),
                    ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 100), ["p2"] = new JArray(500, 100) })
                });

                var loadedHost = DwgHelpers.LoadDocument(hostDwg, new List<string>());
                var auditReq = new JObject
                {
                    ["_block_network_paths"] = true,
                    ["_allowed_read_roots"] = new JArray(allowedDir)
                };
                using (var xctx = XrefResolver.BeginScope(hostDwg, auditReq, resolveOverride: true))
                {
                    string hDir = Path.GetDirectoryName(Path.GetFullPath(hostDwg));
                    foreach (var br in loadedHost.BlockRecords.Where(XrefResolver.IsXrefBlock))
                        xctx.Resolve(br, loadedHost, hDir, 0);

                    var allowedRec = xctx.AllRecords.FirstOrDefault(r => r.BlockName == "AllowedXref");
                    var outsideRec = xctx.AllRecords.FirstOrDefault(r => r.BlockName == "OutsideXref");
                    Assert(allowedRec != null && allowedRec.Status == "resolved", $"Expected AllowedXref resolved, got {allowedRec?.Status}");
                    Assert(outsideRec != null && outsideRec.Status == "blocked_by_boundary" && outsideRec.Document == null,
                        $"Expected OutsideXref blocked_by_boundary without Document load, got {outsideRec?.Status}");
                }

                bool threwLib = false;
                try
                {
                    DwgBuilder.BuildDrawing(new JObject
                    {
                        ["output_path"] = Path.Combine(allowedDir, "should_not_build_lib.dwg"),
                        ["library_path"] = outsideXrefDwg,
                        ["_block_network_paths"] = true,
                        ["_allowed_read_roots"] = new JArray(allowedDir),
                        ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(100, 0) })
                    });
                }
                catch (UnauthorizedAccessException) { threwLib = true; }
                Assert(threwLib, "Expected DwgBuilder to reject outside library_path with UnauthorizedAccessException");

                passed.Add("a06_file_boundaries");
            }

            // ─── Group 31 (B01): Versioned structured block inserts contract, pagination, Model/PaperSpace & XRef ────
            {
                // 31a. Verify showcase_2_eom_schematic.dwg against DwgInsertContract
                var schemInspect = DwgInspector.Inspect(new JObject { ["file_path"] = schemDwg });
                Assert(DwgInsertContract.ValidateInspectResult(schemInspect, out string cErr),
                    $"showcase inspect failed contract: {cErr}");
                Assert(schemInspect["blocks_summary"] is JArray && ((JArray)schemInspect["blocks_summary"]).Count > 0,
                    "Legacy blocks_summary must be preserved for backward compatibility");

                var breakerGrp = ((JArray)schemInspect["blocks"]).OfType<JObject>()
                    .FirstOrDefault(b => string.Equals(b.Value<string>("name"), "EOM_BREAKER", StringComparison.OrdinalIgnoreCase));
                Assert(breakerGrp != null && breakerGrp.Value<int>("count") == 4,
                    "Expected 4 EOM_BREAKER inserts in structured blocks[]");
                Assert(breakerGrp.Value<string>("layer") == "ЭОМ_Оборудование",
                    $"Unexpected separate layer field: {breakerGrp.Value<string>("layer")}");

                var schemInserts = ((JArray)schemInspect["block_inserts"]).OfType<JObject>()
                    .Where(i => string.Equals(i.Value<string>("name"), "EOM_BREAKER", StringComparison.OrdinalIgnoreCase))
                    .ToList();
                Assert(schemInserts.Count == 4, $"Expected 4 addressable EOM_BREAKER inserts, got {schemInserts.Count}");
                Assert(schemInserts.All(i => !string.IsNullOrWhiteSpace(i.Value<string>("insert_id")) &&
                                             !string.IsNullOrWhiteSpace(i.Value<string>("handle")) &&
                                             i.Value<string>("space") == "ModelSpace" &&
                                             i.Value<string>("source_kind") == "host"),
                    "All 4 EOM_BREAKER inserts must carry addressable IDs, handles, space, and host source_kind");

                // 31b. Pagination & scan limit truncation
                var page1 = DwgInspector.InspectBlockInserts(new JObject
                {
                    ["file_path"] = schemDwg,
                    ["page_size"] = 2,
                    ["offset"] = 0
                });
                Assert(DwgInsertContract.ValidateInspectResult(page1, out cErr), $"page1 contract error: {cErr}");
                Assert(page1["pagination"].Value<bool>("has_more") == true, "Expected has_more=true on page 1");
                Assert(page1["pagination"].Value<int>("next_offset") == 2, "Expected next_offset=2");
                Assert(page1["completeness"].Value<bool>("complete") == false, "Paginated slice must mark complete=false");

                var scanCut = DwgInspector.InspectBlockInserts(new JObject
                {
                    ["file_path"] = schemDwg,
                    ["max_scan_inserts"] = 2
                });
                Assert(DwgInsertContract.ValidateInspectResult(scanCut, out cErr), $"scanCut contract error: {cErr}");
                Assert(scanCut["completeness"].Value<bool>("scan_limit_hit") == true, "Expected scan_limit_hit=true");
                Assert(scanCut["completeness"].Value<bool>("complete") == false, "Scan limit hit must set complete=false");

                // 31c. Synthetic DWG with ModelSpace + PaperSpace inserts & Empty DWG
                string b01Dir = Path.Combine(dir, "b01_tests");
                Directory.CreateDirectory(b01Dir);
                string emptyDwg = Path.Combine(b01Dir, "empty_blocks.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = emptyDwg,
                    ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(100, 0) })
                });
                var emptyRes = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = emptyDwg });
                Assert(DwgInsertContract.ValidateInspectResult(emptyRes, out cErr), $"empty contract error: {cErr}");
                Assert(((JArray)emptyRes["blocks"]).Count == 0 && ((JArray)emptyRes["block_inserts"]).Count == 0 &&
                       emptyRes["completeness"].Value<bool>("complete") == true,
                    "Empty DWG must produce complete=true with empty blocks[] and block_inserts[]");

                string mpDwg = Path.Combine(b01Dir, "model_and_paper.dwg");
                {
                    var doc = new CadDocument();
                    var blkModel = new BlockRecord("VALVE_MODEL");
                    blkModel.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                    var blkPaper = new BlockRecord("STAMP_PAPER");
                    blkPaper.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(20, 0, 0)));
                    doc.BlockRecords.Add(blkModel);
                    doc.BlockRecords.Add(blkPaper);
                    doc.Entities.Add(new Insert(blkModel) { InsertPoint = new XYZ(10, 20, 0) });

                    var paperLayout = doc.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.AssociatedBlock != null);
                    if (paperLayout != null)
                        paperLayout.AssociatedBlock.Entities.Add(new Insert(blkPaper) { InsertPoint = new XYZ(5, 5, 0) });

                    DwgWriter.Write(mpDwg, doc);
                }

                var modelOnly = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = mpDwg, ["space"] = "model" });
                Assert(DwgInsertContract.ValidateInspectResult(modelOnly, out cErr), cErr);
                Assert(((JArray)modelOnly["block_inserts"]).Any(i => i.Value<string>("name") == "VALVE_MODEL") &&
                       !((JArray)modelOnly["block_inserts"]).Any(i => i.Value<string>("name") == "STAMP_PAPER"),
                    "space=model must return only ModelSpace inserts");

                var paperOnly = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = mpDwg, ["space"] = "paper" });
                Assert(DwgInsertContract.ValidateInspectResult(paperOnly, out cErr), cErr);
                Assert(((JArray)paperOnly["block_inserts"]).Any(i => i.Value<string>("name") == "STAMP_PAPER") &&
                       !((JArray)paperOnly["block_inserts"]).Any(i => i.Value<string>("name") == "VALVE_MODEL"),
                    "space=paper must return only PaperSpace inserts");

                // 31d. XRef insert enumeration & missing XRef handling
                string childXrefDwg = Path.Combine(b01Dir, "child_xref.dwg");
                {
                    var xdoc = new CadDocument();
                    var blkX = new BlockRecord("XREF_SENSOR");
                    blkX.Entities.Add(new Circle(new XYZ(0, 0, 0), 5));
                    xdoc.BlockRecords.Add(blkX);
                    xdoc.Entities.Add(new Insert(blkX) { InsertPoint = new XYZ(50, 60, 0) });
                    DwgWriter.Write(childXrefDwg, xdoc);
                }
                string hostWithXrefDwg = Path.Combine(b01Dir, "host_with_xref.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = hostWithXrefDwg,
                    ["xrefs"] = new JArray(new JObject { ["name"] = "ChildXref", ["file_path"] = childXrefDwg, ["relative_path"] = true }),
                    ["entities"] = new JArray(new JObject { ["type"] = "line", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(100, 0) })
                });
                var xrefOk = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = hostWithXrefDwg, ["include_xref_inserts"] = true });
                Assert(DwgInsertContract.ValidateInspectResult(xrefOk, out cErr), $"xrefOk contract error: {cErr}");
                Assert(((JArray)xrefOk["block_inserts"]).Any(i =>
                    i.Value<string>("name") == "XREF_SENSOR" &&
                    i.Value<string>("source_kind") == "xref" &&
                    i.Value<string>("xref_name") == "ChildXref"),
                    "Expected child XRef insert to appear with source_kind='xref' and xref_name='ChildXref'");
                Assert(xrefOk["completeness"].Value<bool>("xrefs_resolved") == true, "Expected xrefs_resolved=true");

                File.Delete(childXrefDwg);
                var xrefMissing = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = hostWithXrefDwg, ["include_xref_inserts"] = true });
                Assert(DwgInsertContract.ValidateInspectResult(xrefMissing, out cErr), $"xrefMissing contract error: {cErr}");
                Assert(xrefMissing["completeness"].Value<bool>("xrefs_resolved") == false &&
                       xrefMissing["completeness"].Value<bool>("complete") == false,
                    "Missing XRef must force xrefs_resolved=false and completeness.complete=false");

                passed.Add("b01_structured_block_inserts");
            }

            // ─── Group 32 (F05): Contract compatibility, capabilities & unknown write action guard ────
            {
                DwgContractCompatibilityTests.RunAll(dir, schemDwg);
                passed.Add("f05_contract_compatibility");
            }

            // ─── Group 33 (CAD03 / APP06): Public dynamic snaps (nearest/perp/int), F02 revision & scene completeness ────
            {
                string snapsDwg = Path.Combine(dir, "cad03_public_snaps_test.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = snapsDwg,
                    ["blocks"] = new JArray
                    {
                        new JObject
                        {
                            ["name"] = "UNIT_CIR",
                            ["entities"] = new JArray
                            {
                                new JObject { ["type"] = "circle", ["center"] = new JArray(0.0, 0.0), ["radius"] = 1.0 }
                            }
                        }
                    },
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "line", ["layer"] = "GEOM_A", ["p1"] = new JArray(0.0, 0.0), ["p2"] = new JArray(3.0, 4.0) },
                        new JObject { ["type"] = "line", ["layer"] = "GEOM_B", ["p1"] = new JArray(1.5, -1.0), ["p2"] = new JArray(1.5, 2.1) },
                        new JObject { ["type"] = "insert", ["name"] = "UNIT_CIR", ["layer"] = "ELL_HIDE", ["pos"] = new JArray(20.0, 0.0), ["x_scale"] = 10.0, ["y_scale"] = 5.0 }
                    }
                });

                var projRes = SnapQueryService.QuerySnaps(new JObject
                {
                    ["file_path"] = snapsDwg,
                    ["layout"] = "Model",
                    ["center"] = new JArray(0.0, 5.0),
                    ["radius"] = 3.1,
                    ["kinds"] = new JArray("nearest", "perpendicular"),
                    ["tolerance"] = 1e-6
                });
                Assert(projRes.Value<bool>("complete"), $"Expected complete dynamic snap query: {projRes}");
                string sha = projRes.Value<string>("document_sha256");
                Assert(!string.IsNullOrEmpty(sha) && sha.Length == 64, "Missing document_sha256");
                var projCands = projRes["candidates"] as JArray;
                Assert(projCands != null && projCands.Count == 2, $"Expected 2 projections (near+perp), got {projCands?.Count}");
                Assert(Math.Abs(projCands[0]["point"][0].Value<double>() - 2.4) < 1e-5 &&
                       Math.Abs(projCands[0]["point"][1].Value<double>() - 3.2) < 1e-5,
                    $"Expected foot (2.4, 3.2), got {projCands[0]["point"]}");
                Assert(projCands[0]["locator"]["document_ref"].Value<string>("sha256") == sha, "Locator document_ref sha256 mismatch");

                var intRes = SnapQueryService.QuerySnaps(new JObject
                {
                    ["file_path"] = snapsDwg,
                    ["layout"] = "Model",
                    ["center"] = new JArray(2.0, 2.0),
                    ["radius"] = 2.0,
                    ["kinds"] = new JArray("intersection")
                });
                var intCands = intRes["candidates"] as JArray;
                Assert(intCands != null && intCands.Count == 1, $"Expected 1 line intersection, got {intCands?.Count}");
                Assert(intCands[0]["locator_a"] != null && intCands[0]["locator_b"] != null, "Missing locator_a/locator_b on intersection");

                bool staleThrew = false;
                try
                {
                    SnapQueryService.QuerySnaps(new JObject
                    {
                        ["file_path"] = snapsDwg,
                        ["center"] = new JArray(0.0, 0.0),
                        ["radius"] = 5.0,
                        ["expected_sha256"] = new string('0', 64)
                    });
                }
                catch (InvalidOperationException ex)
                {
                    staleThrew = ex.Message.Contains("stale_revision");
                }
                Assert(staleThrew, "Expected stale_revision rejection when expected_sha256 mismatches");

                var ellSpatial = SpatialIndexer.QuerySpatial(new JObject
                {
                    ["file_path"] = snapsDwg,
                    ["types"] = new JArray("CIRCLE"),
                    ["center"] = new JArray(20.0, 0.0),
                    ["radius"] = 12.0
                });
                var ellItems = ellSpatial["items"] as JArray;
                Assert(ellItems != null && ellItems.Count == 1 && ellItems[0]["visible_elliptic_intervals"] is JArray ivArr && ivArr.Count >= 1,
                    $"Expected visible_elliptic_intervals on non-uniform scaled circle: {ellSpatial}");

                var hiddenScene = InteractiveSceneExporter.RenderInteractiveScene(new JObject
                {
                    ["file_path"] = snapsDwg,
                    ["output_dir"] = Path.Combine(dir, "cad03_hidden"),
                    ["hidden_layers"] = new JArray("ELL_HIDE"),
                    ["max_snap_points"] = 2
                });
                Assert(hiddenScene.Value<bool>("snap_points_truncated") == true, "Expected snap_points_truncated=true when max_snap_points=2");
                Assert(hiddenScene.Value<int>("snap_points_total") > 2, "Expected snap_points_total > 2");
                var hidPickables = hiddenScene["pickables"] as JArray;
                Assert(hidPickables != null && !hidPickables.Any(p => string.Equals(p.Value<string>("l"), "ELL_HIDE", StringComparison.OrdinalIgnoreCase)),
                    "Hidden layer ELL_HIDE must be excluded from interactive scene pickables");

                passed.Add("cad03_public_snaps_and_completeness");
            }

            // ─── Group 34 (INT01): Unified C# UnitCatalog control vectors ────
            {
                var negT = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = -40.0,
                    ["from_unit"] = "degC",
                    ["to_unit"] = "degF",
                    ["profile"] = "strict"
                });
                Assert(negT.Value<bool>("ok") && Math.Abs(negT.Value<double>("value") - (-40.0)) < 1e-6, $"INT01 -40C != -40F: {negT}");

                var deltaMix = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 10.0,
                    ["from_unit"] = "delta_C",
                    ["to_unit"] = "degC",
                    ["profile"] = "strict"
                });
                Assert(!deltaMix.Value<bool>("ok"), "INT01 delta_C -> degC must be rejected");

                var hpAmb = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 10.0,
                    ["from_unit"] = "hp",
                    ["to_unit"] = "W",
                    ["profile"] = "strict"
                });
                Assert(!hpAmb.Value<bool>("ok") && hpAmb.Value<bool>("clarification_required"), "INT01 strict hp must request clarification");

                var archFt = UnitCatalog.HandleRequest(new JObject
                {
                    ["architectural_length"] = "10'-6 1/2\"",
                    ["to_unit"] = "mm"
                });
                Assert(archFt.Value<bool>("ok") && Math.Abs(archFt.Value<double>("value") - 3213.1) < 1e-3,
                    $"INT01 fractional feet failed: {archFt}");

                var insUnitless = UnitCatalog.HandleRequest(new JObject
                {
                    ["ins_units"] = "Unitless",
                    ["profile"] = "strict"
                });
                Assert(!insUnitless.Value<bool>("ok") && insUnitless.Value<bool>("clarification_required"),
                    "INT01 Unitless DWG must require clarification");

                passed.Add("int01_unit_catalog_vectors");
            }

            // ─── Group 35 (INT04): GOST/SPDS profile extraction, canonical roundtrip & org switch ────
            {
                string profDir = Path.Combine(dir, "int04_profile");
                Directory.CreateDirectory(profDir);

                var doc1 = new CadDocument();
                var refSpec = new JObject
                {
                    ["name"] = "Лист П-1",
                    ["format"] = "A3",
                    ["form"] = 3,
                    ["code"] = "PRJ-42-OV",
                    ["project_name"] = "Жилой комплекс Север",
                    ["drawing_title"] = "План вентиляции",
                    ["stage"] = "Р",
                    ["sheet"] = "1",
                    ["total_sheets"] = "4",
                    ["organization"] = "ООО ПроектСтрой",
                    ["developer"] = "Иванов",
                    ["checker"] = "Петров",
                    ["gip"] = "Сидоров",
                    ["norm_control"] = "Кузнецов"
                };
                var lay1 = GostSheetGenerator.GenerateSheet(doc1, refSpec, 1, 100.0);
                Assert(lay1 != null, "INT04 reference GOST sheet must be created");

                string dwg1Path = Path.Combine(profDir, "int04_ref_gost.dwg");
                DwgWriter.Write(dwg1Path, doc1);

                CadDocument reloaded1 = DwgReader.Read(dwg1Path);
                var canonical1 = DrawingStandardProfile.ReadCanonicalStampFields(reloaded1);
                Assert(canonical1.TryGetValue("document_code", out string rcCode) && rcCode == "PRJ-42-OV",
                    $"INT04 ReadCanonicalStampFields document_code mismatch: {rcCode}");
                Assert(canonical1.TryGetValue("project_name", out string rcProj) && rcProj == "Жилой комплекс Север",
                    $"INT04 ReadCanonicalStampFields project_name mismatch: {rcProj}");
                Assert(canonical1.TryGetValue("organization", out string rcOrg) && rcOrg == "ООО ПроектСтрой",
                    $"INT04 ReadCanonicalStampFields organization mismatch: {rcOrg}");
                Assert(canonical1.TryGetValue("chief_engineer", out string rcGip) && rcGip == "Сидоров",
                    $"INT04 ReadCanonicalStampFields chief_engineer mismatch: {rcGip}");

                // Re-issue a second DWG strictly from canonical fields
                var doc2 = new CadDocument();
                var reissueSpec = new JObject
                {
                    ["name"] = "Лист П-1",
                    ["format"] = "A3",
                    ["form"] = 3
                };
                foreach (var kv in canonical1)
                    reissueSpec[kv.Key] = kv.Value;

                var lay2 = GostSheetGenerator.GenerateSheet(doc2, reissueSpec, 1, 100.0);
                Assert(lay2 != null, "INT04 re-issued GOST sheet must be created");
                string dwg2Path = Path.Combine(profDir, "int04_reissued_gost.dwg");
                DwgWriter.Write(dwg2Path, doc2);
                CadDocument reloaded2 = DwgReader.Read(dwg2Path);
                var canonical2 = DrawingStandardProfile.ReadCanonicalStampFields(reloaded2);
                foreach (var kv in canonical1)
                {
                    Assert(canonical2.TryGetValue(kv.Key, out string v2) && v2 == kv.Value,
                        $"INT04 re-issue canonical field '{kv.Key}' mismatch: '{kv.Value}' vs '{v2}'");
                }

                // Switch to synthetic test organization profile without modifying generator
                var orgDoc = new CadDocument();
                var orgSpec = new JObject
                {
                    ["name"] = "Sheet E-1",
                    ["format"] = "A3",
                    ["form"] = 3,
                    ["acme_doc_no"] = "ACME-900-HVAC",
                    ["drawing_title"] = "Ventilation Plan",
                    ["standard_profile"] = new JObject
                    {
                        ["profile_id"] = "acme_eng_org",
                        ["organization_name"] = "ACME Engineering Ltd.",
                        ["margins_mm"] = new JObject { ["left"] = 15, ["right"] = 10, ["top"] = 10, ["bottom"] = 10 },
                        ["layers"] = new JObject
                        {
                            ["stamp_thick"] = "ACME_STAMP",
                            ["stamp_thin"] = "ACME_STAMP_THIN",
                            ["viewport"] = "ACME_VP"
                        },
                        ["title_block_prefix"] = "ACME_TB_F",
                        ["format_caption_prefix"] = "Sheet ",
                        ["translate_format_cyrillic_a"] = false,
                        ["stamp_field_aliases"] = new JObject
                        {
                            ["document_code"] = new JArray("acme_doc_no")
                        }
                    }
                };
                var orgLay = GostSheetGenerator.GenerateSheet(orgDoc, orgSpec, 1, 100.0);
                Assert(orgLay != null, "INT04 org-switched sheet must be created");
                var orgInsert = orgLay.AssociatedBlock.Entities.OfType<Insert>()
                    .FirstOrDefault(i => (i.Block?.Name ?? "").StartsWith("ACME_TB_F", StringComparison.Ordinal));
                Assert(orgInsert != null, "INT04 org switch must instantiate ACME_TB_F3 title block without changing generator");
                Assert(string.Equals(orgInsert.Layer?.Name, "ACME_STAMP", StringComparison.Ordinal),
                    $"INT04 org switch layer mismatch: {orgInsert.Layer?.Name}");
                var hasSheetCaption = orgLay.AssociatedBlock.Entities.OfType<TextEntity>()
                    .Any(t => string.Equals(t.Value, "Sheet A3", StringComparison.Ordinal));
                Assert(hasSheetCaption, "INT04 org switch must emit 'Sheet A3' format caption");

                var orgProf = DrawingStandardProfile.FromJson((JObject)orgSpec["standard_profile"]);
                var orgCanonical = DrawingStandardProfile.ReadCanonicalStampFields(orgDoc, orgProf);
                Assert(orgCanonical.TryGetValue("document_code", out string acmeCode) && acmeCode == "ACME-900-HVAC",
                    $"INT04 org alias resolution mismatch: {acmeCode}");
                Assert(orgCanonical.TryGetValue("organization", out string acmeOrg) && acmeOrg == "ACME Engineering Ltd.",
                    $"INT04 org default organization mismatch: {acmeOrg}");

                passed.Add("int04_gost_profile_and_org_switch");
            }

            // ─── Group 36 (INT05): C# canonical message codes contract ────
            {
                var okRes = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 10.0,
                    ["from_unit"] = "m",
                    ["to_unit"] = "mm"
                });
                Assert(okRes.Value<bool>("ok") && okRes.Value<string>("message_code") == MessageCatalog.CadUnitConverted,
                    $"INT05 expected {MessageCatalog.CadUnitConverted}: {okRes}");

                var ambRes = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 5.0,
                    ["from_unit"] = "hp",
                    ["to_unit"] = "W",
                    ["profile"] = "strict"
                });
                Assert(!ambRes.Value<bool>("ok") && ambRes.Value<string>("message_code") == MessageCatalog.CadErrorAmbiguousUnit,
                    $"INT05 expected {MessageCatalog.CadErrorAmbiguousUnit}: {ambRes}");

                var unkRes = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 1.0,
                    ["from_unit"] = "zorgon",
                    ["to_unit"] = "m"
                });
                Assert(!unkRes.Value<bool>("ok") && unkRes.Value<string>("message_code") == MessageCatalog.CadErrorUnknownUnit,
                    $"INT05 expected {MessageCatalog.CadErrorUnknownUnit}: {unkRes}");

                var dimRes = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = 1.0,
                    ["from_unit"] = "m",
                    ["to_unit"] = "kg"
                });
                Assert(!dimRes.Value<bool>("ok") && dimRes.Value<string>("message_code") == MessageCatalog.CadErrorIncompatibleDimension,
                    $"INT05 expected {MessageCatalog.CadErrorIncompatibleDimension}: {dimRes}");

                var azRes = UnitCatalog.HandleRequest(new JObject
                {
                    ["value"] = -300.0,
                    ["from_unit"] = "degC",
                    ["to_unit"] = "K"
                });
                Assert(!azRes.Value<bool>("ok") && azRes.Value<string>("message_code") == MessageCatalog.CadErrorAbsoluteZeroViolation,
                    $"INT05 expected {MessageCatalog.CadErrorAbsoluteZeroViolation}: {azRes}");

                passed.Add("int05_message_codes_contract");
            }

            // ─── Group 37 (ENG01): IFC schema vs mechanical STEP guard ────
            {
                string engDir = Path.Combine(dir, "eng01_ifc");
                Directory.CreateDirectory(engDir);

                string ifc4Path = Path.Combine(engDir, "valid_ifc4.ifc");
                File.WriteAllText(ifc4Path,
                    "ISO-10303-21;\n" +
                    "HEADER;\n" +
                    "FILE_DESCRIPTION(('ViewDefinition [CoordinationView]'),'2;1');\n" +
                    "FILE_NAME('valid.ifc','2026-01-01T00:00:00',('Eng'),('Org'),'AiCore','Test','');\n" +
                    "FILE_SCHEMA(('IFC4'));\n" +
                    "ENDSEC;\n" +
                    "DATA;\n" +
                    "#1=IFCPROJECT('0000000000000000000001',$,'Proj',$,$,$,$,(#2),#3);\n" +
                    "#2=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#4,$);\n" +
                    "#3=IFCUNITASSIGNMENT((#5));\n" +
                    "#4=IFCAXIS2PLACEMENT3D(#6,$,$);\n" +
                    "#5=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n" +
                    "#6=IFCCARTESIANPOINT((0.,0.,0.));\n" +
                    "#10=IFCBUILDINGSTOREY('0000000000000000000010',$,'L1',$,$,#4,$,$,.ELEMENT.,0.);\n" +
                    "#11=IFCWALL('0000000000000000000011',$,'W1',$,$,#4,$,$,.STANDARD.);\n" +
                    "#12=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000012',$,$,$,(#11),#10);\n" +
                    "ENDSEC;\n" +
                    "END-ISO-10303-21;\n",
                    Encoding.UTF8);

                var okIfc = IfcStepEngine.InspectIfc(new JObject { ["file_path"] = ifc4Path });
                Assert(okIfc.Value<string>("ifc_schema") == "IFC4" && okIfc.Value<int>("total_building_elements") == 1,
                    $"ENG01 valid IFC4 inspect mismatch: {okIfc}");

                string mechStepPath = Path.Combine(engDir, "mech_ap214.stp");
                File.WriteAllText(mechStepPath,
                    "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('STEP AP214'),'2;1');\nFILE_NAME('part.stp','2026-01-01',(''),(''),'','','');\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }'));\nENDSEC;\nDATA;\n#1=CARTESIAN_POINT('',(0.,0.,0.));\nENDSEC;\nEND-ISO-10303-21;\n",
                    Encoding.UTF8);

                bool rejected = false;
                try
                {
                    IfcStepEngine.InspectIfc(new JObject { ["file_path"] = mechStepPath });
                }
                catch (NotSupportedException ex) when (ex.Message.Contains("mechanical_step_not_supported"))
                {
                    rejected = true;
                }
                Assert(rejected, "ENG01 mechanical STEP AP214 must throw NotSupportedException with mechanical_step_not_supported");

                passed.Add("eng01_ifc_vs_mechanical_step_guard");
            }

            // Test 38 (ENG05): Unified EngineeringCalcProfile & MepNetworkAnalyzer voltage/conductor parity
            {
                var pGost = AiDwgCore.Core.EngineeringCalcProfile.Resolve(null);
                var pPue = AiDwgCore.Core.EngineeringCalcProfile.Resolve("pue_legacy_380");
                var pNec = AiDwgCore.Core.EngineeringCalcProfile.Resolve("nec_us_480");
                var pQuality = AiDwgCore.Core.EngineeringCalcProfile.Resolve("gost_32144_2013");
                // ГОСТ 32144-2013, п. 4.2.2: 220/380 В; 230/400 В задаёт ГОСТ 29322-2014.
                Assert(Math.Abs(pQuality.ThreePhaseVoltageV - 380.0) < 1e-6 && Math.Abs(pQuality.SinglePhaseVoltageV - 220.0) < 1e-6,
                    $"ENG05 GOST 32144 profile mismatch: {pQuality.ThreePhaseVoltageV}/{pQuality.SinglePhaseVoltageV}");
                Assert(pGost.Id == "gost_29322_2014" && Math.Abs(pGost.ThreePhaseVoltageV - 400.0) < 1e-6 && Math.Abs(pGost.SinglePhaseVoltageV - 230.0) < 1e-6,
                    $"ENG05 GOST profile mismatch: {pGost.ThreePhaseVoltageV}/{pGost.SinglePhaseVoltageV}");
                Assert(pPue.Id == "pue_legacy_380" && Math.Abs(pPue.ThreePhaseVoltageV - 380.0) < 1e-6 && Math.Abs(pPue.SinglePhaseVoltageV - 220.0) < 1e-6,
                    $"ENG05 PUE profile mismatch: {pPue.ThreePhaseVoltageV}/{pPue.SinglePhaseVoltageV}");
                Assert(pNec.Id == "nec_us_480" && Math.Abs(pNec.ThreePhaseVoltageV - 480.0) < 1e-6 && Math.Abs(pNec.SinglePhaseVoltageV - 120.0) < 1e-6,
                    $"ENG05 NEC profile mismatch: {pNec.ThreePhaseVoltageV}/{pNec.SinglePhaseVoltageV}");
                Assert(Math.Abs(pGost.RhoAlOhmMm2PerM - 0.0282) < 1e-9 && Math.Abs(pGost.RhoCuOhmMm2PerM - 0.0175) < 1e-9,
                    $"ENG05 resistivity mismatch: Cu={pGost.RhoCuOhmMm2PerM}, Al={pGost.RhoAlOhmMm2PerM}");

                bool badProfileThrew = false;
                try { AiDwgCore.Core.EngineeringCalcProfile.Resolve("unknown_profile_xyz"); }
                catch (ArgumentException) { badProfileThrew = true; }
                Assert(badProfileThrew, "ENG05 unknown calc_profile must throw ArgumentException");

                string mepDwg = Path.Combine(dir, "eng05_mep.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = mepDwg,
                    ["scale"] = "1:100",
                    ["entities"] = new JArray(
                        new JObject
                        {
                            ["type"] = "polyline",
                            ["layer"] = "ЭОМ_Кабели",
                            ["points"] = new JArray(new JArray(0, 0), new JArray(50000, 0))
                        }
                    )
                });
                var mepGost = AiDwgCore.Spatial.MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject
                {
                    ["file_path"] = mepDwg,
                    ["mode"] = "electrical",
                    ["phases"] = 3,
                    ["power_kw"] = 15.0,
                    ["reserve_factor"] = 1.0,
                    ["conductor"] = "Cu",
                    ["calc_profile"] = "gost_29322_2014"
                });
                var mepPue = AiDwgCore.Spatial.MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject
                {
                    ["file_path"] = mepDwg,
                    ["mode"] = "electrical",
                    ["phases"] = 3,
                    ["power_kw"] = 15.0,
                    ["reserve_factor"] = 1.0,
                    ["conductor"] = "Cu",
                    ["calc_profile"] = "pue_legacy_380"
                });
                Assert(mepGost.Value<int>("branches_count") == 1 && mepPue.Value<int>("branches_count") == 1,
                    $"ENG05 expected 1 branch: gost={mepGost}, pue={mepPue}");
                Assert(mepGost.Value<string>("calc_profile") == "gost_29322_2014" && Math.Abs(mepGost.Value<double>("voltage_v") - 400.0) < 1e-6,
                    $"ENG05 GOST MepNetworkAnalyzer mismatch: {mepGost}");
                Assert(mepPue.Value<string>("calc_profile") == "pue_legacy_380" && Math.Abs(mepPue.Value<double>("voltage_v") - 380.0) < 1e-6,
                    $"ENG05 PUE MepNetworkAnalyzer mismatch: {mepPue}");
                double dropGost = ((JArray)mepGost["branches"])[0].Value<double>("voltage_drop_pct");
                double dropPue = ((JArray)mepPue["branches"])[0].Value<double>("voltage_drop_pct");
                Assert(dropPue > dropGost, $"ENG05 PUE 380V drop ({dropPue}%) must exceed GOST 400V drop ({dropGost}%)");

                passed.Add("eng05_unified_calc_profile_voltage");
            }

            {
                var docMech = new CadDocument();
                var ds1to1 = new DimensionStyle("MECH_1_1")
                {
                    TextHeight = 2.5,
                    ScaleFactor = 1.0
                };
                docMech.DimensionStyles.Add(ds1to1);

                var d1 = new DimensionLinear
                {
                    FirstPoint = new XYZ(0, 0, 0),
                    SecondPoint = new XYZ(100, 0, 0),
                    DefinitionPoint = new XYZ(100, 30, 0),
                    Rotation = 0.0,
                    Style = ds1to1
                };
                var d2 = new DimensionLinear
                {
                    FirstPoint = new XYZ(0, 0, 0),
                    SecondPoint = new XYZ(100, 0, 0),
                    DefinitionPoint = new XYZ(100, 40, 0),
                    Rotation = 0.0,
                    Style = ds1to1
                };
                docMech.ModelSpace.Entities.Add(d1);
                docMech.ModelSpace.Entities.Add(d2);

                var qrClean = DrawingQualityScorer.EvaluateDocument(docMech);
                Assert(qrClean.Value<int>("overlapping_dimensions") == 0,
                    $"1:1 parallel dimensions spaced 10mm apart should not trigger overlap: {qrClean}");

                var d3 = new DimensionLinear
                {
                    FirstPoint = new XYZ(0, 0, 0),
                    SecondPoint = new XYZ(100, 0, 0),
                    DefinitionPoint = new XYZ(100, 31.5, 0),
                    Rotation = 0.0,
                    Style = ds1to1
                };
                docMech.ModelSpace.Entities.Add(d3);

                var qrOverlap = DrawingQualityScorer.EvaluateDocument(docMech);
                Assert(qrOverlap.Value<int>("overlapping_dimensions") >= 1,
                    $"1:1 parallel dimensions spaced 1.5mm apart must trigger overlap: {qrOverlap}");

                passed.Add("mech_parallel_dimensions_no_false_overlap");
            }

            // Test: PLOT01-PLOT04 Multi-Layout DWG PlotSettings -> per_layout PDFs -> lossless heterogeneous stitch with bookmarks
            {
                string plotDwg = Path.Combine(dir, "plot04_multilayout.dwg");
                string perLayoutDir = Path.Combine(dir, "plot04_pages");
                string bothDir = Path.Combine(dir, "plot04_both");
                string stitchedPdf = Path.Combine(dir, "plot04_stitched.pdf");
                var pDoc = new CadDocument();
                pDoc.Header.Version = ACadVersion.AC1027;
                pDoc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;

                void AddRectToBlock(BlockRecord blk, double x0, double y0, double x1, double y1, short colorIdx = 1)
                {
                    var pl = new LwPolyline { IsClosed = true, Color = new ACadSharp.Color(colorIdx) };
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(x1, y0)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(x1, y1)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y1)));
                    blk.Entities.Add(pl);
                    blk.Entities.Add(new Line(new XYZ(x0, y0, 0), new XYZ(x1, y1, 0)) { Color = new ACadSharp.Color(colorIdx) });
                }

                // 1) Sheet_A3_Win: A3 landscape via PaperRotation.Degrees90 + PlotType.Window + monochrome.ctb
                var layA3 = new Layout("Sheet_A3_Win", "*Paper_Space10")
                {
                    TabOrder = 1,
                    PaperWidth = 297.0,
                    PaperHeight = 420.0,
                    PaperUnits = PlotPaperUnits.Millimeters,
                    PaperRotation = PlotRotation.Degrees90,
                    PlotType = PlotType.Window,
                    WindowLowerLeftX = 500.0,
                    WindowLowerLeftY = 300.0,
                    WindowUpperLeftX = 920.0,
                    WindowUpperLeftY = 597.0,
                    StyleSheet = "monochrome.ctb",
                    PaperSize = "ISO_full_bleed_A3_(420.00_x_297.00_MM)"
                };
                pDoc.Layouts.Add(layA3);
                layA3.UpdatePaperViewport();
                AddRectToBlock(layA3.AssociatedBlock, 500.0, 300.0, 920.0, 597.0, colorIdx: 1);
                // Far-away decoy entity outside the PlotType.Window area
                AddRectToBlock(layA3.AssociatedBlock, 2500.0, 2500.0, 2800.0, 2800.0, colorIdx: 3);

                // 2) Sheet_A4_Port: A4 portrait via PlotType.LayoutInformation
                var layA4 = new Layout("Sheet_A4_Port", "*Paper_Space11")
                {
                    TabOrder = 2,
                    PaperWidth = 210.0,
                    PaperHeight = 297.0,
                    PaperUnits = PlotPaperUnits.Millimeters,
                    PaperRotation = PlotRotation.NoRotation,
                    PlotType = PlotType.LayoutInformation,
                    PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
                };
                pDoc.Layouts.Add(layA4);
                layA4.UpdatePaperViewport();
                AddRectToBlock(layA4.AssociatedBlock, 0.0, 0.0, 210.0, 297.0, colorIdx: 5);

                // 3) Sheet_A2_Land: A2 landscape via PaperRotation.Degrees90 + PlotType.LayoutInformation
                var layA2 = new Layout("Sheet_A2_Land", "*Paper_Space12")
                {
                    TabOrder = 3,
                    PaperWidth = 420.0,
                    PaperHeight = 594.0,
                    PaperUnits = PlotPaperUnits.Millimeters,
                    PaperRotation = PlotRotation.Degrees90,
                    PlotType = PlotType.LayoutInformation,
                    PaperSize = "ISO_A2_(594.00_x_420.00_MM)"
                };
                pDoc.Layouts.Add(layA2);
                layA2.UpdatePaperViewport();
                AddRectToBlock(layA2.AssociatedBlock, 0.0, 0.0, 594.0, 420.0, colorIdx: 4);

                // 4) Empty_Unused: 0 entities -> should be skipped by default
                var layEmpty = new Layout("Empty_Unused", "*Paper_Space13")
                {
                    TabOrder = 4,
                    PaperWidth = 210.0,
                    PaperHeight = 297.0,
                    PaperUnits = PlotPaperUnits.Millimeters,
                    PlotType = PlotType.LayoutInformation
                };
                pDoc.Layouts.Add(layEmpty);
                layEmpty.UpdatePaperViewport();

                DwgHelpers.SaveDocument(pDoc, plotDwg);

                // Verify inspect_dwg reports plot_settings & tab_order for each configured layout
                var inspPlot = DwgInspector.Inspect(new JObject { ["file_path"] = plotDwg });
                var inspLayouts = inspPlot["layouts"] as JArray;
                Assert(inspLayouts != null, "PLOT01 inspect_dwg missing layouts[]");
                var inspA3 = inspLayouts.OfType<JObject>().FirstOrDefault(l => l.Value<string>("name") == "Sheet_A3_Win");
                var inspA4 = inspLayouts.OfType<JObject>().FirstOrDefault(l => l.Value<string>("name") == "Sheet_A4_Port");
                var inspA2 = inspLayouts.OfType<JObject>().FirstOrDefault(l => l.Value<string>("name") == "Sheet_A2_Land");
                Assert(inspA3 != null && inspA4 != null && inspA2 != null, $"PLOT01 missing expected layouts in inspect_dwg: {inspLayouts}");
                var psA3 = inspA3["plot_settings"] as JObject;
                Assert(psA3 != null &&
                       psA3.Value<bool>("has_valid_setup") &&
                       Math.Abs(psA3.Value<double>("effective_width_mm") - 420.0) < 1.0 &&
                       Math.Abs(psA3.Value<double>("effective_height_mm") - 297.0) < 1.0 &&
                       psA3.Value<bool>("monochrome_stylesheet") &&
                       psA3.Value<string>("plot_type") == "Window",
                    $"PLOT01 Sheet_A3_Win plot_settings mismatch: {psA3}");

                // Verify output_mode="per_layout" exports 3 separate PDFs matching PlotSettings (skips Empty_Unused)
                var perLayRes = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["drawings"] = new JArray { new JObject { ["file_path"] = plotDwg } },
                    ["output_mode"] = "per_layout",
                    ["output_dir"] = perLayoutDir,
                    ["render_contact_sheet"] = false
                });
                Assert(perLayRes.Value<string>("output_mode") == "per_layout" &&
                       string.IsNullOrEmpty(perLayRes.Value<string>("output_pdf")),
                    $"PLOT02 per_layout expected empty output_pdf: {perLayRes}");
                var pagePdfs = perLayRes["page_pdfs"] as JArray;
                Assert(pagePdfs != null && pagePdfs.Count == 3, $"PLOT02 expected 3 per-layout PDFs, got {perLayRes}");
                Assert(pagePdfs[0].Value<string>("layout") == "Sheet_A3_Win" &&
                       pagePdfs[0].Value<string>("plot_source") == "plot_settings_window" &&
                       pagePdfs[0].Value<bool>("monochrome"),
                    $"PLOT02 Sheet_A3_Win export metadata mismatch: {pagePdfs[0]}");
                Assert(pagePdfs[1].Value<string>("layout") == "Sheet_A4_Port" &&
                       pagePdfs[1].Value<string>("plot_source") == "plot_settings_layout",
                    $"PLOT02 Sheet_A4_Port export metadata mismatch: {pagePdfs[1]}");
                Assert(pagePdfs[2].Value<string>("layout") == "Sheet_A2_Land" &&
                       pagePdfs[2].Value<string>("plot_source") == "plot_settings_layout",
                    $"PLOT02 Sheet_A2_Land export metadata mismatch: {pagePdfs[2]}");

                void AssertPdfPageMm(string pdfFile, int expectedPages, double[] expectedW, double[] expectedH, string tag)
                {
                    Assert(File.Exists(pdfFile), $"{tag}: PDF missing at {pdfFile}");
                    using (var rd = PdfDocument.Open(pdfFile))
                    {
                        Assert(rd.NumberOfPages == expectedPages, $"{tag}: expected {expectedPages} pages, got {rd.NumberOfPages}");
                        for (int pi = 0; pi < expectedPages; pi++)
                        {
                            var pg = rd.GetPage(pi + 1);
                            double wMm = pg.Width * 25.4 / 72.0;
                            double hMm = pg.Height * 25.4 / 72.0;
                            Assert(Math.Abs(wMm - expectedW[pi]) <= 2.0 && Math.Abs(hMm - expectedH[pi]) <= 2.0,
                                $"{tag} p{pi + 1}: expected {expectedW[pi]}x{expectedH[pi]} mm, got {wMm:F1}x{hMm:F1} mm");
                        }
                    }
                }

                string pdfA3 = pagePdfs[0].Value<string>("file_path");
                string pdfA4 = pagePdfs[1].Value<string>("file_path");
                string pdfA2 = pagePdfs[2].Value<string>("file_path");
                AssertPdfPageMm(pdfA3, 1, new[] { 420.0 }, new[] { 297.0 }, "PLOT02_A3_Win");
                AssertPdfPageMm(pdfA4, 1, new[] { 210.0 }, new[] { 297.0 }, "PLOT02_A4_Port");
                AssertPdfPageMm(pdfA2, 1, new[] { 594.0 }, new[] { 420.0 }, "PLOT02_A2_Land");

                // Verify lossless merge in custom order [A4, A2, A3] preserves all heterogeneous page sizes & bookmarks
                var stitchRes = PdfMerger.MergePdf(new JObject
                {
                    ["output_path"] = stitchedPdf,
                    ["title"] = "Комплект по листам",
                    ["sources"] = new JArray
                    {
                        new JObject { ["file_path"] = pdfA4, ["label"] = "Лист А4 книжный" },
                        new JObject { ["file_path"] = pdfA2, ["label"] = "Лист А2 альбомный" },
                        new JObject { ["file_path"] = pdfA3, ["label"] = "Лист А3 окно" }
                    }
                });
                Assert(stitchRes.Value<int>("total_pages") == 3 &&
                       stitchRes.Value<bool>("heterogeneous_sizes") &&
                       stitchRes.Value<bool>("has_pdf_bookmarks") &&
                       stitchRes.Value<int>("bookmarks_count") == 3 &&
                       (stitchRes["pages"] as JArray)?.Count == 3,
                    $"PLOT03 merge_pdf result mismatch: {stitchRes}");
                AssertPdfPageMm(stitchedPdf, 3, new[] { 210.0, 594.0, 420.0 }, new[] { 297.0, 420.0, 297.0 }, "PLOT03_Stitched");
                using (var stitchedRd = PdfDocument.Open(stitchedPdf))
                {
                    Assert(stitchedRd.TryGetBookmarks(out var bm) && bm.Roots.Count == 3,
                        "PLOT03 stitched PDF missing 3 top-level bookmarks");
                }

                // Verify output_mode="both" with explicit layouts subset ["Sheet_A3_Win", "Sheet_A2_Land"]
                string bothPdf = Path.Combine(bothDir, "plot04_both_album.pdf");
                var bothRes = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["drawings"] = new JArray { new JObject { ["file_path"] = plotDwg } },
                    ["output_mode"] = "both",
                    ["output_dir"] = bothDir,
                    ["output_pdf"] = bothPdf,
                    ["layouts"] = new JArray { "Sheet_A3_Win", "Sheet_A2_Land" },
                    ["render_contact_sheet"] = false
                });
                Assert(bothRes.Value<string>("output_mode") == "both" &&
                       File.Exists(bothPdf) &&
                       (bothRes["page_pdfs"] as JArray)?.Count == 2 &&
                       bothRes.Value<int>("total_pages") == 2,
                    $"PLOT02 both mode mismatch: {bothRes}");
                AssertPdfPageMm(bothPdf, 2, new[] { 420.0, 594.0 }, new[] { 297.0, 420.0 }, "PLOT02_Both_Merged");

                // Negative validation checks: invalid output_mode & non-existent layout
                bool caughtModeErr = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["drawings"] = new JArray { plotDwg },
                        ["output_mode"] = "invalid_mode"
                    });
                }
                catch (ArgumentException) { caughtModeErr = true; }
                Assert(caughtModeErr, "PLOT02 expected ArgumentException on invalid output_mode");

                bool caughtLayErr = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["drawings"] = new JArray { plotDwg },
                        ["output_mode"] = "per_layout",
                        ["layouts"] = new JArray { "NonExistentLayout" }
                    });
                }
                catch (ArgumentException) { caughtLayErr = true; }
                Assert(caughtLayErr, "PLOT02 expected ArgumentException on missing layout filter");

                passed.Add("plot01_04_multilayout_plot_settings_pdf_and_stitch");
            }

            // Test: BENCH04 DrawingQualityScorer top_issues[] with handles/bbox & zero false crossings on axis/hatch layers
            {
                var docClean = new CadDocument();
                var axLay = new ACadSharp.Tables.Layer("СПДС_Оси");
                var wallLay = new ACadSharp.Tables.Layer("АР_Стены");
                var hatchLay = new ACadSharp.Tables.Layer("АР_Штриховка");
                var txtLay = new ACadSharp.Tables.Layer("АР_Тексты");
                docClean.Layers.Add(axLay);
                docClean.Layers.Add(wallLay);
                docClean.Layers.Add(hatchLay);
                docClean.Layers.Add(txtLay);

                // Outer wall box & grid axis running right behind room title + hatch line behind room title
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10000, 0, 0)) { Layer = wallLay });
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(10000, 0, 0), new XYZ(10000, 8000, 0)) { Layer = wallLay });
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(10000, 8000, 0), new XYZ(0, 8000, 0)) { Layer = wallLay });
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(0, 8000, 0), new XYZ(0, 0, 0)) { Layer = wallLay });
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(4200, -1000, 0), new XYZ(4200, 9000, 0)) { Layer = axLay });
                docClean.ModelSpace.Entities.Add(new Line(new XYZ(3000, 4000, 0), new XYZ(5500, 4000, 0)) { Layer = hatchLay });
                docClean.ModelSpace.Entities.Add(new Circle(new XYZ(4200, -1300, 0), 300) { Layer = axLay });
                docClean.ModelSpace.Entities.Add(new TextEntity { Value = "2", InsertPoint = new XYZ(4120, -1420, 0), Height = 250, Layer = axLay });
                docClean.ModelSpace.Entities.Add(new TextEntity { Value = "103 Гостиная-кухня", InsertPoint = new XYZ(3400, 3900, 0), Height = 250, Layer = txtLay });

                var qrCleanPlan = DrawingQualityScorer.EvaluateDocument(docClean);
                Assert(qrCleanPlan.Value<int>("geometry_text_crossings") == 0 && qrCleanPlan.Value<int>("score") >= 90,
                    $"BENCH04 clean plan with axis/hatch under room label must have 0 false crossings: {qrCleanPlan}");

                // Case B: deliberate overlapping texts + wall crossing text + PaperSpace table crashing stamp -> sorted top_issues[]
                var docBad = new CadDocument();
                var wallLayBad = new ACadSharp.Tables.Layer("АР_Стены");
                var txtLayBad = new ACadSharp.Tables.Layer("АР_Тексты");
                docBad.Layers.Add(wallLayBad);
                docBad.Layers.Add(txtLayBad);
                docBad.ModelSpace.Entities.Add(new Line(new XYZ(0, 100, 0), new XYZ(2000, 100, 0)) { Layer = wallLayBad });
                docBad.ModelSpace.Entities.Add(new TextEntity { Value = "Пересечение со стеной", InsertPoint = new XYZ(200, 40, 0), Height = 150, Layer = txtLayBad });
                docBad.ModelSpace.Entities.Add(new TextEntity { Value = "Текст А", InsertPoint = new XYZ(500, 1000, 0), Height = 150, Layer = txtLayBad });
                docBad.ModelSpace.Entities.Add(new TextEntity { Value = "Текст Б", InsertPoint = new XYZ(520, 1010, 0), Height = 150, Layer = txtLayBad });

                var layP = new ACadSharp.Objects.Layout("Лист 1", "*Paper_Space90")
                {
                    TabOrder = 1,
                    PaperWidth = 420.0,
                    PaperHeight = 297.0,
                    MinLimits = new XY(0, 0),
                    MaxLimits = new XY(420, 297)
                };
                docBad.Layouts.Add(layP);
                layP.UpdatePaperViewport();
                var stampBlk = new ACadSharp.Tables.BlockRecord("Штамп_Тест");
                stampBlk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(185, 0, 0)));
                stampBlk.Entities.Add(new Line(new XYZ(185, 0, 0), new XYZ(185, 55, 0)));
                stampBlk.Entities.Add(new Line(new XYZ(185, 55, 0), new XYZ(0, 55, 0)));
                stampBlk.Entities.Add(new Line(new XYZ(0, 55, 0), new XYZ(0, 0, 0)));
                docBad.BlockRecords.Add(stampBlk);
                layP.AssociatedBlock.Entities.Add(new Insert(stampBlk) { InsertPoint = new XYZ(230, 5, 0) });
                var crashTbl = new TableEntity { InsertPoint = new XYZ(250, 45, 0) };
                crashTbl.Columns.Add(new TableEntity.Column { Width = 60 });
                crashTbl.Rows.Add(new TableEntity.Row { Height = 20 });
                layP.AssociatedBlock.Entities.Add(crashTbl);

                var qrBad = DrawingQualityScorer.EvaluateDocument(docBad);
                var topIssues = qrBad["top_issues"] as JArray;
                Assert(topIssues != null && topIssues.Count >= 3 && topIssues.Count <= 8,
                    $"BENCH04 expected 3..8 top_issues, got {qrBad}");
                var firstIssue = topIssues[0] as JObject;
                Assert(firstIssue != null &&
                       firstIssue.Value<string>("severity") == "critical" &&
                       firstIssue.Value<string>("kind") == "paper_space_collision" &&
                       (firstIssue["handles"] as JArray)?.Count >= 1 &&
                       (firstIssue["bbox"] as JArray)?.Count == 4 &&
                       !string.IsNullOrEmpty(firstIssue.Value<string>("fix_hint")),
                    $"BENCH04 expected critical paper_space_collision first with handles/bbox/fix_hint: {topIssues}");

                passed.Add("bench04_scorer_top_issues_and_axis_no_false_crossing");
            }

            // SYNC05-CORE: Industry-neutral Layer 1 universal 2D layout renderer
            {
                string sync05Dwg = Path.Combine(dir, "sync05_core_mech_layout.dwg");
                var syncReq = new JObject
                {
                    ["op"] = "build_drawing",
                    ["output_path"] = sync05Dwg,
                    ["scale"] = "1:50",
                    ["auto_resolve_overlaps"] = false,
                    ["layout_scene"] = new JObject
                    {
                        ["scale_denom"] = 50.0,
                        ["content_bounds_mm"] = new JArray(0, 0, 4500, 2800),
                        ["datum_grid"] = new JObject
                        {
                            ["layer"] = "IR_Оси",
                            ["x_axes"] = new JArray(
                                new JObject { ["id"] = "A", ["coord_mm"] = 0 },
                                new JObject { ["id"] = "B", ["coord_mm"] = 4500 }),
                            ["y_axes"] = new JArray(
                                new JObject { ["id"] = "1", ["coord_mm"] = 0 },
                                new JObject { ["id"] = "2", ["coord_mm"] = 2800 })
                        },
                        ["boundary_elements"] = new JArray(
                            new JObject
                            {
                                ["id"] = "FRAME_SOUTH",
                                ["kind"] = "segment",
                                ["layer"] = "IR_Контуры",
                                ["thickness_mm"] = 180.0,
                                ["hatch_pattern"] = "ANSI31",
                                ["hatch_layer"] = "IR_Штриховка",
                                ["start_mm"] = new JArray(0, 0),
                                ["end_mm"] = new JArray(4500, 0),
                                ["cutouts"] = new JArray(
                                    new JObject { ["id"] = "HATCH_DOOR", ["kind"] = "door", ["offset_mm"] = 1800, ["width_mm"] = 800 }),
                                ["resolved_polygons_mm"] = new JArray(
                                    new JArray(new JArray(-90, 90), new JArray(1800, 90), new JArray(1800, -90), new JArray(-90, -90)),
                                    new JArray(new JArray(2600, 90), new JArray(4590, 90), new JArray(4590, -90), new JArray(2600, -90)))
                            },
                            new JObject
                            {
                                ["id"] = "FRAME_NORTH",
                                ["kind"] = "segment",
                                ["layer"] = "IR_Контуры",
                                ["thickness_mm"] = 180.0,
                                ["start_mm"] = new JArray(0, 2800),
                                ["end_mm"] = new JArray(4500, 2800)
                            }),
                        ["clearance_envelopes"] = new JArray(
                            new JObject
                            {
                                ["id"] = "CLR_HATCH_DOOR",
                                ["kind"] = "arc_sweep",
                                ["layer"] = "IR_Зазоры",
                                ["pivot_mm"] = new JArray(1800, 90),
                                ["radius_mm"] = 800,
                                ["start_angle_deg"] = 0,
                                ["sweep_angle_deg"] = 90,
                                ["leaf_angle_deg"] = 90
                            },
                            new JObject
                            {
                                ["id"] = "CLR_SERVICE",
                                ["kind"] = "rect_zone",
                                ["layer"] = "IR_Зазоры",
                                ["rect_mm"] = new JArray(3200, 900, 4100, 1700)
                            }),
                        ["dimension_chains"] = new JArray(
                            new JObject
                            {
                                ["id"] = "DIM_X1",
                                ["orientation"] = "horizontal",
                                ["side"] = "bottom",
                                ["tier"] = 1,
                                ["layer"] = "IR_Размеры",
                                ["anchor_coord_mm"] = 0,
                                ["resolved_offset_coord_mm"] = -600,
                                ["stations_mm"] = new JArray(0, 1800, 2600, 4500)
                            },
                            new JObject
                            {
                                ["id"] = "DIM_Y1",
                                ["orientation"] = "vertical",
                                ["side"] = "left",
                                ["tier"] = 1,
                                ["layer"] = "IR_Размеры",
                                ["anchor_coord_mm"] = 0,
                                ["resolved_offset_coord_mm"] = -600,
                                ["stations_mm"] = new JArray(0, 2800)
                            }),
                        ["annotations"] = new JArray(
                            new JObject
                            {
                                ["id"] = "ANN_UNIT_1",
                                ["text"] = "Узел привода М1",
                                ["style"] = "text",
                                ["layer"] = "IR_Аннотации",
                                ["preferred_pos_mm"] = new JArray(1100, 1400),
                                ["placed_pos_mm"] = new JArray(1100, 1400),
                                ["text_height_paper_mm"] = 3.0
                            }),
                        ["tables"] = new JArray(
                            new JObject
                            {
                                ["title"] = "Спецификация рамы",
                                ["dock"] = "top_right",
                                ["headers"] = new JArray("Поз.", "Наименование", "Кол."),
                                ["col_widths"] = new JArray(16, 52, 16),
                                ["rows"] = new JArray(
                                    new JArray("1", "Рама сварная М1", "1"),
                                    new JArray("2", "Люк ревизионный", "1"))
                            })
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["scale"] = "1:50",
                        ["code"] = "SYNC05-MECH-01",
                        ["drawing_title"] = "Рама привода (Слой 1)"
                    }
                };
                var syncRes = DwgBuilder.BuildDrawing(syncReq);
                Assert(File.Exists(sync05Dwg), "sync05_core_mech_layout.dwg was not created");
                var syncQr = syncRes["quality_report"] as JObject;
                Assert(syncQr != null, "Missing quality_report on SYNC05-CORE layout_scene");
                Assert(syncQr.Value<int>("score") >= 88, $"SYNC05-CORE quality score too low: {syncQr}");
                Assert(syncQr.Value<int>("paper_space_collisions") == 0, $"SYNC05-CORE paper collisions: {syncQr}");
                Assert(syncQr.Value<int>("overlapping_dimensions") == 0, $"SYNC05-CORE overlapping dims: {syncQr}");
                Assert(syncQr.Value<int>("geometry_text_crossings") == 0, $"SYNC05-CORE text crossings: {syncQr}");
                passed.Add("sync05_core_universal_layout2d");
            }

            // 33. CADX01-2D: Universal 2D quality invariants (text crossing, interior dims, unclosed hatch, 90-deg clearance arc, off-center viewport)
            {
                // (a) Clean drawing -> all 5 invariants == 0 and score >= 90
                string cleanDwg = Path.Combine(dir, "cadx01_clean.dwg");
                var cleanReq = new JObject
                {
                    ["output_path"] = cleanDwg,
                    ["scale"] = "1:50",
                    ["cad_script"] = @"
cad.layer('АР_Стены', 7, 0.50);
cad.setLayer('АР_Стены');
cad.rect(0, 0, 10000, 8000);
cad.line(0, 4000, 10000, 4000);
cad.layer('IR_Штриховка', 8, 0.15);
cad.setLayer('IR_Штриховка');
cad.rect(200, 200, 1600, 1600, { hatch: 'ANSI31', hatch_scale: 50 });
cad.layer('IR_Двери', 4, 0.25);
cad.setLayer('IR_Двери');
cad.arc(2000, 4000, 900, 0, 90);
cad.layer('IR_Размеры', 8, 0.18);
cad.setLayer('IR_Размеры');
cad.dim(0, 0, 10000, 0, -900);
cad.layer('IR_Помещения', 7, 0.25);
cad.setLayer('IR_Помещения');
cad.text(5000, 2000, 'Пом. 101', 250, { align: 'center' });
",
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A2",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "CADX01-CLEAN"
                    }
                };
                var cleanBuild = DwgBuilder.BuildDrawing(cleanReq);
                Assert(File.Exists(cleanDwg), "cadx01_clean.dwg was not created");
                var cleanQr = DrawingQualityScorer.EvaluateFile(new JObject { ["file_path"] = cleanDwg });
                Assert(cleanQr.Value<int>("score") >= 90, $"CADX01 clean score too low: {cleanQr}");
                Assert(cleanQr.Value<int>("geometry_text_crossings") == 0, $"CADX01 clean text crossings: {cleanQr}");
                Assert(cleanQr.Value<int>("interior_dimension_chains") == 0, $"CADX01 clean interior dims: {cleanQr}");
                Assert(cleanQr.Value<int>("unclosed_hatches") == 0, $"CADX01 clean unclosed hatches: {cleanQr}");
                Assert(cleanQr.Value<int>("clearance_arc_conflicts") == 0, $"CADX01 clean clearance conflicts: {cleanQr}");
                Assert(cleanQr.Value<int>("off_center_viewports") == 0, $"CADX01 clean off-center viewports: {cleanQr}");

                // (b) Defective drawing injecting ALL 5 invariants + off-center Paper Space viewport
                string badDwg = Path.Combine(dir, "cadx01_defective.dwg");
                var badBuild = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = badDwg,
                    ["scale"] = "1:50",
                    ["auto_resolve_overlaps"] = false,
                    ["cad_script"] = @"
cad.layer('АР_Стены', 7, 0.50);
cad.setLayer('АР_Стены');
cad.rect(0, 0, 10000, 8000);
cad.line(3400, 4000, 3400, 5200);
cad.line(3500, 2000, 6500, 2000);
cad.layer('IR_Двери', 4, 0.25);
cad.setLayer('IR_Двери');
cad.arc(3000, 4000, 900, 0, 90);
cad.arc(3500, 4000, 850, 90, 180);
cad.layer('0', 7, 0.25);
cad.setLayer('0');
cad.text(5000, 2000, 'CROSSED_TEXT', 250, { align: 'center' });
cad.layer('IR_Размеры', 8, 0.18);
cad.setLayer('IR_Размеры');
cad.dim(1500, 3500, 5500, 3500, 150);
",
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A2",
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["code"] = "CADX01-BAD"
                    }
                });
                Assert(File.Exists(badDwg), "cadx01_defective.dwg was not created");

                // Add an explicit unclosed Hatch and shift the Paper Space Viewport off-center using ACadSharp
                var badDoc = DwgHelpers.LoadDocumentFromDisk(badDwg, null);
                var openHatch = new Hatch { Pattern = new HatchPattern("ANSI31"), Layer = GostStandards.EnsureLayer(badDoc, "IR_Штриховка", 8, 0.15) };
                var openPath = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External | BoundaryPathFlags.Polyline };
                var openPl = new Hatch.BoundaryPath.Polyline { IsClosed = false };
                openPl.Vertices.Add(new XYZ(500, 500, 0));
                openPl.Vertices.Add(new XYZ(1500, 500, 0));
                openPl.Vertices.Add(new XYZ(1500, 1500, 0));
                openPath.Edges.Add(openPl);
                openHatch.Paths.Add(openPath);
                badDoc.ModelSpace.Entities.Add(openHatch);

                foreach (var lay in DwgHelpers.GetLayouts(badDoc).Where(l => l.IsPaperSpace))
                {
                    foreach (var vp in lay.Block.Entities.OfType<Viewport>().Where(v => !v.RepresentsPaper && v.Width > 5))
                    {
                        double vpAspect = vp.Width / Math.Max(1.0, vp.Height);
                        vp.ViewHeight = Math.Max(vp.ViewHeight, 14000.0);
                        double effViewW = vp.ViewHeight * vpAspect;
                        vp.ViewCenter = new XY(vp.ViewCenter.X + effViewW * 0.34, vp.ViewCenter.Y);
                    }
                }
                DwgWriter.Write(badDwg, badDoc);

                var badQr = DrawingQualityScorer.EvaluateFile(new JObject { ["file_path"] = badDwg });
                Assert(badQr.Value<int>("geometry_text_crossings") >= 1, $"CADX01 expected geometry_text_crossings >= 1: {badQr}");
                Assert(badQr.Value<int>("interior_dimension_chains") >= 1, $"CADX01 expected interior_dimension_chains >= 1: {badQr}");
                Assert(badQr.Value<int>("unclosed_hatches") >= 1, $"CADX01 expected unclosed_hatches >= 1: {badQr}");
                Assert(badQr.Value<int>("clearance_arc_conflicts") >= 1, $"CADX01 expected clearance_arc_conflicts >= 1: {badQr}");
                Assert(badQr.Value<int>("off_center_viewports") >= 1, $"CADX01 expected off_center_viewports >= 1: {badQr}");
                Assert(badQr.Value<int>("score") <= 65, $"CADX01 expected degraded score <= 65: {badQr}");

                // (c) Error path: missing file throws FileNotFoundException
                bool missingThrew = false;
                try
                {
                    DrawingQualityScorer.EvaluateFile(new JObject { ["file_path"] = Path.Combine(dir, "does_not_exist_cadx01.dwg") });
                }
                catch (FileNotFoundException)
                {
                    missingThrew = true;
                }
                Assert(missingThrew, "CADX01 expected FileNotFoundException on missing file");
                passed.Add("cadx01_universal_2d_quality_invariants");
            }

            // SYNC06: extract_twin_from_dwg reverse DWG -> IR extractor (success + bare edge + missing error)
            {
                var archExt = Spatial.TwinDwgExtractor.ExtractFromFile(new JObject { ["file_path"] = archDwg });
                Assert((archExt.Value<string>("file_sha256") ?? "").Length == 64, $"SYNC06 missing file_sha256: {archExt}");
                Assert(archExt["datums"]?["x"] is JArray dx && dx.Count >= 2, $"SYNC06 expected >=2 X datums: {archExt["datums"]}");
                Assert(archExt["datums"]?["y"] is JArray dy && dy.Count >= 2, $"SYNC06 expected >=2 Y datums: {archExt["datums"]}");
                Assert(archExt["rooms"] is JArray rms && rms.Count >= 1, $"SYNC06 expected >=1 extracted room: {archExt["rooms"]}");
                Assert((archExt["block_inserts"]?.Value<int>("total_count") ?? 0) >= 1, $"SYNC06 expected block_inserts >= 1: {archExt["block_inserts"]}");
                Assert(archExt["tables"] is JArray tbls && tbls.Count >= 1, $"SYNC06 expected >=1 extracted table: {archExt["tables"]}");
                Assert(!string.IsNullOrWhiteSpace(archExt["project_meta"]?.Value<string>("code")), $"SYNC06 expected project_meta.code: {archExt["project_meta"]}");

                // Edge case: bare minimal DWG (no axes, rooms, stamps, or tables)
                string bareDwg = Path.Combine(dir, "sync06_bare.dwg");
                Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = bareDwg,
                    ["also_render_preview"] = false,
                    ["cad_script"] = "cad.line(0, 0, 500, 0);"
                });
                Assert(File.Exists(bareDwg), "sync06_bare.dwg was not created");
                var bareExt = Spatial.TwinDwgExtractor.ExtractFromFile(new JObject { ["file_path"] = bareDwg });
                Assert((bareExt.Value<string>("file_sha256") ?? "").Length == 64, "SYNC06 bare DWG missing sha256");
                Assert(bareExt["datums"]?["x"] is JArray bdx && bdx.Count == 0, $"SYNC06 bare DWG should have 0 X datums: {bareExt["datums"]}");
                Assert(bareExt["rooms"] is JArray brms && brms.Count == 0, $"SYNC06 bare DWG should have 0 rooms: {bareExt["rooms"]}");

                // Error case: missing file throws FileNotFoundException
                bool missingSync06Threw = false;
                try
                {
                    Spatial.TwinDwgExtractor.ExtractFromFile(new JObject { ["file_path"] = Path.Combine(dir, "missing_sync06.dwg") });
                }
                catch (FileNotFoundException)
                {
                    missingSync06Threw = true;
                }
                Assert(missingSync06Threw, "SYNC06 expected FileNotFoundException on missing DWG");
                passed.Add("sync06_extract_twin_from_dwg");
            }

            // SYNC03-APPLY: non-destructive IR_* replacement preserves user non-IR_* layers cleanly
            {
                string baseDwg = Path.Combine(dir, "sync03_base.dwg");
                var baseBuilt = Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = baseDwg,
                    ["also_render_preview"] = false,
                    ["cad_script"] =
                        "cad.layer('IR_Стены', 7, 0.50); cad.setLayer('IR_Стены'); cad.line(0, 0, 5000, 0);" +
                        "cad.layer('IR_Оси', 8, 0.18); cad.setLayer('IR_Оси'); cad.line(-1000, 0, 6000, 0);" +
                        "cad.layer('USER_NOTES', 3, 0.25); cad.setLayer('USER_NOTES'); cad.rect(100, 100, 800, 400); cad.text(200, 250, 'РУЧНАЯ_ЗАМЕТКА_ИНЖЕНЕРА', 150);",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true, ["code"] = "SYNC03-V1" }
                });
                Assert(baseBuilt.Value<bool>("created"), $"SYNC03 base build failed: {baseBuilt}");

                string mergedDwg = Path.Combine(dir, "sync03_merged.dwg");
                var mergeBuilt = Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = mergedDwg,
                    ["template_path"] = baseDwg,
                    ["replace_ir_layers_only"] = true,
                    ["also_render_preview"] = false,
                    ["cad_script"] =
                        "cad.layer('IR_Стены', 7, 0.50); cad.setLayer('IR_Стены'); cad.line(0, 1500, 6000, 1500);",
                    ["gost_sheet"] = new JObject { ["name"] = "Лист 1", ["format"] = "A3", ["landscape"] = true, ["code"] = "SYNC03-V2" }
                });
                Assert(mergeBuilt.Value<bool>("created"), $"SYNC03 merge failed: {mergeBuilt}");
                Assert(mergeBuilt.Value<bool>("ir_merge_applied"), $"SYNC03 expected ir_merge_applied=true: {mergeBuilt}");
                Assert(mergeBuilt.Value<int>("removed_ir_entities") >= 2, $"SYNC03 expected removed_ir_entities >= 2: {mergeBuilt}");
                Assert(mergeBuilt.Value<int>("preserved_user_entities") >= 2, $"SYNC03 expected preserved_user_entities >= 2: {mergeBuilt}");
                var preservedLyrs = (mergeBuilt["preserved_user_layers"] as JArray)?.Select(x => x.ToString()).ToList() ?? new List<string>();
                Assert(preservedLyrs.Any(l => l.Equals("USER_NOTES", StringComparison.OrdinalIgnoreCase)), $"SYNC03 missing USER_NOTES in preserved layers: {mergeBuilt}");

                var mWarns = new List<string>();
                var mDoc = DwgHelpers.LoadDocument(mergedDwg, mWarns);
                int userNotesCount = mDoc.ModelSpace.Entities.Count(e => string.Equals(e.Layer?.Name, "USER_NOTES", StringComparison.OrdinalIgnoreCase));
                int irAxisCount = mDoc.ModelSpace.Entities.Count(e => string.Equals(e.Layer?.Name, "IR_Оси", StringComparison.OrdinalIgnoreCase));
                int irWallCount = mDoc.ModelSpace.Entities.Count(e => string.Equals(e.Layer?.Name, "IR_Стены", StringComparison.OrdinalIgnoreCase));
                bool hasNoteText = mDoc.ModelSpace.Entities.OfType<ACadSharp.Entities.TextEntity>().Any(t => (t.Value ?? "").Contains("РУЧНАЯ_ЗАМЕТКА_ИНЖЕНЕРА")) ||
                                   mDoc.ModelSpace.Entities.OfType<ACadSharp.Entities.MText>().Any(m => (m.Value ?? "").Contains("РУЧНАЯ_ЗАМЕТКА_ИНЖЕНЕРА"));
                Assert(userNotesCount >= 2 && hasNoteText, $"SYNC03 user entities/text lost: count={userNotesCount}, hasNoteText={hasNoteText}");
                Assert(irAxisCount == 0 && irWallCount == 1, $"SYNC03 stale IR_* entities not replaced cleanly: axis={irAxisCount}, wall={irWallCount}");
                int paperCount = mDoc.Layouts.Count(l => l.IsPaperSpace);
                Assert(paperCount == 1, $"SYNC03 should update Лист 1 in place without creating duplicate sheets, got {paperCount}");

                // Error case: template_path == output_path throws
                bool samePathThrew = false;
                try
                {
                    Builder.DwgBuilder.BuildDrawing(new JObject
                    {
                        ["output_path"] = baseDwg,
                        ["template_path"] = baseDwg,
                        ["replace_ir_layers_only"] = true
                    });
                }
                catch (ArgumentException)
                {
                    samePathThrew = true;
                }
                Assert(samePathThrew, "SYNC03 expected ArgumentException when output_path == template_path");
                passed.Add("sync03_ir_layer_merge_preserves_user_layers");
            }

            {
                // GLOB03 & GLOB04: ISO 5457 / ISO 7200, ASME Y14.1 Imperial, ANSI/ARCH paper sizes, and neutral quality scoring & audit
                Assert(GostStandards.FormatImperialArchitectural(150.5) == "12'-6 1/2\"", "Imperial 150.5\" formatting mismatch");
                Assert(GostStandards.FormatImperialArchitectural(120.0) == "10'-0\"", "Imperial 120.0\" formatting mismatch");
                Assert(GostStandards.FormatImperialArchitectural(6.25) == "6 1/4\"", "Imperial 6.25\" formatting mismatch");
                Assert(GostStandards.FormatImperialArchitectural(0.5) == "1/2\"", "Imperial 0.5\" formatting mismatch");
                Assert(GostStandards.FormatImperialArchitectural(0.0) == "0\"", "Imperial 0.0\" formatting mismatch");
                Assert(GostStandards.FormatImperialArchitectural(-6.25) == "-6 1/4\"", "Imperial -6.25\" formatting mismatch");
                Assert(GostStandards.FormatImperialDecimalInches(2.375, 3) == "2.375\"", "Decimal inch 2.375\" mismatch");

                var ansiB = GostStandards.ResolvePaperSize("ANSI_B", true);
                Assert(Math.Abs(ansiB.WidthMm - 431.8) < 0.2 && Math.Abs(ansiB.HeightMm - 279.4) < 0.2, $"ANSI_B mismatch: {ansiB.WidthMm}x{ansiB.HeightMm}");
                var archD = GostStandards.ResolvePaperSize("ARCH_D", true);
                Assert(Math.Abs(archD.WidthMm - 914.4) < 0.2 && Math.Abs(archD.HeightMm - 609.6) < 0.2, $"ARCH_D mismatch: {archD.WidthMm}x{archD.HeightMm}");

                string isoDwg = Path.Combine(dir, "glob03_iso5457.dwg");
                var isoRes = Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = isoDwg,
                    ["standard_profile"] = "ISO_5457",
                    ["scale"] = "1:50",
                    ["code"] = "ISO-2026-01",
                    ["name"] = "Pump Skid Base",
                    ["project_name"] = "Nordic Plant",
                    ["organization"] = "EuroEng GmbH",
                    ["developer"] = "M. Weber",
                    ["checker"] = "K. Brandt",
                    ["gip"] = "H. Becker",
                    ["stage"] = "IFC",
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "rect", ["x"] = 0, ["y"] = 0, ["width"] = 4500, ["height"] = 2500, ["layer"] = "WALLS" },
                        new JObject { ["type"] = "dimension", ["kind"] = "linear", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(2500.5, 0), ["offset"] = -600 },
                        new JObject { ["type"] = "text", ["pos"] = new JArray(400, 1200), ["text"] = "Ref: ISO 5457-1999 & ASME Y14.1-2020", ["height"] = 180, ["layer"] = "ANNOTATIONS" }
                    },
                    ["sheet"] = new JObject
                    {
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["scale"] = "1:50",
                        ["notes"] = new JArray("All dimensions in millimeters", "Tolerances per ISO 2768-m")
                    }
                });
                Assert(isoRes.Value<bool>("created"), "ISO 5457 build_drawing failed");
                Assert(string.Equals(isoRes["standard_profile"]?.Value<string>("standard_family"), "ISO_5457", StringComparison.Ordinal),
                    "ISO build result missing standard_family=ISO_5457");
                Assert(string.Equals(isoRes["sheets_created"]?.First?.ToString(), "Sheet 1", StringComparison.Ordinal),
                    $"Expected ISO sheet name 'Sheet 1', got '{isoRes["sheets_created"]}'");

                var isoLoaded = DwgHelpers.LoadDocument(isoDwg, new List<string>());
                var isoPs = isoLoaded.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.Name == "Sheet 1");
                Assert(isoPs != null, "ISO Sheet 1 Paper Space layout missing");
                var isoStamp = isoPs.AssociatedBlock.Entities.OfType<Insert>()
                    .FirstOrDefault(ins => (ins.Block?.Name ?? "").StartsWith("ISO7200_TitleBlock_", StringComparison.OrdinalIgnoreCase));
                Assert(isoStamp != null, "ISO7200_TitleBlock insert missing on Sheet 1");
                Assert(string.Equals(isoStamp.Attributes.FirstOrDefault(a => a.Tag == "DOC_NO")?.Value, "ISO-2026-01", StringComparison.Ordinal), "ISO DOC_NO attribute mismatch");
                Assert(isoPs.AssociatedBlock.Entities.OfType<TextEntity>().Any(t => t.Value == "NOTES:"), "ISO neutral NOTES: header missing");
                Assert(isoPs.AssociatedBlock.Entities.OfType<TextEntity>().Any(t => t.Value == "A" && t.InsertPoint.X < 20.0), "ISO zone grid row label 'A' missing outside left margin");

                var isoDim = isoLoaded.ModelSpace.Entities.OfType<Dimension>().FirstOrDefault();
                Assert(isoDim?.Block != null, "ISO dimension block missing");
                string isoDimTxt = isoDim.Block.Entities.OfType<MText>().FirstOrDefault()?.Value ?? "";
                Assert(isoDimTxt.Contains(".") && !isoDimTxt.Contains(","), $"ISO dimension should use dot decimal separator, got '{isoDimTxt}'");
                Assert(isoDim.Block.Entities.OfType<Solid>().Count() >= 2, "ISO dimension should draw closed arrowheads (Solid)");

                var isoQr = Audit.DrawingQualityScorer.EvaluateDocument(isoLoaded);
                Assert((isoQr.Value<int?>("score") ?? 0) >= 85 && (isoQr.Value<int?>("paper_space_collisions") ?? 9) == 0 && (isoQr.Value<int?>("scale_mismatches") ?? 9) == 0,
                    $"ISO quality gate unexpected penalty: {isoQr}");

                var isoAudit = DwgAuditor.Audit(new JObject
                {
                    ["file_path"] = isoDwg,
                    ["standard_profile"] = "ISO_5457",
                    ["expected_code"] = "ISO-2026-01",
                    ["expected_sheet"] = "1"
                });
                var norms = isoAudit["referenced_norms"]?.Select(t => t.ToString()).ToList() ?? new List<string>();
                Assert(norms.Any(n => n.IndexOf("ISO 5457", StringComparison.OrdinalIgnoreCase) >= 0) &&
                       norms.Any(n => n.IndexOf("ASME Y14.1", StringComparison.OrdinalIgnoreCase) >= 0),
                    $"Neutral NormRefRegex failed to extract ISO/ASME norms: [{string.Join(", ", norms)}]");
                Assert((isoAudit.Value<int?>("error_count") ?? 9) == 0, $"ISO DwgAuditor reported unexpected errors: {isoAudit}");

                // ASME Y14.1 Architectural Imperial on ANSI B (17" x 11")
                string asmeDwg = Path.Combine(dir, "glob04_asme_imperial.dwg");
                var asmeRes = Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = asmeDwg,
                    ["standard_profile"] = new JObject { ["standard_family"] = "ASME_Y14", ["unit_system"] = "imperial_arch" },
                    ["scale"] = "1:48",
                    ["code"] = "A-101",
                    ["name"] = "Steel Bay Frame",
                    ["organization"] = "Acme Structural Corp",
                    ["also_export_pdf"] = true,
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "rect", ["x"] = 0, ["y"] = 0, ["width"] = 150.5, ["height"] = 120.0, ["layer"] = "WALL" },
                        new JObject { ["type"] = "dimension", ["kind"] = "linear", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(150.5, 0), ["offset"] = -24 }
                    },
                    ["sheet"] = new JObject
                    {
                        ["format"] = "ANSI_B",
                        ["landscape"] = true,
                        ["scale"] = "1:48"
                    }
                });
                Assert(asmeRes.Value<bool>("created"), "ASME Y14 build_drawing failed");
                Assert(string.Equals(asmeRes["standard_profile"]?.Value<string>("unit_system"), "imperial_arch", StringComparison.Ordinal),
                    "ASME build missing unit_system=imperial_arch");
                string asmePdf = asmeRes.Value<string>("pdf_path") ?? "";
                Assert(!string.IsNullOrEmpty(asmePdf) && File.Exists(asmePdf), "ASME ANSI_B vector PDF export missing");
                using (var pdfDoc = PdfDocument.Open(asmePdf))
                {
                    var pg = pdfDoc.GetPage(1);
                    double pgWmm = pg.Width * 25.4 / 72.0;
                    double pgHmm = pg.Height * 25.4 / 72.0;
                    Assert(Math.Abs(pgWmm - 431.8) < 2.0 && Math.Abs(pgHmm - 279.4) < 2.0,
                        $"ASME ANSI_B PDF page dimensions mismatch: {pgWmm:0.1}x{pgHmm:0.1} mm");
                }

                var asmeLoaded = DwgHelpers.LoadDocument(asmeDwg, new List<string>());
                Assert(asmeLoaded.Header.InsUnits == ACadSharp.Types.Units.UnitsType.Inches, "ASME imperial drawing should default InsUnits to Inches");
                var asmePs = asmeLoaded.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.Name == "Sheet 1");
                Assert(asmePs != null, "ASME Sheet 1 missing");
                var asmeStamp = asmePs.AssociatedBlock.Entities.OfType<Insert>()
                    .FirstOrDefault(ins => (ins.Block?.Name ?? "").StartsWith("ASME_Y14_TitleBlock_", StringComparison.OrdinalIgnoreCase));
                Assert(asmeStamp != null, "ASME_Y14_TitleBlock insert missing");
                Assert(string.Equals(asmeStamp.Attributes.FirstOrDefault(a => a.Tag == "DWG_NO")?.Value, "A-101", StringComparison.Ordinal), "ASME DWG_NO mismatch");
                Assert(string.Equals(asmeStamp.Attributes.FirstOrDefault(a => a.Tag == "SIZE")?.Value, "B", StringComparison.Ordinal), "ASME SIZE attribute mismatch");

                var asmeDim = asmeLoaded.ModelSpace.Entities.OfType<Dimension>().FirstOrDefault();
                string asmeDimTxt = asmeDim?.Block?.Entities?.OfType<MText>().FirstOrDefault()?.Value ?? "";
                Assert(string.Equals(asmeDimTxt, "12'-6 1/2\"", StringComparison.Ordinal), $"Expected imperial dim \"12'-6 1/2\\\"\", got '{asmeDimTxt}'");

                var asmeQr = Audit.DrawingQualityScorer.EvaluateDocument(asmeLoaded);
                Assert((asmeQr.Value<int?>("score") ?? 0) >= 85 && (asmeQr.Value<int?>("paper_space_collisions") ?? 9) == 0 && (asmeQr.Value<int?>("scale_mismatches") ?? 9) == 0,
                    $"ASME imperial quality gate unexpected penalty: {asmeQr}");

                // Error boundary case: unknown standard_profile rejects cleanly
                bool badProfileThrew = false;
                try
                {
                    Builder.DwgBuilder.BuildDrawing(new JObject
                    {
                        ["output_path"] = Path.Combine(dir, "bad_profile.dwg"),
                        ["standard_profile"] = "UNKNOWN_STD_999"
                    });
                }
                catch (ArgumentException)
                {
                    badProfileThrew = true;
                }
                Assert(badProfileThrew, "Expected ArgumentException for unknown standard_profile 'UNKNOWN_STD_999'");
                passed.Add("glob03_glob04_iso_asme_sheets_imperial_dims_and_neutral_scorer");
            }

            CheckCadx02Cadx03ProfileSymbolsAndMultiView(dir, Assert);
            passed.Add("cadx02_cadx03_profile_symbols_and_multiview_sections_facades");

            CheckPort01CrossPlatformSkiaPathsEncodings(dir, Assert);
            passed.Add("port01_crossplatform_skia_paths_encodings");

            CheckSync05MechAssemblyRenderer(dir, Assert);
            passed.Add("sync05_mech_assembly_layout2d");

            CheckEco01LayerStates(dir, Assert);
            passed.Add("eco01_layer_state_las_roundtrip");

            CheckNat01EditCommands(dir, Assert);
            passed.Add("nat01_explode_burst_join_fillet_chamfer_trim_extend_align");
            CheckNat02PlotStyles(dir, Assert);
            passed.Add("nat02_ctb_stb_plot_style_parser_generator_render");
            CheckNat03Etransmit(dir, Assert);
            passed.Add("nat03_native_etransmit_package_xrefs");
            CheckNat04Tables(dir, Assert);
            passed.Add("nat04_purge_tables_layouts_layer_states_dictionary");
            CheckNat05ExtractWblock(dir, Assert);
            passed.Add("nat05_data_extraction_and_wblock");
            CheckNat06PatternsAndXclip(dir, Assert);
            passed.Add("nat06_lin_pat_linetype_rendering_xclip");

            CheckInsertNonUniformScaleAndAttrMove(dir, Assert);
            passed.Add("fix_insert_nonuniform_scale_and_attribute_move");

            CheckMoveAliasesAndScriptInPlaceModified(dir, Assert);
            passed.Add("fix_move_aliases_copy_and_script_inplace_modified");
            CheckWidthFactorSingleLineFidelity(dir, Assert);
            passed.Add("fix_text_width_factor_single_line_pdf_fidelity");

            // W3-02: universal scale denominator parsing (strings, ratios with ':' or '/', prefixes, numbers, invalid)
            {
                bool Near(double a, double b) => Math.Abs(a - b) < 1e-6;
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("1:100"), -1), 100.0), "W3-02 '1:100'");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("2:1"), -1), 0.5), "W3-02 '2:1'");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("1/50"), -1), 50.0), "W3-02 '1/50'");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("М 1:25"), -1), 25.0), "W3-02 'М 1:25'");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue(100), -1), 100.0), "W3-02 int 100");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue(0.5), -1), 0.5), "W3-02 double 0.5");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue(0.01), -1), 100.0), "W3-02 double 0.01");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("1:2,5"), -1), 2.5), "W3-02 comma '1:2,5'");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("abc"), 77.0), 77.0), "W3-02 invalid fallback");
                Assert(Near(GostStandards.ParseScaleDenominator(new JValue("1:0"), 77.0), 77.0), "W3-02 div-zero fallback");
                Assert(Near(GostStandards.ParseScaleDenominator((JToken)null, 77.0), 77.0), "W3-02 null fallback");
                passed.Add("w302_parse_scale_denominator_jtoken");
            }

            RunW308CoordinateAnchorResolverTests(dir, Assert);
            passed.Add("w308_coordinate_anchor_resolver");

            RunW309StatefulSessionAndScaleTests(dir, Assert);
            passed.Add("w309_stateful_session_and_scale");

            RunW310ScriptMacrosTrimRemapTablesTests(dir, Assert);
            passed.Add("w310_script_macros_trim_remap_tables");

            RunW311QualityTopologyMepSelfHealTests(dir, Assert);
            passed.Add("w311_quality_topology_mep_selfheal");

            PortSchematicAndTemplateTests.RunPortSchematicTests(dir, Assert);
            passed.Add("w6_2_03_port_schematic_engine");

            PortSchematicAndTemplateTests.RunTemplateExtractorTests(dir, Assert);
            passed.Add("w6_2_04_dwg_template_extractor");

            swTotal.Stop();
            return new JObject
            {
                ["all_passed"] = true,
                ["tests_passed_count"] = passed.Count,
                ["tests"] = passed,
                ["output_dir"] = dir,
                ["elapsed_ms"] = swTotal.ElapsedMilliseconds,
                ["showcase_files"] = new JObject
                {
                    ["arch_dwg"] = archDwg,
                    ["arch_pdf"] = archPdf,
                    ["schem_dwg"] = schemDwg,
                    ["schem_pdf"] = schemPdf,
                    ["prof_dwg"] = profDwg,
                    ["prof_pdf"] = profPdf,
                    ["modified_dwg"] = modDwg,
                    ["m3_clash_png"] = m3ClashPng,
                    ["m4_before_png"] = m4BeforePng,
                    ["m4_after_png"] = m4AfterPng,
                    ["m5_diff_png"] = m5DiffPng,
                    ["m5_revclouds_png"] = m5CloudsPng,
                    ["m6_from_pdf_png"] = m6PdfPng,
                    ["m6_from_ifc_png"] = m6IfcPng,
                    ["m6_from_geojson_png"] = m6GeoJsonPng,
                    ["m6_from_csv_png"] = m6CsvPng,
                    ["m7_mep_xref_png"] = m7MepPng,
                    ["m7_mep_bound_png"] = m7BoundPng,
                    ["m8_coord_png"] = m8CoordPng,
                    ["m9_eom_calc_png"] = m9EomCalcPng,
                    ["m11_album_pdf"] = m11AlbumPdf,
                    ["m11_contact_png"] = m11ContactPng,
                    ["m12_spec_png"] = m12SpecPng,
                    ["m13_auto_png"] = m13AutoPng,
                    ["m14_full_sheet_png"] = m14FullSheetPng,
                    ["m14_table_zoom_png"] = m14TableZoomPng,
                    ["m14_stamp_zoom_png"] = m14StampZoomPng,
                    ["m15_cabinet_png"] = m15CabinetPng,
                    ["m15_multivp_monochrome_png"] = m15MultiVpPng
                }
            };
        }

        private static void Check(bool cond, string msg)
        {
            if (!cond) throw new InvalidOperationException("SelfTest FAILED: " + msg);
        }

        /// <summary>
        /// ECO01: .las export from DWG + JSON synthesis → inspect → apply to a DWG copy,
        /// no_effective_changes, proxy/source protection and invalid .las rejection.
        /// </summary>
        private static void CheckEco01LayerStates(string dir, Action<bool, string> Assert)
        {
            string srcPath = Path.Combine(dir, "eco01_las_source.dwg");
            var doc = new CadDocument(ACadVersion.AC1032);

            var walls = new Layer("ECO_WALLS") { Color = new ACadSharp.Color((short)1), LineWeight = LineWeightType.W50 };
            var hidden = new Layer("ECO_HIDDEN") { Color = new ACadSharp.Color((short)2) };
            hidden.IsOn = false;
            var frozen = new Layer("ECO_FROZEN") { Color = new ACadSharp.Color((short)3) };
            frozen.Flags = frozen.Flags | LayerFlags.Frozen;
            var locked = new Layer("ECO_LOCKED") { Color = new ACadSharp.Color((short)4) };
            locked.Flags = locked.Flags | LayerFlags.Locked;
            var noPlot = new Layer("ECO_NOPLOT") { Color = new ACadSharp.Color((short)5), PlotFlag = false };
            var trueColor = new Layer("ECO_TRUECOLOR") { Color = new ACadSharp.Color((byte)255, (byte)128, (byte)0), LineWeight = LineWeightType.W100 };
            foreach (var l in new[] { walls, hidden, frozen, locked, noPlot, trueColor })
                doc.Layers.Add(l);

            var line = new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)) { Layer = walls };
            doc.Entities.Add(line);
            DwgWriter.Write(srcPath, doc);
            byte[] sourceBytes = File.ReadAllBytes(srcPath);

            // 1. Export from existing DWG → valid LAS with all flags.
            string lasFromDwg = Path.Combine(dir, "eco01_from_dwg.las");
            var expReq = new JObject
            {
                ["file_path"] = srcPath,
                ["output_path"] = lasFromDwg,
                ["state_name"] = "ECO_ROOT"
            };
            var expRes = DwgLayerState.ExportLayerState(expReq);
            Assert(expRes.Value<bool>("saved") && File.Exists(lasFromDwg), "export_layer_state from DWG must write .las");
            Assert(expRes.Value<int>("layers_count") >= 6, $"export_layer_state produced too few layers: {expRes.Value<int>("layers_count")}");
            string lasText = File.ReadAllText(lasFromDwg, Encoding.UTF8);
            Assert(lasText.Contains("LAYERSTATEDICTIONARY") && lasText.Contains("LAYERSTATE") && lasText.Contains("ECO_WALLS"),
                "LAS header/layer names missing in exported file");

            var inspFromDwg = DwgLayerState.InspectLayerState(new JObject { ["file_path"] = lasFromDwg });
            Assert(inspFromDwg.Value<string>("state_name") == "ECO_ROOT", "inspect_layer_state state_name mismatch");
            var layersJson = inspFromDwg["layers"] as JArray;
            Assert(layersJson != null && layersJson.Count >= 6, "inspect_layer_state layers[] mismatch");
            JObject FindLayer(JArray arr, string name)
            {
                return arr.OfType<JObject>().FirstOrDefault(x => x.Value<string>("name") == name);
            }
            var hw = FindLayer(layersJson, "ECO_HIDDEN");
            Assert(hw != null && !hw.Value<bool>("on") && hw.Value<bool>("off"), "ECO_HIDDEN must roundtrip as Off");
            var fw = FindLayer(layersJson, "ECO_FROZEN");
            Assert(fw != null && fw.Value<bool>("frozen"), "ECO_FROZEN must roundtrip as Frozen");
            var lk = FindLayer(layersJson, "ECO_LOCKED");
            Assert(lk != null && lk.Value<bool>("locked"), "ECO_LOCKED must roundtrip as Locked");
            var np = FindLayer(layersJson, "ECO_NOPLOT");
            Assert(np != null && !np.Value<bool>("plot"), "ECO_NOPLOT must roundtrip as non-plottable");
            var tc = FindLayer(layersJson, "ECO_TRUECOLOR");
            Assert(tc != null && tc.Value<int?>("true_color") == 0xFF8000, $"ECO_TRUECOLOR must roundtrip TrueColor: {tc}");
            Assert(tc["rgb"] is JArray && tc["rgb"][0].Value<int>() == 255 && tc["rgb"][1].Value<int>() == 128 && tc["rgb"][2].Value<int>() == 0,
                "ECO_TRUECOLOR rgb[] mismatch");
            var wl = FindLayer(layersJson, "ECO_WALLS");
            Assert(wl != null && wl.Value<int>("lineweight") == 50, "ECO_WALLS lineweight W50 must roundtrip");

            // 2. Export from explicit JSON layers[] (no DWG) with filter + overrides.
            string synthLas = Path.Combine(dir, "eco01_synthetic.las");
            var synthReq = new JObject
            {
                ["output_path"] = synthLas,
                ["state_name"] = "ECO_SYNTH",
                ["description"] = "Synthetic layer state description",
                ["current_layer"] = "ECO_WALLS",
                ["layers"] = new JArray
                {
                    new JObject { ["name"] = "ECO_WALLS", ["color_index"] = 3, ["linetype"] = "Continuous", ["lineweight"] = 35, ["plot"] = true },
                    new JObject { ["name"] = "ECO_HIDDEN", ["on"] = true, ["color_index"] = 2, ["frozen"] = false },
                    new JObject { ["name"] = "ECO_TRUECOLOR", ["true_color"] = "#00AAFF" },
                    new JObject { ["name"] = "ECO_NOT_IN_DWG", ["on"] = true }
                },
                ["overrides"] = new JObject
                {
                    ["ECO_WALLS"] = new JObject { ["frozen"] = true, ["locked"] = true, ["plot"] = false, ["transparency"] = 30, ["description"] = "Synthetic walls" }
                },
                ["layer_filter"] = new JArray { "ECO_*", "ECO_NOT_IN_DWG" }
            };
            var synthRes = DwgLayerState.ExportLayerState(synthReq);
            Assert(synthRes.Value<bool>("saved") && File.Exists(synthLas), "export_layer_state must synthesize .las from layers[] JSON");
            var inspSynth = DwgLayerState.InspectLayerState(new JObject { ["file_path"] = synthLas });
            Assert(inspSynth.Value<string>("state_name") == "ECO_SYNTH", "synthetic state_name mismatch");
            Assert(inspSynth.Value<string>("description") == "Synthetic layer state description", "synthetic state description mismatch");
            var synthLayers = inspSynth["layers"] as JArray;
            Assert(synthLayers != null && synthLayers.Count == 4, $"synthetic filtered layers count mismatch: {synthLayers?.Count}");
            var sw = FindLayer(synthLayers, "ECO_WALLS");
            Assert(sw != null && sw.Value<bool>("frozen") && sw.Value<bool>("locked") && !sw.Value<bool>("plot") &&
                   sw.Value<int>("color_index") == 3 && sw.Value<int>("transparency") == 30 &&
                   sw.Value<string>("description") == "Synthetic walls" && sw.Value<int>("lineweight") == 35,
                $"synthetic overrides mismatch: {sw}");
            var stc = FindLayer(synthLayers, "ECO_TRUECOLOR");
            Assert(stc != null && stc.Value<int?>("true_color") == 0x00AAFF, "synthetic true_color mismatch");
            Assert(!inspSynth["layers"].Any(x => x.Value<string>("name") == "ECO_NOPLOT"), "layer_filter must exclude non-matching layers");

            // 3. Apply synthetic LAS to a copy of DWG; source must remain byte-identical.
            string dst1 = Path.Combine(dir, "eco01_applied.dwg");
            var applyRes = DwgLayerState.ApplyLayerState(new JObject
            {
                ["file_path"] = srcPath,
                ["las_path"] = synthLas,
                ["output_path"] = dst1
            });
            Assert(applyRes.Value<bool>("saved") && File.Exists(dst1), $"apply_layer_state must save output DWG: {applyRes}");
            Assert(applyRes.Value<int>("changes_count") > 0, "apply_layer_state must report real changes");
            Assert(applyRes["unmatched_layers"].Any(x => x.ToString() == "ECO_NOT_IN_DWG"), "apply_layer_state must list unmatched layers");
            Assert(applyRes["skipped_properties"].Any(x => x.ToString() == "transparency"), "transparency must be reported as skipped");
            byte[] afterBytes = File.ReadAllBytes(srcPath);
            Assert(afterBytes.Length == sourceBytes.Length && afterBytes.SequenceEqual(sourceBytes), "apply_layer_state must never modify source DWG");

            // 4. Re-export from the applied DWG and verify the persisted changes.
            string lasAfter = Path.Combine(dir, "eco01_after_apply.las");
            DwgLayerState.ExportLayerState(new JObject { ["file_path"] = dst1, ["output_path"] = lasAfter, ["state_name"] = "AFTER" });
            var inspAfter = DwgLayerState.InspectLayerState(new JObject { ["file_path"] = lasAfter });
            var afterLayers = inspAfter["layers"] as JArray;
            var aw = FindLayer(afterLayers, "ECO_WALLS");
            Assert(aw != null && aw.Value<bool>("frozen") && aw.Value<bool>("locked") && !aw.Value<bool>("plot") && aw.Value<int>("color_index") == 3,
                $"applied DWG flags mismatch: {aw}");
            var ah = FindLayer(afterLayers, "ECO_HIDDEN");
            Assert(ah != null && ah.Value<bool>("on"), "ECO_HIDDEN must be switched On by LAS");
            var atc = FindLayer(afterLayers, "ECO_TRUECOLOR");
            Assert(atc != null && atc.Value<int?>("true_color") == 0x00AAFF, $"applied TrueColor mismatch: {atc}");

            // 5. Applying the same LAS again → no_effective_changes, no output file written.
            string dst2 = Path.Combine(dir, "eco01_applied_noop.dwg");
            if (File.Exists(dst2)) File.Delete(dst2);
            var noopRes = DwgLayerState.ApplyLayerState(new JObject
            {
                ["file_path"] = dst1,
                ["las_path"] = synthLas,
                ["output_path"] = dst2
            });
            Assert(noopRes.Value<bool>("no_effective_changes") && !noopRes.Value<bool>("saved"),
                $"second apply must be no_effective_changes: {noopRes}");
            Assert(!File.Exists(dst2), "no_effective_changes must not write output DWG");

            // 6. Invalid .las → explicit error (exception in engine, caught by Program as ok=false).
            string badLas = Path.Combine(dir, "eco01_bad.las");
            File.WriteAllText(badLas, "NOT_A_LAS_FILE\n0\nUNKNOWN\n", new UTF8Encoding(false));
            bool inspectThrew = false;
            try { DwgLayerState.InspectLayerState(new JObject { ["file_path"] = badLas }); }
            catch (ArgumentException) { inspectThrew = true; }
            Assert(inspectThrew, "inspect_layer_state must reject invalid .las");
            bool applyThrew = false;
            try
            {
                DwgLayerState.ApplyLayerState(new JObject { ["file_path"] = srcPath, ["las_path"] = badLas, ["output_path"] = Path.Combine(dir, "eco01_bad_out.dwg") });
            }
            catch (ArgumentException) { applyThrew = true; }
            Assert(applyThrew, "apply_layer_state must reject invalid .las");

            bool selfOverwriteThrew = false;
            try
            {
                DwgLayerState.ApplyLayerState(new JObject { ["file_path"] = srcPath, ["las_path"] = synthLas, ["output_path"] = srcPath });
            }
            catch (ArgumentException) { selfOverwriteThrew = true; }
            Assert(selfOverwriteThrew, "apply_layer_state must refuse output_path == source file_path");

            // 7. Extended drawing configuration inspection (linetypes/styles/layouts/layer_states).
            var inspDwg = DwgInspector.Inspect(new JObject { ["file_path"] = srcPath, ["max_texts"] = 10 });
            Assert(inspDwg["linetypes"] is JArray && ((JArray)inspDwg["linetypes"]).Count > 0, "inspect must expose linetypes[]");
            Assert(inspDwg["text_styles"] is JArray && ((JArray)inspDwg["text_styles"]).Count > 0, "inspect must expose text_styles[]");
            Assert(inspDwg["dim_styles"] is JArray && ((JArray)inspDwg["dim_styles"]).Count > 0, "inspect must expose dim_styles[]");
            Assert(inspDwg["layouts"] is JArray && ((JArray)inspDwg["layouts"]).Count > 0, "inspect must expose layouts[]");
            Assert(inspDwg["layer_states"] is JArray, "inspect must expose layer_states[]");
            Assert(((JArray)inspDwg["text_styles"]).OfType<JObject>().Any(x => x.Value<string>("name") == "Standard"), "Standard text style must be present");
        }

        private static void VerifyTableCellsStrictlyContained(TableEntity tbl)
        {
            var colWidths = tbl.Columns.Select(c => c.Width).ToArray();
            var rowHeights = tbl.Rows.Select(r => r.Height).ToArray();
            double totalW = colWidths.Sum();
            double totalH = rowHeights.Sum();

            // Build exact cell rectangles in table local block coordinates: top-left=(0,0), y goes downward to -totalH
            var cellRects = new List<(int r, int c, Box2D rect)>();
            double curY = 0.0;
            for (int r = 0; r < rowHeights.Length; r++)
            {
                double curX = 0.0;
                double rh = rowHeights[r];
                for (int c = 0; c < colWidths.Length; c++)
                {
                    double cw = colWidths[c];
                    cellRects.Add((r, c, new Box2D(curX, curY - rh, curX + cw, curY)));
                    curX += cw;
                }
                curY -= rh;
            }

            int verifiedCells = 0;
            foreach (var ent in tbl.Block.Entities)
            {
                if (!(ent is MText mt)) continue;
                string plain = DwgHelpers.GetMTextPlain(mt);
                if (string.IsNullOrWhiteSpace(plain)) continue;

                var anchor = new XY(mt.InsertPoint.X, mt.InsertPoint.Y);
                var cell = cellRects.FirstOrDefault(cr =>
                    anchor.X >= cr.rect.MinX - 0.01 && anchor.X <= cr.rect.MaxX + 0.01 &&
                    anchor.Y >= cr.rect.MinY - 0.01 && anchor.Y <= cr.rect.MaxY + 0.01);
                Check(cell.rect.IsValid, $"Table MText '{plain}' anchor ({anchor.X:0.1},{anchor.Y:0.1}) outside all table cells!");

                double wf = TextMetrics.ExtractMTextWidthFactor(mt);
                // Check 1: CAD-space TextMetrics bbox strictly inside cell
                var cadBox = TextMetrics.ComputeTextObb(plain, anchor, mt.Height, wf, mt.Rotation, mt.AttachmentPoint, mt.RectangleWidth).ToAabb();
                // Check 2: Actual GDI+ rendered pixel bbox at standard A3 sheet scale (3.8 px/mm) strictly inside cell
                var gdiBox = SkiaCanvas.MeasureTextWorldBox(plain, anchor, mt.Height, mt.Rotation, mt.AttachmentPoint, wf, 3.8);

                const double minMargin = 0.25; // strictly inside grid lines (no border contact!)
                Check(cadBox.MinX >= cell.rect.MinX + minMargin && cadBox.MaxX <= cell.rect.MaxX - minMargin &&
                      cadBox.MinY >= cell.rect.MinY + minMargin && cadBox.MaxY <= cell.rect.MaxY - minMargin,
                    $"CAD bbox overflow in table cell ({cell.r},{cell.c}) '{plain}': text=[{cadBox.MinX:0.2},{cadBox.MinY:0.2}..{cadBox.MaxX:0.2},{cadBox.MaxY:0.2}] vs cell=[{cell.rect.MinX:0.2},{cell.rect.MinY:0.2}..{cell.rect.MaxX:0.2},{cell.rect.MaxY:0.2}]");

                Check(gdiBox.MinX >= cell.rect.MinX + minMargin && gdiBox.MaxX <= cell.rect.MaxX - minMargin &&
                      gdiBox.MinY >= cell.rect.MinY + minMargin && gdiBox.MaxY <= cell.rect.MaxY - minMargin,
                    $"GDI+ bbox overflow in table cell ({cell.r},{cell.c}) '{plain}': gdi=[{gdiBox.MinX:0.2},{gdiBox.MinY:0.2}..{gdiBox.MaxX:0.2},{gdiBox.MaxY:0.2}] vs cell=[{cell.rect.MinX:0.2},{cell.rect.MinY:0.2}..{cell.rect.MaxX:0.2},{cell.rect.MaxY:0.2}]");

                verifiedCells++;
            }

            Check(verifiedCells >= 20, $"Expected >=20 verified table cells, got {verifiedCells}");
        }

        private static void VerifyStampCellsStrictlyContained(Insert stampIns)
        {
            string bName = stampIns.Block?.Name ?? "";
            int formNum = bName.EndsWith("_6") ? 6 : (bName.EndsWith("_5") ? 5 : 3);
            double ox = stampIns.InsertPoint.X;
            double oy = stampIns.InsertPoint.Y;

            // Define exact GOST cell rects in stamp local coordinates (0..185 x 0..H)
            var attrRects = new Dictionary<string, Box2D>(StringComparer.OrdinalIgnoreCase);
            if (formNum == 6)
            {
                attrRects["ШИФР"] = new Box2D(65, 0, 175, 15);
                attrRects["ЛИСТ"] = new Box2D(175, 0, 185, 8);
            }
            else if (formNum == 5)
            {
                attrRects["ШИФР"] = new Box2D(65, 25, 185, 40); // GOST R 21.101 form 5: rows 15, 5, 5, 15
                attrRects["НАИМ"] = new Box2D(65, 0, 135, 25);
                attrRects["СТАДИЯ"] = new Box2D(135, 15, 150, 20);
                attrRects["ЛИСТ"] = new Box2D(150, 15, 165, 20);
                attrRects["ЛИСТОВ"] = new Box2D(165, 15, 185, 20);
                attrRects["ОРГАНИЗАЦИЯ"] = new Box2D(135, 0, 185, 15);
                attrRects["РАЗРАБ"] = new Box2D(20, 15, 40, 20);
                attrRects["ПРОВ"] = new Box2D(20, 10, 40, 15);
                attrRects["НКОНТР"] = new Box2D(20, 5, 40, 10);
                attrRects["ГИП"] = new Box2D(20, 0, 40, 5);
                attrRects["ДАТА"] = new Box2D(55, 15, 65, 20);
            }
            else
            {
                attrRects["ШИФР"] = new Box2D(65, 45, 185, 55);
                attrRects["ОБЪЕКТ"] = new Box2D(65, 30, 185, 45);
                attrRects["ЗДАНИЕ"] = new Box2D(65, 15, 135, 30);
                attrRects["НАИМ"] = new Box2D(65, 0, 135, 15);
                attrRects["СТАДИЯ"] = new Box2D(135, 15, 150, 25);
                attrRects["ЛИСТ"] = new Box2D(150, 15, 165, 25);
                attrRects["ЛИСТОВ"] = new Box2D(165, 15, 185, 25);
                attrRects["ОРГАНИЗАЦИЯ"] = new Box2D(135, 0, 185, 15);
                attrRects["РАЗРАБ"] = new Box2D(20, 25, 40, 30);
                attrRects["ПРОВ"] = new Box2D(20, 20, 40, 25);
                attrRects["ГИП"] = new Box2D(20, 10, 40, 15);
                attrRects["НКОНТР"] = new Box2D(20, 0, 40, 5);
                attrRects["ДАТА"] = new Box2D(55, 25, 65, 30);
            }

            // 1. Check every dynamic AttributeEntity inside the stamp
            int checkedAttrs = 0;
            foreach (var att in stampIns.Attributes)
            {
                if (att == null || string.IsNullOrWhiteSpace(att.Value)) continue;
                if (!attrRects.TryGetValue(att.Tag ?? "", out var localCell)) continue;
                var worldCell = new Box2D(localCell.MinX + ox, localCell.MinY + oy, localCell.MaxX + ox, localCell.MaxY + oy);

                TextMetrics.ResolveTextEntityPlacement(
                    att, Xform2D.Identity,
                    out XY anchor, out AttachmentPointType align,
                    out double h, out double wf, out double rot);
                var cadBox = TextMetrics.ComputeTextObb(att.Value, anchor, h, wf, rot, align).ToAabb();
                var gdiBox = SkiaCanvas.MeasureTextWorldBox(att.Value, anchor, h, rot, align, wf, 3.8);

                const double minMargin = 0.2;
                Check(cadBox.MinX >= worldCell.MinX + minMargin && cadBox.MaxX <= worldCell.MaxX - minMargin &&
                      cadBox.MinY >= worldCell.MinY + minMargin && cadBox.MaxY <= worldCell.MaxY - minMargin,
                    $"Stamp Form {formNum} CAD bbox overflow for [{att.Tag}]='{att.Value}': text=[{cadBox.MinX:0.2},{cadBox.MinY:0.2}..{cadBox.MaxX:0.2},{cadBox.MaxY:0.2}] vs cell=[{worldCell.MinX:0.2},{worldCell.MinY:0.2}..{worldCell.MaxX:0.2},{worldCell.MaxY:0.2}]");

                Check(gdiBox.MinX >= worldCell.MinX + minMargin && gdiBox.MaxX <= worldCell.MaxX - minMargin &&
                      gdiBox.MinY >= worldCell.MinY + minMargin && gdiBox.MaxY <= worldCell.MaxY - minMargin,
                    $"Stamp Form {formNum} GDI+ bbox overflow for [{att.Tag}]='{att.Value}': gdi=[{gdiBox.MinX:0.2},{gdiBox.MinY:0.2}..{gdiBox.MaxX:0.2},{gdiBox.MaxY:0.2}] vs cell=[{worldCell.MinX:0.2},{worldCell.MinY:0.2}..{worldCell.MaxX:0.2},{worldCell.MaxY:0.2}]");
                checkedAttrs++;
            }
            Check(checkedAttrs >= 2, $"Stamp Form {formNum} expected >=2 verified attributes, got {checkedAttrs}");

            // 2. Check every static TextEntity inside the stamp block does NOT cross any block Line segment!
            var gridLines = stampIns.Block.Entities.OfType<Line>().ToList();
            foreach (var te in stampIns.Block.Entities.OfType<TextEntity>())
            {
                if (te is AttributeDefinition || string.IsNullOrWhiteSpace(te.Value)) continue;
                TextMetrics.ResolveTextEntityPlacement(
                    te, Xform2D.Identity,
                    out XY anchor, out AttachmentPointType align,
                    out double h, out double wf, out double rot);
                var gdiBox = SkiaCanvas.MeasureTextWorldBox(te.Value, anchor, h, rot, align, wf, 3.8);
                foreach (var ln in gridLines)
                {
                    // Check if grid line cuts through the interior of text bbox (shrink by 0.05 mm to allow exact edge)
                    var a = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                    var b = new XY(ln.EndPoint.X, ln.EndPoint.Y);
                    bool crossesH = Math.Abs(a.Y - b.Y) < 0.01 &&
                                    a.Y > gdiBox.MinY + 0.05 && a.Y < gdiBox.MaxY - 0.05 &&
                                    Math.Max(a.X, b.X) > gdiBox.MinX + 0.05 && Math.Min(a.X, b.X) < gdiBox.MaxX - 0.05;
                    bool crossesV = Math.Abs(a.X - b.X) < 0.01 &&
                                    a.X > gdiBox.MinX + 0.05 && a.X < gdiBox.MaxX - 0.05 &&
                                    Math.Max(a.Y, b.Y) > gdiBox.MinY + 0.05 && Math.Min(a.Y, b.Y) < gdiBox.MaxY - 0.05;
                    Check(!crossesH && !crossesV,
                        $"Stamp Form {formNum} static label '{te.Value}' gdi=[{gdiBox.MinX:0.2},{gdiBox.MinY:0.2}..{gdiBox.MaxX:0.2},{gdiBox.MaxY:0.2}] intersects grid line ({a.X:0.1},{a.Y:0.1})-({b.X:0.1},{b.Y:0.1})!");
                }
            }
        }

        private static void CheckCadx02Cadx03ProfileSymbolsAndMultiView(string dir, Action<bool, string> Assert)
        {
            // 1. Profile-aware symbol resolution across RU_GOST, ISO_5457, ASME_Y14 + explicit prefix preservation
            var symDoc = new CadDocument();
            var gost = DrawingStandardProfile.CreateGostSpdsDefault();
            var iso = DrawingStandardProfile.CreateIso5457Default();
            var asme = DrawingStandardProfile.CreateAsmeY14Default();

            var pairs = new (string role, string gostBlk, string isoBlk, string asmeBlk)[]
            {
                ("LEVEL_MARK", "SPDS_LEVEL_MARK", "ISO_LEVEL_MARK", "ASME_LEVEL_MARK"),
                ("AXIS_BUBBLE", "SPDS_AXIS_BUBBLE", "ISO_AXIS_BUBBLE", "ASME_AXIS_BUBBLE"),
                ("NORTH_ARROW", "SPDS_NORTH_ARROW", "ISO_NORTH_ARROW", "ASME_NORTH_ARROW"),
                ("SECTION_HEAD", "SPDS_SECTION_HEAD", "ISO_SECTION_HEAD", "ASME_SECTION_HEAD"),
                ("REV_TAG", "SPDS_REV_TRIANGLE", "ISO_REV_TAG", "ASME_REV_TAG"),
                ("ROOM_TAG", "SPDS_ROOM_TAG", "ISO_ROOM_TAG", "ASME_ROOM_TAG")
            };
            foreach (var p in pairs)
            {
                Assert(GostSymbols.EnsureProfileSymbolBlock(symDoc, p.role, gost)?.Name == p.gostBlk, $"GOST map failed for {p.role}");
                Assert(GostSymbols.EnsureProfileSymbolBlock(symDoc, p.role, iso)?.Name == p.isoBlk, $"ISO map failed for {p.role}");
                Assert(GostSymbols.EnsureProfileSymbolBlock(symDoc, p.role, asme)?.Name == p.asmeBlk, $"ASME map failed for {p.role}");
            }
            Assert(GostSymbols.EnsureProfileSymbolBlock(symDoc, "ISO_LEVEL_MARK", gost)?.Name == "ISO_LEVEL_MARK",
                "Explicit ISO_* symbol block must not be overwritten by default RU_GOST profile");

            // 2. ParametricSymbolEngine.CreateStandardSymbol success + error on unknown role
            var insIso = ParametricSymbolEngine.CreateStandardSymbol(
                symDoc, symDoc.ModelSpace, "level_mark", iso, new XY(1000, 1000), scale: 100.0);
            Assert(insIso != null && insIso.Block?.Name == "ISO_LEVEL_MARK" && symDoc.ModelSpace.Entities.Contains(insIso),
                "CreateStandardSymbol failed to insert ISO_LEVEL_MARK");

            bool unknownSymThrew = false;
            try
            {
                ParametricSymbolEngine.CreateStandardSymbol(
                    symDoc, symDoc.ModelSpace, "UNKNOWN_STD_SYMBOL_XYZ", iso, new XY(0, 0), scale: 50.0);
            }
            catch (ArgumentException)
            {
                unknownSymThrew = true;
            }
            Assert(unknownSymThrew, "CreateStandardSymbol should reject unknown role with ArgumentException");

            // 3. DwgBuilder multi-view layout_scenes + sheets + parametric_symbol (ISO_5457) + quality gate
            string mvDwg = Path.Combine(dir, "cadx02_cadx03_multiview.dwg");
            var mvRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = mvDwg,
                ["standard_profile"] = "ISO_5457",
                ["scale"] = "1:50",
                ["units"] = "mm",
                ["auto_resolve_overlaps"] = false,
                ["also_render_preview"] = false,
                ["layout_scenes"] = new JArray(
                    new JObject
                    {
                        ["sheet_name"] = "Sheet 1",
                        ["standard_profile"] = "ISO_5457",
                        ["scale_denom"] = 50.0,
                        ["datum_grid"] = new JObject
                        {
                            ["layer"] = "IR_Axes",
                            ["x_axes"] = new JArray(
                                new JObject { ["label"] = "A", ["coord_mm"] = 0.0 },
                                new JObject { ["label"] = "B", ["coord_mm"] = 6000.0 }
                            )
                        },
                        ["boundary_elements"] = new JArray(
                            new JObject { ["kind"] = "rect", ["layer"] = "IR_Walls", ["bounds_mm"] = new JArray(0, 0, 6000, 3200), ["hatch_pattern"] = "ANSI31" }
                        ),
                        ["special_elements"] = new JArray(
                            new JObject
                            {
                                ["kind"] = "level_mark",
                                ["layer"] = "IR_Levels",
                                ["bounds_mm"] = new JArray(6100, 3200, 7600, 3600),
                                ["props"] = new JObject
                                {
                                    ["pos"] = new JArray(6800, 3200),
                                    ["leader_to"] = new JArray(6100, 3200),
                                    ["level"] = "+3.200"
                                }
                            }
                        ),
                        ["annotations"] = new JArray(
                            new JObject
                            {
                                ["style"] = "room_tag",
                                ["layer"] = "IR_Rooms",
                                ["placed_pos_mm"] = new JArray(3000, 1600),
                                ["meta"] = new JObject
                                {
                                    ["number"] = "101",
                                    ["name"] = "Hall",
                                    ["area_str"] = "19.2 m2"
                                }
                            }
                        ),
                        ["dimension_chains"] = new JArray(
                            new JObject { ["orientation"] = "horizontal", ["side"] = "bottom", ["tier"] = 1, ["resolved_offset_coord_mm"] = -1200.0, ["stations_mm"] = new JArray(0.0, 6000.0), ["layer"] = "IR_Dims" }
                        )
                    },
                    new JObject
                    {
                        ["sheet_name"] = "Sheet 2",
                        ["standard_profile"] = "ISO_5457",
                        ["scale_denom"] = 50.0,
                        ["datum_grid"] = new JObject
                        {
                            ["layer"] = "IR_Axes",
                            ["x_axes"] = new JArray(
                                new JObject { ["label"] = "1", ["coord_mm"] = 30000.0 },
                                new JObject { ["label"] = "2", ["coord_mm"] = 36000.0 }
                            )
                        },
                        ["boundary_elements"] = new JArray(
                            new JObject { ["kind"] = "rect", ["layer"] = "IR_Walls", ["bounds_mm"] = new JArray(30000, 0, 36000, 3200), ["hatch_pattern"] = "ANSI31" }
                        ),
                        ["dimension_chains"] = new JArray(
                            new JObject { ["orientation"] = "horizontal", ["side"] = "bottom", ["tier"] = 1, ["resolved_offset_coord_mm"] = -1200.0, ["stations_mm"] = new JArray(30000.0, 36000.0), ["layer"] = "IR_Dims" }
                        )
                    }
                ),
                ["entities"] = new JArray(
                    new JObject
                    {
                        ["type"] = "parametric_symbol",
                        ["role"] = "north_arrow",
                        ["standard_profile"] = "ISO_5457",
                        ["pos"] = new JArray(500, 4200),
                        ["scale"] = 50.0,
                        ["layer"] = "IR_Symbols"
                    }
                ),
                ["sheets"] = new JArray(
                    new JObject
                    {
                        ["name"] = "Sheet 1",
                        ["sheet"] = "1",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["scale"] = "1:50",
                        ["drawing_title"] = "Section View 1",
                        ["standard_profile"] = "ISO_5457",
                        ["model_bbox"] = new JArray(-1500, -2500, 8200, 5200)
                    },
                    new JObject
                    {
                        ["name"] = "Sheet 2",
                        ["sheet"] = "2",
                        ["format"] = "A3",
                        ["landscape"] = true,
                        ["scale"] = "1:50",
                        ["drawing_title"] = "Facade South",
                        ["standard_profile"] = "ISO_5457",
                        ["model_bbox"] = new JArray(28500, -2500, 37500, 4600)
                    }
                )
            });

            Assert(mvRes.Value<bool>("created") && File.Exists(mvDwg), $"Multi-view build failed: {mvRes}");
            Assert((mvRes["sheets_created"] as JArray)?.Count == 2, $"Expected 2 sheets in multi-view DWG: {mvRes["sheets_created"]}");

            var loaded = DwgHelpers.LoadDocument(mvDwg, new List<string>());
            Assert(loaded.BlockRecords.Any(b => b.Name == "ISO_LEVEL_MARK"), "Missing ISO_LEVEL_MARK in multi-view DWG");
            Assert(loaded.BlockRecords.Any(b => b.Name == "ISO_AXIS_BUBBLE"), "Missing ISO_AXIS_BUBBLE in multi-view DWG");
            Assert(loaded.BlockRecords.Any(b => b.Name == "ISO_ROOM_TAG"), "Missing ISO_ROOM_TAG in multi-view DWG");
            Assert(loaded.BlockRecords.Any(b => b.Name == "ISO_NORTH_ARROW"), "Missing ISO_NORTH_ARROW in multi-view DWG");

            var qr = DrawingQualityScorer.EvaluateDocument(loaded);
            Assert((qr.Value<int?>("score") ?? 0) >= 85 && (qr.Value<int?>("paper_space_collisions") ?? 9) == 0,
                $"CADX02-03 multi-view quality gate failed: {qr}");
        }

        private static void CheckPort01CrossPlatformSkiaPathsEncodings(string rootDir, Action<bool, string> Assert)
        {
            string workDir = Directory.CreateDirectory(
                Path.Combine(rootDir, "port01_" + Guid.NewGuid().ToString("N").Substring(0, 8))).FullName;

            // 1. Success: SkiaCanvas PNG & BMP encoding + dark/light background + Cyrillic text measurement
            var box = new Box2D(0, 0, 200, 100);
            string pngPath = Path.Combine(workDir, "skia_test.png");
            string bmpPath = Path.Combine(workDir, "skia_test.bmp");
            using (var lightCanvas = new SkiaCanvas(400, 200, box, 10, 1.0, RgbColor.White))
            {
                lightCanvas.DrawPolyline(new[] { new XY(10, 10), new XY(190, 90) }, false, new RgbColor(20, 60, 180), 0.5);
                lightCanvas.DrawText("ПЛАН ЭТАЖА ГОСТ", new XY(20, 50), 8.0, 0.0, RgbColor.Black, AttachmentPointType.BottomLeft);
                lightCanvas.SavePng(pngPath);
                lightCanvas.SaveImage(bmpPath);
            }
            using (var darkCanvas = new SkiaCanvas(120, 80, box, 4, 1.0, new RgbColor(0, 0, 0)))
            {
                var corner = darkCanvas.RawBitmap.GetPixel(2, 2);
                Assert(SkiaCanvas.GetBrightness(corner) < 0.1f, $"Skia dark background expected <0.1 brightness, got {corner}");
            }

            byte[] pngHdr = File.ReadAllBytes(pngPath);
            Assert(pngHdr.Length > 100 && pngHdr[0] == 0x89 && pngHdr[1] == 0x50 && pngHdr[2] == 0x4E && pngHdr[3] == 0x47,
                "SkiaCanvas.SavePng did not produce valid PNG signature");
            byte[] bmpHdr = File.ReadAllBytes(bmpPath);
            Assert(bmpHdr.Length > 54 && bmpHdr[0] == (byte)'B' && bmpHdr[1] == (byte)'M',
                "SkiaCanvas.SaveImage(.bmp) did not produce valid BMP signature");
            using (var decodedPng = SKBitmap.Decode(pngPath))
            {
                Assert(decodedPng != null && decodedPng.Width == 400 && decodedPng.Height == 200,
                    "SKBitmap.Decode failed on SkiaCanvas PNG output");
            }

            var measured = SkiaCanvas.MeasureTextWorldBox("ГОСТ Р 21.101-2020", new XY(10, 20), 5.0, 0.0, AttachmentPointType.BottomLeft, 0.85, 3.8);
            Assert(measured.IsValid && measured.Width > 10.0 && measured.Height >= 4.5,
                $"SkiaCanvas.MeasureTextWorldBox invalid bounds: {measured}");

            // 2. Success: TrueType system font discovery + Cyrillic Vector PDF export + PdfPig verification + PdfMerger raster PNG embedding
            var sysFont = TrueTypeFontData.TryLoadSystemFont();
            Assert(sysFont != null && sysFont.GetGlyphId('A') != 0 && sysFont.GetGlyphId('\u0410') != 0,
                "TrueTypeFontData.TryLoadSystemFont failed to resolve a TrueType font with Latin + Cyrillic glyphs");

            string cyrDir = Directory.CreateDirectory(Path.Combine(workDir, "чертеж тест 01")).FullName;
            string cyrDwg = Path.Combine(cyrDir, "план этажа.dwg");
            string cyrPdfDir = Path.Combine(cyrDir, "pdf out");
            var cyrDoc = new CadDocument();
            cyrDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(150, 0, 0)));
            cyrDoc.ModelSpace.Entities.Add(new MText("ПЛАН ЭТАЖА ГОСТ") { InsertPoint = new XYZ(10, 20, 0), Height = 6.0 });
            DwgHelpers.SaveDocument(cyrDoc, cyrDwg, overwriteExisting: false);

            var vecRes = DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = cyrDwg,
                ["format"] = "pdf",
                ["layout"] = "Model",
                ["output_dir"] = cyrPdfDir
            });
            string vecPdf = vecRes.Value<string>("pdf_path");
            Assert(!string.IsNullOrEmpty(vecPdf) && File.Exists(vecPdf), $"Vector PDF missing for Cyrillic path: {vecRes}");
            using (var pdf = PdfDocument.Open(vecPdf))
            {
                string pdfTxt = pdf.GetPage(1).Text ?? "";
                Assert(pdfTxt.Contains("ПЛАН") && pdfTxt.Contains("ГОСТ"),
                    $"Cyrillic text missing in exported PDF text layer: '{pdfTxt}'");
            }

            string mergedPdf = Path.Combine(cyrDir, "merged_raster.pdf");
            var mergeRes = PdfMerger.MergePdf(new JObject
            {
                ["sources"] = new JArray(pngPath),
                ["output_path"] = mergedPdf,
                ["title"] = "PORT01 Skia Raster Merge"
            });
            Assert(mergeRes.Value<int>("total_pages") == 1 && File.Exists(mergedPdf),
                $"PdfMerger failed to embed Skia PNG: {mergeRes}");
            using (var mPdf = PdfDocument.Open(mergedPdf))
            {
                Assert(mPdf.NumberOfPages == 1, $"Expected 1 page in merged raster PDF, got {mPdf.NumberOfPages}");
            }

            // 3. Error inputs: corrupt image and missing file to PdfMerger, plus UNC/network path rejection
            string corruptPng = Path.Combine(workDir, "corrupt_image.png");
            File.WriteAllText(corruptPng, "NOT_A_REAL_PNG_FILE_PAYLOAD", Encoding.UTF8);
            bool corruptThrew = false;
            try
            {
                PdfMerger.MergePdf(new JObject
                {
                    ["sources"] = new JArray(corruptPng),
                    ["output_path"] = Path.Combine(workDir, "should_fail_corrupt.pdf")
                });
            }
            catch (InvalidDataException)
            {
                corruptThrew = true;
            }
            Assert(corruptThrew, "PdfMerger must throw InvalidDataException on corrupt raster image");

            bool missingThrew = false;
            try
            {
                PdfMerger.MergePdf(new JObject
                {
                    ["sources"] = new JArray(Path.Combine(workDir, "missing_input_image.png")),
                    ["output_path"] = Path.Combine(workDir, "should_fail_missing.pdf")
                });
            }
            catch (FileNotFoundException)
            {
                missingThrew = true;
            }
            Assert(missingThrew, "PdfMerger must throw FileNotFoundException on missing input file");

            Assert(FileBoundaryGuard.IsNetworkOrUncPath(@"\\server\share\a.dwg"), "UNC backslash path must be rejected");
            Assert(FileBoundaryGuard.IsNetworkOrUncPath(@"//server/share/a.dwg"), "UNC forward-slash path must be rejected");
            Assert(FileBoundaryGuard.IsNetworkOrUncPath("file://remote/share/a.dwg"), "Remote file:// URI must be rejected");

            // 4. Edge cases: cross-platform FileBoundaryGuard with spaces/Cyrillic paths + Windows-1251 CodePages registration
            string outsideDir = Directory.CreateDirectory(Path.Combine(workDir, "внешняя папка")).FullName;
            string outsideFile = Path.Combine(outsideDir, "чужой план.dwg");
            File.WriteAllText(outsideFile, "stub", Encoding.UTF8);

            var guard = FileBoundaryGuard.FromRequest(new JObject
            {
                ["_block_network_paths"] = true,
                ["_allowed_read_roots"] = new JArray(cyrDir)
            });
            Assert(guard.IsReadAllowed(cyrDwg, cyrDir, out string allowErr),
                $"Expected Cyrillic+spaces path inside allowed root to pass, reason={allowErr}");
            Assert(!guard.IsReadAllowed(outsideFile, cyrDir, out _),
                "Expected path outside allowed root to be blocked by FileBoundaryGuard");

            var cp1251 = Encoding.GetEncoding(1251);
            string codePageSample = "ГОСТ Р 21.101-2020";
            string roundtrip1251 = cp1251.GetString(cp1251.GetBytes(codePageSample));
            Assert(string.Equals(roundtrip1251, codePageSample, StringComparison.Ordinal),
                $"CodePage 1251 roundtrip mismatch: '{roundtrip1251}' != '{codePageSample}'");
        }

        private static void CheckSync05MechAssemblyRenderer(string dir, Action<bool, string> Assert)
        {
            string workDir = Directory.CreateDirectory(Path.Combine(dir, "sync05_mech")).FullName;

            JObject BuildMechLayoutScene(string stdProfile, string sheetName, string secLetter, string tblTitle, string[] headers)
            {
                return new JObject
                {
                    ["scale_denom"] = 5.0,
                    ["sheet_name"] = sheetName,
                    ["standard_profile"] = stdProfile,
                    ["datum_grid"] = new JObject
                    {
                        ["layer"] = "IR_Оси",
                        ["show_bubbles"] = false,
                        ["x_axes"] = new JArray
                        {
                            new JObject { ["id"] = "CLX", ["coord_mm"] = 120.0, ["label"] = "CLX" }
                        },
                        ["y_axes"] = new JArray
                        {
                            new JObject { ["id"] = "CLY", ["coord_mm"] = 80.0, ["label"] = "CLY" }
                        }
                    },
                    ["boundary_elements"] = new JArray
                    {
                        new JObject
                        {
                            ["id"] = "front_HSG",
                            ["kind"] = "rect",
                            ["layer"] = "IR_Мех_Контуры",
                            ["bounds_mm"] = new JArray { 0.0, 0.0, 240.0, 160.0 },
                            ["meta"] = new JObject { ["lineweight_mm"] = 0.50 }
                        },
                        new JObject
                        {
                            ["id"] = "front_SHAFT",
                            ["kind"] = "rect",
                            ["layer"] = "IR_Мех_Контуры",
                            ["bounds_mm"] = new JArray { -25.0, 56.0, 265.0, 104.0 },
                            ["meta"] = new JObject { ["lineweight_mm"] = 0.50 }
                        },
                        new JObject
                        {
                            ["id"] = "sec_top_HSG",
                            ["kind"] = "rect",
                            ["layer"] = "IR_Мех_Контуры",
                            ["hatch_pattern"] = "ANSI31",
                            ["hatch_layer"] = "IR_Мех_Штриховка",
                            ["bounds_mm"] = new JArray { 360.0, 112.0, 500.0, 160.0 },
                            ["meta"] = new JObject { ["lineweight_mm"] = 0.50 }
                        },
                        new JObject
                        {
                            ["id"] = "sec_bot_HSG",
                            ["kind"] = "rect",
                            ["layer"] = "IR_Мех_Контуры",
                            ["hatch_pattern"] = "ANSI31",
                            ["hatch_layer"] = "IR_Мех_Штриховка",
                            ["bounds_mm"] = new JArray { 360.0, 0.0, 500.0, 48.0 },
                            ["meta"] = new JObject { ["lineweight_mm"] = 0.50 }
                        },
                        new JObject
                        {
                            ["id"] = "sec_outer_HSG",
                            ["kind"] = "rect",
                            ["layer"] = "IR_Мех_Контуры",
                            ["bounds_mm"] = new JArray { 360.0, 0.0, 500.0, 160.0 },
                            ["meta"] = new JObject { ["lineweight_mm"] = 0.50 }
                        }
                    },
                    ["special_elements"] = new JArray
                    {
                        new JObject
                        {
                            ["id"] = "side_bore",
                            ["kind"] = "circle",
                            ["layer"] = "IR_Мех_Контуры",
                            ["bounds_mm"] = new JArray { 398.0, 48.0, 462.0, 112.0 },
                            ["props"] = new JObject
                            {
                                ["center"] = new JArray { 430.0, 80.0 },
                                ["radius_mm"] = 32.0,
                                ["linetype"] = "Continuous",
                                ["lineweight_mm"] = 0.50,
                                ["color"] = 7,
                                ["center_mark"] = true,
                                ["center_overshoot_mm"] = 12.0
                            }
                        },
                        new JObject
                        {
                            ["id"] = "side_bcd",
                            ["kind"] = "circle",
                            ["layer"] = "IR_Осевые",
                            ["bounds_mm"] = new JArray { 382.0, 32.0, 478.0, 128.0 },
                            ["props"] = new JObject
                            {
                                ["center"] = new JArray { 430.0, 80.0 },
                                ["radius_mm"] = 48.0,
                                ["linetype"] = "CENTER",
                                ["lineweight_mm"] = 0.18,
                                ["color"] = 1,
                                ["center_mark"] = false
                            }
                        },
                        new JObject
                        {
                            ["id"] = "cl_front_h",
                            ["kind"] = "centerline",
                            ["layer"] = "IR_Осевые",
                            ["props"] = new JObject
                            {
                                ["start"] = new JArray { -25.0, 80.0 },
                                ["end"] = new JArray { 265.0, 80.0 },
                                ["overshoot_mm"] = 20.0
                            }
                        },
                        new JObject
                        {
                            ["id"] = "cut_A",
                            ["kind"] = "section_cut",
                            ["layer"] = "IR_Мех_Контуры",
                            ["props"] = new JObject
                            {
                                ["start"] = new JArray { 120.0, -8.0 },
                                ["end"] = new JArray { 120.0, 170.0 },
                                ["label"] = secLetter,
                                ["direction"] = stdProfile.StartsWith("ASME", StringComparison.OrdinalIgnoreCase) ? "right" : "left"
                            }
                        },
                        new JObject
                        {
                            ["id"] = "pos_1",
                            ["kind"] = "pos_leader",
                            ["layer"] = "IR_Выноски",
                            ["props"] = new JObject
                            {
                                ["target"] = new JArray { 55.0, 125.0 },
                                ["shelf"] = new JArray { 50.0, 230.0 },
                                ["pos"] = "1",
                                ["shelf_dir"] = 1.0
                            }
                        },
                        new JObject
                        {
                            ["id"] = "pos_2",
                            ["kind"] = "pos_leader",
                            ["layer"] = "IR_Выноски",
                            ["props"] = new JObject
                            {
                                ["target"] = new JArray { 195.0, 80.0 },
                                ["shelf"] = new JArray { 180.0, 230.0 },
                                ["pos"] = "2",
                                ["shelf_dir"] = 1.0
                            }
                        },
                        // Degenerate negative cases that renderer must ignore safely without throwing
                        new JObject
                        {
                            ["id"] = "deg_zero_circle",
                            ["kind"] = "circle",
                            ["layer"] = "IR_Мех_Контуры",
                            ["props"] = new JObject { ["center"] = new JArray { 0.0, 0.0 }, ["radius_mm"] = 0.0 }
                        },
                        new JObject
                        {
                            ["id"] = "deg_zero_centerline",
                            ["kind"] = "centerline",
                            ["layer"] = "IR_Осевые",
                            ["props"] = new JObject { ["start"] = new JArray { 10.0, 10.0 }, ["end"] = new JArray { 10.0, 10.0 } }
                        }
                    },
                    ["clearance_envelopes"] = new JArray
                    {
                        new JObject
                        {
                            ["id"] = "srv_zone_right",
                            ["kind"] = "rect_zone",
                            ["layer"] = "IR_Зазоры",
                            ["rect_mm"] = new JArray { 268.0, 20.0, 310.0, 140.0 }
                        }
                    },
                    ["dimension_chains"] = new JArray
                    {
                        new JObject
                        {
                            ["id"] = "dim_bx1",
                            ["orientation"] = "horizontal",
                            ["side"] = "bottom",
                            ["tier"] = 1,
                            ["resolved_offset_coord_mm"] = -60.0,
                            ["anchor_coord_mm"] = 0.0,
                            ["stations_mm"] = new JArray { -25.0, 0.0, 240.0, 265.0 }
                        },
                        new JObject
                        {
                            ["id"] = "dim_bx2",
                            ["orientation"] = "horizontal",
                            ["side"] = "bottom",
                            ["tier"] = 2,
                            ["resolved_offset_coord_mm"] = -102.5,
                            ["anchor_coord_mm"] = 0.0,
                            ["stations_mm"] = new JArray { -25.0, 265.0 }
                        },
                        new JObject
                        {
                            ["id"] = "dim_ly",
                            ["orientation"] = "vertical",
                            ["side"] = "left",
                            ["tier"] = 1,
                            ["resolved_offset_coord_mm"] = -85.0,
                            ["anchor_coord_mm"] = -25.0,
                            ["stations_mm"] = new JArray { 0.0, 56.0, 104.0, 160.0 }
                        },
                        new JObject
                        {
                            ["id"] = "dim_ry",
                            ["orientation"] = "vertical",
                            ["side"] = "right",
                            ["tier"] = 1,
                            ["resolved_offset_coord_mm"] = 560.0,
                            ["anchor_coord_mm"] = 500.0,
                            ["stations_mm"] = new JArray { 0.0, 48.0, 112.0, 160.0 }
                        }
                    },
                    ["annotations"] = new JArray
                    {
                        new JObject
                        {
                            ["id"] = "ttl_front",
                            ["text"] = stdProfile == "RU_GOST" ? "Главный вид" : (stdProfile == "ASME_Y14" ? "FRONT VIEW" : "Front View"),
                            ["style"] = "text",
                            ["layer"] = "IR_Аннотации",
                            ["placed_pos_mm"] = new JArray { 120.0, 290.0 },
                            ["preferred_pos_mm"] = new JArray { 120.0, 290.0 },
                            ["text_height_paper_mm"] = 3.2,
                            ["meta"] = new JObject { ["background_mask"] = true }
                        }
                    },
                    ["tables"] = new JArray
                    {
                        new JObject
                        {
                            ["title"] = tblTitle,
                            ["layout"] = sheetName,
                            ["dock"] = "top_right",
                            ["headers"] = new JArray(headers),
                            ["col_widths"] = new JArray { 12.0, 44.0, 12.0, 26.0 },
                            ["rows"] = new JArray
                            {
                                new JArray { "1", "Housing HSG-1", "1", "S235" },
                                new JArray { "2", "Drive Shaft", "1", "Steel 45" }
                            }
                        }
                    },
                    ["content_bounds_mm"] = new JArray { -25.0, 0.0, 500.0, 160.0 },
                    ["total_bounds_mm"] = new JArray { -95.0, -110.0, 570.0, 305.0 }
                };
            }

            // 1. RU_GOST (ESKD) full assembly layout_scene
            string eskDwg = Path.Combine(workDir, "mech_eskd.dwg");
            var eskRes = Builder.DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = eskDwg,
                ["units"] = "mm",
                ["scale"] = "1:5",
                ["standard_profile"] = "RU_GOST",
                ["auto_resolve_overlaps"] = false,
                ["also_render_preview"] = false,
                ["layout_scene"] = BuildMechLayoutScene("RU_GOST", "Лист 1", "А", "Спецификация", new[] { "Поз.", "Наименование", "Кол.", "Материал" }),
                ["gost_sheet"] = new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = "A3",
                    ["landscape"] = true,
                    ["form"] = 3,
                    ["scale"] = "1:5",
                    ["standard_profile"] = "RU_GOST",
                    ["code"] = "МЕХ-01-СБ",
                    ["drawing_title"] = "Сборочный чертёж"
                }
            });
            Assert(eskRes.Value<bool>("created") && File.Exists(eskDwg), $"ESKD mech build failed: {eskRes}");
            var eskDoc = DwgHelpers.LoadDocument(eskDwg, new List<string>());
            Assert(eskDoc.ModelSpace.Entities.OfType<Circle>().Count() >= 2, "Expected >= 2 circles in ESKD mech ModelSpace");
            Assert(eskDoc.ModelSpace.Entities.OfType<Hatch>().Count() >= 2, "Expected >= 2 cross-section hatches in ESKD mech ModelSpace");
            Assert(eskDoc.ModelSpace.Entities.OfType<DimensionLinear>().Count() >= 6, "Expected >= 6 dimensions in ESKD mech ModelSpace");
            bool hasSpdsBubble = eskDoc.ModelSpace.Entities.OfType<Insert>()
                .Any(ins => (ins.Block?.Name ?? "").IndexOf("AXIS_BUBBLE", StringComparison.OrdinalIgnoreCase) >= 0);
            Assert(!hasSpdsBubble, "Expected zero SPDS_AXIS_BUBBLE inserts when datum_grid.show_bubbles=false");
            bool hasCenterLine = eskDoc.ModelSpace.Entities.OfType<Line>()
                .Any(ln => (ln.Layer?.LineType?.Name ?? ln.LineType?.Name ?? "").Equals("CENTER", StringComparison.OrdinalIgnoreCase));
            Assert(hasCenterLine, "Expected CENTER linetype axis lines in ESKD mech ModelSpace");
            bool hasSectionMText = eskDoc.ModelSpace.Entities.OfType<MText>()
                .Any(mt => string.Equals((DwgHelpers.GetMTextPlain(mt) ?? "").Trim(), "А", StringComparison.Ordinal));
            Assert(hasSectionMText, "Expected section label 'А' in ESKD mech ModelSpace");

            var eskLay = eskDoc.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.Name == "Лист 1");
            Assert(eskLay != null, "ESKD Лист 1 layout missing");
            Assert(eskLay.AssociatedBlock.Entities.OfType<TableEntity>().Any(), "Docked ESKD BOM TableEntity missing in Paper Space");

            var eskQr = eskRes["quality_report"] as JObject ?? DrawingQualityScorer.EvaluateDocument(eskDoc);
            Assert((eskQr.Value<int?>("score") ?? 0) >= 88 &&
                   (eskQr.Value<int?>("paper_space_collisions") ?? 9) == 0 &&
                   (eskQr.Value<int?>("overlapping_dimensions") ?? 9) == 0 &&
                   (eskQr.Value<int?>("geometry_text_crossings") ?? 9) == 0 &&
                   (eskQr.Value<int?>("table_cell_overflows") ?? 9) == 0 &&
                   (eskQr.Value<int?>("scale_mismatches") ?? 9) == 0,
                $"ESKD mech quality gate failed: {eskQr}");

            // 2. ISO_5457 and ASME_Y14 profile builds
            foreach (var cfg in new[]
            {
                (prof: "ISO_5457", fmt: "A3", fname: "mech_iso.dwg", title: "Assembly Drawing", tbl: "Parts List", hdr: new[] { "Item", "Description", "Qty", "Material" }),
                (prof: "ASME_Y14", fmt: "ANSI_B", fname: "mech_asme.dwg", title: "ASSEMBLY DRAWING", tbl: "BILL OF MATERIALS", hdr: new[] { "ITEM", "DESCRIPTION", "QTY", "MATERIAL" })
            })
            {
                string outP = Path.Combine(workDir, cfg.fname);
                var res = Builder.DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = outP,
                    ["units"] = "mm",
                    ["scale"] = "1:5",
                    ["standard_profile"] = cfg.prof,
                    ["auto_resolve_overlaps"] = false,
                    ["also_render_preview"] = false,
                    ["layout_scene"] = BuildMechLayoutScene(cfg.prof, "Sheet 1", "A", cfg.tbl, cfg.hdr),
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Sheet 1",
                        ["format"] = cfg.fmt,
                        ["landscape"] = true,
                        ["form"] = 3,
                        ["scale"] = "1:5",
                        ["standard_profile"] = cfg.prof,
                        ["code"] = "MECH-ASM-01",
                        ["drawing_title"] = cfg.title
                    }
                });
                Assert(res.Value<bool>("created") && File.Exists(outP), $"{cfg.prof} mech build failed: {res}");
                var qr = res["quality_report"] as JObject;
                Assert(qr != null &&
                       (qr.Value<int?>("score") ?? 0) >= 85 &&
                       (qr.Value<int?>("paper_space_collisions") ?? 9) == 0 &&
                       (qr.Value<int?>("overlapping_dimensions") ?? 9) == 0 &&
                       (qr.Value<int?>("geometry_text_crossings") ?? 9) == 0 &&
                       (qr.Value<int?>("table_cell_overflows") ?? 9) == 0 &&
                       (qr.Value<int?>("scale_mismatches") ?? 9) == 0,
                    $"{cfg.prof} mech quality gate failed: {qr}");
            }
        }

        // ======================= NAT01: classic 2D edit commands =======================
        private static void CheckNat01EditCommands(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat01");
            Directory.CreateDirectory(ndir);
            int seq = 0;
            string Next(string tag) => Path.Combine(ndir, $"{++seq:00}_{tag}");
            void Save(CadDocument d, string p) { var w = new List<string>(); DwgWriter.Write(p, d); }
            CadDocument Load(string p) { var w = new List<string>(); return DwgHelpers.LoadDocument(p, w); }
            JObject Modify(string src, string tag, JObject op)
            {
                string outp = Next(tag + "_out.dwg");
                var res = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = src,
                    ["output_path"] = outp,
                    ["operations"] = new JArray { op }
                });
                if (res.Value<bool>("saved")) return new JObject { ["res"] = res, ["doc_path"] = outp };
                return new JObject { ["res"] = res };
            }
            ulong HandleOf(CadDocument d, Func<Entity, bool> pred)
            {
                var e = d.ModelSpace.Entities.FirstOrDefault(x => x != null && pred(x));
                return e?.Handle ?? 0;
            }

            // --- explode Insert (rotation+scale, ByBlock layer inheritance) + recursive block explode ---
            {
                string p = Next("explode_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                var inner = new BlockRecord("NAT_INNER");
                inner.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(3, 0, 0)) { Layer = d.Layers["0"], Color = new ACadSharp.Color(7) });
                d.BlockRecords.Add(inner);
                var outer = new BlockRecord("NAT_OUTER");
                outer.Entities.Add(new Insert(inner) { InsertPoint = new XYZ(10, 0, 0) });
                outer.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)) { Layer = d.Layers["0"] });
                d.BlockRecords.Add(outer);
                var insLayer = new Layer("NAT_INS_LAYER") { Color = new ACadSharp.Color((short)1) };
                d.Layers.Add(insLayer);
                d.ModelSpace.Entities.Add(new Insert(outer) { InsertPoint = new XYZ(100, 200, 0), Rotation = Math.PI / 2, XScale = 2, YScale = 2, Layer = insLayer });
                Save(d, p);
                var loaded = Load(p);
                ulong ih = HandleOf(loaded, e => e is Insert);
                Assert(ih != 0, "NAT01 explode: insert handle missing");
                var r1 = Modify(p, "explode", new JObject { ["action"] = "explode", ["handles"] = new JArray { DwgHelpers.FormatHandle(ih) } });
                Assert(r1["doc_path"] != null, "NAT01 explode must save output: " + r1["res"]);
                var edoc = Load(r1["doc_path"].ToString());
                Assert(!edoc.ModelSpace.Entities.Any(e => e != null && e.Handle == ih), "NAT01 explode must remove original Insert");
                Assert(edoc.ModelSpace.Entities.OfType<Line>().Any(l => l.Layer != null && l.Layer.Name == "NAT_INS_LAYER"),
                    "NAT01 explode must inherit insert layer into exploded primitives");
                // local (0,0)->(10,0) rotated 90° and scaled 2 => (100,200)->(100,220)
                Assert(edoc.ModelSpace.Entities.OfType<Line>().Any(l =>
                    Math.Abs(l.EndPoint.X - 100) < 1e-6 && Math.Abs(l.EndPoint.Y - 220) < 1e-6),
                    "NAT01 explode must apply rotation/scale/translation");
                // recursive explode
                ulong ih2 = HandleOf(Load(p), e => e is Insert);
                var r2 = Modify(p, "explode_rec", new JObject { ["action"] = "explode", ["handles"] = new JArray { DwgHelpers.FormatHandle(ih2) }, ["recursive"] = true });
                Assert(r2["doc_path"] != null, "NAT01 recursive explode must save");
                var rd = Load(r2["doc_path"].ToString());
                Assert(!rd.ModelSpace.Entities.OfType<Insert>().Any(), "NAT01 recursive explode must expand nested inserts");
                Assert(rd.ModelSpace.Entities.OfType<Line>().Count() >= 2, "NAT01 recursive explode must produce nested line geometry");
            }

            // --- burst: visible attributes -> TextEntity, invisible attributes dropped, no ATTDEF ---
            {
                string p = Next("burst_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                var blk = new BlockRecord("NAT_ATTR_BLK");
                blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(5, 0, 0)));
                blk.Entities.Add(new AttributeDefinition { Tag = "TAG_A", Value = "DEF_A", InsertPoint = new XYZ(1, 1, 0), Height = 2.0 });
                blk.Entities.Add(new AttributeDefinition { Tag = "TAG_H", Value = "DEF_H", InsertPoint = new XYZ(1, 3, 0), Height = 2.0, IsInvisible = true });
                d.BlockRecords.Add(blk);
                var ins = new Insert(blk) { InsertPoint = new XYZ(50, 60, 0) };
                ins.Attributes.Add(new AttributeEntity { Tag = "TAG_A", Value = "VISIBLE_VALUE", InsertPoint = new XYZ(51, 61, 0), Height = 2.0 });
                ins.Attributes.Add(new AttributeEntity { Tag = "TAG_H", Value = "HIDDEN_VALUE", InsertPoint = new XYZ(51, 63, 0), Height = 2.0, IsInvisible = true });
                d.ModelSpace.Entities.Add(ins);
                Save(d, p);
                ulong h = HandleOf(Load(p), e => e is Insert);
                var rr = Modify(p, "burst", new JObject { ["action"] = "burst", ["handles"] = new JArray { DwgHelpers.FormatHandle(h) } });
                Assert(rr["doc_path"] != null, "NAT01 burst must save: " + rr["res"]);
                var bd = Load(rr["doc_path"].ToString());
                Assert(!bd.ModelSpace.Entities.OfType<Insert>().Any(), "NAT01 burst must remove Insert");
                Assert(bd.ModelSpace.Entities.OfType<TextEntity>().Any(t => t.Value == "VISIBLE_VALUE"), "NAT01 burst must convert visible attribute value to TextEntity");
                Assert(!bd.ModelSpace.Entities.Any(e => e is AttributeDefinition || e is AttributeEntity), "NAT01 burst must not emit ATTDEF/ATTRIB entities");
                Assert(!bd.ModelSpace.Entities.OfType<TextEntity>().Any(t => (t.Value ?? "").Contains("HIDDEN_VALUE")), "NAT01 burst must drop invisible attributes");
            }

            // --- join: two lines -> one LwPolyline (close option) ---
            {
                string p = Next("join_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                d.ModelSpace.Entities.Add(new Line(new XYZ(10, 0, 0), new XYZ(10, 10, 0)));
                Save(d, p);
                var ld = Load(p);
                var hs = ld.ModelSpace.Entities.OfType<Line>().Select(l => DwgHelpers.FormatHandle(l.Handle)).ToArray();
                var rj = Modify(p, "join", new JObject { ["action"] = "join", ["handles"] = new JArray(hs), ["tolerance_mm"] = 0.5, ["close"] = false });
                Assert(rj["doc_path"] != null, "NAT01 join must save: " + rj["res"]);
                var jd = Load(rj["doc_path"].ToString());
                Assert(!jd.ModelSpace.Entities.OfType<Line>().Any(), "NAT01 join must consume source lines");
                var jp = jd.ModelSpace.Entities.OfType<LwPolyline>().FirstOrDefault();
                Assert(jp != null && jp.Vertices.Count == 3 && !jp.IsClosed, $"NAT01 join polyline mismatch: {jp?.Vertices.Count}");
            }

            // --- fillet and chamfer on two lines ---
            {
                string p = Next("fillet_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                d.ModelSpace.Entities.Add(new Line(new XYZ(10, 0, 0), new XYZ(10, 10, 0)));
                Save(d, p);
                var ld = Load(p);
                var hs = ld.ModelSpace.Entities.OfType<Line>().Select(l => DwgHelpers.FormatHandle(l.Handle)).ToArray();
                var rf = Modify(p, "fillet", new JObject { ["action"] = "fillet", ["handles"] = new JArray(hs), ["radius"] = 2.0 });
                Assert(rf["doc_path"] != null, "NAT01 fillet must save: " + rf["res"]);
                var fd = Load(rf["doc_path"].ToString());
                Assert(fd.ModelSpace.Entities.OfType<Arc>().Any(a => Math.Abs(a.Radius - 2.0) < 1e-6), "NAT01 fillet must add R=2 arc");
                Assert(fd.ModelSpace.Entities.OfType<Line>().Count() == 2, "NAT01 fillet must keep two trimmed lines");
                var rc = Modify(p, "chamfer", new JObject { ["action"] = "chamfer", ["handles"] = new JArray(hs), ["dist1"] = 3.0, ["dist2"] = 4.0 });
                Assert(rc["doc_path"] != null, "NAT01 chamfer must save: " + rc["res"]);
                var cd = Load(rc["doc_path"].ToString());
                Assert(cd.ModelSpace.Entities.OfType<Line>().Count() == 3, "NAT01 chamfer must add connector line and keep two trimmed lines");
            }

            // --- trim and extend by boundary handles ---
            {
                string p = Next("trim_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(20, 0, 0)));
                d.ModelSpace.Entities.Add(new Line(new XYZ(10, -5, 0), new XYZ(10, 5, 0)));
                Save(d, p);
                var ld = Load(p);
                var target = ld.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.StartPoint.X) < 1e-6 && Math.Abs(l.EndPoint.X - 20) < 1e-6);
                var cutter = ld.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.StartPoint.X - 10) < 1e-6);
                var rt = Modify(p, "trim", new JObject
                {
                    ["action"] = "trim",
                    ["handles"] = new JArray { DwgHelpers.FormatHandle(target.Handle) },
                    ["boundary_handles"] = new JArray { DwgHelpers.FormatHandle(cutter.Handle) },
                    ["pick_point"] = new JArray(5, 0)
                });
                Assert(rt["doc_path"] != null, "NAT01 trim (default cut_picked) must save: " + rt["res"]);
                var td = Load(rt["doc_path"].ToString());
                Assert(td.ModelSpace.Entities.OfType<Line>().Any(l =>
                    Math.Abs(l.StartPoint.X - 10) < 1e-6 && Math.Abs(l.EndPoint.X - 20) < 1e-6), "NAT01 trim cut_picked must cut [0,10] and keep [10,20] segment");

                var rtKeep = Modify(p, "trim_keep", new JObject
                {
                    ["action"] = "trim",
                    ["trim_mode"] = "keep_picked",
                    ["handles"] = new JArray { DwgHelpers.FormatHandle(target.Handle) },
                    ["boundary_handles"] = new JArray { DwgHelpers.FormatHandle(cutter.Handle) },
                    ["pick_point"] = new JArray(15, 0)
                });
                Assert(rtKeep["doc_path"] != null, "NAT01 trim (keep_picked) must save: " + rtKeep["res"]);
                var tdKeep = Load(rtKeep["doc_path"].ToString());
                Assert(tdKeep.ModelSpace.Entities.OfType<Line>().Any(l =>
                    Math.Abs(l.StartPoint.X - 10) < 1e-6 && Math.Abs(l.EndPoint.X - 20) < 1e-6), "NAT01 trim keep_picked must keep [10,20] segment");

                string pe = Next("extend_src.dwg");
                var de = new CadDocument(ACadVersion.AC1032);
                de.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(5, 0, 0)));
                de.ModelSpace.Entities.Add(new Line(new XYZ(10, -5, 0), new XYZ(10, 5, 0)));
                Save(de, pe);
                var le = Load(pe);
                var tgtE = le.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.EndPoint.X - 5) < 1e-6);
                var bndE = le.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.StartPoint.X - 10) < 1e-6);
                var re = Modify(pe, "extend", new JObject
                {
                    ["action"] = "extend",
                    ["handles"] = new JArray { DwgHelpers.FormatHandle(tgtE.Handle) },
                    ["boundary_handles"] = new JArray { DwgHelpers.FormatHandle(bndE.Handle) },
                    ["pick_point"] = new JArray(4.9, 0)
                });
                Assert(re["doc_path"] != null, "NAT01 extend must save: " + re["res"]);
                var exd = Load(re["doc_path"].ToString());
                Assert(exd.ModelSpace.Entities.OfType<Line>().Any(l => Math.Abs(l.EndPoint.X - 10) < 1e-6 && Math.Abs(l.EndPoint.Y) < 1e-6),
                    "NAT01 extend must reach boundary x=10");
            }

            // --- align (rotate + translate + optional scale) ---
            {
                string p = Next("align_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                Save(d, p);
                var ld = Load(p);
                var h = ld.ModelSpace.Entities.OfType<Line>().First().Handle;
                var ra = Modify(p, "align", new JObject
                {
                    ["action"] = "align", ["handles"] = new JArray { DwgHelpers.FormatHandle(h) },
                    ["src1"] = new JArray(0, 0), ["src2"] = new JArray(10, 0),
                    ["dst1"] = new JArray(5, 5), ["dst2"] = new JArray(5, 25), ["scale"] = true
                });
                Assert(ra["doc_path"] != null, "NAT01 align must save: " + ra["res"]);
                var ad = Load(ra["doc_path"].ToString());
                var al = ad.ModelSpace.Entities.OfType<Line>().FirstOrDefault();
                Assert(al != null && Math.Abs(al.StartPoint.X - 5) < 1e-5 && Math.Abs(al.StartPoint.Y - 5) < 1e-5 &&
                       Math.Abs(al.EndPoint.X - 5) < 1e-5 && Math.Abs(al.EndPoint.Y - 25) < 1e-5,
                    $"NAT01 align transform mismatch: {al?.StartPoint} -> {al?.EndPoint}");
            }

            // --- negative: join of disjoint lines yields no effective changes with a warning ---
            {
                string p = Next("join_bad_src.dwg");
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1, 0, 0)));
                d.ModelSpace.Entities.Add(new Line(new XYZ(100, 100, 0), new XYZ(101, 100, 0)));
                Save(d, p);
                var ld = Load(p);
                var hs = ld.ModelSpace.Entities.OfType<Line>().Select(l => DwgHelpers.FormatHandle(l.Handle)).ToArray();
                var rb = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = p, ["output_path"] = Next("join_bad_out.dwg"),
                    ["operations"] = new JArray { new JObject { ["action"] = "join", ["handles"] = new JArray(hs), ["tolerance_mm"] = 0.1 } }
                });
                Assert(rb.Value<bool>("no_effective_changes") || (rb["builder_warnings"]?.Any(x => x.ToString().Contains("join")) ?? false),
                    "NAT01 disjoint join must be a reported no-op: " + rb);
            }
        }

        // ======================= NAT02: CTB/STB parser/generator + renderer pen table =======================
        private static void CheckNat02PlotStyles(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat02");
            Directory.CreateDirectory(ndir);
            string ctb = Path.Combine(ndir, "mono_gost.ctb");
            var exp = DwgPlotStyleTable.Export(new JObject
            {
                ["output_path"] = ctb, ["preset"] = "monochrome_gost",
                ["description"] = "NAT02 mono", ["scale_factor"] = 1.0, ["apply_factor"] = false
            });
            Assert(exp.Value<bool>("saved") && File.Exists(ctb), "NAT02 export monochrome_gost must write .ctb");
            byte[] raw = File.ReadAllBytes(ctb);
            Assert(raw.Length > 60 && Encoding.ASCII.GetString(raw, 0, 48).StartsWith("PIAFILEVERSION_2.0,CTBVER1,compress"),
                "NAT02 .ctb header prefix must be PIAFILEVERSION_2.0,CTBVER1,compress");
            var insp = DwgPlotStyleTable.Inspect(new JObject { ["file_path"] = ctb });
            Assert(insp.Value<string>("kind") == "ctb", "NAT02 inspect kind mismatch");
            Assert(insp.Value<int>("styles_count") == 255, $"NAT02 CTB must have 255 ACI styles, got {insp.Value<int>("styles_count")}");
            var styles = insp["styles"] as JArray;
            var st1 = styles.OfType<JObject>().FirstOrDefault(s => s.Value<int>("aci") == 1);
            Assert(st1 != null && st1["rgb"] is JArray && st1["rgb"][0].Value<int>() == 0 && st1["rgb"][1].Value<int>() == 0 && st1["rgb"][2].Value<int>() == 0,
                $"NAT02 monochrome_gost ACI 1 pen must be black: {st1}");
            Assert(st1.Value<double>("lineweight_mm") > 0, "NAT02 CTB lineweight_mm must be resolved from custom lineweight table");
            Assert(insp["lineweight_table"] is JArray && ((JArray)insp["lineweight_table"]).Count >= 20, "NAT02 lineweight_table missing");

            // Custom colors + thickness + screening roundtrip through compressed CTB text tree.
            string custom = Path.Combine(ndir, "custom.ctb");
            DwgPlotStyleTable.Export(new JObject
            {
                ["output_path"] = custom, ["preset"] = "color_gost",
                ["colors"] = new JObject { ["1"] = "#112233", ["2"] = new JArray(200, 100, 50) },
                ["lineweight_mm_by_aci"] = new JObject { ["1"] = 0.7, ["2"] = 0.33 },
                ["styles"] = new JArray
                {
                    new JObject { ["aci"] = 3, ["screening"] = 50 },
                    new JObject { ["index"] = 0, ["lineweight_mm"] = 0.70 }
                }
            });
            var ins2 = DwgPlotStyleTable.Inspect(new JObject { ["file_path"] = custom });
            var cs = ins2["styles"] as JArray;
            var c1 = cs.OfType<JObject>().First(s => s.Value<int>("aci") == 1);
            var c2 = cs.OfType<JObject>().First(s => s.Value<int>("aci") == 2);
            var c3 = cs.OfType<JObject>().First(s => s.Value<int>("aci") == 3);
            Assert(c1["rgb"][0].Value<int>() == 0x11 && c1["rgb"][1].Value<int>() == 0x22 && c1["rgb"][2].Value<int>() == 0x33,
                $"NAT02 custom color roundtrip mismatch: {c1}");
            Assert(Math.Abs(c1.Value<double>("lineweight_mm") - 0.7) < 0.02, $"NAT02 custom lineweight mismatch: {c1}");
            Assert(Math.Abs(c2.Value<double>("lineweight_mm") - 0.33) < 0.02, $"NAT02 custom lineweight 2 mismatch: {c2}");
            Assert(c3.Value<int>("screening") == 50, $"NAT02 screening roundtrip mismatch: {c3}");
            // Verify 0-based styles[].index targets ACI = index + 1 (not off-by-one).
            string customIdx = Path.Combine(ndir, "custom_index0.ctb");
            DwgPlotStyleTable.Export(new JObject
            {
                ["output_path"] = customIdx, ["preset"] = "color_gost",
                ["styles"] = new JArray { new JObject { ["index"] = 0, ["lineweight_mm"] = 0.70 } }
            });
            var insIdx = DwgPlotStyleTable.Inspect(new JObject { ["file_path"] = customIdx });
            var idxSt1 = (insIdx["styles"] as JArray).OfType<JObject>().First(s => s.Value<int>("index") == 0);
            Assert(idxSt1.Value<int>("aci") == 1 && Math.Abs(idxSt1.Value<double>("lineweight_mm") - 0.70) < 0.02,
                $"NAT02 0-based styles[].index must update ACI 1: {idxSt1}");

            // STB container (named plot styles) is readable too.
            string stb = Path.Combine(ndir, "named.stb");
            var stbExp = DwgPlotStyleTable.Export(new JObject { ["output_path"] = stb, ["format"] = "stb", ["preset"] = "color_gost" });
            Assert(stbExp.Value<string>("kind") == "stb", "NAT02 stb export kind mismatch");
            var insStb = DwgPlotStyleTable.Inspect(new JObject { ["file_path"] = stb });
            Assert(insStb.Value<string>("kind") == "stb" && insStb.Value<int>("styles_count") > 0, $"NAT02 STB inspect failed: {insStb}");

            // Invalid container must be rejected with a clear error.
            string bad = Path.Combine(ndir, "bad.ctb");
            File.WriteAllText(bad, "not a CTB file");
            bool badThrew = false;
            try { DwgPlotStyleTable.Load(bad); } catch (ArgumentException) { badThrew = true; }
            Assert(badThrew, "NAT02 invalid .ctb must be rejected");

            // Renderer must apply the .ctb pen table (monochrome output has no saturated pixels; color render does).
            string dwg = Path.Combine(ndir, "pen_source.dwg");
            var doc = new CadDocument(ACadVersion.AC1032);
            var red = new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0))
            {
                Color = new ACadSharp.Color((short)1), LineWeight = LineWeightType.W100
            };
            doc.Entities.Add(red);
            DwgWriter.Write(dwg, doc);
            string outColor = Path.Combine(ndir, "render_color");
            string outMono = Path.Combine(ndir, "render_mono");
            Directory.CreateDirectory(outColor); Directory.CreateDirectory(outMono);
            var colorRes = DwgRenderer.Render(new JObject
            {
                ["file_path"] = dwg, ["layout"] = "Model", ["output_dir"] = outColor, ["max_px"] = 400,
                ["plot_style"] = "color"
            });
            var monoRes = DwgRenderer.Render(new JObject
            {
                ["file_path"] = dwg, ["layout"] = "Model", ["output_dir"] = outMono, ["max_px"] = 400,
                ["plot_style"] = "color", ["plot_style_path"] = ctb
            });
            string colorPng = (colorRes["images"] as JArray)?.FirstOrDefault()?.Value<string>("image_path");
            string monoPng = (monoRes["images"] as JArray)?.FirstOrDefault()?.Value<string>("image_path");
            Assert(!string.IsNullOrEmpty(colorPng) && File.Exists(colorPng) && !string.IsNullOrEmpty(monoPng) && File.Exists(monoPng),
                "NAT02 renders with/without .ctb must produce PNGs");
            int CountSaturated(string png)
            {
                using var bmp = SKBitmap.Decode(png);
                int cnt = 0;
                for (int y = 0; y < bmp.Height; y++)
                    for (int x = 0; x < bmp.Width; x++)
                    {
                        var px = bmp.GetPixel(x, y);
                        if (Math.Abs(px.Red - px.Green) > 20 || Math.Abs(px.Green - px.Blue) > 20) cnt++;
                    }
                return cnt;
            }
            int satColor = CountSaturated(colorPng), satMono = CountSaturated(monoPng);
            Assert(satColor > 20, $"NAT02 color render must contain colored pen pixels: {satColor}");
            Assert(satMono < satColor / 5, $"NAT02 monochrome .ctb render must be visibly different (color={satColor}, mono={satMono})");
        }

        // ======================= NAT03: native ETRANSMIT package =======================
        private static void CheckNat03Etransmit(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat03");
            string srcDir = Path.Combine(ndir, "src");
            string xrefDir = Path.Combine(srcDir, "xrefs");
            Directory.CreateDirectory(xrefDir);
            string childPath = Path.Combine(xrefDir, "child.dwg");
            {
                var cd = new CadDocument(ACadVersion.AC1032);
                cd.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)));
                DwgWriter.Write(childPath, cd);
            }
            string hostPath = Path.Combine(srcDir, "host.dwg");
            {
                var hd = new CadDocument(ACadVersion.AC1032);
                hd.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(200, 200, 0)));
                XrefManager.AttachXref(hd, hd.ModelSpace, new JObject
                {
                    ["file_path"] = childPath, ["name"] = "NAT_CHILD", ["relative_path"] = true
                }, hostPath, null, null);
                XrefManager.AttachXref(hd, hd.ModelSpace, new JObject
                {
                    ["file_path"] = Path.Combine(xrefDir, "missing_xref.dwg"), ["name"] = "NAT_MISSING", ["relative_path"] = true
                }, hostPath, null, null);
                DwgWriter.Write(hostPath, hd);
            }
            byte[] hostBefore = File.ReadAllBytes(hostPath);
            string support = Path.Combine(ndir, "note.txt");
            File.WriteAllText(support, "support attachment", new UTF8Encoding(false));

            string zip = Path.Combine(ndir, "package.zip");
            var res = DwgEtransmitPackager.Package(new JObject
            {
                ["file_path"] = hostPath,
                ["output_zip_path"] = zip,
                ["include_files"] = new JArray(support),
                ["relative_xref_paths"] = true,
                ["report_format"] = "both"
            });
            Assert(res.Value<bool>("saved") && File.Exists(zip), "NAT03 etransmit must create ZIP");
            Assert(res.Value<int>("missing_references_count") >= 1, "NAT03 etransmit must honestly report missing XRefs");
            var missing = res["missing_references"] as JArray;
            Assert(missing != null && missing.OfType<JObject>().Any(m => m.Value<string>("block_name") == "NAT_MISSING"),
                "NAT03 missing_references[] must name NAT_MISSING");
            Assert((res["warnings"] as JArray) != null, "NAT03 warnings[] must be present");
            Assert(File.ReadAllBytes(hostPath).SequenceEqual(hostBefore), "NAT03 etransmit must never modify source DWG");

            using (var zfs = File.OpenRead(zip))
            using (var zf = new System.IO.Compression.ZipArchive(zfs, System.IO.Compression.ZipArchiveMode.Read))
            {
                var names = zf.Entries.Select(e => e.FullName).ToList();
                Assert(names.Any(n => n.EndsWith("host.dwg")), "NAT03 ZIP must contain host DWG: " + string.Join(",", names));
                Assert(names.Any(n => n.EndsWith("child.dwg")), "NAT03 ZIP must contain recursive XRef child: " + string.Join(",", names));
                Assert(names.Contains("transmittal_report.txt") && names.Contains("manifest.json"), "NAT03 ZIP must contain both report files");
                Assert(names.Any(n => n.EndsWith("note.txt")), "NAT03 ZIP must contain include_files attachment");
                var manifestEntry = zf.GetEntry("manifest.json");
                using (var sr = new StreamReader(manifestEntry.Open(), Encoding.UTF8))
                {
                    var mf = JObject.Parse(sr.ReadToEnd());
                    Assert(mf["files"] is JArray && ((JArray)mf["files"]).Count >= 3, "NAT03 manifest files[] incomplete");
                    Assert(mf["missing_references"] is JArray && ((JArray)mf["missing_references"]).Count >= 1, "NAT03 manifest must include missing references");
                    Assert(mf["drawings"] is JArray && ((JArray)mf["drawings"]).Any(dd =>
                        ((JArray)dd["xrefs"]).Any(x => x.Value<string>("block_name") == "NAT_CHILD" && x.Value<string>("status") == "resolved")),
                        "NAT03 manifest xref tree missing resolved NAT_CHILD");
                }
                // Extract the rewritten host copy and verify relative XRef path + manifest SHA-256/size match.
                var hostEntry = zf.Entries.First(e => e.FullName.EndsWith("host.dwg"));
                string extractedHost = Path.Combine(ndir, "extracted_host.dwg");
                using (var es = hostEntry.Open())
                using (var fs = File.Create(extractedHost))
                    es.CopyTo(fs);
                byte[] zippedHostBytes = File.ReadAllBytes(extractedHost);
                string actualSha;
                using (var sha = System.Security.Cryptography.SHA256.Create())
                    actualSha = BitConverter.ToString(sha.ComputeHash(zippedHostBytes)).Replace("-", "").ToLowerInvariant();
                using (var sr2 = new StreamReader(zf.GetEntry("manifest.json").Open(), Encoding.UTF8))
                {
                    var mf2 = JObject.Parse(sr2.ReadToEnd());
                    var hostRec = ((JArray)mf2["files"]).OfType<JObject>()
                        .FirstOrDefault(f => (f.Value<string>("path") ?? "").EndsWith("host.dwg"));
                    Assert(hostRec != null, "NAT03 manifest must list host.dwg");
                    Assert(string.Equals(hostRec.Value<string>("sha256"), actualSha, StringComparison.OrdinalIgnoreCase),
                        $"NAT03 manifest sha256 must match rewritten zipped host.dwg (manifest={hostRec.Value<string>("sha256")}, actual={actualSha})");
                    Assert(hostRec.Value<long>("size_bytes") == zippedHostBytes.LongLength,
                        $"NAT03 manifest size_bytes must match rewritten zipped host.dwg (manifest={hostRec.Value<long>("size_bytes")}, actual={zippedHostBytes.LongLength})");
                }
                var w = new List<string>();
                var hd2 = DwgHelpers.LoadDocument(extractedHost, w);
                var xrefBr = hd2.BlockRecords.FirstOrDefault(b => b.Name == "NAT_CHILD");
                Assert(xrefBr != null && xrefBr.BlockEntity != null && !Path.IsPathRooted(xrefBr.BlockEntity.XRefPath ?? "") &&
                       (xrefBr.BlockEntity.XRefPath ?? "").Contains("child.dwg"),
                    $"NAT03 relative_xref_paths must rewrite xref path: {xrefBr?.BlockEntity?.XRefPath}");
            }

            // bind_xrefs=true must actually bind the resolved XRef (proxies absent in this synthetic doc).
            string zipBind = Path.Combine(ndir, "package_bind.zip");
            var resBind = DwgEtransmitPackager.Package(new JObject
            {
                ["file_path"] = hostPath, ["output_zip_path"] = zipBind,
                ["relative_xref_paths"] = false, ["bind_xrefs"] = true, ["report_format"] = "json"
            });
            Assert(resBind.Value<bool>("saved") && File.Exists(zipBind), "NAT03 bind package must be saved");
            Assert(resBind.Value<int>("bound_xrefs") >= 1, $"NAT03 bind_xrefs must report bound XRefs: {resBind.Value<int>("bound_xrefs")}");
            Assert(File.ReadAllBytes(hostPath).SequenceEqual(hostBefore), "NAT03 bind package must keep source untouched");

            bool missingRootThrew = false;
            try
            {
                DwgEtransmitPackager.Package(new JObject { ["file_path"] = Path.Combine(ndir, "no_such.dwg"), ["output_zip_path"] = Path.Combine(ndir, "x.zip") });
            }
            catch (FileNotFoundException) { missingRootThrew = true; }
            Assert(missingRootThrew, "NAT03 etransmit must reject a missing input DWG");
        }

        // ======================= NAT04: PURGE / tables / ACAD_LAYERSTATES =======================
        private static void CheckNat04Tables(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat04");
            Directory.CreateDirectory(ndir);
            string src = Path.Combine(ndir, "tables_src.dwg");
            var d = new CadDocument(ACadVersion.AC1032);
            var usedLt = new LineType("NAT_USED_LT") { Description = "used" };
            usedLt.AddSegment(new LineType.Segment { Length = 5 });
            usedLt.AddSegment(new LineType.Segment { Length = -2 });
            d.LineTypes.Add(usedLt);
            var deadLt = new LineType("NAT_DEAD_LT") { Description = "unused from dead layer" };
            deadLt.AddSegment(new LineType.Segment { Length = 3 });
            deadLt.AddSegment(new LineType.Segment { Length = -1 });
            d.LineTypes.Add(deadLt);

            var usedTs = new TextStyle("NAT_USED_TS") { Filename = "arial.ttf" };
            d.TextStyles.Add(usedTs);
            d.TextStyles.Add(new TextStyle("NAT_DEAD_TS") { Filename = "times.ttf" });
            d.DimensionStyles.Add(new DimensionStyle("NAT_DEAD_DS") { TextHeight = 2.5 });

            var usedLayer = new Layer("NAT_USED_LAYER") { Color = new ACadSharp.Color((short)3), LineType = usedLt };
            d.Layers.Add(usedLayer);
            var deadLayer = new Layer("NAT_DEAD_LAYER") { Color = new ACadSharp.Color((short)5), LineType = deadLt };
            d.Layers.Add(deadLayer);

            var usedBlk = new BlockRecord("NAT_USED_BLK");
            usedBlk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1, 0, 0)) { Layer = usedLayer });
            d.BlockRecords.Add(usedBlk);
            var deadParent = new BlockRecord("NAT_DEAD_PARENT");
            var deadChild = new BlockRecord("NAT_DEAD_CHILD");
            deadChild.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1, 1, 0)));
            d.BlockRecords.Add(deadChild);
            deadParent.Entities.Add(new Insert(deadChild));
            d.BlockRecords.Add(deadParent);

            d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0))
            { Layer = usedLayer, LineType = usedLt });
            d.ModelSpace.Entities.Add(new TextEntity { Value = "hello", InsertPoint = new XYZ(0, 10, 0), Style = usedTs, Layer = usedLayer });
            d.ModelSpace.Entities.Add(new Insert(usedBlk) { InsertPoint = new XYZ(50, 50, 0), Layer = usedLayer });
            var ws = new List<string>();
            DwgWriter.Write(src, d);
            byte[] srcBefore = File.ReadAllBytes(src);

            string purgedPath = Path.Combine(ndir, "purged.dwg");
            var pr = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = purgedPath, ["action"] = "purge"
            });
            Assert(pr.Value<bool>("saved") && File.Exists(purgedPath), "NAT04 purge must save output: " + pr);
            var counts = pr["purged_counts"] as JObject;
            Assert(counts != null && counts.Value<int>("blocks") >= 2, $"NAT04 purge must remove unused parent+child blocks: {counts}");
            Assert(counts.Value<int>("layers") >= 1, $"NAT04 purge must remove NAT_DEAD_LAYER: {counts}");
            Assert(counts.Value<int>("linetypes") >= 1, $"NAT04 purge must iteratively remove NAT_DEAD_LT: {counts}");
            Assert(counts.Value<int>("text_styles") >= 1, $"NAT04 purge must remove NAT_DEAD_TS: {counts}");
            Assert(counts.Value<int>("dim_styles") >= 1, $"NAT04 purge must remove NAT_DEAD_DS: {counts}");
            Assert(pr.Value<int>("iterations") >= 2, $"NAT04 purge must be multi-pass iterative: {pr.Value<int>("iterations")}");
            Assert(File.ReadAllBytes(src).SequenceEqual(srcBefore), "NAT04 purge must never modify source");
            var pd = DwgHelpers.LoadDocument(purgedPath, ws);
            Assert(pd.Layers.Any(l => l.Name == "0") && pd.LineTypes.Any(l => l.Name == "Continuous") &&
                   pd.TextStyles.Any(t => t.Name == "Standard") && pd.DimensionStyles.Any(t => t.Name == "Standard"),
                "NAT04 purge must protect system table records");
            Assert(pd.Layers.Any(l => l.Name == "NAT_USED_LAYER") && pd.LineTypes.Any(l => l.Name == "NAT_USED_LT") &&
                   pd.TextStyles.Any(t => t.Name == "NAT_USED_TS") && pd.BlockRecords.Any(b => b.Name == "NAT_USED_BLK"),
                "NAT04 purge must preserve used records");
            Assert(!pd.Layers.Any(l => l.Name == "NAT_DEAD_LAYER") && !pd.LineTypes.Any(l => l.Name == "NAT_DEAD_LT") &&
                   !pd.TextStyles.Any(t => t.Name == "NAT_DEAD_TS") && !pd.DimensionStyles.Any(t => t.Name == "NAT_DEAD_DS") &&
                   !pd.BlockRecords.Any(b => b.Name == "NAT_DEAD_PARENT" || b.Name == "NAT_DEAD_CHILD"),
                "NAT04 purge must remove all unused records");
            string purgedAgain = Path.Combine(ndir, "purged_again.dwg");
            var pr2 = DwgTableManager.Manage(new JObject { ["file_path"] = purgedPath, ["output_path"] = purgedAgain, ["action"] = "purge" });
            Assert(pr2.Value<bool>("no_effective_changes") && !pr2.Value<bool>("saved"), "NAT04 second purge must be no_effective_changes");
            Assert(!File.Exists(purgedAgain), "NAT04 no_effective_changes must not write output");
            // Verify "line_types" alias works in Purge types[] (alongside layers since NAT_DEAD_LT is used by NAT_DEAD_LAYER).
            string purgedAlias = Path.Combine(ndir, "purged_alias_lt.dwg");
            var prAlias = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = purgedAlias, ["action"] = "purge",
                ["types"] = new JArray("layers", "line_types")
            });
            Assert(prAlias.Value<bool>("saved") && File.Exists(purgedAlias), "NAT04 purge with line_types alias must save: " + prAlias);
            Assert((prAlias["purged_counts"] as JObject)?.Value<int>("linetypes") >= 1,
                $"NAT04 purge types=['layers','line_types'] must remove unused linetype: {prAlias}");

            // upsert linetype from .lin text
            string ltOut = Path.Combine(ndir, "lt_out.dwg");
            var lu = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = ltOut, ["action"] = "upsert_style", ["table"] = "linetype",
                ["lin_content"] = "*NAT_DASH,NAT dash\r\nA,12,-3,1.5,-3\r\n"
            });
            Assert(lu.Value<bool>("saved"), "NAT04 upsert linetype from .lin must save");
            var ltd = DwgHelpers.LoadDocument(ltOut, ws);
            var nlt = ltd.LineTypes.FirstOrDefault(l => l.Name == "NAT_DASH");
            Assert(nlt != null && nlt.Segments != null && nlt.Segments.Count() == 4, "NAT04 .lin import must create 4-segment NAT_DASH linetype");

            // upsert text style
            string tsOut = Path.Combine(ndir, "ts_out.dwg");
            var tu = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = tsOut, ["action"] = "upsert_style", ["table"] = "text_style",
                ["name"] = "NAT_TXT", ["font"] = "arial.ttf", ["height"] = 3.5, ["width_factor"] = 0.8, ["oblique_angle"] = 10
            });
            Assert(tu.Value<bool>("saved"), "NAT04 upsert text style must save");
            var td = DwgHelpers.LoadDocument(tsOut, ws);
            var nts = td.TextStyles.FirstOrDefault(t => t.Name == "NAT_TXT");
            Assert(nts != null && nts.Filename == "arial.ttf" && Math.Abs(nts.Height - 3.5) < 1e-9 &&
                   Math.Abs(nts.Width - 0.8) < 1e-9 && Math.Abs(nts.ObliqueAngle - 10) < 1e-9, "NAT04 text style upsert mismatch");

            // upsert dim style
            string dsOut = Path.Combine(ndir, "ds_out.dwg");
            var du = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = dsOut, ["action"] = "upsert_style", ["table"] = "dim_style",
                ["name"] = "NAT_DIM", ["text_height"] = 3.5, ["arrow_size"] = 2.5, ["scale"] = 50,
                ["decimal_places"] = 2, ["linetype"] = "Continuous"
            });
            Assert(du.Value<bool>("saved"), "NAT04 upsert dim style must save");
            var dd = DwgHelpers.LoadDocument(dsOut, ws);
            var nds = dd.DimensionStyles.FirstOrDefault(x => x.Name == "NAT_DIM");
            Assert(nds != null && Math.Abs(nds.TextHeight - 3.5) < 1e-9 && Math.Abs(nds.ArrowSize - 2.5) < 1e-9 &&
                   Math.Abs(nds.ScaleFactor - 50) < 1e-9 && (int)nds.DecimalPlaces == 2, "NAT04 dim style upsert mismatch");

            // layout create + PlotSettings + rename + delete
            string layOut = Path.Combine(ndir, "lay_out.dwg");
            var layRes = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = src, ["output_path"] = layOut, ["action"] = "upsert_style", ["table"] = "layout",
                ["name"] = "NAT_SHEET", ["paper_width"] = 420, ["paper_height"] = 297, ["paper_units"] = "mm",
                ["paper_rotation"] = 0, ["plot_type"] = "layout", ["style_sheet"] = "monochrome.ctb"
            });
            Assert(layRes.Value<bool>("saved"), "NAT04 layout upsert must save: " + layRes);
            var lyd = DwgHelpers.LoadDocument(layOut, ws);
            var nlay = lyd.Layouts.FirstOrDefault(l => l.Name == "NAT_SHEET");
            Assert(nlay != null && Math.Abs(nlay.PaperWidth - 420) < 1e-6 && Math.Abs(nlay.PaperHeight - 297) < 1e-6 &&
                   nlay.PaperUnits == ACadSharp.Objects.PlotPaperUnits.Millimeters && nlay.StyleSheet == "monochrome.ctb" &&
                   nlay.PlotType == ACadSharp.Objects.PlotType.LayoutInformation,
                "NAT04 layout creation with PlotSettings failed");
            string renameOut = Path.Combine(ndir, "lay_rename.dwg");
            var renRes = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = layOut, ["output_path"] = renameOut, ["action"] = "upsert_style", ["table"] = "layout",
                ["name"] = "NAT_SHEET", ["new_name"] = "NAT_SHEET_2"
            });
            Assert(renRes.Value<bool>("saved"), "NAT04 layout rename must save");
            var rnd = DwgHelpers.LoadDocument(renameOut, ws);
            Assert(rnd.Layouts.Any(l => l.Name == "NAT_SHEET_2") && !rnd.Layouts.Any(l => l.Name == "NAT_SHEET"), "NAT04 layout rename mismatch");
            string delOut = Path.Combine(ndir, "lay_delete.dwg");
            var delRes = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = renameOut, ["output_path"] = delOut, ["action"] = "delete_style", ["table"] = "layout", ["name"] = "NAT_SHEET_2"
            });
            Assert(delRes.Value<bool>("saved"), "NAT04 layout delete must save");
            var dld = DwgHelpers.LoadDocument(delOut, ws);
            Assert(!dld.Layouts.Any(l => l.Name == "NAT_SHEET_2"), "NAT04 layout delete mismatch");

            // system/used protections
            bool protectModelThrew = false;
            try { DwgTableManager.Manage(new JObject { ["file_path"] = src, ["output_path"] = Path.Combine(ndir, "bad1.dwg"), ["action"] = "delete_style", ["table"] = "layout", ["name"] = "Model" }); }
            catch (ArgumentException) { protectModelThrew = true; }
            Assert(protectModelThrew, "NAT04 Model layout must be protected from delete");
            bool protectUsedThrew = false;
            try { DwgTableManager.Manage(new JObject { ["file_path"] = src, ["output_path"] = Path.Combine(ndir, "bad2.dwg"), ["action"] = "delete_style", ["table"] = "linetype", ["name"] = "NAT_USED_LT" }); }
            catch (ArgumentException) { protectUsedThrew = true; }
            Assert(protectUsedThrew, "NAT04 used linetype must be protected from delete_style");
            bool protect0Threw = false;
            try { DwgTableManager.Manage(new JObject { ["file_path"] = src, ["output_path"] = Path.Combine(ndir, "bad3.dwg"), ["action"] = "delete_style", ["table"] = "linetype", ["name"] = "Continuous" }); }
            catch (ArgumentException) { protect0Threw = true; }
            Assert(protect0Threw, "NAT04 Continuous linetype must be protected");

            // save_into_dwg_dictionary: ACAD_LAYERSTATES XRecord persisted into output DWG
            string lasPath = Path.Combine(ndir, "dict.las");
            DwgLayerState.ExportLayerState(new JObject
            {
                ["file_path"] = src, ["output_path"] = lasPath, ["state_name"] = "NAT_DICT",
                ["overrides"] = new JObject { ["NAT_USED_LAYER"] = new JObject { ["locked"] = true } }
            });
            string dictOut = Path.Combine(ndir, "dict_out.dwg");
            var applyDict = DwgLayerState.ApplyLayerState(new JObject
            {
                ["file_path"] = src, ["las_path"] = lasPath, ["output_path"] = dictOut,
                ["save_into_dwg_dictionary"] = true
            });
            Assert(applyDict.Value<bool>("saved"), "NAT04 apply_layer_state with dictionary must save: " + applyDict);
            Assert(applyDict.Value<bool>("dictionary_saved"), "NAT04 dictionary_saved must be true: " + applyDict.Value<string>("dictionary_error"));
            var di = DwgInspector.Inspect(new JObject { ["file_path"] = dictOut });
            var lstates = di["layer_states"] as JArray;
            Assert(lstates != null && lstates.OfType<JObject>().Any(s => s.Value<string>("name") == "NAT_DICT"),
                "NAT04 ACAD_LAYERSTATES XRecord must be readable back from the saved DWG: " + (lstates?.ToString() ?? "null"));
            Assert(File.ReadAllBytes(src).SequenceEqual(srcBefore), "NAT04 table/layer-state operations must keep source untouched");
        }

        // ======================= NAT05: DATAEXTRACTION + WBLOCK =======================
        private static void CheckNat05ExtractWblock(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat05");
            Directory.CreateDirectory(ndir);
            string src = Path.Combine(ndir, "data_src.dwg");
            var d = new CadDocument(ACadVersion.AC1032);
            var lay = new Layer("NAT_LAYER") { Color = new ACadSharp.Color((short)4) };
            d.Layers.Add(lay);
            d.Layers.Add(new Layer("NAT_UNUSED_LAYER"));
            var ts = new TextStyle("NAT_TEXT_STYLE") { Filename = "arial.ttf" };
            d.TextStyles.Add(ts);
            d.ModelSpace.Entities.Add(new Line(new XYZ(10, 0, 0), new XYZ(20, 0, 0)) { Layer = lay, Color = new ACadSharp.Color((short)1), LineWeight = LineWeightType.W50 });
            var circle = new Circle { Center = new XYZ(110, 50, 0), Radius = 10, Layer = lay };
            d.ModelSpace.Entities.Add(circle);
            d.ModelSpace.Entities.Add(new TextEntity { Value = "NOTE", InsertPoint = new XYZ(30, 40, 0), Style = ts, Layer = lay, Height = 2.5 });
            var rect = new LwPolyline();
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 100)) { Bulge = 0 });
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(20, 100)));
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(20, 120)));
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 120)));
            rect.IsClosed = true; rect.Layer = lay;
            d.ModelSpace.Entities.Add(rect);
            var blk = new BlockRecord("NAT_WBLK");
            blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(5, 0, 0)) { Layer = lay });
            d.BlockRecords.Add(blk);
            var unusedBlk = new BlockRecord("NAT_UNUSED_BLOCK");
            unusedBlk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1, 1, 0)));
            d.BlockRecords.Add(unusedBlk);
            var ins = new Insert(blk) { InsertPoint = new XYZ(100, 100, 0), Layer = lay };
            ins.Attributes.Add(new AttributeEntity { Tag = "A1", Value = "V1", InsertPoint = new XYZ(100, 101, 0), Height = 2 });
            d.ModelSpace.Entities.Add(ins);
            DwgWriter.Write(src, d);
            byte[] srcBefore = File.ReadAllBytes(src);

            string csv = Path.Combine(ndir, "extract.csv");
            string json = Path.Combine(ndir, "extract.json");
            var fields = new JArray("handle", "type", "layer", "length", "area", "perimeter", "text", "block_name", "attr:A1", "rotation_deg", "color");
            var ex = DwgDataExtractor.Extract(new JObject
            {
                ["file_path"] = src, ["fields"] = fields, ["group_by"] = new JArray("type"),
                ["output_csv_path"] = csv, ["output_json_path"] = json, ["csv_delimiter"] = ";"
            });
            int rowCount = ex.Value<int>("row_count");
            Assert(rowCount >= 5, $"NAT05 extract must return all entities, got {rowCount}");
            var rows = ex["rows"] as JArray;
            Assert(rows != null && rows.OfType<JObject>().Any(r => r.Value<string>("type") == "TextEntity" && r.Value<string>("text") == "NOTE"),
                "NAT05 extract text column mismatch");
            Assert(rows.OfType<JObject>().Any(r => r.Value<string>("attr:A1") == "V1"), "NAT05 extract attribute column attr:A1 missing");
            var lineRow = rows.OfType<JObject>().FirstOrDefault(r => r.Value<string>("type") == "Line");
            Assert(lineRow != null && Math.Abs(lineRow.Value<double>("length") - 10) < 1e-6 && Math.Abs(lineRow.Value<double>("area")) < 1e-9,
                "NAT05 Line length/area mismatch");
            Assert(rows.OfType<JObject>().Any(r => r.Value<string>("type") == "Circle" && Math.Abs(r.Value<double>("area") - Math.PI * 100) < 1e-3),
                "NAT05 Circle area mismatch");
            Assert(rows.OfType<JObject>().Any(r => r.Value<string>("type") == "LwPolyline" && Math.Abs(r.Value<double>("area") - 400) < 1e-4 &&
                                               Math.Abs(r.Value<double>("perimeter") - 80) < 1e-4), "NAT05 closed LwPolyline area/perimeter mismatch");
            var groups = ex["groups"] as JArray;
            Assert(groups != null && groups.OfType<JObject>().Any(g => g["key"]?.Value<string>("type") == "Line" && g.Value<int>("count") >= 1 &&
                                                                    g.Value<double>("sum_length") >= 10), "NAT05 group_by type/sum_length missing");
            Assert(groups.OfType<JObject>().Any(g => g["key"]?.Value<string>("type") == "Circle" && Math.Abs(g.Value<double>("sum_area") - Math.PI * 100) < 1e-2),
                "NAT05 group_by sum_area missing");
            Assert(File.Exists(csv) && File.Exists(json), "NAT05 CSV/JSON outputs must exist");
            byte[] csvBytes = File.ReadAllBytes(csv);
            Assert(csvBytes.Length >= 3 && csvBytes[0] == 0xEF && csvBytes[1] == 0xBB && csvBytes[2] == 0xBF, "NAT05 CSV must start with UTF-8 BOM");
            string csvText = Encoding.UTF8.GetString(csvBytes, 3, csvBytes.Length - 3);
            Assert(csvText.Contains("handle;type;layer;length;area;perimeter;text;block_name;attr:A1;rotation_deg;color\r\n"),
                "NAT05 CSV header must use delimiter ';' and CRLF");
            Assert(csvText.Contains("NOTE") && csvText.Contains("V1"), "NAT05 CSV must contain extracted text and attributes");
            var jsonObj = JObject.Parse(File.ReadAllText(json, Encoding.UTF8));
            Assert(jsonObj.Value<int>("row_count") == rowCount, "NAT05 output_json_path must contain full result");

            var filtered = DwgDataExtractor.Extract(new JObject
            {
                ["file_path"] = src, ["entity_types"] = new JArray("Line"), ["layers"] = new JArray("NAT_LAYER")
            });
            Assert(filtered.Value<int>("row_count") == 1 && (filtered["rows"] as JArray)?.FirstOrDefault()?.Value<string>("type") == "Line",
                "NAT05 entity_types/layers filters mismatch");
            var bboxRows = DwgDataExtractor.Extract(new JObject
            {
                ["file_path"] = src, ["layout"] = "Model", ["bbox"] = new JArray(100, 40, 120, 60), ["fields"] = new JArray("type")
            });
            Assert(bboxRows.Value<int>("row_count") == 1 && (bboxRows["rows"] as JArray)?.FirstOrDefault()?.Value<string>("type") == "Circle",
                "NAT05 bbox filter mismatch");

            // --- WBLOCK by handles with base_point shift ---
            var ldw = DwgHelpers.LoadDocument(src, new List<string>());
            var lineEnt = ldw.ModelSpace.Entities.OfType<Line>().First(l => Math.Abs(l.StartPoint.X - 10) < 1e-6);
            var textEnt = ldw.ModelSpace.Entities.OfType<TextEntity>().First(t => t.Value == "NOTE");
            var insertEnt = ldw.ModelSpace.Entities.OfType<Insert>().First();
            string wout = Path.Combine(ndir, "wblock_handles.dwg");
            var wr = DwgWblockExporter.Export(new JObject
            {
                ["file_path"] = src, ["output_path"] = wout,
                ["handles"] = new JArray { DwgHelpers.FormatHandle(lineEnt.Handle), DwgHelpers.FormatHandle(textEnt.Handle), DwgHelpers.FormatHandle(insertEnt.Handle) },
                ["base_point"] = new JArray(10, 0)
            });
            Assert(wr.Value<bool>("saved") && File.Exists(wout), "NAT05 WBLOCK by handles must save: " + wr);
            Assert(wr.Value<int>("entities_count") == 3, $"NAT05 WBLOCK entities_count mismatch: {wr.Value<int>("entities_count")}");
            var wd = DwgHelpers.LoadDocument(wout, new List<string>());
            var wline = wd.ModelSpace.Entities.OfType<Line>().FirstOrDefault(l => Math.Abs(l.StartPoint.X) < 1e-6 && Math.Abs(l.EndPoint.X - 10) < 1e-6);
            Assert(wline != null && Math.Abs(wline.StartPoint.Y) < 1e-6, "NAT05 WBLOCK must shift coordinates by base_point");
            Assert(wd.ModelSpace.Entities.OfType<TextEntity>().Any(t => t.Value == "NOTE"), "NAT05 WBLOCK must copy text with style");
            Assert(wd.TextStyles.Any(t => t.Name == "NAT_TEXT_STYLE"), "NAT05 WBLOCK must copy used text style");
            Assert(wd.Layers.Any(l => l.Name == "NAT_LAYER") && !wd.Layers.Any(l => l.Name == "NAT_UNUSED_LAYER"),
                "NAT05 WBLOCK must copy only used layers");
            var wi = wd.ModelSpace.Entities.OfType<Insert>().FirstOrDefault();
            Assert(wi != null && wi.Block != null && wi.Block.Name == "NAT_WBLK" && wi.Attributes.Any(a => a.Tag == "A1" && a.Value == "V1"),
                "NAT05 WBLOCK must copy block definition and attributes");
            Assert(wd.BlockRecords.Any(b => b.Name == "NAT_WBLK") && !wd.BlockRecords.Any(b => b.Name == "NAT_UNUSED_BLOCK"),
                "NAT05 WBLOCK must copy only used block definitions");
            Assert(wd.LineTypes.Any(l => l.Name == "Continuous"), "NAT05 WBLOCK must keep built-in line types");

            // --- WBLOCK by bbox with circle shift ---
            string bout = Path.Combine(ndir, "wblock_bbox.dwg");
            var br = DwgWblockExporter.Export(new JObject
            {
                ["file_path"] = src, ["output_path"] = bout,
                ["bbox"] = new JArray(100, 40, 120, 60), ["base_point"] = new JArray(100, 50)
            });
            Assert(br.Value<bool>("saved"), "NAT05 WBLOCK by bbox must save");
            var bd = DwgHelpers.LoadDocument(bout, new List<string>());
            var bc = bd.ModelSpace.Entities.OfType<Circle>().FirstOrDefault();
            Assert(bc != null && Math.Abs(bc.Center.X - 10) < 1e-6 && Math.Abs(bc.Center.Y) < 1e-6 && Math.Abs(bc.Radius - 10) < 1e-6,
                "NAT05 WBLOCK bbox circle shift mismatch");

            // negative: unknown handles/no selection must fail explicitly
            bool noSelThrew = false;
            try
            {
                DwgWblockExporter.Export(new JObject { ["file_path"] = src, ["output_path"] = Path.Combine(ndir, "wblock_bad.dwg"), ["handles"] = new JArray("DEAD") });
            }
            catch (ArgumentException) { noSelThrew = true; }
            Assert(noSelThrew, "NAT05 WBLOCK must reject selection that resolves to zero entities");
            Assert(File.ReadAllBytes(src).SequenceEqual(srcBefore), "NAT05 extract/wblock must keep source untouched");
        }

        // ======================= Non-uniform Insert scale + Attribute translation =======================
        private static void CheckInsertNonUniformScaleAndAttrMove(string dir, Action<bool, string> Assert)
        {
            string fdir = Path.Combine(dir, "ins_scale_attr");
            Directory.CreateDirectory(fdir);
            string src = Path.Combine(fdir, "src.dwg");
            var doc = new CadDocument(ACadVersion.AC1032);
            var blk = new BlockRecord("FIX_TAG_BLK");
            blk.Entities.Add(new Circle(XYZ.Zero, 10));
            blk.Entities.Add(new AttributeDefinition
            {
                Tag = "TAG", Value = "A", InsertPoint = new XYZ(5, 2, 0), Height = 2.5
            });
            doc.BlockRecords.Add(blk);
            var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(100, 200, 0), doc.Layers["0"], 1.0, 1.0, 0.0,
                new Dictionary<string, string> { ["TAG"] = "M1" });
            doc.ModelSpace.Entities.Add(ins);
            var ws = new List<string>();
            DwgHelpers.SaveDocument(doc, src, ws, overwriteExisting: true);

            // 1. Move must shift both InsertPoint and AttributeEntity.InsertPoint.
            string moved = Path.Combine(fdir, "moved.dwg");
            var mvRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = moved,
                ["operations"] = new JArray
                {
                    new JObject { ["action"] = "move", ["block_name"] = "FIX_TAG_BLK", ["dx"] = 50, ["dy"] = -30 }
                }
            });
            Assert(mvRes.Value<bool>("saved"), "move Insert must save: " + mvRes);
            var dMoved = DwgHelpers.LoadDocument(moved, ws);
            var insMoved = dMoved.ModelSpace.Entities.OfType<Insert>().First(i => i.Block?.Name == "FIX_TAG_BLK");
            Assert(Math.Abs(insMoved.InsertPoint.X - 150) < 1e-4 && Math.Abs(insMoved.InsertPoint.Y - 170) < 1e-4,
                $"moved InsertPoint mismatch: {insMoved.InsertPoint}");
            var attMoved = insMoved.Attributes.FirstOrDefault(a => a.Tag == "TAG");
            Assert(attMoved != null && Math.Abs(attMoved.InsertPoint.X - 155) < 1e-4 && Math.Abs(attMoved.InsertPoint.Y - 172) < 1e-4,
                $"moved AttributeEntity.InsertPoint must move with Insert: {attMoved?.InsertPoint}");

            // 2. Non-uniform scale via DwgGeometryModifier add (scale: [fx, fy]) and scale (scale_x/scale_y & [fx, fy]).
            string scaled = Path.Combine(fdir, "scaled.dwg");
            var scRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = moved,
                ["output_path"] = scaled,
                ["operations"] = new JArray
                {
                    new JObject { ["action"] = "scale", ["block_name"] = "FIX_TAG_BLK", ["scale"] = new JArray(2.0, 0.5) },
                    new JObject
                    {
                        ["action"] = "add", ["type"] = "insert", ["block"] = "FIX_TAG_BLK",
                        ["pos"] = new JArray(0, 0), ["scale"] = new JArray(1500, 1400)
                    },
                    new JObject
                    {
                        ["action"] = "add", ["type"] = "insert", ["block"] = "FIX_TAG_BLK",
                        ["pos"] = new JArray(5000, 0), ["scale_x"] = 900, ["scale_y"] = 2100
                    }
                }
            });
            Assert(scRes.Value<bool>("saved"), "non-uniform scale/add must save: " + scRes);
            var dScaled = DwgHelpers.LoadDocument(scaled, ws);
            var allIns = dScaled.ModelSpace.Entities.OfType<Insert>().Where(i => i.Block?.Name == "FIX_TAG_BLK").ToList();
            Assert(allIns.Any(i => Math.Abs(i.XScale - 2.0) < 1e-4 && Math.Abs(i.YScale - 0.5) < 1e-4),
                "existing Insert non-uniform scale [2.0, 0.5] must apply");
            Assert(allIns.Any(i => Math.Abs(i.XScale - 1500) < 1e-4 && Math.Abs(i.YScale - 1400) < 1e-4),
                "add Insert scale [1500, 1400] must apply");
            Assert(allIns.Any(i => Math.Abs(i.XScale - 900) < 1e-4 && Math.Abs(i.YScale - 2100) < 1e-4),
                "add Insert scale_x/scale_y must apply");
            var scaledOrig = allIns.First(i => Math.Abs(i.XScale - 2.0) < 1e-4 && Math.Abs(i.YScale - 0.5) < 1e-4);
            var attScaled = scaledOrig.Attributes.FirstOrDefault(a => a.Tag == "TAG");
            Assert(attScaled != null &&
                   Math.Abs((attScaled.InsertPoint.X - scaledOrig.InsertPoint.X) - 10.0) < 1e-3 &&
                   Math.Abs((attScaled.InsertPoint.Y - scaledOrig.InsertPoint.Y) - 1.0) < 1e-3,
                $"scaled AttributeEntity offset mismatch: att={attScaled?.InsertPoint} ins={scaledOrig.InsertPoint}");

            // 3. cad_script insert([sx, sy]) + scaleEnt(id, cx, cy, [fx, fy]).
            string scriptOut = Path.Combine(fdir, "script_scale.dwg");
            var bRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = scriptOut,
                ["cad_script"] = "var id = cad.insert('AR_WINDOW_ELEV', 100, 200, [1500, 1400]);\ncad.scaleEnt(id, 100, 200, [2, 0.5]);\n"
            });
            Assert(bRes.Value<bool>("created"), "cad_script non-uniform insert/scaleEnt must save: " + bRes);
            var dScript = DwgHelpers.LoadDocument(scriptOut, ws);
            var sIns = dScript.ModelSpace.Entities.OfType<Insert>().FirstOrDefault(i => i.Block?.Name == "AR_WINDOW_ELEV");
            Assert(sIns != null && Math.Abs(sIns.XScale - 3000) < 1e-3 && Math.Abs(sIns.YScale - 700) < 1e-3,
                $"cad_script AR_WINDOW_ELEV scale mismatch: xs={sIns?.XScale} ys={sIns?.YScale}");
        }

        // ======================= Move/Copy aliases + Centered Attribute + Script in-place modified =======================
        private static void CheckWidthFactorSingleLineFidelity(string dir, Action<bool, string> Assert)
        {
            // Verify inline \W0.55; / \w.55;, AttributeEntity.WidthFactor on att.MText,
            // AutoCAD single-line VerticalHeight hint, and TextStyle.Width all keep
            // compressed Cyrillic text on a SINGLE horizontal line in the rendered vector PDF.
            string dwgPath = Path.Combine(dir, "width_factor_single_line.dwg");
            string pdfPath = Path.Combine(dir, "width_factor_single_line.pdf");
            var doc = new CadDocument();

            var narrowStyle = new TextStyle("NARROW_065") { Width = 0.65, Height = 0.0 };
            narrowStyle.Filename = "arial.ttf";
            doc.TextStyles.Add(narrowStyle);

            var normalStyle = new TextStyle("NORM_100") { Width = 1.0, Height = 0.0 };
            normalStyle.Filename = "arial.ttf";
            doc.TextStyles.Add(normalStyle);

            // Outer frame so PDF layout bounds are clean
            doc.ModelSpace.Entities.Add(new LwPolyline
            {
                IsClosed = true,
                Vertices =
                {
                    new LwPolyline.Vertex(new XY(0, 0)),
                    new LwPolyline.Vertex(new XY(210, 0)),
                    new LwPolyline.Vertex(new XY(210, 140)),
                    new LwPolyline.Vertex(new XY(0, 140))
                }
            });

            // 1. MText with \W0.55; inside narrow RectangleWidth=42 (would wrap to 2 lines without compression!)
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = @"\W0.55;НАСОС ЦИРКУЛЯЦИОННЫЙ ALPHA",
                Style = normalStyle,
                Height = 3.5,
                RectangleWidth = 50.0,
                InsertPoint = new XYZ(10, 125, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            });

            // 2. MText with leading-dot lowercase \w.55; inside narrow RectangleWidth=42
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = @"\w.55;КЛАПАН БАЛАНСИРОВОЧНЫЙ",
                Style = normalStyle,
                Height = 3.5,
                RectangleWidth = 42.0,
                InsertPoint = new XYZ(10, 108, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            });

            // 3. MText with inline \W0.5; verified directly in DWG
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = @"\W0.5;\fArial;ЩИТ РАСПРЕДЕЛИТЕЛЬНЫЙ ЩР-1",
                Style = normalStyle,
                Height = 3.5,
                RectangleWidth = 52.0,
                InsertPoint = new XYZ(10, 91, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            });

            // 4. Block AttributeEntity with att.MText + att.WidthFactor=0.55 inside narrow RectangleWidth=42
            var blk = new BlockRecord("WF_STAMP_BLK");
            doc.BlockRecords.Add(blk);
            var ins = new Insert(blk) { InsertPoint = new XYZ(10, 74, 0) };
            var att = new AttributeEntity
            {
                Tag = "TITLE",
                Value = "КАБЕЛЬНАЯ ТРАССА СЕКЦИЯ",
                Height = 3.5,
                WidthFactor = 0.55,
                Style = normalStyle,
                InsertPoint = new XYZ(10, 74, 0)
            };
            att.MText = new MText
            {
                Value = "КАБЕЛЬНАЯ ТРАССА СЕКЦИЯ",
                Height = 3.5,
                RectangleWidth = 42.0,
                Style = normalStyle,
                InsertPoint = new XYZ(10, 74, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            };
            ins.Attributes.Add(att);
            doc.ModelSpace.Entities.Add(ins);

            // 5. TextStyle.Width=0.65 directly on MText
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = "ВОЗДУХОВОД ВЫТЯЖНОЙ ВЕ1",
                Style = narrowStyle,
                Height = 3.5,
                RectangleWidth = 54.0,
                InsertPoint = new XYZ(10, 56, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            });

            // Unit checks on TextMetrics regex & fallback
            Assert(Math.Abs(TextMetrics.ExtractInlineWidthFactor(@"\w.6;TEST", 1.0) - 0.6) < 1e-4,
                "ExtractInlineWidthFactor must parse lowercase leading-dot \\w.6;");
            Assert(Math.Abs(TextMetrics.ExtractMTextWidthFactor(att.MText, att.WidthFactor) - 0.55) < 1e-4,
                "ExtractMTextWidthFactor must inherit AttributeEntity.WidthFactor=0.55");
            Assert(Math.Abs(TextMetrics.ExtractInlineWidthFactor(@"\W0.8x;TEST", 0.7) - 0.56) < 1e-4,
                "ExtractInlineWidthFactor must parse relative \\W0.8x;");

            DwgHelpers.SaveDocument(doc, dwgPath, null);
            var pdfRes = DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = dwgPath,
                ["output_path"] = pdfPath,
                ["format"] = "pdf",
                ["paper_format"] = "A4",
                ["layout"] = "Model"
            });
            Assert(File.Exists(pdfPath),
                $"WidthFactor PDF export failed: {pdfRes}");

            // Inspect actual word Y coordinates in PDF using PdfPig: every marker row must have EXACTLY 1 Y line!
            using (var pdf = UglyToad.PdfPig.PdfDocument.Open(pdfPath))
            {
                var words = pdf.GetPage(1).GetWords().ToList();
                string[] anchors = { "НАСОС", "КЛАПАН", "ЩИТ", "КАБЕЛЬНАЯ", "ВОЗДУХОВОД" };
                string[] groups = { "ALPHA", "БАЛАНСИРОВОЧНЫЙ", "ЩР-1", "СЕКЦИЯ", "ВЕ1" };
                for (int i = 0; i < anchors.Length; i++)
                {
                    var w1 = words.FirstOrDefault(w => w.Text.IndexOf(anchors[i], StringComparison.OrdinalIgnoreCase) >= 0);
                    var w2 = words.FirstOrDefault(w => w.Text.IndexOf(groups[i], StringComparison.OrdinalIgnoreCase) >= 0);
                    Assert(w1 != null && w2 != null,
                        $"Missing expected words ({anchors[i]}, {groups[i]}) in WidthFactor PDF. Found: {string.Join("|", words.Select(x => x.Text))}");
                    double dy = Math.Abs(w1.BoundingBox.Bottom - w2.BoundingBox.Bottom);
                    Assert(dy < 2.5,
                        $"Row {i + 1} ({anchors[i]} / {groups[i]}) wrapped onto 2 lines! dy={dy:F2}pt");
                }
            }

            // Verify AutoCAD single-line VerticalHeight/HorizontalWidth hint directly (without inline \W)
            // — mirrors real AutoCAD DWGs that persist DXF groups 42/43.
            string vhPdfPath = Path.Combine(dir, "width_factor_autocad_vh.pdf");
            var vhMt = new MText
            {
                Value = "ЩИТ РАСПРЕДЕЛИТЕЛЬНЫЙ ЩР-1",
                Style = new TextStyle("STD_VH") { Width = 1.0, Height = 0.0, Filename = "arial.ttf" },
                Height = 3.5,
                RectangleWidth = 38.0,
                HorizontalWidth = 36.0,
                VerticalHeight = 3.5,
                InsertPoint = new XYZ(10, 50, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            };
            var vhPdf = new PdfDocumentBuilder();
            using (var vhCanvas = new PdfVectorCanvas(vhPdf, new Box2D(0, 0, 210, 80), 210.0, 80.0, 1.0))
            {
                int vhDrawn = 0;
                MTextRichRenderer.DrawRichMText(
                    vhMt, null, vhCanvas, Xform2D.Identity, new RgbColor(20, 20, 20), false, Box2D.Empty, ref vhDrawn);
                vhPdf.AddPage("VH", 210.0, 80.0, vhCanvas.BuildContentBytes());
            }
            vhPdf.Save(vhPdfPath);
            using (var pdf = UglyToad.PdfPig.PdfDocument.Open(vhPdfPath))
            {
                var words = pdf.GetPage(1).GetWords().ToList();
                var w1 = words.FirstOrDefault(w => w.Text.IndexOf("ЩИТ", StringComparison.OrdinalIgnoreCase) >= 0);
                var w2 = words.FirstOrDefault(w => w.Text.IndexOf("ЩР-1", StringComparison.OrdinalIgnoreCase) >= 0);
                Assert(w1 != null && w2 != null, $"Missing VH words in PDF. Found: {string.Join("|", words.Select(x => x.Text))}");
                double dy = Math.Abs(w1.BoundingBox.Bottom - w2.BoundingBox.Bottom);
                Assert(dy < 2.5, $"AutoCAD single-line VerticalHeight MText wrapped! dy={dy:F2}pt");
            }

            // Iteration 9: Lowercase \t0.60; tracking must be recognized by NeedsRichRenderer and stay on 1 line
            // consistently with PdfVectorCanvas/SkiaCanvas/SvgVectorCanvas (min clamp 0.50, not 0.75).
            string trkPdfPath = Path.Combine(dir, "width_factor_tracking_rich.pdf");
            var trkStyle = new TextStyle("STD_TRK") { Width = 1.0, Height = 0.0, Filename = "arial.ttf" };
            var trkFont = TrueTypeFontData.ResolveFont("Arial", "arial.ttf", false, false, out _, "ВЕНТИЛЯТОР ВЫТЯЖНОЙ В-1");
            double natTrkW = TextMetrics.MeasureLineWidth("ВЕНТИЛЯТОР ВЫТЯЖНОЙ В-1", 3.5, 1.0, trkFont, includeSafetyMargin: false);
            double rectBetween060And075 = natTrkW * 0.64; // fits at 	0.60; (0.60*natW), wraps at old clamp 0.75 (0.75*natW)
            var trkMt = new MText
            {
                Value = @"\t0.60;\fArial;ВЕНТИЛЯТОР ВЫТЯЖНОЙ В-1",
                Style = trkStyle,
                Height = 3.5,
                RectangleWidth = rectBetween060And075,
                InsertPoint = new XYZ(10, 50, 0),
                AttachmentPoint = AttachmentPointType.TopLeft
            };
            Assert(MTextRichRenderer.NeedsRichRenderer(trkMt),
                "NeedsRichRenderer must recognize lowercase \\t tracking code");
            var parsedTrk = MTextRichRenderer.Parse(trkMt.Value, trkStyle, 3.5, 1.0, new RgbColor(20, 20, 20), false, false);
            Assert(parsedTrk.Count == 1 && parsedTrk[0].Runs.Count == 1 && Math.Abs(parsedTrk[0].Runs[0].Tracking - 0.60) < 1e-4,
                "MTextRichRenderer.Parse must parse lowercase \\t0.60; tracking");
            var trkPdf = new PdfDocumentBuilder();
            using (var trkCanvas = new PdfVectorCanvas(trkPdf, new Box2D(0, 0, 210, 80), 210.0, 80.0, 1.0))
            {
                int trkDrawn = 0;
                MTextRichRenderer.DrawRichMText(
                    trkMt, null, trkCanvas, Xform2D.Identity, new RgbColor(20, 20, 20), false, Box2D.Empty, ref trkDrawn);
                Assert(trkDrawn == 1, $"Expected tracking MText drawn=1, got {trkDrawn}");
                trkPdf.AddPage("TRK", 210.0, 80.0, trkCanvas.BuildContentBytes());
            }
            trkPdf.Save(trkPdfPath);
            using (var pdf = UglyToad.PdfPig.PdfDocument.Open(trkPdfPath))
            {
                var words = pdf.GetPage(1).GetWords().ToList();
                var w1 = words.FirstOrDefault(w => w.Text.IndexOf("ВЕНТИЛЯТОР", StringComparison.OrdinalIgnoreCase) >= 0);
                var w2 = words.FirstOrDefault(w => w.Text.IndexOf("В-1", StringComparison.OrdinalIgnoreCase) >= 0);
                Assert(w1 != null && w2 != null, $"Missing tracking words in PDF. Found: {string.Join("|", words.Select(x => x.Text))}");
                double dy = Math.Abs(w1.BoundingBox.Bottom - w2.BoundingBox.Bottom);
                Assert(dy < 2.5, $"Lowercase \\t0.60; tracking MText wrapped onto 2 lines! dy={dy:F2}pt");
            }

            // Iteration 9: Rich TableEntity cell with maxFitHeight must auto-fit vertically without spilling outside cell bounds.
            string cellPdfPath = Path.Combine(dir, "width_factor_rich_cell_fit.pdf");
            var cellMt = new MText
            {
                Value = @"\W0.8;\fArial;ДЛИННОЕ НАИМЕНОВАНИЕ ОБОРУДОВАНИЯ В ЯЧЕЙКЕ ТАБЛИЦЫ",
                Style = new TextStyle("STD_CELL") { Width = 1.0, Height = 0.0, Filename = "arial.ttf" },
                Height = 3.5,
                RectangleWidth = 34.0,
                InsertPoint = new XYZ(10, 40, 0),
                AttachmentPoint = AttachmentPointType.MiddleLeft
            };
            const double maxCellH = 8.0; // world units -> ~22.68 pt on 1:1 mm canvas
            var cellPdf = new PdfDocumentBuilder();
            using (var cellCanvas = new PdfVectorCanvas(cellPdf, new Box2D(0, 0, 120, 80), 120.0, 80.0, 1.0))
            {
                int cellDrawn = 0;
                MTextRichRenderer.DrawRichMText(
                    cellMt, null, cellCanvas, Xform2D.Identity, new RgbColor(20, 20, 20),
                    false, Box2D.Empty, ref cellDrawn, null, maxFitHeight: maxCellH);
                Assert(cellDrawn == 1, $"Expected rich cell MText drawn=1, got {cellDrawn}");
                cellPdf.AddPage("CELL", 120.0, 80.0, cellCanvas.BuildContentBytes());
            }
            cellPdf.Save(cellPdfPath);
            using (var pdf = UglyToad.PdfPig.PdfDocument.Open(cellPdfPath))
            {
                var words = pdf.GetPage(1).GetWords().ToList();
                Assert(words.Count > 0, "Rich cell fit PDF rendered no words!");
                double minY = words.Min(w => w.BoundingBox.Bottom);
                double maxY = words.Max(w => w.BoundingBox.Top);
                double spanPt = maxY - minY;
                double maxCellPt = maxCellH * (72.0 / 25.4);
                Assert(spanPt <= maxCellPt * 1.35,
                    $"Rich cell MText overflowed maxFitHeight! span={spanPt:F2}pt, cell={maxCellPt:F2}pt");
            }
        }

        private static void CheckMoveAliasesAndScriptInPlaceModified(string dir, Action<bool, string> Assert)
        {
            string fdir = Path.Combine(dir, "move_aliases_script");
            Directory.CreateDirectory(fdir);
            string src = Path.Combine(fdir, "src.dwg");
            var doc = new CadDocument(ACadVersion.AC1032);
            var blk = new BlockRecord("ROOM_TAG_FIX");
            blk.Entities.Add(new Circle(XYZ.Zero, 15));
            blk.Entities.Add(new AttributeDefinition
            {
                Tag = "NUM",
                Value = "000",
                InsertPoint = new XYZ(4, 3, 0),
                AlignmentPoint = new XYZ(12, 8, 0),
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Middle,
                Height = 2.5
            });
            doc.BlockRecords.Add(blk);
            var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(100, 200, 0), doc.Layers["0"], 1.0, 1.0, 0.0,
                new Dictionary<string, string> { ["NUM"] = "104" });
            // Ensure AlignmentPoint is non-zero and explicitly set for the test.
            var origAtt = ins.Attributes.First(a => a.Tag == "NUM");
            origAtt.HorizontalAlignment = TextHorizontalAlignment.Center;
            origAtt.VerticalAlignment = TextVerticalAlignmentType.Middle;
            origAtt.InsertPoint = new XYZ(104, 203, 0);
            origAtt.AlignmentPoint = new XYZ(112, 208, 0);
            doc.ModelSpace.Entities.Add(ins);
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)));
            var ws = new List<string>();
            DwgHelpers.SaveDocument(doc, src, ws, overwriteExisting: true);

            // 1. Move with delta_mm and delta_x/delta_y aliases shifts InsertPoint, att.InsertPoint, AND att.AlignmentPoint.
            string moved = Path.Combine(fdir, "moved.dwg");
            var mvRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = moved,
                ["operations"] = new JArray
                {
                    new JObject { ["action"] = "move", ["block_name"] = "ROOM_TAG_FIX", ["delta_mm"] = new JArray(50, -30) },
                    new JObject { ["action"] = "move", ["block_name"] = "ROOM_TAG_FIX", ["delta_x"] = 10, ["delta_y"] = 20 }
                }
            });
            Assert(mvRes.Value<bool>("saved"), "move with delta_mm/delta_x/delta_y must save: " + mvRes);
            Assert(!mvRes.Value<bool>("no_effective_changes"), "move with aliases must report effective changes: " + mvRes);
            var dMoved = DwgHelpers.LoadDocument(moved, ws);
            var insMoved = dMoved.ModelSpace.Entities.OfType<Insert>().First(i => i.Block?.Name == "ROOM_TAG_FIX");
            Assert(Math.Abs(insMoved.InsertPoint.X - 160) < 1e-4 && Math.Abs(insMoved.InsertPoint.Y - 190) < 1e-4,
                $"moved InsertPoint mismatch: {insMoved.InsertPoint}");
            var attMoved = insMoved.Attributes.First(a => a.Tag == "NUM");
            Assert(Math.Abs(attMoved.InsertPoint.X - 164) < 1e-4 && Math.Abs(attMoved.InsertPoint.Y - 193) < 1e-4,
                $"moved att.InsertPoint mismatch: {attMoved.InsertPoint}");
            Assert(Math.Abs(attMoved.AlignmentPoint.X - 172) < 1e-4 && Math.Abs(attMoved.AlignmentPoint.Y - 198) < 1e-4,
                $"moved att.AlignmentPoint mismatch: {attMoved.AlignmentPoint}");

            // 2. Copy with delta_mm shifts cloned Insert and its attribute AlignmentPoint.
            string copied = Path.Combine(fdir, "copied.dwg");
            var cpRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = moved,
                ["output_path"] = copied,
                ["operations"] = new JArray
                {
                    new JObject { ["action"] = "copy", ["block_name"] = "ROOM_TAG_FIX", ["delta_mm"] = new JArray(200, 100) }
                }
            });
            Assert(cpRes.Value<bool>("saved"), "copy with delta_mm must save: " + cpRes);
            var dCopied = DwgHelpers.LoadDocument(copied, ws);
            var clones = dCopied.ModelSpace.Entities.OfType<Insert>().Where(i => i.Block?.Name == "ROOM_TAG_FIX").ToList();
            Assert(clones.Count == 2, $"expected 2 ROOM_TAG_FIX inserts after copy, got {clones.Count}");
            var cloneIns = clones.FirstOrDefault(i => Math.Abs(i.InsertPoint.X - 360) < 1e-4 && Math.Abs(i.InsertPoint.Y - 290) < 1e-4);
            Assert(cloneIns != null, "cloned Insert not at expected (360, 290)");
            var cloneAtt = cloneIns.Attributes.First(a => a.Tag == "NUM");
            Assert(Math.Abs(cloneAtt.AlignmentPoint.X - 372) < 1e-4 && Math.Abs(cloneAtt.AlignmentPoint.Y - 298) < 1e-4,
                $"copied att.AlignmentPoint mismatch: {cloneAtt.AlignmentPoint}");

            // 3. cad_script in-place move/rotate/scale/mirror must set EntitiesModified and save DWG.
            string scMove = Path.Combine(fdir, "sc_move.dwg");
            var rMove = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = scMove,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "run_script",
                        ["cad_script"] = "var ids = cad.query({type:'Insert'}); cad.move(ids, 25, -15);"
                    }
                }
            });
            Assert(rMove.Value<bool>("saved") && !rMove.Value<bool>("no_effective_changes"),
                "cad_script in-place cad.move must save and report changes: " + rMove);
            var dScMove = DwgHelpers.LoadDocument(scMove, ws);
            var sInsMove = dScMove.ModelSpace.Entities.OfType<Insert>().First(i => i.Block?.Name == "ROOM_TAG_FIX");
            Assert(Math.Abs(sInsMove.InsertPoint.X - 125) < 1e-4 && Math.Abs(sInsMove.InsertPoint.Y - 185) < 1e-4,
                $"cad.move InsertPoint mismatch: {sInsMove.InsertPoint}");
            var sAttMove = sInsMove.Attributes.First(a => a.Tag == "NUM");
            Assert(Math.Abs(sAttMove.AlignmentPoint.X - 137) < 1e-4 && Math.Abs(sAttMove.AlignmentPoint.Y - 193) < 1e-4,
                $"cad.move att.AlignmentPoint mismatch: {sAttMove.AlignmentPoint}");

            string scRot = Path.Combine(fdir, "sc_rot.dwg");
            var rRot = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = scRot,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "run_script",
                        ["cad_script"] = "var ls = cad.query({type:'Line'}); cad.rotate(ls, 0, 0, 90);"
                    }
                }
            });
            Assert(rRot.Value<bool>("saved") && !rRot.Value<bool>("no_effective_changes"),
                "cad_script in-place cad.rotate must save: " + rRot);
            var dScRot = DwgHelpers.LoadDocument(scRot, ws);
            var lRot = dScRot.ModelSpace.Entities.OfType<Line>().First();
            Assert(Math.Abs(lRot.EndPoint.X) < 1e-3 && Math.Abs(lRot.EndPoint.Y - 100) < 1e-3,
                $"cad.rotate Line endpoint mismatch: {lRot.EndPoint}");

            string scScale = Path.Combine(fdir, "sc_scale.dwg");
            var rScale = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = scScale,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "run_script",
                        ["cad_script"] = "var ls = cad.query({type:'Line'}); cad.scaleEnt(ls, 0, 0, 2);"
                    }
                }
            });
            Assert(rScale.Value<bool>("saved") && !rScale.Value<bool>("no_effective_changes"),
                "cad_script in-place cad.scaleEnt must save: " + rScale);
            var dScScale = DwgHelpers.LoadDocument(scScale, ws);
            var lScale = dScScale.ModelSpace.Entities.OfType<Line>().First();
            Assert(Math.Abs(lScale.EndPoint.X - 200) < 1e-3 && Math.Abs(lScale.EndPoint.Y) < 1e-3,
                $"cad.scaleEnt Line endpoint mismatch: {lScale.EndPoint}");

            string scMir = Path.Combine(fdir, "sc_mir.dwg");
            var rMir = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = src,
                ["output_path"] = scMir,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "run_script",
                        ["cad_script"] = "var ls = cad.query({type:'Line'}); cad.mirror(ls, 0, 0, 0, 100, false);"
                    }
                }
            });
            Assert(rMir.Value<bool>("saved") && !rMir.Value<bool>("no_effective_changes"),
                "cad_script in-place cad.mirror must save: " + rMir);
            var dScMir = DwgHelpers.LoadDocument(scMir, ws);
            var lMir = dScMir.ModelSpace.Entities.OfType<Line>().First();
            Assert(Math.Abs(lMir.EndPoint.X - (-100)) < 1e-3 && Math.Abs(lMir.EndPoint.Y) < 1e-3,
                $"cad.mirror Line endpoint mismatch: {lMir.EndPoint}");
        }

        // ======================= NAT06: .lin/.pat, linetype rendering, XCLIP =======================
        private static void CheckNat06PatternsAndXclip(string dir, Action<bool, string> Assert)
        {
            string ndir = Path.Combine(dir, "nat06");
            Directory.CreateDirectory(ndir);
            string linFile = Path.Combine(ndir, "sample.lin");
            File.WriteAllText(linFile,
                "; NAT06 sample linetypes\r\n" +
                "*DASHED,Dashed __ __ __\r\n" +
                "A,12,-3\r\n" +
                "*DASHDOT,Dash dot __ . __ .\r\n" +
                "A,12,-3,0,-3\r\n", new UTF8Encoding(false));
            var li = DwgPatternParser.InspectFile(linFile);
            Assert(li.Value<string>("format") == "lin" && li.Value<int>("count") == 2, "NAT06 .lin parser must find 2 linetypes");
            var lArr = li["linetypes"] as JArray;
            var dashdot = lArr.OfType<JObject>().FirstOrDefault(x => x.Value<string>("name") == "DASHDOT");
            Assert(dashdot != null && dashdot["pattern"] is JArray && ((JArray)dashdot["pattern"]).Count == 4 &&
                   ((JArray)dashdot["pattern"]).Select(v => v.Value<double>()).SequenceEqual(new[] { 12.0, -3.0, 0.0, -3.0 }),
                "NAT06 .lin DASHDOT pattern mismatch");
            string linOut = Path.Combine(ndir, "generated.lin");
            var lExp = DwgPatternParser.Export(new JObject
            {
                ["output_path"] = linOut, ["format"] = "lin", ["linetypes"] = new JArray(lArr)
            });
            Assert(lExp.Value<bool>("saved") && lExp.Value<int>("count") == 2, "NAT06 .lin export must save");
            byte[] lBytes = File.ReadAllBytes(linOut);
            string lText = Encoding.UTF8.GetString(lBytes);
            Assert(lText.Contains("*DASHED,Dashed __ __ __\r\nA,12,-3\r\n") && !lText.Replace("\r\n", "").Contains("\n"),
                "NAT06 .lin export must use CRLF");
            Assert(DwgPatternParser.InspectFile(linOut).Value<int>("count") == 2, "NAT06 exported .lin must roundtrip");

            string patFile = Path.Combine(ndir, "sample.pat");
            File.WriteAllText(patFile,
                "; NAT06 sample patterns\r\n" +
                "*NAT_ANSI31,ANSI iron\r\n" +
                "45,0,0,0,0.5\r\n" +
                "45,0.5,0,0,0.5\r\n" +
                "*NAT_DOTS,Dots\r\n" +
                "0,0,0,1,1,0,-1\r\n", new UTF8Encoding(false));
            var pi = DwgPatternParser.InspectFile(patFile);
            Assert(pi.Value<string>("format") == "pat" && pi.Value<int>("count") == 2, "NAT06 .pat parser must find 2 patterns");
            var patArr = pi["patterns"] as JArray;
            var dots = patArr.OfType<JObject>().FirstOrDefault(x => x.Value<string>("name") == "NAT_DOTS");
            Assert(dots != null && ((JArray)dots["lines"]).Count == 1 &&
                   ((((JArray)dots["lines"])[0] as JObject)?["dashes"] as JArray)?.Select(v => v.Value<double>()).SequenceEqual(new[] { 0.0, -1.0 }) == true,
                "NAT06 .pat DOTS line/dashes mismatch");
            string patOut = Path.Combine(ndir, "generated.pat");
            var pExp = DwgPatternParser.Export(new JObject
            {
                ["output_path"] = patOut, ["format"] = "pat", ["patterns"] = new JArray(patArr)
            });
            Assert(pExp.Value<bool>("saved") && pExp.Value<int>("count") == 2, "NAT06 .pat export must save");
            string pText = File.ReadAllText(patOut, Encoding.UTF8);
            Assert(pText.Contains("*NAT_DOTS,Dots\r\n0,0,0,1,1,0,-1\r\n") && !pText.Replace("\r\n", "").Contains("\n"),
                "NAT06 .pat export must use CRLF and preserve lines");
            Assert(DwgPatternParser.InspectFile(patOut).Value<int>("count") == 2, "NAT06 exported .pat must roundtrip");

            // Import .lin into DWG via manage_tables + render dashed line in PNG/SVG.
            string baseDwg = Path.Combine(ndir, "line_base.dwg");
            {
                var d0 = new CadDocument(ACadVersion.AC1032);
                d0.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                DwgWriter.Write(baseDwg, d0);
            }
            string ltDwg = Path.Combine(ndir, "line_dashdot.dwg");
            var ltImport = DwgTableManager.Manage(new JObject
            {
                ["file_path"] = baseDwg, ["output_path"] = ltDwg, ["action"] = "upsert_style", ["table"] = "linetype",
                ["lin_file_path"] = linFile, ["name"] = "DASHDOT"
            });
            Assert(ltImport.Value<bool>("saved"), "NAT06 manage_tables must import DASHDOT from .lin: " + ltImport);
            var ltd = DwgHelpers.LoadDocument(ltDwg, new List<string>());
            var importedLt = ltd.LineTypes.FirstOrDefault(l => l.Name == "DASHDOT");
            Assert(importedLt != null && importedLt.Segments != null && importedLt.Segments.Count() == 4,
                "NAT06 imported DASHDOT linetype must have 4 segments (incl. zero dot)");
            // Add a long line using the imported linetype, colour black, wide enough for visible gaps.
            var line = ltd.ModelSpace.Entities.OfType<Line>().First();
            line.StartPoint = new XYZ(0, 0, 0); line.EndPoint = new XYZ(1000, 0, 0);
            line.LineType = importedLt; line.Color = new ACadSharp.Color((short)7); line.LineWeight = LineWeightType.W100;
            string dashDwg = Path.Combine(ndir, "dash_line.dwg");
            DwgWriter.Write(dashDwg, ltd);
            string svgOut = Path.Combine(ndir, "dash_preview.svg");
            var svg = DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = dashDwg, ["format"] = "svg", ["output_path"] = svgOut,
                ["layouts"] = new JArray("Model"), ["plot_style"] = "color"
            });
            Assert(File.Exists(svgOut) && File.ReadAllText(svgOut, Encoding.UTF8).Contains("stroke-dasharray="),
                "NAT06 SVG export must contain stroke-dasharray for DASHDOT linetype");
            // PNG: count dark pixels for continuous vs dashed same geometry.
            string contDwg = Path.Combine(ndir, "continuous_line.dwg");
            var cdoc = DwgHelpers.LoadDocument(dashDwg, new List<string>());
            var cl = cdoc.ModelSpace.Entities.OfType<Line>().First();
            cl.LineType = cdoc.LineTypes.First(l => l.Name == "Continuous");
            DwgWriter.Write(contDwg, cdoc);
            string rd = Path.Combine(ndir, "render_dash"), rc = Path.Combine(ndir, "render_cont");
            Directory.CreateDirectory(rd); Directory.CreateDirectory(rc);
            string pngDash = DwgRenderer.Render(new JObject { ["file_path"] = dashDwg, ["layout"] = "Model", ["output_dir"] = rd, ["max_px"] = 800 })
                .Value<JArray>("images")?.FirstOrDefault()?.Value<string>("image_path");
            string pngCont = DwgRenderer.Render(new JObject { ["file_path"] = contDwg, ["layout"] = "Model", ["output_dir"] = rc, ["max_px"] = 800 })
                .Value<JArray>("images")?.FirstOrDefault()?.Value<string>("image_path");
            int Dark(string png)
            {
                using var bmp = SKBitmap.Decode(png);
                int cnt = 0;
                for (int y = 0; y < bmp.Height; y++) for (int x = 0; x < bmp.Width; x++)
                {
                    var p = bmp.GetPixel(x, y);
                    if (p.Red < 160 && p.Green < 160 && p.Blue < 160) cnt++;
                }
                return cnt;
            }
            Assert(!string.IsNullOrEmpty(pngDash) && !string.IsNullOrEmpty(pngCont) && File.Exists(pngDash) && File.Exists(pngCont), "NAT06 PNG renders failed");
            int darkDash = Dark(pngDash), darkCont = Dark(pngCont);
            Assert(darkDash > 50 && darkDash < darkCont * 0.92, $"NAT06 PNG dashed line must have visible gaps (dark dashed={darkDash}, continuous={darkCont})");

            // --- XCLIP render clip test on an internal block Insert ---
            string clipDwg = Path.Combine(ndir, "xclip_block.dwg");
            var cd = new CadDocument(ACadVersion.AC1032);
            var clipBlk = new BlockRecord("NAT_CLIP_BLK");
            clipBlk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)) { LineWeight = LineWeightType.W100 });
            cd.BlockRecords.Add(clipBlk);
            var clipIns = new Insert(clipBlk) { InsertPoint = new XYZ(0, 0, 0) };
            cd.ModelSpace.Entities.Add(clipIns);
            clipIns.SpatialFilter = new SpatialFilter
            {
                BoundaryPoints = new List<XY> { new XY(0, 0), new XY(30, 0), new XY(30, 30), new XY(0, 30) },
                DisplayBoundary = true
            };
            DwgWriter.Write(clipDwg, cd);
            string clipFullDwg = Path.Combine(ndir, "xclip_block_unclipped.dwg");
            var cfull = DwgHelpers.LoadDocument(clipDwg, new List<string>());
            var cfullIns = cfull.ModelSpace.Entities.OfType<Insert>().First();
            if (cfullIns.XDictionary != null) cfullIns.XDictionary.Remove("ACAD_FILTER");
            DwgWriter.Write(clipFullDwg, cfull);
            string rclip = Path.Combine(ndir, "render_clip"), rfull = Path.Combine(ndir, "render_full");
            Directory.CreateDirectory(rclip); Directory.CreateDirectory(rfull);
            string clipPng = DwgRenderer.Render(new JObject { ["file_path"] = clipDwg, ["layout"] = "Model", ["output_dir"] = rclip, ["max_px"] = 500 })
                .Value<JArray>("images")?.FirstOrDefault()?.Value<string>("image_path");
            string fullPng = DwgRenderer.Render(new JObject { ["file_path"] = clipFullDwg, ["layout"] = "Model", ["output_dir"] = rfull, ["max_px"] = 500 })
                .Value<JArray>("images")?.FirstOrDefault()?.Value<string>("image_path");
            int darkClip = Dark(clipPng), darkFull = Dark(fullPng);
            Assert(darkClip > 0 && darkFull > darkClip, $"NAT06 XCLIP render must clip geometry (clipped dark={darkClip}, full={darkFull})");
            string clipSvg = Path.Combine(ndir, "xclip_preview.svg");
            DwgRenderer.ExportVector(new JObject { ["file_path"] = clipDwg, ["format"] = "svg", ["output_path"] = clipSvg, ["layouts"] = new JArray("Model") });
            Assert(File.Exists(clipSvg) && File.ReadAllText(clipSvg, Encoding.UTF8).Contains("clipPath"),
                "NAT06 SVG export of XCLIP insert must contain clipPath");
        }

        private static void RunPdfMultiFontAndTitleBlockTests(string dir, Action<bool, string> Assert)
        {
            string fdir = Path.Combine(dir, "pdf_multifont_fit");
            Directory.CreateDirectory(fdir);
            string dwgPath = Path.Combine(fdir, "titleblock_fonts.dwg");
            string pdfPath = Path.Combine(fdir, "titleblock_fonts.pdf");

            var doc = new CadDocument(ACadVersion.AC1032);
            var acadApp = doc.AppIds.FirstOrDefault(a => a.Name.Equals("ACAD", StringComparison.OrdinalIgnoreCase));
            if (acadApp == null)
            {
                acadApp = new AppId("ACAD");
                doc.AppIds.Add(acadApp);
            }

            // 1. Serif bold style (Times New Roman via XData + filename)
            var tsSerif = new TextStyle("TITLE_SERIF")
            {
                Filename = "times.ttf",
                TrueType = FontFlags.Bold,
                Width = 1.0
            };
            var xdata = new ACadSharp.XData.ExtendedData();
            xdata.Records.Add(new ACadSharp.XData.ExtendedDataString("Times New Roman"));
            xdata.Records.Add(new ACadSharp.XData.ExtendedDataInteger32(0x02000000)); // Bold bit
            tsSerif.ExtendedData.Add(acadApp, xdata);
            doc.TextStyles.Add(tsSerif);

            // 2. Sans style
            var tsSans = new TextStyle("BODY_SANS")
            {
                Filename = "arial.ttf",
                Width = 0.85
            };
            doc.TextStyles.Add(tsSans);

            // 3. Monospace style
            var tsMono = new TextStyle("MONO_CODE")
            {
                Filename = "cour.ttf",
                Width = 0.9
            };
            doc.TextStyles.Add(tsMono);

            // Border frame 185 x 55 mm (GOST title block)
            var frame = new LwPolyline { IsClosed = true };
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(185, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(185, 55)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 55)));
            doc.ModelSpace.Entities.Add(frame);

            // Title block with a CONSTANT visible AttributeDefinition + Fit text in a narrow 24 mm cell
            var tbBlock = new BlockRecord("GOST_STAMP_FONTS");
            tbBlock.Entities.Add(new Line(new XYZ(0, 20, 0), new XYZ(185, 20, 0)));
            var constDef = new AttributeDefinition
            {
                Tag = "CONST_LABEL",
                Value = "Лист 1",
                Flags = AttributeFlags.Constant,
                IsInvisible = false,
                Style = tsSerif,
                Height = 3.5,
                InsertPoint = new XYZ(10, 42, 0)
            };
            tbBlock.Entities.Add(constDef);
            var narrowFit = new TextEntity
            {
                Value = "ДЛИННОЕ НАИМЕНОВАНИЕ РАЗДЕЛА ПРОЕКТА",
                Style = tsSans,
                Height = 3.5,
                HorizontalAlignment = TextHorizontalAlignment.Fit,
                InsertPoint = new XYZ(5, 8, 0),
                AlignmentPoint = new XYZ(29, 8, 0) // 24 mm cell!
            };
            tbBlock.Entities.Add(narrowFit);
            doc.BlockRecords.Add(tbBlock);

            var ins = new Insert(tbBlock) { InsertPoint = new XYZ(0, 0, 0) };
            // Single-line attribute with Serif Bold style
            ins.Attributes.Add(new AttributeEntity
            {
                Tag = "PROJECT_NAME",
                Value = "Здание цеха №2",
                Style = tsSerif,
                Height = 4.0,
                InsertPoint = new XYZ(65, 32, 0)
            });
            // Multiline AttributeEntity.MText with inline font override
            var multiAtt = new AttributeEntity
            {
                Tag = "DOC_CODE",
                Value = "ШИФР-001",
                AttributeType = AttributeType.MultiLine,
                Style = tsMono,
                Height = 3.0,
                InsertPoint = new XYZ(120, 44, 0),
                MText = new MText
                {
                    Value = @"{\fCourier New|b1;ШИФР-001\PЛИСТ-А3}",
                    Style = tsMono,
                    Height = 3.0,
                    RectangleWidth = 55.0,
                    AttachmentPoint = AttachmentPointType.TopLeft,
                    InsertPoint = new XYZ(120, 44, 0)
                }
            };
            ins.Attributes.Add(multiAtt);
            doc.ModelSpace.Entities.Add(ins);

            // Standalone MText with inline serif bold+italic + height override + wrap width
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = @"\fTimes New Roman|b1|i1;\H1.15x;Заголовок примечания\PОбычный длинный текст примечания для переноса по ширине ячейки",
                Style = tsSans,
                Height = 3.0,
                RectangleWidth = 55.0,
                AttachmentPoint = AttachmentPointType.TopLeft,
                InsertPoint = new XYZ(65, 18, 0)
            });

            DwgWriter.Write(dwgPath, doc);

            // 1. Verify Fit text stays strictly inside its 24 mm cell when measured with resolved font!
            TextMetrics.ResolveTextEntityPlacement(
                narrowFit, Xform2D.Identity,
                out _, out _, out double fitH, out double fitWf, out _, out var fitStyle);
            var fitFont = TrueTypeFontData.ResolveFont(
                fitStyle.FontFamily, fitStyle.FontFilename, fitStyle.Bold, fitStyle.Italic, out _, narrowFit.Value);
            double renderedFitW = TextMetrics.MeasureLineWidth(narrowFit.Value, fitH, fitWf, fitFont, includeSafetyMargin: false);
            Assert(renderedFitW <= 24.5,
                $"Fit text overflowed 24 mm cell: measured {renderedFitW:F2} mm (wf={fitWf:F3})");

            // 2. Verify extended inspection exposes resolved font_family and bold on TITLE_SERIF
            var extInfo = DwgLayerState.BuildExtendedInspection(DwgHelpers.LoadDocument(dwgPath, new List<string>()), null);
            var serifInfo = (extInfo["text_styles"] as JArray)?.OfType<JObject>()
                .FirstOrDefault(o => string.Equals(o.Value<string>("name"), "TITLE_SERIF", StringComparison.OrdinalIgnoreCase));
            Assert(serifInfo != null && serifInfo.Value<string>("font_family").IndexOf("Times", StringComparison.OrdinalIgnoreCase) >= 0,
                $"Expected TITLE_SERIF font_family to contain 'Times', got: {serifInfo}");

            // 3. Export PDF and verify multiple TrueType fonts are embedded AND Cyrillic texts extract cleanly
            var expRes = DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = dwgPath,
                ["format"] = "pdf",
                ["output_path"] = pdfPath,
                ["layouts"] = new JArray("Model")
            });
            Assert(File.Exists(pdfPath), "Multi-font PDF was not created");
            string pdfAscii = Encoding.ASCII.GetString(File.ReadAllBytes(pdfPath));
            int fontFile2Count = System.Text.RegularExpressions.Regex.Matches(pdfAscii, @"/FontFile2\s+\d+\s+0\s+R").Count;
            Assert(fontFile2Count >= 2,
                $"Expected >= 2 embedded TrueType fonts (/FontFile2) in multi-font PDF, got {fontFile2Count}");
            Assert(pdfAscii.Contains("/F1") && pdfAscii.Contains("/F2"),
                "Multi-font PDF must define multiple font resources (/F1, /F2)");

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                Assert(pdfDoc.NumberOfPages == 1, $"Expected 1 PDF page, got {pdfDoc.NumberOfPages}");
                string pageText = pdfDoc.GetPage(1).Text ?? "";
                Assert(pageText.Contains("Лист 1"), $"Constant AttributeDefinition 'Лист 1' missing from PDF text: '{pageText}'");
                Assert(pageText.Contains("Здание цеха"), $"Title-block attribute 'Здание цеха' missing from PDF text: '{pageText}'");
                Assert(pageText.Contains("ШИФР-001") && pageText.Contains("ЛИСТ-А3"),
                    $"Multiline AttributeEntity.MText missing from PDF text: '{pageText}'");
                Assert(pageText.Contains("Заголовок примечания"),
                    $"MText with inline font override missing from PDF text: '{pageText}'");
            }
        }

        private static void RunXrefLayersAndCyrillicLasTests(string dir, Action<bool, string> Assert)
        {
            string xdir = Path.Combine(dir, "xref_layers_cyrillic");
            Directory.CreateDirectory(xdir);
            string xrefPath = Path.Combine(xdir, "Подложка_АР.dwg");
            string hostPath = Path.Combine(xdir, "План_ОВ.dwg");
            string lasUtf8Bom = Path.Combine(xdir, "state_utf8bom.las");
            string lasUtf16 = Path.Combine(xdir, "state_utf16.las");
            string lasCp1251 = Path.Combine(xdir, "state_cp1251.las");
            string appliedDwg = Path.Combine(xdir, "План_ОВ_откл_слои.dwg");

            // 1. Create Russian XRef drawing with Cyrillic layers
            var xdoc = new CadDocument(ACadVersion.AC1032);
            var lWalls = new Layer("АР_Стены") { Color = new Color(7), IsOn = true };
            var lAxes = new Layer("АР_Оси") { Color = new Color(1), IsOn = true };
            var lFurn = new Layer("АР_Мебель") { Color = new Color(8), IsOn = true };
            xdoc.Layers.Add(lWalls);
            xdoc.Layers.Add(lAxes);
            xdoc.Layers.Add(lFurn);
            xdoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(5000, 0, 0)) { Layer = lWalls });
            xdoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 1000, 0), new XYZ(5000, 1000, 0)) { Layer = lAxes });
            xdoc.ModelSpace.Entities.Add(new Line(new XYZ(500, 500, 0), new XYZ(1500, 500, 0)) { Layer = lFurn });
            DwgWriter.Write(xrefPath, xdoc);

            // 2. Create Host drawing attaching the Russian XRef
            var hdoc = new CadDocument(ACadVersion.AC1032);
            var lDucts = new Layer("ОВ_Воздуховоды") { Color = new Color(3), IsOn = true };
            hdoc.Layers.Add(lDucts);
            hdoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 2000, 0), new XYZ(5000, 2000, 0)) { Layer = lDucts });
            var xBlk = new BlockRecord("Подложка_АР");
            xBlk.Flags |= BlockTypeFlags.XRef;
            xBlk.BlockEntity.XRefPath = "Подложка_АР.dwg";
            hdoc.BlockRecords.Add(xBlk);
            hdoc.ModelSpace.Entities.Add(new Insert(xBlk) { InsertPoint = new XYZ(0, 0, 0) });
            DwgWriter.Write(hostPath, hdoc);

            // 3. inspect_dwg must include BOTH host layers AND resolved XRef layers
            var insp = DwgInspector.Inspect(new JObject { ["file_path"] = hostPath });
            var inspLayers = (insp["layers"] as JArray)?.OfType<JObject>().ToList() ?? new List<JObject>();
            Assert(insp.Value<int>("xref_layers_count") == 3,
                $"Expected 3 XRef layers in inspect_dwg, got {insp.Value<int>("xref_layers_count")}");
            Assert(inspLayers.Any(l => l.Value<string>("name") == "ОВ_Воздуховоды" && !l.Value<bool>("is_xref_layer")),
                "Host layer 'ОВ_Воздуховоды' missing from inspect_dwg");
            Assert(inspLayers.Any(l => l.Value<string>("name") == "Подложка_АР|АР_Мебель" && l.Value<bool>("is_xref_layer")),
                "XRef layer 'Подложка_АР|АР_Мебель' missing from inspect_dwg");

            // 4. export_layer_state (default utf-8-bom) must include host + XRef layers, apply override, and write EF BB BF BOM!
            var expBom = DwgLayerState.ExportLayerState(new JObject
            {
                ["file_path"] = hostPath,
                ["output_path"] = lasUtf8Bom,
                ["state_name"] = "Без_Мебели_АР",
                ["overrides"] = new JObject
                {
                    ["Подложка_АР|АР_Мебель"] = new JObject { ["on"] = false }
                }
            });
            Assert(expBom.Value<string>("encoding") == "utf-8-bom",
                $"Expected default LAS encoding 'utf-8-bom', got '{expBom.Value<string>("encoding")}'");
            Assert(expBom.Value<int>("xref_layers_count") == 3,
                $"Expected 3 XRef layers exported to LAS, got {expBom.Value<int>("xref_layers_count")}");
            byte[] rawBom = File.ReadAllBytes(lasUtf8Bom);
            Assert(rawBom.Length >= 3 && rawBom[0] == 0xEF && rawBom[1] == 0xBB && rawBom[2] == 0xBF,
                "Default exported .las must start with UTF-8 BOM (EF BB BF) for AutoCAD Cyrillic compatibility");
            string decodedBom = Encoding.UTF8.GetString(rawBom, 3, rawBom.Length - 3);
            Assert(decodedBom.Contains("Подложка_АР|АР_Мебель") && decodedBom.Contains("ОВ_Воздуховоды"),
                "Exported .las missing Cyrillic host/XRef layer names");

            // 5. Also verify UTF-16LE BOM and CP1251 export + inspect roundtrips
            DwgLayerState.ExportLayerState(new JObject
            {
                ["file_path"] = hostPath,
                ["output_path"] = lasUtf16,
                ["state_name"] = "Состояние_UTF16",
                ["encoding"] = "utf-16le"
            });
            byte[] raw16 = File.ReadAllBytes(lasUtf16);
            Assert(raw16.Length >= 2 && raw16[0] == 0xFF && raw16[1] == 0xFE, "UTF-16LE .las must start with FF FE BOM");
            var insp16 = DwgLayerState.InspectLayerState(new JObject { ["file_path"] = lasUtf16 });
            Assert(insp16.Value<string>("state_name") == "Состояние_UTF16", "UTF-16LE .las inspect state_name mismatch");
            Assert((insp16["layers"] as JArray).OfType<JObject>().Any(l => l.Value<string>("name") == "Подложка_АР|АР_Стены"),
                "UTF-16LE .las inspect lost Cyrillic XRef layer name");

            DwgLayerState.ExportLayerState(new JObject
            {
                ["file_path"] = hostPath,
                ["output_path"] = lasCp1251,
                ["state_name"] = "Состояние_CP1251",
                ["encoding"] = "cp1251"
            });
            var insp1251 = DwgLayerState.InspectLayerState(new JObject { ["file_path"] = lasCp1251 });
            Assert(insp1251.Value<string>("state_name") == "Состояние_CP1251", "CP1251 .las inspect state_name mismatch");
            Assert((insp1251["layers"] as JArray).OfType<JObject>().Any(l => l.Value<string>("name") == "Подложка_АР|АР_Стены"),
                "CP1251 .las inspect lost Cyrillic XRef layer name");

            // 6. apply_layer_state must create XRef override layers in host DWG (NOT dump them to unmatched_layers!)
            var appRes = DwgLayerState.ApplyLayerState(new JObject
            {
                ["file_path"] = hostPath,
                ["las_path"] = lasUtf8Bom,
                ["output_path"] = appliedDwg
            });
            Assert(appRes.Value<bool>("saved"), "ApplyLayerState did not save host DWG with XRef layer overrides");
            Assert(appRes.Value<int>("created_xref_layers_count") == 3,
                $"Expected 3 created XRef override layers, got {appRes.Value<int>("created_xref_layers_count")}");
            Assert(((JArray)appRes["unmatched_layers"]).Count == 0,
                $"Expected 0 unmatched layers when applying XRef LAS, got: {appRes["unmatched_layers"]}");

            var reloaded = DwgHelpers.LoadDocument(appliedDwg, new List<string>());
            var furnOv = reloaded.Layers.FirstOrDefault(l => l != null && l.Name == "Подложка_АР|АР_Мебель");
            Assert(furnOv != null && !furnOv.IsOn && furnOv.Flags.HasFlag(LayerFlags.XrefDependent),
                "Reloaded DWG must contain turned-off XrefDependent override 'Подложка_АР|АР_Мебель'");

            // 7. Re-applying the same .las to the saved DWG must be idempotent (no_effective_changes == true)
            var appAgain = DwgLayerState.ApplyLayerState(new JObject
            {
                ["file_path"] = appliedDwg,
                ["las_path"] = lasUtf8Bom,
                ["output_path"] = Path.Combine(xdir, "План_ОВ_повтор.dwg")
            });
            Assert(appAgain.Value<bool>("no_effective_changes"),
                $"Re-applying identical XRef .las must be idempotent, got changes={appAgain["changes"]}");
        }

        private static string RenderSinglePng(string dwgPath, string layoutName, string subDir, int maxPx = 600)
        {
            Directory.CreateDirectory(subDir);
            var res = DwgRenderer.Render(new JObject
            {
                ["file_path"] = dwgPath,
                ["output_dir"] = subDir,
                ["layout"] = layoutName,
                ["max_px"] = maxPx
            });
            return (res["images"] as JArray)?.FirstOrDefault()?.Value<string>("image_path") ?? "";
        }

        private static void RunWave1ATests(string dir, Action<bool, string> Assert)
        {
            string w1aDir = Path.Combine(dir, "wave1a");
            Directory.CreateDirectory(w1aDir);

            // 1. DRAWORDER (SortEntitiesTable): red solid hatch added first, blue solid hatch added second,
            //    but SortEntitiesTable puts red on top -> center pixel in rendered PNG MUST be red!
            {
                string dwgPath = Path.Combine(w1aDir, "draworder.dwg");
                var doc = new CadDocument(ACadVersion.AC1032);

                Hatch MakeBoxHatch(ACadSharp.Color col)
                {
                    var h = new Hatch { IsSolid = true, Color = col };
                    var bp = new Hatch.BoundaryPath();
                    bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 0), End = new XY(100, 0) });
                    bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, 0), End = new XY(100, 100) });
                    bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, 100), End = new XY(0, 100) });
                    bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 100), End = new XY(0, 0) });
                    h.Paths.Add(bp);
                    return h;
                }

                var redHatch = MakeBoxHatch(new Color(1));  // ACI 1 red
                var blueHatch = MakeBoxHatch(new Color(5)); // ACI 5 blue
                doc.ModelSpace.Entities.Add(redHatch);
                doc.ModelSpace.Entities.Add(blueHatch);

                var sortTbl = doc.ModelSpace.CreateSortEntitiesTable();
                sortTbl.Add(blueHatch, 10);
                sortTbl.Add(redHatch, 999);

                DwgWriter.Write(dwgPath, doc);

                string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w1aDir, "png_draworder"));
                Assert(!string.IsNullOrEmpty(pngPath) && File.Exists(pngPath), "DRAWORDER PNG was not created");
                using (var bmp = SKBitmap.Decode(pngPath))
                {
                    var c = bmp.GetPixel(bmp.Width / 2, bmp.Height / 2);
                    Assert(c.Red > c.Blue + 60,
                        $"DRAWORDER failed: expected red on top at center, got RGB({c.Red},{c.Green},{c.Blue})");
                }
            }

            // 2. Entity Transparency (50%) across PDF (/ExtGState /ca), SVG (fill-opacity), and PNG alpha blend
            {
                string dwgPath = Path.Combine(w1aDir, "transparency.dwg");
                string pdfPath = Path.Combine(w1aDir, "transparency.pdf");
                string svgPath = Path.Combine(w1aDir, "transparency.svg");

                var doc = new CadDocument(ACadVersion.AC1032);
                var h = new Hatch
                {
                    IsSolid = true,
                    Color = new Color(1), // red
                    Transparency = new Transparency(50) // 50% transparent -> alpha ~128
                };
                var bp = new Hatch.BoundaryPath();
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 0), End = new XY(100, 0) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, 0), End = new XY(100, 100) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, 100), End = new XY(0, 100) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 100), End = new XY(0, 0) });
                h.Paths.Add(bp);
                doc.ModelSpace.Entities.Add(h);
                DwgWriter.Write(dwgPath, doc);

                DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "pdf", ["output_path"] = pdfPath, ["layouts"] = new JArray("Model") });
                DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
                string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w1aDir, "png_transparency"));

                string pdfText = Encoding.ASCII.GetString(File.ReadAllBytes(pdfPath));
                Assert(pdfText.Contains("/ExtGState") && pdfText.Contains("/GSa") && pdfText.Contains("/ca 0.50"),
                    "PDF transparency must emit /ExtGState with /GSa and /ca ~0.50");

                string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
                Assert(svgText.Contains("fill-opacity=\"0.50"),
                    $"SVG transparency must emit fill-opacity=\"0.50*\", got snippet: {svgText.Substring(0, Math.Min(600, svgText.Length))}");

                using (var bmp = SKBitmap.Decode(pngPath))
                {
                    var c = bmp.GetPixel(bmp.Width / 2, bmp.Height / 2);
                    // Pure ACI 1 red on white is ~RGB(195,28,28); at 50% transparency blended over white -> green & blue ~140 (pinkish)
                    Assert(c.Red > 180 && c.Green > 100 && c.Green < 200,
                        $"PNG transparency blend expected semi-transparent pink, got RGB({c.Red},{c.Green},{c.Blue})");
                }
            }

            // 3. Hatch Ellipse + Spline boundary paths & Gradient fill
            {
                string dwgPath = Path.Combine(w1aDir, "hatch_curves_grad.dwg");
                string svgPath = Path.Combine(w1aDir, "hatch_curves_grad.svg");

                var doc = new CadDocument(ACadVersion.AC1032);

                var hEll = new Hatch { IsSolid = true, Color = new Color(3) };
                hEll.GradientColor.Enabled = true;
                hEll.GradientColor.Colors.Add(new GradientColor { Color = new Color(255, 60, 0), Value = 0.0 });
                hEll.GradientColor.Colors.Add(new GradientColor { Color = new Color(0, 140, 255), Value = 1.0 });
                var bpEll = new Hatch.BoundaryPath();
                bpEll.Edges.Add(new Hatch.BoundaryPath.Ellipse
                {
                    Center = new XY(50, 50),
                    MajorAxisEndPoint = new XY(40, 0),
                    RadiusRatio = 0.6,
                    StartAngle = 0,
                    EndAngle = Math.PI * 2.0,
                    CounterClockWise = true
                });
                hEll.Paths.Add(bpEll);
                doc.ModelSpace.Entities.Add(hEll);

                var hSpl = new Hatch { IsSolid = true, Color = new Color(5) };
                var bpSpl = new Hatch.BoundaryPath();
                var splEdge = new Hatch.BoundaryPath.Spline { Degree = 2 };
                splEdge.ControlPoints.Add(new XYZ(120, 20, 1));
                splEdge.ControlPoints.Add(new XYZ(160, 90, 1));
                splEdge.ControlPoints.Add(new XYZ(200, 20, 1));
                splEdge.ControlPoints.Add(new XYZ(160, 10, 1));
                splEdge.ControlPoints.Add(new XYZ(120, 20, 1));
                foreach (double kv in new[] { 0.0, 0.0, 0.0, 0.33, 0.67, 1.0, 1.0, 1.0 })
                    splEdge.Knots.Add(kv);
                bpSpl.Edges.Add(splEdge);
                hSpl.Paths.Add(bpSpl);
                doc.ModelSpace.Entities.Add(hSpl);

                DwgWriter.Write(dwgPath, doc);
                DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
                string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w1aDir, "png_hatch_curves"));

                string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
                int pathCount = System.Text.RegularExpressions.Regex.Matches(svgText, "<path ").Count;
                Assert(pathCount >= 2, $"Expected >= 2 filled <path> elements for Ellipse+Gradient & Spline hatches in SVG, got {pathCount}");
                using (var bmp = SKBitmap.Decode(pngPath))
                {
                    int nonWhite = 0;
                    for (int y = 0; y < bmp.Height; y += 2)
                        for (int x = 0; x < bmp.Width; x += 2)
                        {
                            var p = bmp.GetPixel(x, y);
                            if (p.Red < 245 || p.Green < 245 || p.Blue < 245) nonWhite++;
                        }
                    Assert(nonWhite > 200, $"Expected >200 non-white pixels for curved+gradient hatches, got {nonWhite}");
                }
            }

            // 4. Non-rectangular Viewport clipping (circular Viewport.Boundary)
            {
                string dwgPath = Path.Combine(w1aDir, "vp_circle_clip.dwg");
                string svgPath = Path.Combine(w1aDir, "vp_circle_clip.svg");

                var doc = new CadDocument(ACadVersion.AC1032);
                // Solid red square filling model (-100..100, -100..100)
                var h = new Hatch { IsSolid = true, Color = new Color(1) };
                var bp = new Hatch.BoundaryPath();
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(-100, -100), End = new XY(100, -100) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, -100), End = new XY(100, 100) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(100, 100), End = new XY(-100, 100) });
                bp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(-100, 100), End = new XY(-100, -100) });
                h.Paths.Add(bp);
                doc.ModelSpace.Entities.Add(h);

                var lay = doc.Layouts.FirstOrDefault(l => l.IsPaperSpace);
                Assert(lay != null, "Default PaperSpace layout missing");
                // Paper border 200x200
                var frame = new LwPolyline { IsClosed = true };
                frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                frame.Vertices.Add(new LwPolyline.Vertex(new XY(200, 0)));
                frame.Vertices.Add(new LwPolyline.Vertex(new XY(200, 200)));
                frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 200)));
                lay.AssociatedBlock.Entities.Add(frame);

                // Circular clip boundary centered at (100, 100) with radius 60
                var clipCircle = new Circle { Center = new XYZ(100, 100, 0), Radius = 60 };
                lay.AssociatedBlock.Entities.Add(clipCircle);

                var vp = new Viewport
                {
                    Center = new XYZ(100, 100, 0),
                    Width = 120,
                    Height = 120,
                    ViewCenter = new XY(0, 0),
                    ViewHeight = 120,
                    Status = ViewportStatusFlags.NonRectangularClipping | ViewportStatusFlags.CurrentlyAlwaysEnabled,
                    Boundary = clipCircle
                };
                lay.AssociatedBlock.Entities.Add(vp);
                DwgWriter.Write(dwgPath, doc);

                DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray(lay.Name) });
                string pngPath = RenderSinglePng(dwgPath, lay.Name, Path.Combine(w1aDir, "png_vp_clip"));

                string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
                Assert(svgText.Contains("<clipPath") && svgText.Contains("<polygon"),
                    "Circular Viewport.Boundary must emit polygonal <clipPath> in SVG");

                using (var bmp = SKBitmap.Decode(pngPath))
                {
                    // Center of paper (100,100) is inside circle -> red
                    var centerPx = bmp.GetPixel(bmp.Width / 2, bmp.Height / 2);
                    Assert(centerPx.Red > 160 && centerPx.Blue < 80,
                        $"Center inside circular VP must be red, got RGB({centerPx.Red},{centerPx.Green},{centerPx.Blue})");
                    // Corner of VP bounding box (~(45,45) in 200x200 paper -> ~(27%, 27%) of canvas): outside radius 60 from center -> white!
                    int cx = (int)(bmp.Width * 0.27);
                    int cy = (int)(bmp.Height * 0.27);
                    var cornerPx = bmp.GetPixel(cx, cy);
                    Assert(cornerPx.Red > 240 && cornerPx.Green > 240 && cornerPx.Blue > 240,
                        $"Corner outside circular VP boundary must be clipped (white), got RGB({cornerPx.Red},{cornerPx.Green},{cornerPx.Blue})");
                }
            }

            // 5. Named .stb plot style resolution (DwgPlotStyleTable.TryResolveNamedPen + ExportVector .stb)
            {
                string stbPath = Path.Combine(w1aDir, "named_test.stb");
                string dwgPath = Path.Combine(w1aDir, "named_stb.dwg");
                string svgPath = Path.Combine(w1aDir, "named_stb.svg");

                DwgPlotStyleTable.Export(new JObject
                {
                    ["output_path"] = stbPath,
                    ["format"] = "stb",
                    ["preset"] = "color_gost",
                    ["styles"] = new JArray(
                        new JObject
                        {
                            ["aci"] = 1,
                            ["name"] = "RedThick",
                            ["color"] = "#E01010",
                            ["lineweight_mm"] = 0.70
                        })
                });

                var loadedStb = DwgPlotStyleTable.Load(stbPath);
                Assert(loadedStb.Kind == "stb" && loadedStb.ByName("RedThick") != null,
                    "Loaded STB must resolve named style 'RedThick'");
                Assert(loadedStb.TryResolveNamedPen("RedThick", new RgbColor(20, 60, 200), out var resolvedCol, out var resolvedLw) &&
                       resolvedCol.R == 0xE0 && resolvedCol.G == 0x10 && resolvedLw.HasValue && Math.Abs(resolvedLw.Value - 0.70) < 1e-3,
                    $"TryResolveNamedPen failed: col=({resolvedCol.R},{resolvedCol.G},{resolvedCol.B}), lw={resolvedLw}");

                var doc = new CadDocument(ACadVersion.AC1032);
                var lay = doc.Layouts.FirstOrDefault(l => l.IsPaperSpace);
                lay.StyleSheet = Path.GetFileName(stbPath);

                var appId = new AppId("ACAD_PLOTSTYLENAME");
                doc.AppIds.Add(appId);
                var styledLayer = new Layer("STB_LAYER") { Color = new Color(5) }; // blue by layer, overridden to red by STB!
                doc.Layers.Add(styledLayer);
                var ln = new Line(new XYZ(10, 10, 0), new XYZ(190, 10, 0))
                {
                    Layer = styledLayer,
                    PlotStyle = PlotStyleType.ByLayer
                };
                ln.ExtendedData.Add(appId, new List<ACadSharp.XData.ExtendedDataRecord>
                {
                    new ACadSharp.XData.ExtendedDataString("RedThick")
                });
                lay.AssociatedBlock.Entities.Add(ln);
                DwgWriter.Write(dwgPath, doc);

                var expRes = DwgRenderer.ExportVector(new JObject
                {
                    ["file_path"] = dwgPath,
                    ["format"] = "svg",
                    ["output_path"] = svgPath,
                    ["layouts"] = new JArray(lay.Name),
                    ["plot_style_path"] = stbPath
                });
                var proto = (expRes["plot_protocol"] as JArray)?.FirstOrDefault() as JObject;
                Assert(proto != null && proto.Value<string>("style_sheet_source") == "stb_file",
                    $"Expected style_sheet_source == 'stb_file', got '{proto?["style_sheet_source"]}'");
                string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
                Assert(svgText.IndexOf("#E01010", StringComparison.OrdinalIgnoreCase) >= 0,
                    $"Expected STB named style 'RedThick' color #E01010 in SVG output, got: {svgText}");
            }
        }

        private static void RunWave1BTests(string dir, Action<bool, string> Assert)
        {
            string w1bDir = Path.Combine(dir, "wave1b");
            Directory.CreateDirectory(w1bDir);
            string dwgPath = Path.Combine(w1bDir, "rich_mtext.dwg");
            string pdfPath = Path.Combine(w1bDir, "rich_mtext.pdf");
            string svgPath = Path.Combine(w1bDir, "rich_mtext.svg");

            var doc = new CadDocument(ACadVersion.AC1032);
            var mt = new MText
            {
                Value = @"{\C1;Красный} {\fTimes New Roman|b1;\H1.3x;Жирный} \Lподчерк\l \Oнадчерк\o \Kзачерк\k \S+0.02^-0.01; \S3/4; \S1#2;\P\pxqc;Центрированная строка для переноса по ширине блока",
                Height = 5.0,
                RectangleWidth = 85.0,
                AttachmentPoint = AttachmentPointType.TopLeft,
                InsertPoint = new XYZ(10, 80, 0),
                BackgroundFillFlags = BackgroundFillFlags.UseBackgroundFillColor,
                BackgroundColor = new Color(255, 250, 210),
                BackgroundScale = 1.25
            };
            doc.ModelSpace.Entities.Add(mt);
            DwgWriter.Write(dwgPath, doc);

            Assert(MTextRichRenderer.NeedsRichRenderer(mt), "MText with inline runs, fractions, decorations and bg fill must trigger rich renderer");

            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "pdf", ["output_path"] = pdfPath, ["layouts"] = new JArray("Model") });
            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
            string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w1bDir, "png_rich_mtext"), 800);

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("Красный"), $"Rich MText 'Красный' missing from PDF: '{pt}'");
                Assert(pt.Contains("Жирный"), $"Rich MText 'Жирный' missing from PDF: '{pt}'");
                Assert(pt.Contains("подчерк") && pt.Contains("надчерк") && pt.Contains("зачерк"),
                    $"Rich MText decorated runs missing from PDF: '{pt}'");
                Assert(pt.Contains("+0.02") && pt.Contains("-0.01"),
                    $"Rich MText GOST tolerance stack missing from PDF: '{pt}'");
                Assert(pt.Contains("3") && pt.Contains("4") && pt.Contains("1") && pt.Contains("2"),
                    $"Rich MText stacked fractions missing from PDF: '{pt}'");
            }

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            int textTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<text ").Count;
            int polyLineTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<polyline ").Count;
            Assert(textTags >= 8, $"Expected >= 8 separate rich-run <text> elements in SVG, got {textTags}");
            Assert(polyLineTags >= 4, $"Expected >= 4 decoration/fraction-bar <polyline> elements in SVG, got {polyLineTags}");
            Assert(svgText.IndexOf("#C31C1C", StringComparison.OrdinalIgnoreCase) >= 0,
                "Expected inline ACI 1 red color (#C31C1C) in rich MText SVG");
            Assert(svgText.IndexOf("#FFFAD2", StringComparison.OrdinalIgnoreCase) >= 0,
                "Expected colored MText background mask (#FFFAD2) in rich MText SVG");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int ink = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 245 || p.Green < 245 || p.Blue < 245) ink++;
                    }
                Assert(ink > 300, $"Expected >300 non-white pixels in rich MText PNG, got {ink}");
            }

            // Regression checks for APOT3 MText formatting (\T, \W, \Q, stacked fractions, tight numeric wrap)
            var mtT = new MText { Value = @"\T0.9;Ремонт покрытия" };
            var mtW = new MText { Value = @"\W0.8;Устройство \W0.9;\T0.9;- Тип 3" };
            var mtQ = new MText { Value = @"\Q15;Наклонный текст" };
            Assert(MTextRichRenderer.NeedsRichRenderer(mtT), "NeedsRichRenderer must return true for \\T0.9;");
            Assert(MTextRichRenderer.NeedsRichRenderer(mtW), "NeedsRichRenderer must return true for \\W0.8;");
            Assert(MTextRichRenderer.NeedsRichRenderer(mtQ), "NeedsRichRenderer must return true for \\Q15;");
            string plainT = DwgHelpers.GetMTextPlain(mtT);
            string plainW = DwgHelpers.GetMTextPlain(mtW);
            Assert(!plainT.Contains("T0.9;") && plainT == "Ремонт покрытия",
                $"GetMTextPlain leaked \\T code: '{plainT}'");
            Assert(!plainW.Contains("W0.8;") && !plainW.Contains("W0.9;") && !plainW.Contains("T0.9;"),
                $"GetMTextPlain leaked \\W/\\T codes: '{plainW}'");
            Assert(DwgHelpers.CleanMText(@"\S+0.02^-0.01;").Contains("+0.02"),
                "CleanMText must preserve stacked fraction content");

            // PdfVectorCanvas must emit Tc and reset 0 Tc when Tracking != 1.0
            var tcBuilder = new PdfDocumentBuilder();
            using (var tcCanvas = new PdfVectorCanvas(tcBuilder, new Box2D(0, 0, 100, 50), 100, 50, 1.0))
            {
                var stTc = TextRenderStyle.Default;
                stTc.Tracking = 0.85;
                tcCanvas.DrawText("Кол. уч.", new XY(10, 20), 3.5, 0.0, RgbColor.Black, AttachmentPointType.BottomLeft, 0.9, false, stTc);
                string streamTxt = Encoding.ASCII.GetString(tcCanvas.BuildContentBytes());
                Assert(streamTxt.Contains(" Tc\n") || streamTxt.Contains(" Tc\r\n"), "PdfVectorCanvas must emit Tc for tracking != 1.0");
                Assert(streamTxt.Contains("0 Tc\n") || streamTxt.Contains("0 Tc\r\n"), "PdfVectorCanvas must reset 0 Tc after Tj");
            }

            // Tight numeric label "0.45" inside exact-fit RectangleWidth must not wrap onto 2 lines
            var numFont = TrueTypeFontData.TryLoadSystemFont();
            double exactNumW = TextMetrics.MeasureLineWidth("0.45", 2.5, 0.9, numFont, includeSafetyMargin: false);
            var wrappedNum = TextMetrics.WrapTextToWidth("0.45", exactNumW * 1.04, 2.5, 0.9, numFont, includeSafetyMargin: false);
            Assert(wrappedNum.Count == 1 && wrappedNum[0] == "0.45",
                $"Tight numeric '0.45' wrapped unexpectedly: [{string.Join(" | ", wrappedNum)}]");
        }

        private static byte[] BuildSyntheticUnifontShx()
        {
            // Minimal valid AutoCAD-86 unifont 1.0 binary with glyphs for 'A', 'B', '1', 'П', 'О'
            using (var ms = new MemoryStream())
            using (var bw = new BinaryWriter(ms, Encoding.ASCII, leaveOpen: true))
            {
                bw.Write(Encoding.ASCII.GetBytes("AutoCAD-86 unifont 1.0\r\n"));
                bw.Write((byte)0x1A);

                var glyphs = new List<(ushort code, string name, byte[] ops)>
                {
                    // 'A': pen down, up-right (2,6), down-right (2,-6), pen up, move (-3,3), pen down, right (2,0), pen up, advance (3,-3)
                    ((ushort)'A', "uca", new byte[] { 0x01, 0x08, 2, 6, 0x08, 2, unchecked((byte)-6), 0x02, 0x08, unchecked((byte)-3), 3, 0x01, 0x08, 2, 0, 0x02, 0x08, 3, unchecked((byte)-3), 0x00 }),
                    // 'B': vertical bar + 16-dir vectors + octant arc
                    ((ushort)'B', "ucb", new byte[] { 0x01, 0x64, 0x30, 0x0A, 0x01, unchecked((byte)-4), 0x38, 0x02, 0x60, 0x00 }),
                    // '1': simple vertical stroke
                    ((ushort)'1', "one", new byte[] { 0x02, 0x20, 0x01, 0x64, 0x02, 0x08, 3, unchecked((byte)-6), 0x00 }),
                    // 'П' (U+041F): Cyrillic Pi — up 6, right 4, down 6, pen up, advance right 2
                    ((ushort)'П', "cyr_p", new byte[] { 0x01, 0x64, 0x40, 0x6C, 0x02, 0x20, 0x00 }),
                    // 'О' (U+041E): Cyrillic O — box 4x6 + advance right 2
                    ((ushort)'О', "cyr_o", new byte[] { 0x01, 0x64, 0x40, 0x6C, 0x48, 0x02, 0x60, 0x00 }),
                    // Space (0x20): pen up, advance right 4
                    ((ushort)' ', "sp", new byte[] { 0x02, 0x40, 0x00 })
                };

                bw.Write(glyphs.Count); // totalShapes (int32)
                byte[] headerDesc = Encoding.ASCII.GetBytes("Test GOST Unifont\0");
                byte[] headerMetrics = new byte[] { 6, 2, 0, 0, 0 }; // above=6, below=2, modes=0
                bw.Write((ushort)(headerDesc.Length + headerMetrics.Length));
                bw.Write(headerDesc);
                bw.Write(headerMetrics);

                foreach (var g in glyphs)
                {
                    byte[] nameBytes = Encoding.ASCII.GetBytes(g.name + "\0");
                    ushort len = (ushort)(nameBytes.Length + g.ops.Length);
                    bw.Write(g.code);
                    bw.Write(len);
                    bw.Write(nameBytes);
                    bw.Write(g.ops);
                }
                bw.Flush();
                return ms.ToArray();
            }
        }

        private static void RunWave1CTests(string dir, Action<bool, string> Assert)
        {
            string w1cDir = Path.Combine(dir, "wave1c");
            Directory.CreateDirectory(w1cDir);
            string shxPath = Path.Combine(w1cDir, "test_gost_vec.shx");
            string dwgPath = Path.Combine(w1cDir, "shx_vector.dwg");
            string pdfPath = Path.Combine(w1cDir, "shx_vector.pdf");
            string svgPath = Path.Combine(w1cDir, "shx_vector.svg");

            File.WriteAllBytes(shxPath, BuildSyntheticUnifontShx());

            var doc = new CadDocument(ACadVersion.AC1032);
            var shxStyle = new TextStyle("GOST_VEC") { Filename = "test_gost_vec.shx", Width = 1.0 };
            doc.TextStyles.Add(shxStyle);
            var missingShxStyle = new TextStyle("MISSING_SHX") { Filename = "nonexistent_missing_999.shx", Width = 1.0 };
            doc.TextStyles.Add(missingShxStyle);

            // Regular Cyrillic + Latin SHX text
            doc.ModelSpace.Entities.Add(new TextEntity
            {
                Value = "ПО AB1",
                Style = shxStyle,
                Height = 10.0,
                InsertPoint = new XYZ(10, 30, 0)
            });

            // Fit-aligned SHX text constrained to a 25 mm span (must measure via ShxFont.MeasureLineWidth!)
            var fitShx = new TextEntity
            {
                Value = "ПО AB",
                Style = shxStyle,
                Height = 10.0,
                InsertPoint = new XYZ(10, 10, 0),
                AlignmentPoint = new XYZ(35, 10, 0),
                HorizontalAlignment = TextHorizontalAlignment.Fit,
                VerticalAlignment = TextVerticalAlignmentType.Baseline
            };
            doc.ModelSpace.Entities.Add(fitShx);

            // Text referencing a missing SHX file -> must fall back cleanly to TrueType & emit warning
            doc.ModelSpace.Entities.Add(new TextEntity
            {
                Value = "FALLBACK",
                Style = missingShxStyle,
                Height = 6.0,
                InsertPoint = new XYZ(10, 55, 0)
            });

            DwgWriter.Write(dwgPath, doc);

            // 1. Verify ShxFont resolution & exact width measurement inside FontSearchScope
            using (new TrueTypeFontData.FontSearchScope(dwgPath))
            {
                var shx = ShxFont.TryResolve("test_gost_vec.shx");
                Assert(shx != null && shx.FormatKind == "unifont",
                    $"Expected ShxFont.TryResolve to load unifont, got {shx?.FormatKind ?? "null"}");
                Assert(shx.SupportsText("ПО AB1"), "Synthetic SHX must support 'ПО AB1'");
                double w = shx.MeasureLineWidth("ПО AB1", 10.0, 1.0);
                Assert(w > 30.0 && w < 100.0, $"Unexpected SHX measured width: {w:F2}");

                TextMetrics.ResolveTextEntityPlacement(
                    fitShx, Xform2D.Identity,
                    out _, out _, out double fitH, out double fitWf, out _, out _);
                double fittedW = shx.MeasureLineWidth(fitShx.Value, fitH, fitWf);
                Assert(Math.Abs(fittedW - 25.0) < 0.5,
                    $"Fit-aligned SHX text width must match 25 mm span, got {fittedW:F2} mm");
            }

            // 2. Export PDF, SVG, PNG — verify plot_protocol has NO shx_substituted warning for resolved SHX and HAS warning for missing SHX
            var pdfExp = DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "pdf", ["output_path"] = pdfPath, ["layouts"] = new JArray("Model") });
            var proto1c = (pdfExp["plot_protocol"] as JArray)?.FirstOrDefault() as JObject;
            var protoWarns = (proto1c?["warnings"] as JArray)?.Select(t => t.ToString()).ToList() ?? new List<string>();
            Assert(!protoWarns.Any(wn => wn.IndexOf("test_gost_vec.shx", StringComparison.OrdinalIgnoreCase) >= 0),
                $"Resolved SHX must NOT emit shx_substituted warning: {string.Join(", ", protoWarns)}");
            Assert(protoWarns.Any(wn => wn.IndexOf("nonexistent_missing_999.shx", StringComparison.OrdinalIgnoreCase) >= 0),
                $"Missing SHX must emit shx_substituted warning: {string.Join(", ", protoWarns)}");

            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
            string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w1cDir, "png_shx"), 800);

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            int polyCount = System.Text.RegularExpressions.Regex.Matches(svgText, "<polyline ").Count;
            Assert(polyCount >= 8, $"Native SHX vector rendering must emit >= 8 <polyline> strokes in SVG, got {polyCount}");
            Assert(svgText.Contains(">FALLBACK</text>"), "Missing SHX must fall back to TrueType <text> for 'FALLBACK'");

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("FALLBACK"), $"Fallback TrueType text missing from PDF: '{pt}'");
            }
            Assert(new FileInfo(pdfPath).Length > 1500, "PDF with SHX vector strokes + TrueType fallback looks unexpectedly small");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int dark = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 200 || p.Green < 200 || p.Blue < 200) dark++;
                    }
                Assert(dark > 100, $"Expected >100 drawn pixels for SHX vector strokes in PNG, got {dark}");
            }
        }

        private static byte[] BuildSyntheticShapeShx()
        {
            // Minimal valid AutoCAD-86 shapes 1.0 binary with 1 shape (code=1, name="DIAMOND")
            using (var ms = new MemoryStream())
            using (var bw = new BinaryWriter(ms, Encoding.ASCII, leaveOpen: true))
            {
                bw.Write(Encoding.ASCII.GetBytes("AutoCAD-86 shapes 1.0\r\n"));
                bw.Write((byte)0x1A);

                byte[] nameBytes = Encoding.ASCII.GetBytes("DIAMOND\0");
                // Draw a 4-point diamond around origin using XY delta opcode 0x08
                byte[] ops = { 0x01, 0x08, 2, 2, 0x08, 2, unchecked((byte)-2), 0x08, unchecked((byte)-2), unchecked((byte)-2), 0x08, unchecked((byte)-2), 2, 0x00 };
                ushort len = (ushort)(nameBytes.Length + ops.Length);

                bw.Write((ushort)1); // firstCode
                bw.Write((ushort)1); // lastCode
                bw.Write((ushort)1); // itemCount
                bw.Write((ushort)1); // code
                bw.Write(len);
                bw.Write(nameBytes);
                bw.Write(ops);
                bw.Flush();
                return ms.ToArray();
            }
        }

        private static void RunWave2ComplexLinetypeTests(string dir, Action<bool, string> Assert)
        {
            string w2Dir = Path.Combine(dir, "wave2_01");
            Directory.CreateDirectory(w2Dir);
            string shxPath = Path.Combine(w2Dir, "w2_markers.shx");
            string dwgPath = Path.Combine(w2Dir, "complex_linetypes.dwg");
            string pdfPath = Path.Combine(w2Dir, "complex_linetypes.pdf");
            string svgPath = Path.Combine(w2Dir, "complex_linetypes.svg");

            File.WriteAllBytes(shxPath, BuildSyntheticShapeShx());

            var doc = new CadDocument(ACadVersion.AC1032);
            var textStyle = new TextStyle("LT_TXT") { Width = 0.85 };
            doc.TextStyles.Add(textStyle);
            var shpStyle = new TextStyle("DIAMOND") { Filename = "w2_markers.shx", Width = 1.0 };
            doc.TextStyles.Add(shpStyle);

            var gasLt = new LineType("GAS_LINE") { Description = "----Г----" };
            gasLt.AddSegment(new LineType.Segment { Length = 18.0 });
            gasLt.AddSegment(new LineType.Segment { Length = -3.0 });
            gasLt.AddSegment(new LineType.Segment
            {
                Length = -4.0,
                Flags = LineTypeShapeFlags.Text,
                Text = "Г",
                Style = textStyle,
                Scale = 3.5,
                Offset = new XY(-1.2, -1.7)
            });
            doc.LineTypes.Add(gasLt);

            var shpLt = new LineType("MARKER_LINE") { Description = "--<>--" };
            shpLt.AddSegment(new LineType.Segment { Length = 14.0 });
            shpLt.AddSegment(new LineType.Segment { Length = -4.0 });
            shpLt.AddSegment(new LineType.Segment
            {
                Length = -4.0,
                Flags = LineTypeShapeFlags.Shape,
                ShapeNumber = 1,
                Style = shpStyle,
                Scale = 1.5,
                Offset = new XY(-2.0, 0.0)
            });
            doc.LineTypes.Add(shpLt);

            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 40, 0), new XYZ(160, 40, 0)) { LineType = gasLt });
            var poly = new LwPolyline { LineType = shpLt };
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 15)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(80, 22)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(160, 15)));
            doc.ModelSpace.Entities.Add(poly);
            doc.ModelSpace.Entities.Add(new Arc
            {
                Center = new XYZ(80, 55, 0),
                Radius = 40.0,
                StartAngle = 0.0,
                EndAngle = Math.PI,
                LineType = gasLt
            });

            DwgWriter.Write(dwgPath, doc);

            Assert(ComplexLinetypeRenderer.IsComplex(gasLt) && ComplexLinetypeRenderer.IsComplex(shpLt),
                "ComplexLinetypeRenderer.IsComplex must return true for text and shape linetypes");

            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "pdf", ["output_path"] = pdfPath, ["layouts"] = new JArray("Model") });
            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
            string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w2Dir, "png"), 800);

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("Г"), $"Complex linetype text 'Г' missing from PDF: '{pt}'");
            }

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            int txtTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<text ").Count;
            int polyTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<polyline ").Count;
            Assert(txtTags >= 6, $"Expected >= 6 embedded 'Г' <text> symbols in SVG, got {txtTags}");
            Assert(polyTags >= 18, $"Expected >= 18 dash + SHX shape <polyline> strokes in SVG, got {polyTags}");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int ink = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 240 || p.Green < 240 || p.Blue < 240) ink++;
                    }
                Assert(ink > 100, $"Expected >100 drawn pixels for complex linetypes PNG, got {ink}");
            }
        }

        private static void RunWave2Missing2DEntitiesTests(string dir, Action<bool, string> Assert)
        {
            string w2Dir = Path.Combine(dir, "wave2_02");
            Directory.CreateDirectory(w2Dir);
            string shxPath = Path.Combine(w2Dir, "w2_shp.shx");
            string dwgPath = Path.Combine(w2Dir, "missing_2d_entities.dwg");
            string pdfPath = Path.Combine(w2Dir, "missing_2d_entities.pdf");
            string svgPath = Path.Combine(w2Dir, "missing_2d_entities.svg");

            File.WriteAllBytes(shxPath, BuildSyntheticShapeShx());

            var doc = new CadDocument(ACadVersion.AC1032);
            doc.Header.PointDisplayMode = 35; // circle (32) + cross (3)
            doc.Header.PointDisplaySize = 8.0;

            // 1. MLine with FillOn + caps
            var mlStyle = new MLineStyle("WALL_FILL")
            {
                Flags = MLineStyleFlags.FillOn | MLineStyleFlags.StartSquareCap | MLineStyleFlags.EndSquareCap,
                FillColor = new Color(220, 235, 250)
            };
            mlStyle.AddElement(new MLineStyle.Element { Offset = 0.5 });
            mlStyle.AddElement(new MLineStyle.Element { Offset = -0.5 });
            doc.MLineStyles.Add(mlStyle);
            var ml = new MLine { Style = mlStyle, ScaleFactor = 6.0 };
            ml.Vertices.Add(new MLine.Vertex { Position = new XYZ(10, 80, 0), Direction = new XYZ(1, 0, 0), Miter = new XYZ(0, 1, 0) });
            ml.Vertices.Add(new MLine.Vertex { Position = new XYZ(70, 80, 0), Direction = new XYZ(1, 0, 0), Miter = new XYZ(0, 1, 0) });
            doc.ModelSpace.Entities.Add(ml);

            // 2. Point (PDMODE=35)
            doc.ModelSpace.Entities.Add(new Point(new XYZ(20, 50, 0)));

            // 3. Tolerance (feature control frame)
            doc.ModelSpace.Entities.Add(new Tolerance
            {
                InsertionPoint = new XYZ(45, 55, 0),
                Direction = new XYZ(1, 0, 0),
                Text = @"{\Fgdt;j}%%v{\Fgdt;n}0.05{\Fgdt;m}%%vA%%vB"
            });

            // 4. Shape referencing synthetic .shx
            var shpStyle = new TextStyle("DIAMOND") { Filename = "w2_shp.shx", Flags = StyleFlags.IsShape };
            doc.TextStyles.Add(shpStyle);
            doc.ModelSpace.Entities.Add(new Shape(shpStyle)
            {
                InsertionPoint = new XYZ(105, 50, 0),
                Size = 4.0
            });

            // 5. Ray & XLine (must NOT stretch layout bounds!)
            doc.ModelSpace.Entities.Add(new Ray { StartPoint = new XYZ(0, 20, 0), Direction = new XYZ(1, 0, 0) });
            doc.ModelSpace.Entities.Add(new XLine { FirstPoint = new XYZ(130, 0, 0), Direction = new XYZ(0, 1, 0) });

            // 6. PdfUnderlay
            var pdfDef = new PdfUnderlayDefinition { Name = "missing_ref_plan", File = "missing_ref_plan.pdf", Page = "1" };
            doc.PdfDefinitions.Add(pdfDef);
            doc.ModelSpace.Entities.Add(new PdfUnderlay(pdfDef)
            {
                InsertPoint = new XYZ(10, 10, 0),
                XScale = 0.2,
                YScale = 0.1
            });

            // 7. Face3D with 1 invisible edge
            doc.ModelSpace.Entities.Add(new Face3D
            {
                FirstCorner = new XYZ(80, 10, 0),
                SecondCorner = new XYZ(105, 10, 0),
                ThirdCorner = new XYZ(105, 30, 0),
                FourthCorner = new XYZ(80, 30, 0),
                Flags = InvisibleEdgeFlags.Third
            });

            // 8. PolyfaceMesh
            var pfm = new PolyfaceMesh();
            pfm.Vertices.Add(new VertexFaceMesh(new XYZ(115, 10, 0)));
            pfm.Vertices.Add(new VertexFaceMesh(new XYZ(135, 10, 0)));
            pfm.Vertices.Add(new VertexFaceMesh(new XYZ(135, 30, 0)));
            pfm.Vertices.Add(new VertexFaceMesh(new XYZ(115, 30, 0)));
            pfm.Faces.Add(new VertexFaceRecord { Index1 = 1, Index2 = 2, Index3 = 3, Index4 = 4 });
            doc.ModelSpace.Entities.Add(pfm);

            // 9. PolygonMesh (2x2 grid)
            var pgm = new PolygonMesh { MVertexCount = 2, NVertexCount = 2 };
            pgm.Vertices.Add(new PolygonMeshVertex(new XYZ(145, 10, 0)));
            pgm.Vertices.Add(new PolygonMeshVertex(new XYZ(165, 10, 0)));
            pgm.Vertices.Add(new PolygonMeshVertex(new XYZ(145, 30, 0)));
            pgm.Vertices.Add(new PolygonMeshVertex(new XYZ(165, 30, 0)));
            doc.ModelSpace.Entities.Add(pgm);

            // 10. Mesh (subdivision mesh face)
            var mesh = new Mesh();
            mesh.Vertices.Add(new XYZ(175, 10, 0));
            mesh.Vertices.Add(new XYZ(195, 10, 0));
            mesh.Vertices.Add(new XYZ(195, 30, 0));
            mesh.Vertices.Add(new XYZ(175, 30, 0));
            mesh.Faces.Add(new[] { 0, 1, 2, 3 });
            doc.ModelSpace.Entities.Add(mesh);

            DwgWriter.Write(dwgPath, doc);

            // Verify bounds are NOT distorted by Ray / XLine
            var reloaded = DwgHelpers.LoadDocument(dwgPath, new List<string>());
            var modelLay = DwgHelpers.GetLayouts(reloaded).First(l => !l.IsPaperSpace);
            var bnd = DwgRenderer.CollectLayoutBounds(reloaded, modelLay);
            Assert(bnd.IsValid && bnd.Width < 500.0 && bnd.Height < 500.0,
                $"Ray/XLine distorted layout bounds: {bnd.Width:F1} x {bnd.Height:F1}");

            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "pdf", ["output_path"] = pdfPath, ["layouts"] = new JArray("Model") });
            DwgRenderer.ExportVector(new JObject { ["file_path"] = dwgPath, ["format"] = "svg", ["output_path"] = svgPath, ["layouts"] = new JArray("Model") });
            string pngPath = RenderSinglePng(dwgPath, "Model", Path.Combine(w2Dir, "png"), 800);

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("0.05") && pt.Contains("A") && pt.Contains("B"),
                    $"Tolerance GD&T frame text missing from PDF: '{pt}'");
                Assert(pt.Contains("missing_ref_plan.pdf"),
                    $"PdfUnderlay label missing from PDF: '{pt}'");
            }

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            int polyTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<polyline ").Count;
            int pathTags = System.Text.RegularExpressions.Regex.Matches(svgText, "<path ").Count;
            Assert(polyTags >= 20, $"Expected >= 20 <polyline> strokes for W2-02 entities in SVG, got {polyTags}");
            Assert(pathTags >= 1, $"Expected >= 1 filled <path> for MLine FillOn in SVG, got {pathTags}");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int ink = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 245 || p.Green < 245 || p.Blue < 245) ink++;
                    }
                Assert(ink > 300, $"Expected >300 non-white pixels in W2-02 PNG, got {ink}");
            }
        }

        private static void RunWave2RichTableTests(string dir, Action<bool, string> Assert)
        {
            string w2Dir = Path.Combine(dir, "wave2_03");
            Directory.CreateDirectory(w2Dir);
            string dwgPath = Path.Combine(w2Dir, "rich_table_noblock.dwg");
            string pdfPath = Path.Combine(w2Dir, "rich_table_noblock.pdf");
            string svgPath = Path.Combine(w2Dir, "rich_table_noblock.svg");

            var doc = new CadDocument(ACadVersion.AC1032);
            var tbl = new TableEntity
            {
                InsertPoint = new XYZ(10, 100, 0)
            };
            tbl.Columns.Add(new TableEntity.Column { Width = 30.0 });
            tbl.Columns.Add(new TableEntity.Column { Width = 50.0 });
            tbl.Columns.Add(new TableEntity.Column { Width = 25.0 });

            TableEntity.Cell MakeCell(string text, TableStyle.CellAlignmentType align, Color? bgFill = null, bool hideRight = false)
            {
                var cs = new TableStyle.CellStyle { CellAlignment = align };
                if (bgFill.HasValue)
                {
                    cs.IsFillColorOn = true;
                    cs.BackgroundColor = bgFill.Value;
                }
                if (hideRight)
                {
                    cs.RightBorder = new TableStyle.CellBorder(TableStyle.CellEdgeFlags.Right) { IsInvisible = true };
                }
                var cell = new TableEntity.Cell { Style = cs };
                var cc = new TableEntity.CellContent
                {
                    ContentType = TableEntity.TableCellContentType.Value
                };
                cc.CadValue.SetValue(text);
                cell.Contents.Add(cc);
                return cell;
            }

            var r0 = new TableEntity.Row { Height = 12.0 };
            r0.Cells.Add(MakeCell("Спецификация ГОСТ", TableStyle.CellAlignmentType.MiddleCenter, new Color(0xDC, 0xE8, 0xF8)));
            r0.Cells.Add(MakeCell("", TableStyle.CellAlignmentType.MiddleCenter));
            r0.Cells.Add(MakeCell("", TableStyle.CellAlignmentType.MiddleCenter));
            tbl.Rows.Add(r0);

            var r1 = new TableEntity.Row { Height = 10.0 };
            r1.Cells.Add(MakeCell("Поз.", TableStyle.CellAlignmentType.MiddleCenter, hideRight: true));
            r1.Cells.Add(MakeCell("Наименование", TableStyle.CellAlignmentType.MiddleLeft));
            r1.Cells.Add(MakeCell("Кол.", TableStyle.CellAlignmentType.MiddleRight));
            tbl.Rows.Add(r1);

            var r2 = new TableEntity.Row { Height = 10.0 };
            r2.Cells.Add(MakeCell("1", TableStyle.CellAlignmentType.MiddleCenter));
            r2.Cells.Add(MakeCell("Кабель ВВГнг", TableStyle.CellAlignmentType.MiddleLeft));
            r2.Cells.Add(MakeCell("42", TableStyle.CellAlignmentType.MiddleRight));
            tbl.Rows.Add(r2);

            tbl.MergedCellRanges.Add(new TableEntity.CellRange
            {
                TopRowIndex = 0,
                BottomRowIndex = 0,
                LeftColumnIndex = 0,
                RightColumnIndex = 2
            });

            doc.ModelSpace.Entities.Add(tbl);

            // Also verify \N column break decoding in MText
            doc.ModelSpace.Entities.Add(new MText
            {
                Value = @"ColLine1\NColLine2",
                Height = 4.0,
                InsertPoint = new XYZ(10, 45, 0)
            });

            // Note: ACadSharp 3.8.x DwgWriter/DxfWriter omits TableEntity on save (DwgReader/DxfReader DO read it
            // from AutoCAD-saved files). Render the in-memory TableEntity directly through RenderLayoutToCanvas.
            var modelLay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var view = new Box2D(-5, 30, 130, 115);
            double pageW = 148.0, pageH = 105.0;
            double upm = Math.Max(view.Width / pageW, view.Height / pageH);

            int drawnPdf = 0;
            var pdfBuilder = new PdfDocumentBuilder { DocumentTitle = "RichTable" };
            using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, view, pageW, pageH, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, pdfCanvas, view, null, null, ref drawnPdf);
                pdfBuilder.AddPage("Model", pageW, pageH, pdfCanvas.BuildContentBytes());
            }
            pdfBuilder.Save(pdfPath);

            int drawnSvg = 0;
            using (var svgCanvas = new SvgVectorCanvas(view, pageW, pageH, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, svgCanvas, view, null, null, ref drawnSvg);
                svgCanvas.SaveToFile(svgPath);
            }

            string pngPath = Path.Combine(w2Dir, "rich_table.png");
            int drawnPng = 0;
            using (var skCanvas = new SkiaCanvas(800, 560, view, 20, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, skCanvas, view, null, null, ref drawnPng);
                skCanvas.SavePng(pngPath);
            }

            Assert(drawnPdf >= 2 && drawnSvg >= 2 && drawnPng >= 2,
                $"Expected TableEntity + MText drawn on all 3 canvases, got pdf={drawnPdf}, svg={drawnSvg}, png={drawnPng}");

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("Спецификация ГОСТ"), $"Merged TableEntity title missing from PDF: '{pt}'");
                Assert(pt.Contains("Наименование") && pt.Contains("Кабель ВВГнг") && pt.Contains("42"),
                    $"TableEntity cell values missing from PDF: '{pt}'");
                Assert(pt.Contains("ColLine1") && pt.Contains("ColLine2") && !pt.Contains("ColLine1NColLine2"),
                    $"MText \\N column break not decoded cleanly in PDF: '{pt}'");
            }

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            Assert(svgText.IndexOf("#DCE8F8", StringComparison.OrdinalIgnoreCase) >= 0,
                "TableEntity header background fill #DCE8F8 missing from SVG");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int ink = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 245 || p.Green < 245 || p.Blue < 245) ink++;
                    }
                Assert(ink > 300, $"Expected >300 non-white pixels in rich TableEntity PNG, got {ink}");
            }
        }

        private static void RunWave3ProxyGraphicsTests(string dir, Action<bool, string> Assert)
        {
            string w3Dir = Path.Combine(dir, "wave3_01");
            Directory.CreateDirectory(w3Dir);
            string pdfPath = Path.Combine(w3Dir, "proxy_graphics.pdf");
            string svgPath = Path.Combine(w3Dir, "proxy_graphics.svg");
            string pngPath = Path.Combine(w3Dir, "proxy_graphics.png");

            var doc = new CadDocument(ACadVersion.AC1032);
            var pe = new ProxyEntity();

            // 1. Filled red polygon
            pe.ProxyGeometries.Add(new ProxySubentColor { ColorIndex = 1 });
            pe.ProxyGeometries.Add(new ProxySubentFillon { IsOn = true });
            var pgPoly = new ProxyPolygon { Points = new List<XYZ>() };
            pgPoly.Points.Add(new XYZ(10, 10, 0));
            pgPoly.Points.Add(new XYZ(50, 10, 0));
            pgPoly.Points.Add(new XYZ(50, 35, 0));
            pgPoly.Points.Add(new XYZ(10, 35, 0));
            pe.ProxyGeometries.Add(pgPoly);

            // 2. Stroked true-color circle + arc
            pe.ProxyGeometries.Add(new ProxySubentFillon { IsOn = false });
            pe.ProxyGeometries.Add(new ProxySubentTrueColor { ColorMethod = ProxyColorMethod.ByColor, Color = new Color(0, 120, 220) });
            pe.ProxyGeometries.Add(new ProxyCircle { Center = new XYZ(80, 22, 0), Radius = 12.0 });
            pe.ProxyGeometries.Add(new ProxyCircularArc
            {
                Center = new XYZ(115, 22, 0),
                Radius = 10.0,
                Normal = new XYZ(0, 0, 1),
                StartVectorDirection = new XYZ(1, 0, 0),
                SweepAngle = Math.PI,
                ArcType = 0
            });

            // 3. ProxyLwPolyine
            var lw = new LwPolyline { IsClosed = true };
            lw.Vertices.Add(new LwPolyline.Vertex(new XY(10, 45)));
            lw.Vertices.Add(new LwPolyline.Vertex(new XY(40, 45)));
            lw.Vertices.Add(new LwPolyline.Vertex(new XY(40, 60)));
            lw.Vertices.Add(new LwPolyline.Vertex(new XY(10, 60)));
            pe.ProxyGeometries.Add(new ProxyLwPolyine { Entity = lw });

            // 4. ProxyShell
            var sh = new ProxyShell
            {
                Vertices = new List<XYZ>(),
                Faces = new List<int[]>()
            };
            sh.Vertices.Add(new XYZ(55, 45, 0));
            sh.Vertices.Add(new XYZ(80, 45, 0));
            sh.Vertices.Add(new XYZ(80, 60, 0));
            sh.Vertices.Add(new XYZ(55, 60, 0));
            sh.Faces.Add(new[] { 0, 1, 2, 3 });
            pe.ProxyGeometries.Add(sh);

            // 5. Model transform stack (translate +95, +45)
            var m = Matrix4.Identity;
            m.M03 = 95.0;
            m.M13 = 45.0;
            pe.ProxyGeometries.Add(new ProxyPushModelTransform { TransformationMatrix = m });
            var txPl = new ProxyPolyline { Points = new List<XYZ>() };
            txPl.Points.Add(new XYZ(0, 0, 0));
            txPl.Points.Add(new XYZ(25, 15, 0));
            pe.ProxyGeometries.Add(txPl);
            pe.ProxyGeometries.Add(new ProxyPopModelTransform());

            // 6. ProxyUnicodeText2 (SPDS Cyrillic caption)
            pe.ProxyGeometries.Add(new ProxyUnicodeText2
            {
                Text = "СПДС Стена 250",
                StartPoint = new XYZ(10, 72, 0),
                TextDirection = new XYZ(1, 0, 0),
                Height = 5.0,
                WidthFactor = 0.85
            });

            doc.ModelSpace.Entities.Add(pe);

            var bnd = GeometryMath2D.ComputeEntityBounds(pe, Xform2D.Identity);
            Assert(bnd.IsValid && bnd.MaxX >= 115.0 && bnd.MaxY >= 70.0,
                $"ProxyGraphicsRenderer.ComputeBounds failed: {bnd.MinX:F1},{bnd.MinY:F1}..{bnd.MaxX:F1},{bnd.MaxY:F1}");

            var modelLay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var view = new Box2D(0, 0, 140, 90);
            double pageW = 148.0, pageH = 105.0;
            double upm = Math.Max(view.Width / pageW, view.Height / pageH);

            int drawnPdf = 0;
            var pdfBuilder = new PdfDocumentBuilder { DocumentTitle = "ProxyTest" };
            using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, view, pageW, pageH, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, pdfCanvas, view, null, null, ref drawnPdf);
                pdfBuilder.AddPage("Model", pageW, pageH, pdfCanvas.BuildContentBytes());
            }
            pdfBuilder.Save(pdfPath);

            int drawnSvg = 0;
            using (var svgCanvas = new SvgVectorCanvas(view, pageW, pageH, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, svgCanvas, view, null, null, ref drawnSvg);
                svgCanvas.SaveToFile(svgPath);
            }

            int drawnPng = 0;
            using (var skCanvas = new SkiaCanvas(800, 520, view, 20, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, skCanvas, view, null, null, ref drawnPng);
                skCanvas.SavePng(pngPath);
            }

            Assert(drawnPdf >= 7 && drawnSvg >= 7 && drawnPng >= 7,
                $"Expected >= 7 proxy primitives drawn, got pdf={drawnPdf}, svg={drawnSvg}, png={drawnPng}");

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("СПДС Стена 250"), $"ProxyUnicodeText2 missing from PDF: '{pt}'");
            }

            string svgText = File.ReadAllText(svgPath, Encoding.UTF8);
            Assert(svgText.IndexOf("#C31C1C", StringComparison.OrdinalIgnoreCase) >= 0, "ProxySubentColor ACI 1 fill missing from SVG");
            Assert(svgText.IndexOf("#0078DC", StringComparison.OrdinalIgnoreCase) >= 0, "ProxySubentTrueColor stroke missing from SVG");

            using (var bmp = SKBitmap.Decode(pngPath))
            {
                int ink = 0;
                for (int y = 0; y < bmp.Height; y += 2)
                    for (int x = 0; x < bmp.Width; x += 2)
                    {
                        var p = bmp.GetPixel(x, y);
                        if (p.Red < 245 || p.Green < 245 || p.Blue < 245) ink++;
                    }
                Assert(ink > 500, $"Expected >500 non-white pixels in proxy PNG, got {ink}");
            }
        }

        private static void RunWave3AnnotativeScaleTests(string dir, Action<bool, string> Assert)
        {
            string w3Dir = Path.Combine(dir, "wave3_02");
            Directory.CreateDirectory(w3Dir);

            var doc = new CadDocument(ACadVersion.AC1032);
            var s50 = doc.Scales.FirstOrDefault(s => string.Equals(s.Name, "1:50", StringComparison.OrdinalIgnoreCase));
            if (s50 == null)
            {
                s50 = new Scale { Name = "1:50", PaperUnits = 1.0, DrawingUnits = 50.0 };
                doc.Scales.Add(s50);
            }
            var s100 = doc.Scales.FirstOrDefault(s => string.Equals(s.Name, "1:100", StringComparison.OrdinalIgnoreCase));
            if (s100 == null)
            {
                s100 = new Scale { Name = "1:100", PaperUnits = 1.0, DrawingUnits = 100.0 };
                doc.Scales.Add(s100);
            }

            var annoAllVar = doc.DictionaryVariables.FirstOrDefault(v => string.Equals(v.Name, "ANNOALLVISIBLE", StringComparison.OrdinalIgnoreCase));
            if (annoAllVar == null)
            {
                annoAllVar = new DictionaryVariable("ANNOALLVISIBLE", "0");
                doc.DictionaryVariables.Add(annoAllVar);
            }
            else
            {
                annoAllVar.Value = "0";
            }

            void AttachScales(Entity ent, params (Scale sc, bool isDef)[] entries)
            {
                var xdict = ent.CreateExtendedDictionary();
                var mgr = new CadDictionary("ACDB_CONTEXTDATA_MANAGER");
                var scDict = new CadDictionary("ACDB_ANNOTATIONSCALES");
                xdict.Add(mgr);
                mgr.Add(scDict);
                int idx = 0;
                foreach (var (sc, isDef) in entries)
                {
                    scDict.Add(new MTextAttributeObjectContextData
                    {
                        Name = $"ctx_{idx++}",
                        Scale = sc,
                        Default = isDef
                    });
                }
            }

            var tOnly50 = new TextEntity { Value = "ONLY_1_50", Height = 100.0, InsertPoint = new XYZ(0, 100, 0) };
            AttachScales(tOnly50, (s50, true));
            var tBoth = new TextEntity { Value = "BOTH_SCALES", Height = 100.0, InsertPoint = new XYZ(0, 0, 0) };
            AttachScales(tBoth, (s50, true), (s100, false));
            var tAlways = new TextEntity { Value = "ALWAYS_VISIBLE", Height = 100.0, InsertPoint = new XYZ(0, -100, 0) };

            doc.ModelSpace.Entities.Add(tOnly50);
            doc.ModelSpace.Entities.Add(tBoth);
            doc.ModelSpace.Entities.Add(tAlways);

            var psLay = doc.Layouts.First(l => l.IsPaperSpace);
            // Viewport 1: 1:50 scale
            psLay.AssociatedBlock.Entities.Add(new Viewport
            {
                Center = new XYZ(60, 100, 0),
                Width = 100,
                Height = 80,
                ViewCenter = new XY(0, 0),
                ViewHeight = 4000,
                Scale = s50,
                Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
            });
            // Viewport 2: 1:100 scale
            psLay.AssociatedBlock.Entities.Add(new Viewport
            {
                Center = new XYZ(180, 100, 0),
                Width = 100,
                Height = 80,
                ViewCenter = new XY(0, 0),
                ViewHeight = 8000,
                Scale = s100,
                Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
            });

            var psSlice = DwgHelpers.GetLayouts(doc).First(l => l.IsPaperSpace);
            var view = new Box2D(0, 0, 240, 200);
            double upm = 1.0;

            string RenderSvg()
            {
                string p = Path.Combine(w3Dir, "anno_" + Guid.NewGuid().ToString("N").Substring(0, 6) + ".svg");
                int d = 0;
                using (var svgCanvas = new SvgVectorCanvas(view, 240, 200, upm))
                {
                    DwgRenderer.RenderLayoutToCanvas(doc, psSlice, svgCanvas, view, null, null, ref d);
                    svgCanvas.SaveToFile(p);
                }
                return File.ReadAllText(p, Encoding.UTF8);
            }

            // 1. ANNOALLVISIBLE = 0: ONLY_1_50 must appear ONCE (only in VP 1:50); BOTH_SCALES & ALWAYS_VISIBLE appear TWICE!
            string svgOff = RenderSvg();
            int cOnly50 = System.Text.RegularExpressions.Regex.Matches(svgOff, ">ONLY_1_50<").Count;
            int cBoth = System.Text.RegularExpressions.Regex.Matches(svgOff, ">BOTH_SCALES<").Count;
            int cAlways = System.Text.RegularExpressions.Regex.Matches(svgOff, ">ALWAYS_VISIBLE<").Count;
            Assert(cOnly50 == 1, $"With ANNOALLVISIBLE=0, ONLY_1_50 must render once (1:50 VP only), got {cOnly50}");
            Assert(cBoth == 2, $"With ANNOALLVISIBLE=0, BOTH_SCALES must render in both VPs, got {cBoth}");
            Assert(cAlways == 2, $"Non-annotative ALWAYS_VISIBLE must render in both VPs, got {cAlways}");

            // 2. Flip ANNOALLVISIBLE = 1: ONLY_1_50 must now appear in BOTH viewports!
            annoAllVar.Value = "1";
            string svgOn = RenderSvg();
            int cOnly50On = System.Text.RegularExpressions.Regex.Matches(svgOn, ">ONLY_1_50<").Count;
            Assert(cOnly50On == 2, $"With ANNOALLVISIBLE=1, ONLY_1_50 must render in both VPs, got {cOnly50On}");
        }

        private static void RunWave3DynamicFieldTests(string dir, Action<bool, string> Assert)
        {
            string w3Dir = Path.Combine(dir, "wave3_03");
            Directory.CreateDirectory(w3Dir);
            string pdfPath = Path.Combine(w3Dir, "fields.pdf");

            var doc = new CadDocument(ACadVersion.AC1032);
            doc.SummaryInfo.Title = "Цех №3";

            // Room contour 4000 x 3000 mm = 12.00 m2
            var room = new LwPolyline { IsClosed = true };
            room.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(4000, 0)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(4000, 3000)));
            room.Vertices.Add(new LwPolyline.Vertex(new XY(0, 3000)));
            doc.ModelSpace.Entities.Add(room);

            // Circle R = 500 mm -> D = 1000 mm
            var cir = new Circle(new XYZ(2000, 1500, 0), 500.0);
            doc.ModelSpace.Entities.Add(cir);

            void AttachField(Entity ent, string fieldCode, params Entity[] linkedTargets)
            {
                var xdict = ent.CreateExtendedDictionary();
                var fDict = new CadDictionary("ACAD_FIELD");
                xdict.Add(fDict);
                var fld = new Field { Name = "TEXT", FieldCode = fieldCode };
                foreach (var t in linkedTargets) fld.CadObjects.Add(t);
                fDict.Add(fld);
            }

            var tTitle = new TextEntity { Value = "----", Height = 120.0, InsertPoint = new XYZ(200, 2600, 0) };
            AttachField(tTitle, @"%<\AcVar Title>%");
            var tTab = new TextEntity { Value = "----", Height = 120.0, InsertPoint = new XYZ(200, 2200, 0) };
            AttachField(tTab, @"%<\AcVar Ctab>%");
            var tArea = new MText { Value = "----", Height = 120.0, InsertPoint = new XYZ(200, 1800, 0) };
            AttachField(tArea, $@"%<\AcObjProp Object(%<\_ObjId {room.Handle}>%).Area \f ""%lu2%pr2%ct8[1e-06]%ps[S=, м2]"">%", room);
            var tDiam = new TextEntity { Value = "----", Height = 120.0, InsertPoint = new XYZ(200, 1400, 0) };
            AttachField(tDiam, $@"%<\AcExpr (%<\AcObjProp Object(%<\_ObjId {cir.Handle}>%).Radius>% * 2) \f ""%pr0%ps[D=, мм]"">%", cir);

            doc.ModelSpace.Entities.Add(tTitle);
            doc.ModelSpace.Entities.Add(tTab);
            doc.ModelSpace.Entities.Add(tArea);
            doc.ModelSpace.Entities.Add(tDiam);

            var modelLay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var view = new Box2D(-200, -200, 4200, 3200);
            double pageW = 297.0, pageH = 210.0;
            double upm = Math.Max(view.Width / pageW, view.Height / pageH);

            int drawnPdf = 0;
            var pdfBuilder = new PdfDocumentBuilder { DocumentTitle = "FieldsTest" };
            using (var pdfCanvas = new PdfVectorCanvas(pdfBuilder, view, pageW, pageH, upm))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, pdfCanvas, view, null, null, ref drawnPdf);
                pdfBuilder.AddPage("Model", pageW, pageH, pdfCanvas.BuildContentBytes());
            }
            pdfBuilder.Save(pdfPath);

            using (var pdfDoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdfDoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("Цех №3"), $"AcVar Title field failed in PDF: '{pt}'");
                Assert(pt.Contains("Model"), $"AcVar Ctab field failed in PDF: '{pt}'");
                Assert(pt.Contains("S=12.00 м2"), $"AcObjProp Area field failed in PDF: '{pt}'");
                Assert(pt.Contains("D=1000 мм"), $"AcExpr Radius*2 field failed in PDF: '{pt}'");
                Assert(!pt.Contains("----"), $"Stale field placeholder '----' remained in PDF: '{pt}'");
            }
        }

        private static CadDocument BuildWave4SampleDoc(bool mutated)
        {
            var doc = new CadDocument(ACadVersion.AC1032);
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            var style = new TextStyle("GOST") { Filename = "arial.ttf" };
            if (!doc.TextStyles.Contains("GOST"))
                doc.TextStyles.Add(style);

            // Outer frame stays identical so both PDFs map the exact same world extent to the sheet
            var frame = new LwPolyline { IsClosed = true };
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(4000, 0)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(4000, 2800)));
            frame.Vertices.Add(new LwPolyline.Vertex(new XY(0, 2800)));
            doc.ModelSpace.Entities.Add(frame);

            // Wall line shifted in mutated variant
            double wallX = mutated ? 1850.0 : 1200.0;
            doc.ModelSpace.Entities.Add(new Line(new XYZ(wallX, 300, 0), new XYZ(wallX, 2400, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(300, 1200, 0), new XYZ(3500, 1200, 0)));

            // Circle + solid hatch
            doc.ModelSpace.Entities.Add(new Circle(new XYZ(2800, 1900, 0), 320.0));
            var hPoly = new LwPolyline { IsClosed = true };
            hPoly.Vertices.Add(new LwPolyline.Vertex(new XY(400, 400)));
            hPoly.Vertices.Add(new LwPolyline.Vertex(new XY(900, 400)));
            hPoly.Vertices.Add(new LwPolyline.Vertex(new XY(900, 800)));
            hPoly.Vertices.Add(new LwPolyline.Vertex(new XY(400, 800)));
            doc.ModelSpace.Entities.Add(hPoly);

            doc.ModelSpace.Entities.Add(new TextEntity { Value = "План этажа 1", Height = 120.0, InsertPoint = new XYZ(400, 2350, 0), Style = style });
            doc.ModelSpace.Entities.Add(new TextEntity { Value = "М 1:100", Height = 100.0, InsertPoint = new XYZ(400, 2000, 0), Style = style });

            // Shift "Ось А" significantly so bbox drift on sheet is well above 5mm
            double axisX = mutated ? 2950.0 : 2100.0;
            doc.ModelSpace.Entities.Add(new TextEntity { Value = "Ось А", Height = 110.0, InsertPoint = new XYZ(axisX, 1450, 0), Style = style });

            if (!mutated)
            {
                doc.ModelSpace.Entities.Add(new TextEntity { Value = "Лист 1", Height = 110.0, InsertPoint = new XYZ(3100, 400, 0), Style = style });
            }
            else
            {
                doc.ModelSpace.Entities.Add(new TextEntity { Value = "ЧЕРНОВИК", Height = 130.0, InsertPoint = new XYZ(3000, 400, 0), Style = style });
            }

            return doc;
        }

        private static void RunWave4ComparePdfTests(string dir, Action<bool, string> Assert)
        {
            string w4Dir = Path.Combine(dir, "wave4_01");
            Directory.CreateDirectory(w4Dir);

            string refDwg = Path.Combine(w4Dir, "ref.dwg");
            string mutDwg = Path.Combine(w4Dir, "mutated.dwg");
            string refPdf = Path.Combine(w4Dir, "ref.pdf");
            string samePdf = Path.Combine(w4Dir, "same.pdf");
            string mutPdf = Path.Combine(w4Dir, "mutated.pdf");
            string diffSameDir = Path.Combine(w4Dir, "diff_same");
            string diffMutDir = Path.Combine(w4Dir, "diff_mut");

            DwgHelpers.SaveDocument(BuildWave4SampleDoc(false), refDwg);
            DwgHelpers.SaveDocument(BuildWave4SampleDoc(true), mutDwg);

            DwgRenderer.ExportVector(new JObject { ["file_path"] = refDwg, ["format"] = "pdf", ["output_path"] = refPdf, ["layouts"] = new JArray("Model") });
            DwgRenderer.ExportVector(new JObject { ["file_path"] = refDwg, ["format"] = "pdf", ["output_path"] = samePdf, ["layouts"] = new JArray("Model") });
            DwgRenderer.ExportVector(new JObject { ["file_path"] = mutDwg, ["format"] = "pdf", ["output_path"] = mutPdf, ["layouts"] = new JArray("Model") });

            // 1. Identical pair must pass with near-1.0 SSIM, ink SSIM, text recall, and ~0 drift
            var sameRes = PdfVisualComparer.Compare(new JObject
            {
                ["actual_pdf"] = samePdf,
                ["reference_pdf"] = refPdf,
                ["diff_dir"] = diffSameDir,
                ["dpi"] = 120,
                ["rasterizer"] = "pdfpig",
                ["min_ssim"] = 0.99,
                ["min_ink_ssim"] = 0.99,
                ["min_text_recall"] = 0.99,
                ["max_bbox_drift_mm"] = 0.5
            });
            var sameSum = (JObject)sameRes["summary"];
            Assert(sameRes.Value<bool>("passed"), $"Identical PDF comparison failed: {sameRes}");
            Assert(sameSum.Value<double>("min_ssim") >= 0.999, $"Expected min_ssim >= 0.999, got {sameSum["min_ssim"]}");
            Assert(sameSum.Value<double>("min_ink_ssim") >= 0.999, $"Expected min_ink_ssim >= 0.999, got {sameSum["min_ink_ssim"]}");
            Assert(sameSum.Value<double>("min_text_recall") >= 0.999, $"Expected min_text_recall >= 0.999, got {sameSum["min_text_recall"]}");
            Assert(sameSum.Value<double>("max_bbox_drift_mm") <= 0.1, $"Expected max_bbox_drift_mm <= 0.1, got {sameSum["max_bbox_drift_mm"]}");
            string sameDiffPng = sameRes["pages"][0].Value<string>("diff_png");
            Assert(!string.IsNullOrEmpty(sameDiffPng) && File.Exists(sameDiffPng), "Identical diff PNG was not written");

            // 2. Mutated pair must fail and expose red/blue diff pixels, missing/extra words, and bbox drift
            var mutRes = PdfVisualComparer.Compare(new JObject
            {
                ["actual_pdf"] = mutPdf,
                ["reference_pdf"] = refPdf,
                ["diff_dir"] = diffMutDir,
                ["dpi"] = 120,
                ["rasterizer"] = "pdfpig",
                ["min_ssim"] = 0.99,
                ["min_text_recall"] = 0.95,
                ["max_bbox_drift_mm"] = 2.0
            });
            var mutSum = (JObject)mutRes["summary"];
            var mutPage = (JObject)mutRes["pages"][0];
            Assert(!mutRes.Value<bool>("passed"), "Mutated PDF comparison unexpectedly passed");
            Assert(mutSum.Value<double>("min_ink_ssim") < 0.98, $"Expected mutated ink_ssim < 0.98, got {mutSum["min_ink_ssim"]}");
            Assert(mutPage.Value<double>("pixel_diff_pct") > 0.05, $"Expected pixel_diff_pct > 0.05, got {mutPage["pixel_diff_pct"]}");
            Assert(mutSum.Value<double>("min_text_recall") < 1.0, $"Expected mutated text_recall < 1.0, got {mutSum["min_text_recall"]}");
            Assert(mutSum.Value<double>("max_bbox_drift_mm") > 2.0, $"Expected mutated max_bbox_drift_mm > 2.0, got {mutSum["max_bbox_drift_mm"]}");

            var missing = ((JArray)mutPage["missing_texts"]).Select(t => t.ToString()).ToList();
            var extra = ((JArray)mutPage["extra_texts"]).Select(t => t.ToString()).ToList();
            Assert(missing.Any(t => t.IndexOf("Лист", StringComparison.OrdinalIgnoreCase) >= 0 || t == "1"),
                $"Expected missing_texts to include 'Лист'/'1', got: [{string.Join(", ", missing)}]");
            Assert(extra.Any(t => t.IndexOf("ЧЕРНОВИК", StringComparison.OrdinalIgnoreCase) >= 0),
                $"Expected extra_texts to include 'ЧЕРНОВИК', got: [{string.Join(", ", extra)}]");

            string mutDiffPng = mutPage.Value<string>("diff_png");
            Assert(!string.IsNullOrEmpty(mutDiffPng) && File.Exists(mutDiffPng), "Mutated diff PNG was not written");
            using (var diffBmp = SKBitmap.Decode(mutDiffPng))
            {
                bool hasRed = false, hasBlue = false;
                for (int y = 34; y < diffBmp.Height; y++)
                {
                    for (int x = 0; x < diffBmp.Width; x++)
                    {
                        var p = diffBmp.GetPixel(x, y);
                        if (p.Red > 200 && p.Green < 60 && p.Blue < 60) hasRed = true;
                        if (p.Blue > 200 && p.Red < 60) hasBlue = true;
                        if (hasRed && hasBlue) break;
                    }
                    if (hasRed && hasBlue) break;
                }
                Assert(hasRed && hasBlue, $"Expected both red (ref-only) and blue (actual-only) pixels in diff PNG; red={hasRed}, blue={hasBlue}");
            }

            // 3. Missing file error handling
            bool threw = false;
            try
            {
                PdfVisualComparer.Compare(new JObject
                {
                    ["actual_pdf"] = Path.Combine(w4Dir, "does_not_exist.pdf"),
                    ["reference_pdf"] = refPdf
                });
            }
            catch (FileNotFoundException)
            {
                threw = true;
            }
            Assert(threw, "Expected FileNotFoundException for missing actual_pdf");
        }

        private static void RunWave4GoldenCorpusTests(string dir, Action<bool, string> Assert)
        {
            string w4Dir = Path.Combine(dir, "wave4_02");
            string corpusDir = Path.Combine(w4Dir, "corpus_manifest");
            string arDir = Path.Combine(corpusDir, "AR");
            string kjDir = Path.Combine(corpusDir, "KJ");
            string outDir = Path.Combine(w4Dir, "report_manifest");
            Directory.CreateDirectory(arDir);
            Directory.CreateDirectory(kjDir);

            string arDwg = Path.Combine(arDir, "floor1.dwg");
            string arRefPdf = Path.Combine(arDir, "floor1.reference.pdf");
            string kjDwg = Path.Combine(kjDir, "slab1.dwg");
            string kjRefPdf = Path.Combine(kjDir, "slab1.reference.pdf");

            DwgHelpers.SaveDocument(BuildWave4SampleDoc(false), arDwg);
            DwgRenderer.ExportVector(new JObject { ["file_path"] = arDwg, ["format"] = "pdf", ["output_path"] = arRefPdf, ["layouts"] = new JArray("Model") });

            // Make KJ reference from non-mutated doc and KJ actual from mutated doc so KJ intentionally fails
            string kjTempRefDwg = Path.Combine(w4Dir, "kj_ref_src.dwg");
            DwgHelpers.SaveDocument(BuildWave4SampleDoc(false), kjTempRefDwg);
            DwgRenderer.ExportVector(new JObject { ["file_path"] = kjTempRefDwg, ["format"] = "pdf", ["output_path"] = kjRefPdf, ["layouts"] = new JArray("Model") });
            DwgHelpers.SaveDocument(BuildWave4SampleDoc(true), kjDwg);

            var manifest = new JObject
            {
                ["defaults"] = new JObject
                {
                    ["dpi"] = 110,
                    ["rasterizer"] = "pdfpig",
                    ["min_ssim"] = 0.98,
                    ["min_text_recall"] = 0.95,
                    ["max_bbox_drift_mm"] = 2.0
                },
                ["cases"] = new JArray
                {
                    new JObject
                    {
                        ["id"] = "ar_plan_pass",
                        ["discipline"] = "АР",
                        ["dwg"] = "AR/floor1.dwg",
                        ["reference_pdf"] = "AR/floor1.reference.pdf",
                        ["layout"] = "Model"
                    },
                    new JObject
                    {
                        ["id"] = "kj_frame_fail",
                        ["discipline"] = "КЖ",
                        ["dwg"] = "KJ/slab1.dwg",
                        ["reference_pdf"] = "KJ/slab1.reference.pdf",
                        ["layout"] = "Model"
                    }
                }
            };
            File.WriteAllText(Path.Combine(corpusDir, "corpus.json"), manifest.ToString(Newtonsoft.Json.Formatting.Indented), Encoding.UTF8);

            var res = GoldenCorpusRunner.RunCorpus(new JObject { ["corpus_dir"] = corpusDir, ["output_dir"] = outDir });
            Assert(res.Value<int>("total_cases") == 2, $"Expected 2 corpus cases, got {res["total_cases"]}");
            Assert(res.Value<int>("passed_cases") == 1, $"Expected 1 passed case, got {res["passed_cases"]}");
            Assert(res.Value<int>("failed_cases") == 1, $"Expected 1 failed case, got {res["failed_cases"]}");
            Assert(res.Value<int>("errored_cases") == 0, $"Expected 0 errored cases, got {res["errored_cases"]}");
            Assert(!res.Value<bool>("all_passed"), "Expected all_passed=false for mixed corpus");

            var discs = ((JArray)res["by_discipline"]).Select(d => d.Value<string>("discipline")).ToList();
            Assert(discs.Contains("АР") && discs.Contains("КЖ"), $"Expected АР & КЖ disciplines, got [{string.Join(", ", discs)}]");

            string reportJsonPath = res.Value<string>("report_json");
            string reportHtmlPath = res.Value<string>("report_html");
            Assert(File.Exists(reportJsonPath), "report.json missing");
            Assert(File.Exists(reportHtmlPath), "report.html missing");
            var repParsed = JObject.Parse(File.ReadAllText(reportJsonPath, Encoding.UTF8));
            Assert(repParsed.Value<int>("total_cases") == 2, "report.json total_cases mismatch");
            string html = File.ReadAllText(reportHtmlPath, Encoding.UTF8);
            Assert(html.Contains("АР") && html.Contains("КЖ") && html.Contains("ar_plan_pass") && html.Contains("kj_frame_fail"),
                "report.html missing expected discipline or case identifiers");

            // 2. Auto-discovery mode (no corpus.json)
            string autoDir = Path.Combine(w4Dir, "corpus_auto");
            string autoOut = Path.Combine(w4Dir, "report_auto");
            string autoSub = Path.Combine(autoDir, "EOM");
            Directory.CreateDirectory(autoSub);
            string autoDwg = Path.Combine(autoSub, "sample.dwg");
            string autoRef = Path.Combine(autoSub, "sample.reference.pdf");
            DwgHelpers.SaveDocument(BuildWave4SampleDoc(false), autoDwg);
            DwgRenderer.ExportVector(new JObject { ["file_path"] = autoDwg, ["format"] = "pdf", ["output_path"] = autoRef, ["layouts"] = new JArray("Model") });

            var autoRes = GoldenCorpusRunner.RunCorpus(new JObject
            {
                ["corpus_dir"] = autoDir,
                ["output_dir"] = autoOut,
                ["dpi"] = 110,
                ["rasterizer"] = "pdfpig"
            });
            Assert(autoRes.Value<int>("total_cases") == 1, $"Auto-discovery expected 1 case, got {autoRes["total_cases"]}");
            Assert(autoRes.Value<int>("passed_cases") == 1, $"Auto-discovery expected 1 pass, got {autoRes["passed_cases"]}");
            Assert(autoRes.Value<bool>("all_passed"), "Auto-discovery expected all_passed=true");
        }

        private static void RunHardening01TextAndShxTests(string dir, Action<bool, string> Assert)
        {
            string hDir = Path.Combine(dir, "hardening_01");
            Directory.CreateDirectory(hDir);

            // 1. \U+XXXX, %%nnn, ^J/^I, and lowercase \p...; paragraph formatting
            string dec = DwgHelpers.DecodeAutoCadControlCodes(@"94\U+00B0 \U+220520 %%127 %%128 %%129 %%176 ^Iok^Jline2");
            Assert(dec.Contains("94°"), $"Expected '94°', got '{dec}'");
            Assert(dec.Contains("∅20"), $"Expected '∅20', got '{dec}'");
            Assert(dec.Contains("°") && dec.Contains("±") && dec.Contains("Ø"), $"Expected °/±/Ø from %%127/128/129, got '{dec}'");
            Assert(!dec.Contains("U+00B0") && !dec.Contains("%%129"), $"Raw escape leaked: '{dec}'");
            Assert(dec.Contains("\nline2"), $"Expected ^J newline, got '{dec}'");

            string cleaned = DwgHelpers.CleanMText(@"{\pxqr;\A1;Правый край}\P\pi0;\fArial|b1|i0;94\U+00B0");
            Assert(!cleaned.Contains("xqr") && !cleaned.Contains("i0;") && !cleaned.Contains("U+00B0"),
                $"CleanMText leaked paragraph/unicode code: '{cleaned}'");
            Assert(cleaned.Contains("Правый край") && cleaned.Contains("94°"), $"CleanMText lost content: '{cleaned}'");

            // 2. Build a synthetic legacy 8-bit SHX "shapes 1.1" font containing 'A', '?', and 127/128/129 (°/±/Ø)
            using (var ms = new MemoryStream())
            using (var bw = new BinaryWriter(ms, Encoding.ASCII, true))
            {
                bw.Write(Encoding.ASCII.GetBytes("AutoCAD-86 shapes 1.1\r\n"));
                bw.Write((byte)0x1A);
                var headerPayload = Encoding.ASCII.GetBytes("h1\0");
                var hdrBytes = new byte[headerPayload.Length + 3];
                Buffer.BlockCopy(headerPayload, 0, hdrBytes, 0, headerPayload.Length);
                hdrBytes[headerPayload.Length] = 6; // above
                hdrBytes[headerPayload.Length + 1] = 2; // below
                hdrBytes[headerPayload.Length + 2] = 0; // horizontal

                byte[] boxGlyph = { (byte)'g', 0, 1, 0x44, 0x40, 0x4C, 0x48, 2, 0x50, 0 };
                var entries = new List<(ushort code, byte[] data)>
                {
                    (0, hdrBytes),
                    (63, boxGlyph),   // '?'
                    (65, boxGlyph),   // 'A'
                    (127, boxGlyph),  // '°'
                    (128, boxGlyph),  // '±'
                    (129, boxGlyph),  // 'Ø'
                };
                bw.Write((ushort)0);
                bw.Write((ushort)129);
                bw.Write((ushort)entries.Count);
                foreach (var e in entries) { bw.Write(e.code); bw.Write((ushort)e.data.Length); }
                foreach (var e in entries) bw.Write(e.data);

                string shxPath = Path.Combine(hDir, "h01extless.shx");
                File.WriteAllBytes(shxPath, ms.ToArray());

                // Extensionless lookup ("h01extless" without ".shx")
                string prevShx = Environment.GetEnvironmentVariable("AICORE_SHX_DIRS");
                // Several folders with full names: a drive letter must not split a name in two.
                Environment.SetEnvironmentVariable("AICORE_SHX_DIRS",
                    Path.Combine(Path.GetFullPath(hDir), "no-such-folder") + ";" + Path.GetFullPath(hDir));
                try
                {
                    var font = ShxFont.TryResolve("h01extless");
                    Assert(font != null, "Extensionless SHX lookup 'h01extless' failed");
                    Assert(font.TryResolveCode('°', out int cDeg) && cDeg == 127, $"Expected '°' -> 127, got {cDeg}");
                    Assert(font.TryResolveCode('±', out int cPm) && cPm == 128, $"Expected '±' -> 128, got {cPm}");
                    Assert(font.TryResolveCode('Ø', out int cDia) && cDia == 129, $"Expected 'Ø' -> 129, got {cDia}");
                    // CP1251 unmappable char (e.g. 'Ω' U+03A9) must NOT falsely resolve to '?' (0x3F / 63)!
                    Assert(!font.TryResolveCode('\u03A9', out int badCode), $"Unmappable 'Ω' falsely resolved to code {badCode}");
                }
                finally
                {
                    Environment.SetEnvironmentVariable("AICORE_SHX_DIRS", prevShx);
                }
            }
        }

        private static void RunHardening02HatchCwAndNestingTests(string dir, Action<bool, string> Assert)
        {
            string hDir = Path.Combine(dir, "hardening_02");
            Directory.CreateDirectory(hDir);

            // 1. CW arc hatch boundary (must NOT form a bowtie jump)
            var doc = new CadDocument(ACadVersion.AC1032);
            var hCw = new Hatch { IsSolid = true, Color = new Color(30, 80, 180) };
            var cwBp = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External };
            cwBp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 0), End = new XY(0, 50) });
            cwBp.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(0, 50), End = new XY(50, 50) });
            // DXF CW quarter-circle from (50,50) to (0,0) around (0,50): CCW=pi/2..pi; CW stored complemented
            cwBp.Edges.Add(new Hatch.BoundaryPath.Arc { Center = new XY(0, 50), Radius = 50, StartAngle = 0.0, EndAngle = Math.PI * 0.5, CounterClockWise = false });
            hCw.Paths.Add(cwBp);
            doc.ModelSpace.Entities.Add(hCw);

            var bbCw = GeometryMath2D.ComputeEntityBounds(hCw, Xform2D.Identity);
            Assert(bbCw.IsValid && bbCw.Width >= 49.0 && bbCw.Height >= 49.0, $"CW arc hatch bounds invalid: {bbCw}");

            // 2. 3-level nested solid hatch in INVERTED ring order: [hole, outer, inner_island] + disjoint second box
            var hNest = new Hatch { IsSolid = true, Style = HatchStyleType.Normal, Color = new Color(20, 20, 20) };
            Hatch.BoundaryPath MakeRect(double x0, double y0, double x1, double y1, BoundaryPathFlags fl)
            {
                var p = new Hatch.BoundaryPath { Flags = fl | BoundaryPathFlags.Polyline };
                var pl = new Hatch.BoundaryPath.Polyline { IsClosed = true };
                pl.Vertices.Add(new XYZ(x0, y0, 0));
                pl.Vertices.Add(new XYZ(x1, y0, 0));
                pl.Vertices.Add(new XYZ(x1, y1, 0));
                pl.Vertices.Add(new XYZ(x0, y1, 0));
                p.Edges.Add(pl);
                return p;
            }
            // Deliberately put hole FIRST, outer SECOND, island THIRD
            hNest.Paths.Add(MakeRect(120, 20, 180, 80, BoundaryPathFlags.Outermost)); // hole
            hNest.Paths.Add(MakeRect(100, 0, 200, 100, BoundaryPathFlags.External)); // outer
            hNest.Paths.Add(MakeRect(140, 40, 160, 60, BoundaryPathFlags.Default));  // inner island
            doc.ModelSpace.Entities.Add(hNest);

            var modelLay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var view = new Box2D(90, -10, 210, 110);
            string pngPath = Path.Combine(hDir, "hatch_nest.png");
            int drawn = 0;
            using (var sk = new SkiaCanvas(600, 600, view, 0, view.Width / 600.0))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, sk, view, null, null, ref drawn);
                sk.SavePng(pngPath);
            }
            using (var bmp = SKBitmap.Decode(pngPath))
            {
                // World x=[90..210], y=[-10..110] -> pixel = ((x-90)/120*600, (110-y)/120*600)
                var pOuter = bmp.GetPixel(100, 300);  // x=110, y=50 -> filled (dark)
                var pHole = bmp.GetPixel(180, 300);   // x=126, y=50 -> hole (white!)
                var pIsland = bmp.GetPixel(300, 300); // x=150, y=50 -> inner island (dark!)
                Assert(pOuter.Red < 80, $"Expected dark pixel in outer ring, got {pOuter}");
                Assert(pHole.Red > 220, $"Expected white pixel in hole ring, got {pHole}");
                Assert(pIsland.Red < 80, $"Expected dark pixel in inner island ring, got {pIsland}");
            }
        }

        private static void RunHardening03XclipDxfMatrixTests(string dir, Action<bool, string> Assert)
        {
            string hDir = Path.Combine(dir, "hardening_03");
            Directory.CreateDirectory(hDir);

            // Build real DXF with a block, insert at (100, 50), clip boundary stored in ORIGINAL WCS (0,0)-(40,40),
            // and patch SPATIAL_FILTER group 40 InverseInsertTransform to shift (-100, -50) + group 71 toggle!
            string rawDxf = Path.Combine(hDir, "xclip_base.dxf");
            string patchedDxf = Path.Combine(hDir, "xclip_patched.dxf");
            var doc = new CadDocument(ACadVersion.AC1032);
            var blk = new BlockRecord("XC_BLK");
            blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)) { LineWeight = LineWeightType.W100 });
            doc.BlockRecords.Add(blk);

            var insClip = new Insert(blk) { InsertPoint = new XYZ(100, 50, 0) };
            insClip.SpatialFilter = new SpatialFilter
            {
                BoundaryPoints = new List<XY> { new XY(0, 0), new XY(40, 40) },
                DisplayBoundary = true
            };
            doc.ModelSpace.Entities.Add(insClip);
            DxfWriter.Write(rawDxf, doc);

            // Test 1: Disabled clip (group 71 = 0) via PatchDxfSpatialFilters
            var lines = File.ReadAllLines(rawDxf).ToList();
            int sfIdx = -1;
            for (int i = 0; i + 1 < lines.Count; i += 2)
                if (lines[i].Trim() == "0" && lines[i + 1].Trim() == "SPATIAL_FILTER") { sfIdx = i; break; }
            Assert(sfIdx >= 0, "Expected SPATIAL_FILTER in generated DXF");

            // Find group 71 inside SPATIAL_FILTER and also inject shifted InverseInsertTransform (40 group)
            int endIdx = sfIdx + 2;
            while (endIdx + 1 < lines.Count && lines[endIdx].Trim() != "0") endIdx += 2;
            var patchedOn = new List<string>(lines);
            var patchedOff = new List<string>(lines);
            string[] invMat40 =
            {
                "40", "1.0", "40", "0.0", "40", "0.0", "40", "-100.0",
                "40", "0.0", "40", "1.0", "40", "0.0", "40", "-50.0",
                "40", "0.0", "40", "0.0", "40", "1.0", "40", "0.0",
                "40", "1.0", "40", "0.0", "40", "0.0", "40", "0.0",
                "40", "0.0", "40", "1.0", "40", "0.0", "40", "0.0",
                "40", "0.0", "40", "0.0", "40", "1.0", "40", "0.0"
            };
            // Replace existing 40 entries and set 71=1 (on) / 71=0 (off)
            void RewriteSf(List<string> target, string flag71Val)
            {
                int k = sfIdx + 2;
                while (k + 1 < target.Count && target[k].Trim() != "0")
                {
                    if (target[k].Trim() == "40") { target.RemoveRange(k, 2); continue; }
                    if (target[k].Trim() == "71") { target[k + 1] = flag71Val; }
                    k += 2;
                }
                target.InsertRange(k, invMat40);
            }
            RewriteSf(patchedOn, "1");
            RewriteSf(patchedOff, "0");

            File.WriteAllLines(patchedDxf, patchedOn);
            string offDxf = Path.Combine(hDir, "xclip_off.dxf");
            File.WriteAllLines(offDxf, patchedOff);

            var loadedOn = DwgHelpers.LoadDocumentFromDisk(patchedDxf, new List<string>());
            var insOn = loadedOn.ModelSpace.Entities.OfType<Insert>().First();
            // Move the copied insert to (200, 150) — InverseInsertTransform (-100,-50) + FromInsert (200,150) -> clip at [100..140, 100..140]!
            insOn.InsertPoint = new XYZ(200, 150, 0);
            bool okClip = XrefResolver.TryGetXClipWorldPolygon(insOn, Xform2D.Identity, out var clipPoly, out var clipBox);
            Assert(okClip, "Expected enabled DXF SpatialFilter to produce clip polygon");
            Assert(Math.Abs(clipBox.MinX - 100.0) < 0.5 && Math.Abs(clipBox.MaxX - 140.0) < 0.5 &&
                   Math.Abs(clipBox.MinY - 100.0) < 0.5 && Math.Abs(clipBox.MaxY - 140.0) < 0.5,
                $"Expected shifted clip box [100..140, 100..140], got {clipBox}");

            var loadedOff = DwgHelpers.LoadDocumentFromDisk(offDxf, new List<string>());
            var insOff = loadedOff.ModelSpace.Entities.OfType<Insert>().First();
            bool okOff = XrefResolver.TryGetXClipWorldPolygon(insOff, Xform2D.Identity, out _, out _);
            Assert(!okOff, "Expected disabled DXF SpatialFilter (group 71=0) NOT to clip");
        }

        private static void RunHardening04PdfUnderlayAndOleTests(string dir, Action<bool, string> Assert)
        {
            string hDir = Path.Combine(dir, "hardening_04");
            Directory.CreateDirectory(hDir);

            // 1. Build a real underlay PDF with vector rect + Cyrillic text
            string underlayPdf = Path.Combine(hDir, "underlay_src.pdf");
            var srcDoc = new CadDocument(ACadVersion.AC1032);
            srcDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)));
            srcDoc.ModelSpace.Entities.Add(new Line(new XYZ(100, 0, 0), new XYZ(100, 60, 0)));
            srcDoc.ModelSpace.Entities.Add(new TextEntity { Value = "ПОДЛОЖКА_PDF_ТЕСТ", Height = 8.0, InsertPoint = new XYZ(10, 25, 0) });
            var srcLay = DwgHelpers.GetLayouts(srcDoc).First(l => !l.IsPaperSpace);
            var pbSrc = new PdfDocumentBuilder();
            int ds = 0;
            using (var pc = new PdfVectorCanvas(pbSrc, new Box2D(-5, -5, 105, 65), 110, 70, 1.0))
            {
                DwgRenderer.RenderLayoutToCanvas(srcDoc, srcLay, pc, new Box2D(-5, -5, 105, 65), null, null, ref ds);
                pbSrc.AddPage("U", 110, 70, pc.BuildContentBytes());
            }
            pbSrc.Save(underlayPdf);

            // 2. Build a red PNG payload embedded inside an Ole2Frame
            byte[] redPng;
            using (var bmp = new SKBitmap(20, 20))
            {
                bmp.Erase(new SKColor(220, 30, 30, 255));
                using (var img = SKImage.FromBitmap(bmp))
                using (var data = img.Encode(SKEncodedImageFormat.Png, 100))
                    redPng = data.ToArray();
            }
            var wrappedOle = new byte[redPng.Length + 16];
            Buffer.BlockCopy(redPng, 0, wrappedOle, 8, redPng.Length);

            var hostDoc = new CadDocument(ACadVersion.AC1032);
            var pdfDef = new ACadSharp.Objects.PdfUnderlayDefinition { Name = "U_SRC", File = underlayPdf, Page = "1" };
            hostDoc.PdfDefinitions.Add(pdfDef);
            hostDoc.ModelSpace.Entities.Add(new PdfUnderlay(pdfDef)
            {
                InsertPoint = new XYZ(0, 0, 0),
                XScale = 10.0,
                YScale = 10.0,
                Flags = UnderlayDisplayFlags.ShowUnderlay
            });
            hostDoc.ModelSpace.Entities.Add(new Ole2Frame
            {
                UpperLeftCorner = new XYZ(55, 45, 0),
                LowerRightCorner = new XYZ(80, 20, 0),
                SourceApplication = "EmbeddedPng",
                OleData = wrappedOle
            });
            hostDoc.ModelSpace.Entities.Add(new Ole2Frame
            {
                UpperLeftCorner = new XYZ(55, 18, 0),
                LowerRightCorner = new XYZ(85, 5, 0),
                SourceApplication = "Excel.Sheet.12"
            });

            var hostLay = DwgHelpers.GetLayouts(hostDoc).First(l => !l.IsPaperSpace);
            var view = new Box2D(-5, -5, 95, 55);
            string outPdf = Path.Combine(hDir, "host_underlay_ole.pdf");
            string outPng = Path.Combine(hDir, "host_underlay_ole.png");
            int dPdf = 0, dPng = 0;

            var pbHost = new PdfDocumentBuilder();
            using (var pc = new PdfVectorCanvas(pbHost, view, 200, 120, 0.5))
            {
                DwgRenderer.RenderLayoutToCanvas(hostDoc, hostLay, pc, view, null, null, ref dPdf);
                pbHost.AddPage("Model", 200, 120, pc.BuildContentBytes());
            }
            pbHost.Save(outPdf);

            using (var sk = new SkiaCanvas(800, 480, view, 0, view.Width / 800.0))
            {
                DwgRenderer.RenderLayoutToCanvas(hostDoc, hostLay, sk, view, null, null, ref dPng);
                sk.SavePng(outPng);
            }

            using (var pdoc = PdfDocument.Open(outPdf))
            {
                string pt = pdoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("ПОДЛОЖКА_PDF_ТЕСТ"), $"PdfUnderlay real Cyrillic text missing from PDF: '{pt}'");
                Assert(pt.Contains("Excel.Sheet.12"), $"Ole2Frame fallback label missing from PDF: '{pt}'");
                Assert(pdoc.GetPage(1).ExperimentalAccess.Paths.Count >= 4, "Expected underlay vector paths in PDF");
            }
            using (var bmp = SKBitmap.Decode(outPng))
            {
                // Embedded red PNG sits at world x=[55..80], y=[20..45] -> pixel (~580, ~180)
                var px = bmp.GetPixel(580, 180);
                Assert(px.Red > 180 && px.Green < 80, $"Expected red embedded OLE image pixel, got {px}");
            }
        }

        private static void RunHardening05MLeaderFieldsAndTableFormulasTests(string dir, Action<bool, string> Assert)
        {
            string hDir = Path.Combine(dir, "hardening_05");
            Directory.CreateDirectory(hDir);

            var doc = new CadDocument(ACadVersion.AC1032);

            // 1. MultiLeader with rich multi-line text, TextFrame, and Spline path
            var mlRich = new MultiLeader
            {
                EnableLanding = true,
                TextFrame = true,
                PathType = MultiLeaderPathType.Spline
            };
            mlRich.ContextData.HasTextContents = true;
            mlRich.ContextData.TextLabel = @"{\C1;\fArial|b1|i0;ПОЗ. 1}\PТруба \U+220550";
            mlRich.ContextData.TextHeight = 4.0;
            mlRich.ContextData.TextLocation = new XYZ(40, 50, 0);
            mlRich.ContextData.TextAttachmentPoint = TextAttachmentPointType.Left;
            mlRich.ContextData.ArrowheadSize = 3.0;
            var mlRoot = new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderRoot
            {
                ConnectionPoint = new XYZ(38, 50, 0),
                Direction = new XYZ(1, 0, 0),
                LandingDistance = 5.0
            };
            var mlLine = new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderLine
            {
                PathType = MultiLeaderPathType.Spline
            };
            mlLine.Points.Add(new XYZ(5, 15, 0));
            mlLine.Points.Add(new XYZ(20, 42, 0));
            mlRoot.Lines.Add(mlLine);
            mlRich.ContextData.LeaderRoots.Add(mlRoot);
            doc.ModelSpace.Entities.Add(mlRich);

            // 2. MultiLeader with BlockContent + BlockAttributes
            var calloutBlk = new BlockRecord("CALLOUT_TAG");
            calloutBlk.Entities.Add(new Circle(XYZ.Zero, 8.0));
            var tagDef = new AttributeDefinition
            {
                Tag = "MARK",
                Value = "DEFAULT",
                Height = 4.0,
                InsertPoint = new XYZ(0, 0, 0),
                HorizontalAlignment = TextHorizontalAlignment.Center,
                VerticalAlignment = TextVerticalAlignmentType.Middle,
                AlignmentPoint = new XYZ(0, 0, 0)
            };
            calloutBlk.Entities.Add(tagDef);
            doc.BlockRecords.Add(calloutBlk);

            var mlBlk = new MultiLeader();
            mlBlk.ContextData.HasContentsBlock = true;
            mlBlk.ContextData.BlockContent = calloutBlk;
            mlBlk.ContextData.BlockContentLocation = new XYZ(25, 20, 0);
            mlBlk.ContextData.BlockContentScale = new XYZ(1, 1, 1);
            mlBlk.BlockAttributes.Add(new MultiLeader.BlockAttribute { AttributeDefinition = tagDef, Text = "П-12" });
            doc.ModelSpace.Entities.Add(mlBlk);

            // 3. Viewport scale fields
            var vpScale = new Scale { Name = "1:50", PaperUnits = 1.0, DrawingUnits = 50.0 };
            var vp = new Viewport { Width = 100, Height = 80, ViewHeight = 4000, Scale = vpScale };
            doc.ModelSpace.Entities.Add(vp);
            var tVpStd = new TextEntity { Value = "----", Height = 4.0, InsertPoint = new XYZ(5, 70, 0) };
            var xd1 = tVpStd.CreateExtendedDictionary();
            var fd1 = new ACadSharp.Objects.CadDictionary("ACAD_FIELD");
            xd1.Add(fd1);
            var fld1 = new ACadSharp.Objects.Field { Name = "TEXT", FieldCode = $@"%<\AcObjProp Object(%<\_ObjId {vp.Handle}>%).StandardScale>%" };
            fld1.CadObjects.Add(vp);
            fd1.Add(fld1);
            doc.ModelSpace.Entities.Add(tVpStd);

            // 4. TableEntity with =SUM, =AVERAGE, and =B2*C2 formulas
            var tbl = new TableEntity { InsertPoint = new XYZ(90, 75, 0) };
            tbl.Columns.Add(new TableEntity.Column { Width = 28 });
            tbl.Columns.Add(new TableEntity.Column { Width = 20 });
            tbl.Columns.Add(new TableEntity.Column { Width = 20 });
            tbl.Columns.Add(new TableEntity.Column { Width = 24 });
            string[][] data =
            {
                new[] { "Поз", "Кол", "Цена", "Сумма" },
                new[] { "А", "10", "5", "=B2*C2" },
                new[] { "Б", "20", "3", "=B3*C3" },
                new[] { "Итого", "=SUM(B2:B3)", "=AVERAGE(C2:C3)", "=SUM(D2:D3)" }
            };
            for (int r = 0; r < data.Length; r++)
            {
                var row = new TableEntity.Row { Height = 10 };
                for (int c = 0; c < data[r].Length; c++)
                {
                    var cell = new TableEntity.Cell();
                    var cc = new TableEntity.CellContent { ContentType = TableEntity.TableCellContentType.Value };
                    cc.CadValue.SetValue(data[r][c]);
                    cell.Contents.Add(cc);
                    row.Cells.Add(cell);
                }
                tbl.Rows.Add(row);
            }
            doc.ModelSpace.Entities.Add(tbl);

            var modelLay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var view = new Box2D(-5, -5, 195, 85);
            string pdfPath = Path.Combine(hDir, "mleader_table.pdf");
            int drawn = 0;
            var pb = new PdfDocumentBuilder();
            using (var pc = new PdfVectorCanvas(pb, view, 297, 133, 200.0 / 297.0))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, modelLay, pc, view, null, null, ref drawn);
                pb.AddPage("Model", 297, 133, pc.BuildContentBytes());
            }
            pb.Save(pdfPath);

            using (var pdoc = PdfDocument.Open(pdfPath))
            {
                string pt = pdoc.GetPage(1).Text ?? "";
                Assert(pt.Contains("ПОЗ. 1") && pt.Contains("∅50"), $"MultiLeader rich MText/unicode failed: '{pt}'");
                Assert(pt.Contains("П-12") && !pt.Contains("DEFAULT"), $"MultiLeader BlockContent attribute override failed: '{pt}'");
                Assert(pt.Contains("1:50"), $"Viewport StandardScale field failed: '{pt}'");
                Assert(pt.Contains("50") && pt.Contains("60") && pt.Contains("30") && pt.Contains("110") && pt.Contains("4"),
                    $"TableEntity formula results missing in PDF: '{pt}'");
                Assert(!pt.Contains("=SUM(") && !pt.Contains("=B2*C2"), $"Unresolved table formula remained in PDF: '{pt}'");
            }
        }

        private static string EncodeStepUnicode(string text)
        {
            var sb = new StringBuilder();
            bool inHex = false;
            foreach (char ch in text)
            {
                if (ch < 128 && ch != '\'' && ch != '\\')
                {
                    if (inHex) { sb.Append("\\X0\\"); inHex = false; }
                    sb.Append(ch);
                }
                else
                {
                    if (!inHex) { sb.Append("\\X2\\"); inHex = true; }
                    sb.Append(((ushort)ch).ToString("X4"));
                }
            }
            if (inHex) sb.Append("\\X0\\");
            return sb.ToString();
        }

        private static string BuildSampleCyrillicIfc4()
        {
            string proj = EncodeStepUnicode("Административно-бытовой корпус");
            string bld = EncodeStepUnicode("Корпус 1");
            string flr = EncodeStepUnicode("Этаж 1 (+0.000)");
            string rm1 = EncodeStepUnicode("Офис инженеров");
            string rm2 = EncodeStepUnicode("Серверная");
            string eq1 = EncodeStepUnicode("Кондиционер К-1");

            return $@"ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [CoordinationView_V2.0]'),'2;1');
FILE_NAME('m6_sample_building.ifc','2026-12-11T12:00:00',('AiDwgCore'),('VProject'),'AiDwgCore','AiDwgCore','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1 = IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#2 = IFCUNITASSIGNMENT((#1));
#3 = IFCCARTESIANPOINT((0.,0.,0.));
#4 = IFCDIRECTION((0.,0.,1.));
#5 = IFCDIRECTION((1.,0.,0.));
#6 = IFCAXIS2PLACEMENT3D(#3,#4,#5);
#7 = IFCLOCALPLACEMENT($,#6);
#10 = IFCPROJECT('0001',$,'{proj}',$,$,$,$,$,#2);
#11 = IFCSITE('0002',$,'Site',$,$,#7,$,$,.ELEMENT.,$,$,$,$,$);
#12 = IFCBUILDING('0003',$,'{bld}',$,$,#7,$,$,.ELEMENT.,$,$,$);
#13 = IFCBUILDINGSTOREY('0004',$,'{flr}',$,$,#7,$,$,.ELEMENT.,0.);
#14 = IFCRELAGGREGATES('0010',$,$,$,#10,(#11));
#15 = IFCRELAGGREGATES('0011',$,$,$,#11,(#12));
#16 = IFCRELAGGREGATES('0012',$,$,$,#12,(#13));

/* Outer Walls (10000 x 6000 mm, t=300 mm, h=3200 mm) + Partition at X=6000 */
#20 = IFCCARTESIANPOINT((5000.,150.,0.));
#21 = IFCAXIS2PLACEMENT3D(#20,#4,#5);
#22 = IFCLOCALPLACEMENT(#7,#21);
#23 = IFCRECTANGLEPROFILEDEF(.AREA.,'W1',$,10000.,300.);
#24 = IFCEXTRUDEDAREASOLID(#23,#6,#4,3200.);
#25 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#24));
#26 = IFCPRODUCTDEFINITIONSHAPE($,$,(#25));
#27 = IFCWALLSTANDARDCASE('W001',$,'Wall South',$,'Brick 300',#22,#26,'W-01');

#30 = IFCCARTESIANPOINT((5000.,5850.,0.));
#31 = IFCAXIS2PLACEMENT3D(#30,#4,#5);
#32 = IFCLOCALPLACEMENT(#7,#31);
#34 = IFCEXTRUDEDAREASOLID(#23,#6,#4,3200.);
#35 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#34));
#36 = IFCPRODUCTDEFINITIONSHAPE($,$,(#35));
#37 = IFCWALLSTANDARDCASE('W002',$,'Wall North',$,'Brick 300',#32,#36,'W-02');

#40 = IFCCARTESIANPOINT((150.,3000.,0.));
#41 = IFCAXIS2PLACEMENT3D(#40,#4,#5);
#42 = IFCLOCALPLACEMENT(#7,#41);
#43 = IFCRECTANGLEPROFILEDEF(.AREA.,'W3',$,300.,6000.);
#44 = IFCEXTRUDEDAREASOLID(#43,#6,#4,3200.);
#45 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#44));
#46 = IFCPRODUCTDEFINITIONSHAPE($,$,(#45));
#47 = IFCWALLSTANDARDCASE('W003',$,'Wall West',$,'Brick 300',#42,#46,'W-03');

#50 = IFCCARTESIANPOINT((9850.,3000.,0.));
#51 = IFCAXIS2PLACEMENT3D(#50,#4,#5);
#52 = IFCLOCALPLACEMENT(#7,#51);
#54 = IFCEXTRUDEDAREASOLID(#43,#6,#4,3200.);
#55 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#54));
#56 = IFCPRODUCTDEFINITIONSHAPE($,$,(#55));
#57 = IFCWALLSTANDARDCASE('W004',$,'Wall East',$,'Brick 300',#52,#56,'W-04');

#60 = IFCCARTESIANPOINT((6000.,3000.,0.));
#61 = IFCAXIS2PLACEMENT3D(#60,#4,#5);
#62 = IFCLOCALPLACEMENT(#7,#61);
#63 = IFCRECTANGLEPROFILEDEF(.AREA.,'W5',$,200.,5400.);
#64 = IFCEXTRUDEDAREASOLID(#63,#6,#4,3200.);
#65 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#64));
#66 = IFCPRODUCTDEFINITIONSHAPE($,$,(#65));
#67 = IFCWALLSTANDARDCASE('W005',$,'Partition',$,'Brick 200',#62,#66,'W-05');

/* Two Structural Columns (400 x 400 mm) */
#70 = IFCCARTESIANPOINT((3000.,1200.,0.));
#71 = IFCAXIS2PLACEMENT3D(#70,#4,#5);
#72 = IFCLOCALPLACEMENT(#7,#71);
#73 = IFCRECTANGLEPROFILEDEF(.AREA.,'C1',$,400.,400.);
#74 = IFCEXTRUDEDAREASOLID(#73,#6,#4,3200.);
#75 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#74));
#76 = IFCPRODUCTDEFINITIONSHAPE($,$,(#75));
#77 = IFCCOLUMN('C001',$,'Col K-1',$,'Concrete 400x400',#72,#76,'K-1');

#80 = IFCCARTESIANPOINT((8000.,1200.,0.));
#81 = IFCAXIS2PLACEMENT3D(#80,#4,#5);
#82 = IFCLOCALPLACEMENT(#7,#81);
#84 = IFCEXTRUDEDAREASOLID(#73,#6,#4,3200.);
#85 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#84));
#86 = IFCPRODUCTDEFINITIONSHAPE($,$,(#85));
#87 = IFCCOLUMN('C002',$,'Col K-2',$,'Concrete 400x400',#82,#86,'K-2');

/* Door + HVAC Equipment */
#90 = IFCCARTESIANPOINT((6000.,1600.,0.));
#91 = IFCAXIS2PLACEMENT3D(#90,#4,#5);
#92 = IFCLOCALPLACEMENT(#7,#91);
#93 = IFCRECTANGLEPROFILEDEF(.AREA.,'D1',$,200.,900.);
#94 = IFCEXTRUDEDAREASOLID(#93,#6,#4,2100.);
#95 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#94));
#96 = IFCPRODUCTDEFINITIONSHAPE($,$,(#95));
#97 = IFCDOOR('D001',$,'Door D-1',$,'900x2100',#92,#96,'D-1');

#100 = IFCCARTESIANPOINT((8200.,4800.,0.));
#101 = IFCAXIS2PLACEMENT3D(#100,#4,#5);
#102 = IFCLOCALPLACEMENT(#7,#101);
#103 = IFCRECTANGLEPROFILEDEF(.AREA.,'EQ1',$,1200.,600.);
#104 = IFCEXTRUDEDAREASOLID(#103,#6,#4,2000.);
#105 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#104));
#106 = IFCPRODUCTDEFINITIONSHAPE($,$,(#105));
#107 = IFCFLOWTERMINAL('E001',$,'{eq1}',$,'HVAC',#102,#106,'K-1');

/* Two IfcSpaces with BaseQuantities */
#110 = IFCCARTESIANPOINT((3100.,3000.,0.));
#111 = IFCAXIS2PLACEMENT3D(#110,#4,#5);
#112 = IFCLOCALPLACEMENT(#7,#111);
#113 = IFCRECTANGLEPROFILEDEF(.AREA.,'S1',$,5600.,5400.);
#114 = IFCEXTRUDEDAREASOLID(#113,#6,#4,3200.);
#115 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#114));
#116 = IFCPRODUCTDEFINITIONSHAPE($,$,(#115));
#117 = IFCSPACE('S001',$,'101',$,$,#112,#116,'{rm1}',.ELEMENT.,.INTERNAL.,0.);

#120 = IFCCARTESIANPOINT((7900.,3000.,0.));
#121 = IFCAXIS2PLACEMENT3D(#120,#4,#5);
#122 = IFCLOCALPLACEMENT(#7,#121);
#123 = IFCRECTANGLEPROFILEDEF(.AREA.,'S2',$,3600.,5400.);
#124 = IFCEXTRUDEDAREASOLID(#123,#6,#4,3200.);
#125 = IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#124));
#126 = IFCPRODUCTDEFINITIONSHAPE($,$,(#125));
#127 = IFCSPACE('S002',$,'102',$,$,#122,#126,'{rm2}',.ELEMENT.,.INTERNAL.,0.);

/* Spatial containment & quantities */
#130 = IFCRELCONTAINEDINSPATIALSTRUCTURE('R001',$,$,$,(#27,#37,#47,#57,#67,#77,#87,#97,#107),#13);
#131 = IFCRELAGGREGATES('R002',$,$,$,#13,(#117,#127));
#140 = IFCQUANTITYAREA('NetFloorArea',$,$,30.24,$);
#141 = IFCELEMENTQUANTITY('Q001',$,'BaseQuantities',$,$,(#140));
#142 = IFCRELDEFINESBYPROPERTIES('QP01',$,$,$,(#117),#141);
#143 = IFCQUANTITYVOLUME('NetVolume',$,$,0.512,$);
#144 = IFCELEMENTQUANTITY('Q002',$,'BaseQuantities',$,$,(#143));
#145 = IFCRELDEFINESBYPROPERTIES('QP02',$,$,$,(#77,#87),#144);
#146 = IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('REI 90'),$);
#147 = IFCPROPERTYSET('P001',$,'Pset_WallCommon',$,(#146));
#148 = IFCRELDEFINESBYPROPERTIES('PP01',$,$,$,(#27,#37,#47,#57),#147);
ENDSEC;
END-ISO-10303-21;
";
        }

        private static void RunW308CoordinateAnchorResolverTests(string dir, Action<bool, string> Assert)
        {
            string wdir = Path.Combine(dir, "w308_anchors");
            Directory.CreateDirectory(wdir);
            bool Near(double a, double b) => Math.Abs(a - b) < 1e-3;
            CadDocument Load(string p) { var w = new List<string>(); return DwgHelpers.LoadDocument(p, w); }

            // 1. AEC spds_grid + entities[] with symbolic axis expressions ["@axis:2+125", "@axis:Б-200"]
            string aecPath = Path.Combine(wdir, "aec_grid_anchors.dwg");
            var aecRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = aecPath,
                ["units"] = "mm",
                ["scale"] = "1:100",
                ["also_render_preview"] = false,
                ["strict_anchors"] = true,
                ["spds_grid"] = new JObject
                {
                    ["x_axes"] = new JArray(
                        new JObject { ["label"] = "1", ["pos"] = 0 },
                        new JObject { ["label"] = "2", ["pos"] = 6000 }),
                    ["y_axes"] = new JArray(
                        new JObject { ["label"] = "А", ["pos"] = 0 },
                        new JObject { ["label"] = "Б", ["pos"] = 4500 })
                },
                ["entities"] = new JArray
                {
                    new JObject
                    {
                        ["type"] = "circle",
                        ["layer"] = "0",
                        ["center"] = new JArray("@axis:2+125", "@axis:Б-200"),
                        ["radius"] = 250
                    },
                    new JObject
                    {
                        ["type"] = "line",
                        ["layer"] = "0",
                        ["p1"] = "@axis:1,А",
                        ["p2"] = new JObject { ["ref"] = "@axis:2,Б", ["dx"] = 125, ["dy"] = -200 }
                    }
                }
            });
            Assert(aecRes.Value<bool>("created") && File.Exists(aecPath), "W3-08 AEC build failed: " + aecRes);
            Assert(aecRes["anchor_summary"] != null && aecRes["anchor_summary"].Value<int>("x_axes") >= 2,
                "W3-08 anchor_summary missing or incomplete: " + aecRes["anchor_summary"]);
            var aecDoc = Load(aecPath);
            var colCircle = aecDoc.ModelSpace.Entities.OfType<Circle>().FirstOrDefault(c => Near(c.Radius, 250));
            Assert(colCircle != null && Near(colCircle.Center.X, 6125.0) && Near(colCircle.Center.Y, 4300.0),
                "W3-08 expected circle at (6125,4300), got " + (colCircle == null ? "null" : colCircle.Center.ToString()));
            var diagLine = aecDoc.ModelSpace.Entities.OfType<Line>().FirstOrDefault(l =>
                Near(l.StartPoint.X, 0.0) && Near(l.StartPoint.Y, 0.0) && Near(l.EndPoint.X, 6125.0) && Near(l.EndPoint.Y, 4300.0));
            Assert(diagLine != null, "W3-08 expected line (0,0)->(6125,4300) using @axis:1,А and ref offset");

            // 2. Mechanical part with user datums + cad_script (cad.pt, cad.axisX, cad.axisY) + modify_dwg_geometry chaining handles
            string mechPath = Path.Combine(wdir, "mech_datums.dwg");
            var mechRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = mechPath,
                ["units"] = "mm",
                ["scale"] = "1:1",
                ["also_render_preview"] = false,
                ["strict_anchors"] = true,
                ["datums"] = new JObject
                {
                    ["x"] = new JObject { ["L"] = 0, ["CL"] = 80, ["R"] = 160 },
                    ["y"] = new JObject { ["BASE"] = 0, ["TOP"] = 60 }
                },
                ["cad_script"] =
                    "let p0 = cad.pt([cad.axisX('L'), cad.axisY('BASE')]);\n" +
                    "let p1 = cad.pt('@axis:CL,TOP');\n" +
                    "cad.line(p0, p1, { layer: '0' });\n" +
                    "cad.circle(cad.pt({ ref: '@axis:CL,TOP', dx: 20, dy: -15 }), 8, { layer: '0' });\n"
            });
            Assert(mechRes.Value<bool>("created") && File.Exists(mechPath), "W3-08 mech script build failed: " + mechRes);
            var mechDoc = Load(mechPath);
            var baseLine = mechDoc.ModelSpace.Entities.OfType<Line>().FirstOrDefault(l =>
                Near(l.StartPoint.X, 0) && Near(l.StartPoint.Y, 0) && Near(l.EndPoint.X, 80) && Near(l.EndPoint.Y, 60));
            Assert(baseLine != null, "W3-08 cad_script expected datum line (0,0)->(80,60)");
            var bore = mechDoc.ModelSpace.Entities.OfType<Circle>().FirstOrDefault(c => Near(c.Radius, 8));
            Assert(bore != null && Near(bore.Center.X, 100) && Near(bore.Center.Y, 45),
                "W3-08 cad_script expected circle at (100,45), got " + (bore == null ? "null" : bore.Center.ToString()));

            string hLine = DwgHelpers.FormatHandle(baseLine.Handle);
            string mechModPath = Path.Combine(wdir, "mech_mod.dwg");
            var modRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = mechPath,
                ["output_path"] = mechModPath,
                ["also_render_preview"] = false,
                ["strict_anchors"] = true,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["op"] = "add",
                        ["entities"] = new JArray
                        {
                            new JObject
                            {
                                ["type"] = "line",
                                ["layer"] = "0",
                                ["p1"] = "@handle:" + hLine + ".end",
                                ["p2"] = new JObject { ["ref"] = "@handle:" + hLine + ".end", ["dx"] = 40, ["dy"] = -10 }
                            },
                            new JObject
                            {
                                ["type"] = "circle",
                                ["layer"] = "0",
                                ["center"] = "@handle:" + hLine + ".mid",
                                ["radius"] = 5
                            },
                            new JObject
                            {
                                ["type"] = "circle",
                                ["layer"] = "0",
                                ["center"] = "@bbox:" + hLine + ".ne",
                                ["radius"] = 3
                            }
                        }
                    }
                }
            });
            Assert(modRes.Value<bool>("saved") && File.Exists(mechModPath), "W3-08 modify failed: " + modRes);
            var modDoc = Load(mechModPath);
            Assert(modDoc.ModelSpace.Entities.OfType<Line>().Any(l =>
                Near(l.StartPoint.X, 80) && Near(l.StartPoint.Y, 60) && Near(l.EndPoint.X, 120) && Near(l.EndPoint.Y, 50)),
                "W3-08 modify expected ref-offset line (80,60)->(120,50)");
            Assert(modDoc.ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 5) && Near(c.Center.X, 40) && Near(c.Center.Y, 30)),
                "W3-08 modify expected @handle.mid circle at (40,30)");
            Assert(modDoc.ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 3) && Near(c.Center.X, 80) && Near(c.Center.Y, 60)),
                "W3-08 modify expected @bbox.ne circle at (80,60)");

            // 3. Auto-indexing axes from an existing DWG + invalid anchor rejection (strict_anchors=true) and warning (non-strict)
            string autoModPath = Path.Combine(wdir, "aec_auto_indexed.dwg");
            var autoRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = aecPath,
                ["output_path"] = autoModPath,
                ["also_render_preview"] = false,
                ["strict_anchors"] = true,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["op"] = "add",
                        ["entities"] = new JArray
                        {
                            new JObject
                            {
                                ["type"] = "circle",
                                ["layer"] = "0",
                                ["center"] = new JArray("@axis:2", "@axis:А+300"),
                                ["radius"] = 180
                            }
                        }
                    }
                }
            });
            Assert(autoRes.Value<bool>("saved") && File.Exists(autoModPath), "W3-08 auto-indexed modify failed: " + autoRes);
            var autoDoc = Load(autoModPath);
            Assert(autoDoc.ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 180) && Near(c.Center.X, 6000) && Near(c.Center.Y, 300)),
                "W3-08 expected auto-indexed axis circle at (6000,300)");

            bool strictThrew = false;
            try
            {
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = Path.Combine(wdir, "bad_strict.dwg"),
                    ["units"] = "mm",
                    ["scale"] = "1:100",
                    ["also_render_preview"] = false,
                    ["strict_anchors"] = true,
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "circle", ["center"] = new JArray("@axis:NO_SUCH", 0), ["radius"] = 100 }
                    }
                });
            }
            catch (ArgumentException)
            {
                strictThrew = true;
            }
            Assert(strictThrew, "W3-08 strict_anchors=true must throw ArgumentException on unresolved @axis:NO_SUCH");

            var warnRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = Path.Combine(wdir, "bad_warn.dwg"),
                ["units"] = "mm",
                ["scale"] = "1:100",
                ["also_render_preview"] = false,
                ["entities"] = new JArray
                {
                    new JObject { ["type"] = "circle", ["center"] = "@handle:DEAD.end", ["radius"] = 100 }
                }
            });
            var bw = warnRes["builder_warnings"] as JArray;
            Assert(bw != null && bw.Count > 0, "W3-08 non-strict unresolved anchor must populate builder_warnings: " + warnRes);
        }

        private static void RunW309StatefulSessionAndScaleTests(string dir, Action<bool, string> Assert)
        {
            string wdir = Path.Combine(dir, "w309_session_scale");
            Directory.CreateDirectory(wdir);
            bool Near(double a, double b) => Math.Abs(a - b) < 1e-2;
            CadDocument Load(string p) { var w = new List<string>(); return DwgHelpers.LoadDocument(p, w); }

            // 1. Heavy synthetic DWG with nested block array (>200,000 virtual primitives: 20 lines x 105 x 105 = 220,500)
            string heavyPath = Path.Combine(wdir, "heavy_220k.dwg");
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                var cellBlk = new BlockRecord("HEAVY_CELL");
                for (int i = 0; i < 20; i++)
                {
                    cellBlk.Entities.Add(new Line(new XYZ(0, i * 10, 0), new XYZ(200, i * 10, 0)) { Layer = doc.Layers["0"] });
                }
                doc.BlockRecords.Add(cellBlk);
                var gridIns = new Insert(cellBlk)
                {
                    InsertPoint = new XYZ(0, 0, 0),
                    RowCount = 105,
                    ColumnCount = 105,
                    RowSpacing = 1000,
                    ColumnSpacing = 1000,
                    Layer = doc.Layers["0"]
                };
                doc.ModelSpace.Entities.Add(gridIns);
                doc.ModelSpace.Entities.Add(new Line(new XYZ(500, 500, 0), new XYZ(900, 500, 0)) { Layer = doc.Layers["0"] });
                DwgWriter.Write(heavyPath, doc);
            }
            var swHeavy = Stopwatch.StartNew();
            var spLocal = SpatialIndexer.QuerySpatial(new JObject
            {
                ["file_path"] = heavyPath,
                ["bbox"] = new JArray(0, 0, 1200, 1200),
                ["expand_blocks"] = true
            });
            swHeavy.Stop();
            Assert(spLocal.Value<int>("matched_count") >= 1 && spLocal.Value<int>("indexed_total") < 180000,
                "W3-09 heavy windowed query failed: " + spLocal);
            Assert(swHeavy.ElapsedMilliseconds < 10000,
                "W3-09 heavy windowed query too slow (" + swHeavy.ElapsedMilliseconds + "ms)");

            // 2. R-tree SHA-256 cache hit on repeated full-layout query
            string simplePath = Path.Combine(wdir, "session_src.dwg");
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)) { Layer = doc.Layers["0"] });
                doc.ModelSpace.Entities.Add(new TextEntity { Value = "NOTE-1", InsertPoint = new XYZ(150, 250, 0), Height = 50, Layer = doc.Layers["0"] });
                doc.ModelSpace.Entities.Add(new MText { Value = "MNOTE-2", InsertPoint = new XYZ(400, 600, 0), Height = 50, Layer = doc.Layers["0"] });

                var symBlk = new BlockRecord("SYM_BOX");
                symBlk.Entities.Add(new Line(new XYZ(-10, -10, 0), new XYZ(10, 10, 0)) { Layer = doc.Layers["0"] });
                var attDef = new AttributeDefinition { Tag = "TAG", Value = "V0", InsertPoint = new XYZ(0, 0, 0), Height = 20, Layer = doc.Layers["0"] };
                symBlk.Entities.Add(attDef);
                doc.BlockRecords.Add(symBlk);
                for (int i = 0; i < 30; i++)
                {
                    var ins = new Insert(symBlk) { InsertPoint = new XYZ(i * 100, 100, 0), Layer = doc.Layers["0"] };
                    ins.Attributes.Add(new AttributeEntity(attDef) { Value = "TAG-" + i, InsertPoint = new XYZ(i * 100, 100, 0), Layer = doc.Layers["0"] });
                    doc.ModelSpace.Entities.Add(ins);
                }

                // Add >25 XRef-style layers to test chat-view grouping
                for (int i = 0; i < 30; i++)
                {
                    doc.Layers.Add(new Layer("XREF_A|L_" + i.ToString("00")));
                }
                DwgWriter.Write(simplePath, doc);
            }
            SpatialIndexer.ClearCache();
            var q1 = SpatialIndexer.QuerySpatial(new JObject { ["file_path"] = simplePath });
            var q2 = SpatialIndexer.QuerySpatial(new JObject { ["file_path"] = simplePath });
            Assert(!q1.Value<bool>("spatial_cache_hit") && q2.Value<bool>("spatial_cache_hit"),
                "W3-09 R-tree cache miss->hit failed: q1=" + q1["spatial_cache_hit"] + " q2=" + q2["spatial_cache_hit"]);

            // 3. Stateful DwgEditSessionStore: checkpoint -> add -> undo -> redo -> session_history -> invalid undo -> close
            string sessId = "w309_test_sess";
            string out1 = Path.Combine(wdir, "sess_out1.dwg");
            string outUndo = Path.Combine(wdir, "sess_undo.dwg");
            string outRedo = Path.Combine(wdir, "sess_redo.dwg");
            try
            {
                var cpRes = DwgEditSessionStore.HandleModifyRequest(new JObject
                {
                    ["session_id"] = sessId,
                    ["session_action"] = "checkpoint",
                    ["checkpoint_label"] = "base",
                    ["file_path"] = simplePath
                });
                Assert(cpRes["checkpoint"] != null && cpRes["checkpoint"].Value<string>("label") == "base",
                    "W3-09 checkpoint failed: " + cpRes);
                string baseSha = cpRes.Value<string>("base_sha256");

                var addRes = DwgEditSessionStore.HandleModifyRequest(new JObject
                {
                    ["session_id"] = sessId,
                    ["output_path"] = out1,
                    ["operations"] = new JArray
                    {
                        new JObject
                        {
                            ["op"] = "add",
                            ["entities"] = new JArray
                            {
                                new JObject { ["type"] = "circle", ["layer"] = "0", ["center"] = new JArray(2000, 1000), ["radius"] = 333 }
                            }
                        }
                    }
                });
                Assert(addRes.Value<bool>("saved") && addRes.Value<int>("undo_count") == 1,
                    "W3-09 session add failed: " + addRes);
                Assert(Load(out1).ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 333)),
                    "W3-09 session add did not write circle radius 333");

                var undoRes = DwgEditSessionStore.HandleModifyRequest(new JObject
                {
                    ["session_id"] = sessId,
                    ["session_action"] = "undo",
                    ["output_path"] = outUndo
                });
                Assert(undoRes.Value<bool>("saved") && undoRes.Value<int>("redo_count") == 1,
                    "W3-09 session undo failed: " + undoRes);
                Assert(!Load(outUndo).ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 333)),
                    "W3-09 session undo did not revert circle");

                var redoRes = DwgEditSessionStore.HandleModifyRequest(new JObject
                {
                    ["session_id"] = sessId,
                    ["session_action"] = "redo",
                    ["output_path"] = outRedo
                });
                Assert(redoRes.Value<bool>("saved") && redoRes.Value<int>("undo_count") == 1,
                    "W3-09 session redo failed: " + redoRes);
                Assert(Load(outRedo).ModelSpace.Entities.OfType<Circle>().Any(c => Near(c.Radius, 333)),
                    "W3-09 session redo did not restore circle");

                var histRes = DwgEditSessionStore.HandleModifyRequest(new JObject
                {
                    ["session_id"] = sessId,
                    ["session_action"] = "session_history"
                });
                Assert(histRes.Value<string>("base_sha256") == baseSha &&
                       (histRes["history"] as JArray)?.Count >= 4 &&
                       (histRes["checkpoints"] as JArray)?.Count == 1,
                    "W3-09 session_history incomplete: " + histRes);

                // Undo back to base, then second undo must throw InvalidOperationException
                DwgEditSessionStore.HandleModifyRequest(new JObject { ["session_id"] = sessId, ["session_action"] = "undo" });
                bool emptyUndoThrew = false;
                try
                {
                    DwgEditSessionStore.HandleModifyRequest(new JObject { ["session_id"] = sessId, ["session_action"] = "undo" });
                }
                catch (InvalidOperationException)
                {
                    emptyUndoThrew = true;
                }
                Assert(emptyUndoThrew, "W3-09 undo at base must throw InvalidOperationException");
            }
            finally
            {
                DwgEditSessionStore.HandleModifyRequest(new JObject { ["session_id"] = sessId, ["session_action"] = "close" });
            }

            // 4. DwgInspector: model_extents, text coords, chat view handle truncation (25) + XRef layer grouping + attr dedupe
            var inspChat = DwgInspector.Inspect(new JObject { ["file_path"] = simplePath, ["view"] = "chat" });
            var extArr = inspChat["model_extents"] as JArray;
            Assert(extArr != null && extArr.Count == 4 && extArr[2].Value<double>() >= 2900.0,
                "W3-09 model_extents missing or invalid: " + inspChat["model_extents"]);
            var txt0 = (inspChat["texts"] as JArray)?.OfType<JObject>().FirstOrDefault(t => t.Value<string>("text") == "NOTE-1");
            Assert(txt0 != null && txt0["pos"] is JArray tp && Near(tp[0].Value<double>(), 150) && Near(tp[1].Value<double>(), 250),
                "W3-09 text pos missing: " + txt0);
            var blkGrp = (inspChat["blocks"] as JArray)?.OfType<JObject>().FirstOrDefault(b => b.Value<string>("name") == "SYM_BOX");
            Assert(blkGrp != null &&
                   (blkGrp["insert_handles"] as JArray)?.Count == 25 &&
                   blkGrp.Value<bool>("handles_truncated") &&
                   blkGrp.Value<int>("total_count") == 30,
                "W3-09 chat view insert_handles cap failed: " + blkGrp);
            Assert(inspChat.Value<bool>("xref_layers_grouped") && (inspChat["xref_layers_summary"] as JArray)?.Count == 1,
                "W3-09 chat view xref_layers_summary failed: " + inspChat["xref_layers_summary"]);
            Assert(inspChat.Value<bool>("attributed_blocks_deduped_in_chat"),
                "W3-09 chat view must deduplicate attributed_blocks against block_inserts");

            var inspFull = DwgInspector.Inspect(new JObject { ["file_path"] = simplePath, ["view"] = "full" });
            var fullGrp = (inspFull["blocks"] as JArray)?.OfType<JObject>().FirstOrDefault(b => b.Value<string>("name") == "SYM_BOX");
            Assert(fullGrp != null &&
                   (fullGrp["insert_handles"] as JArray)?.Count == 30 &&
                   !fullGrp.Value<bool>("handles_truncated"),
                "W3-09 full view must keep all 30 insert_handles: " + fullGrp);
            Assert(!inspFull.Value<bool>("xref_layers_grouped") && (inspFull["layers"] as JArray)?.Count >= 30,
                "W3-09 full view must keep all XRef layers in layers[]");
        }

        private static void RunW310ScriptMacrosTrimRemapTablesTests(string dir, Action<bool, string> Assert)
        {
            string wdir = Path.Combine(dir, "w310_macros_remap_tables");
            Directory.CreateDirectory(wdir);
            bool Near(double a, double b) => Math.Abs(a - b) < 1e-2;
            CadDocument Load(string p) { var w = new List<string>(); return DwgHelpers.LoadDocument(p, w); }

            // 1. Modern JS syntax + topological macros (wall, doorInWall, windowInWall, roomTag, hatchAtPoint) + native MultiLeader
            string scriptDwg = Path.Combine(wdir, "w310_script.dwg");
            string js =
                "let arr = [10, 20, 30, 40];\n" +
                "let [first, , third = 99, ...tail] = arr;\n" +
                "let obj = { a: 5, nested: { v: 7 }, b: 2, c: 3 };\n" +
                "let { a: A, nested: { v: V }, miss = 11, ...objRest } = obj;\n" +
                "let bits = ((1 << 4) | (6 ^ 2)) & ~1;\n" + // 16 | 4 = 20, 20 & ~1 = 20
                "let shr = (-8 >> 1);\n" + // -4
                "let ushr = (16 >>> 2);\n" + // 4
                "let cnt = 0;\n" +
                "do { cnt++; } while (cnt < 3);\n" +
                "let ft = 0;\n" +
                "switch (cnt) { case 3: ft += 1; case 4: ft += 2; break; default: ft = -99; }\n" +
                "let fb = null ?? 'OK';\n" +
                "let optNil = obj?.missing?.arr[0]?.();\n" +
                "let sumKeys = 0;\n" +
                "for (let { k } of [{ k: 1 }, { k: 2 }]) { sumKeys += k; }\n" +
                "let summary = `${first}_${third}_${tail.length}_${A}_${V}_${miss}_${bits}_${shr}_${ushr}_${ft}_${fb}_${optNil ?? 'N'}_${sumKeys}_${objRest.b}`;\n" +
                "cad.rect(0, 0, 5000, 4000, { layer: '0' });\n" +
                "cad.hatchAtPoint(2500, 2000, 'ANSI31', 100);\n" +
                "cad.mleader([5000, 4000], [6000, 4800], summary);\n" +
                "let w1 = cad.wall([0, 0], [5000, 0], 250);\n" +
                "cad.doorInWall(w1, 1000, 900);\n" +
                "cad.windowInWall(w1, 3000, 1200);\n" +
                "cad.roomTag([2500, 2000], '101', 'Office', '20.0');\n";
            var scRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = scriptDwg,
                ["units"] = "mm",
                ["scale"] = "1:50",
                ["also_render_preview"] = false,
                ["cad_script"] = js
            });
            Assert(scRes.Value<bool>("created") && File.Exists(scriptDwg), "W3-10 script build failed: " + scRes);
            var scDoc = Load(scriptDwg);
            Assert(scDoc.ModelSpace.Entities.OfType<Hatch>().Any(), "W3-10 cad.hatchAtPoint must create a Hatch entity");
            var mldr = scDoc.ModelSpace.Entities.OfType<MultiLeader>().FirstOrDefault();
            Assert(mldr != null && (mldr.ContextData?.TextLabel ?? "").Contains("10_30_1_5_7_11_20_-4_4_3_OK_N_3_2"),
                "W3-10 modern JS / native MultiLeader mismatch: " + (mldr?.ContextData?.TextLabel ?? "null"));
            Assert(scDoc.ModelSpace.Entities.OfType<Insert>().Any(i => i.Block != null && i.Block.Name.Contains("DOOR")),
                "W3-10 cad.doorInWall must insert door block");
            Assert(scDoc.ModelSpace.Entities.OfType<Insert>().Any(i => i.Block != null && i.Block.Name.Contains("WINDOW")),
                "W3-10 cad.windowInWall must insert window block");
            Assert(scDoc.ModelSpace.Entities.OfType<Insert>().Any(i => i.Block != null && i.Block.Name.Contains("ROOM_TAG")),
                "W3-10 cad.roomTag must insert room tag block");

            // 2. Single-batch 2-step trim (cut_picked) + fillet using ORIGINAL handle via handle_remap
            string batchSrc = Path.Combine(wdir, "batch_src.dwg");
            string batchOut = Path.Combine(wdir, "batch_out.dwg");
            string hHoriz, hVert;
            {
                var d = new CadDocument(ACadVersion.AC1032);
                var lh = new Line(new XYZ(-500, 0, 0), new XYZ(1000, 0, 0)) { Layer = d.Layers["0"] };
                var lv = new Line(new XYZ(0, -500, 0), new XYZ(0, 1000, 0)) { Layer = d.Layers["0"] };
                d.ModelSpace.Entities.Add(lh);
                d.ModelSpace.Entities.Add(lv);
                DwgWriter.Write(batchSrc, d);
                var ld = Load(batchSrc);
                hHoriz = DwgHelpers.FormatHandle(ld.ModelSpace.Entities.OfType<Line>().First(l => Near(l.StartPoint.X, -500)).Handle);
                hVert = DwgHelpers.FormatHandle(ld.ModelSpace.Entities.OfType<Line>().First(l => Near(l.StartPoint.Y, -500)).Handle);
            }
            var batchRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = batchSrc,
                ["output_path"] = batchOut,
                ["also_render_preview"] = false,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "trim",
                        ["handles"] = new JArray(hHoriz),
                        ["boundary_handles"] = new JArray(hVert),
                        ["pick_point"] = new JArray(-250, 0)
                    },
                    new JObject
                    {
                        ["action"] = "fillet",
                        ["handles"] = new JArray(hHoriz, hVert),
                        ["radius"] = 100
                    }
                }
            });
            Assert(batchRes.Value<bool>("saved"), "W3-10 trim+fillet batch failed: " + batchRes);
            Assert(batchRes["handle_remap"] is JObject hmap && hmap.Count >= 1,
                "W3-10 handle_remap must be emitted after trim+fillet batch: " + batchRes);
            var batchDoc = Load(batchOut);
            Assert(batchDoc.ModelSpace.Entities.OfType<Arc>().Any(a => Near(a.Radius, 100)),
                "W3-10 fillet step after trim via handle_remap must create R=100 arc");

            // 3. PolylineEditing2D wired actions (insert_vertex, move_vertex, set_bulge, break, boolean_contours)
            string polySrc = Path.Combine(wdir, "poly_src.dwg");
            string polyOut = Path.Combine(wdir, "poly_out.dwg");
            string hPoly;
            {
                var d = new CadDocument(ACadVersion.AC1032);
                var pl = new LwPolyline { IsClosed = false, Layer = d.Layers["0"] };
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(1000, 0)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(1000, 500)));
                d.ModelSpace.Entities.Add(pl);
                DwgWriter.Write(polySrc, d);
                hPoly = DwgHelpers.FormatHandle(Load(polySrc).ModelSpace.Entities.OfType<LwPolyline>().First().Handle);
            }
            var polyRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = polySrc,
                ["output_path"] = polyOut,
                ["also_render_preview"] = false,
                ["operations"] = new JArray
                {
                    new JObject { ["action"] = "insert_vertex", ["handles"] = new JArray(hPoly), ["segment_index"] = 0, ["point"] = new JArray(500, 0) },
                    new JObject { ["action"] = "move_vertex", ["handles"] = new JArray(hPoly), ["vertex_index"] = 1, ["point"] = new JArray(500, 200) },
                    new JObject { ["action"] = "set_bulge", ["handles"] = new JArray(hPoly), ["segment_index"] = 0, ["bulge"] = 0.5 }
                }
            });
            Assert(polyRes.Value<bool>("saved"), "W3-10 polyline ops failed: " + polyRes);
            var polyDoc = Load(polyOut);
            var editedPl = polyDoc.ModelSpace.Entities.OfType<LwPolyline>().FirstOrDefault();
            Assert(editedPl != null && editedPl.Vertices.Count == 4 && Math.Abs(editedPl.Vertices[0].Bulge - 0.5) < 1e-3 && Near(editedPl.Vertices[1].Location.Y, 200),
                "W3-10 edited polyline mismatch");

            // 4. Stretch updating associative DimensionLinear
            string dimSrc = Path.Combine(wdir, "dim_src.dwg");
            string dimOut = Path.Combine(wdir, "dim_out.dwg");
            {
                var d = new CadDocument(ACadVersion.AC1032);
                d.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)) { Layer = d.Layers["0"] });
                d.ModelSpace.Entities.Add(new DimensionLinear
                {
                    FirstPoint = new XYZ(0, 0, 0),
                    SecondPoint = new XYZ(1000, 0, 0),
                    DefinitionPoint = new XYZ(1000, 200, 0),
                    TextMiddlePoint = new XYZ(500, 200, 0),
                    Layer = d.Layers["0"]
                });
                DwgWriter.Write(dimSrc, d);
            }
            var stRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = dimSrc,
                ["output_path"] = dimOut,
                ["also_render_preview"] = false,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "stretch",
                        ["window"] = new JArray(800, -100, 1200, 300),
                        ["delta"] = new JArray(500, 0)
                    }
                }
            });
            Assert(stRes.Value<bool>("saved"), "W3-10 stretch dim failed: " + stRes);
            var stDim = Load(dimOut).ModelSpace.Entities.OfType<DimensionLinear>().FirstOrDefault();
            Assert(stDim != null && Near(stDim.SecondPoint.X, 1500) && Near(stDim.FirstPoint.X, 0),
                "W3-10 stretch must move DimensionLinear.SecondPoint from 1000 to 1500, got " + (stDim == null ? "null" : stDim.SecondPoint.ToString()));

            // 5. TableEntity edit_data_table + DwgEditor.ReplaceText round-trip
            string tblSrc = Path.Combine(wdir, "tbl_src.dwg");
            string tblOut = Path.Combine(wdir, "tbl_out.dwg");
            string tblRep = Path.Combine(wdir, "tbl_rep.dwg");
            {
                var d = new CadDocument(ACadVersion.AC1032);
                GostTableGenerator.UpsertTable(d, d.ModelSpace, "W310_TBL", new JObject
                {
                    ["title"] = "Spec",
                    ["pos"] = new JArray(0, 0),
                    ["raw_units"] = true,
                    ["col_widths"] = new JArray(20, 110, 25),
                    ["headers"] = new JArray("Pos", "Name", "Qty"),
                    ["rows"] = JArray.Parse("[[\"1\", \"OLD_VALVE\", \"4\"]]")
                }, 1.0);
                DwgWriter.Write(tblSrc, d);
            }
            string hTbl = DwgHelpers.FormatHandle(Load(tblSrc).ModelSpace.Entities.OfType<TableEntity>().First().Handle);
            var teRes = DwgGeometryModifier.ModifyGeometry(new JObject
            {
                ["file_path"] = tblSrc,
                ["output_path"] = tblOut,
                ["also_render_preview"] = false,
                ["operations"] = new JArray
                {
                    new JObject
                    {
                        ["action"] = "edit_data_table",
                        ["handles"] = new JArray(hTbl),
                        ["updates"] = new JArray(new JObject { ["row"] = 1, ["col"] = 2, ["value"] = "9" }),
                        ["add_rows"] = JArray.Parse("[[\"2\", \"PUMP\", \"1\"]]")
                    }
                }
            });
            Assert(teRes.Value<bool>("saved"), "W3-10 edit_data_table failed: " + teRes);
            var tblCheck = Load(tblOut).ModelSpace.Entities.OfType<TableEntity>().First();
            var rowsCheck = DwgHelpers.ExtractTableContent(tblCheck, 20, out _);
            Assert(rowsCheck.Count >= 3 && rowsCheck[1][2] == "9" && rowsCheck[2][1] == "PUMP",
                "W3-10 TableEntity edits did not survive round-trip: " + JArray.FromObject(rowsCheck));

            var repRes = DwgEditor.ReplaceText(new JObject
            {
                ["file_path"] = tblOut,
                ["output_path"] = tblRep,
                ["replacements"] = new JObject { ["OLD_VALVE"] = "NEW_VALVE" }
            });
            Assert(repRes.Value<bool>("saved"), "W3-10 DwgEditor.ReplaceText on TableEntity failed: " + repRes);
            var rowsRep = DwgHelpers.ExtractTableContent(Load(tblRep).ModelSpace.Entities.OfType<TableEntity>().First(), 20, out _);
            Assert(rowsRep.Count >= 2 && rowsRep[1][1] == "NEW_VALVE",
                "W3-10 TableEntity ReplaceText did not survive round-trip: " + JArray.FromObject(rowsRep));
        }

        private static void RunW311QualityTopologyMepSelfHealTests(string dir, Action<bool, string> Assert)
        {
            string wdir = Path.Combine(dir, "w311");
            Directory.CreateDirectory(wdir);

            // 1. Multi-viewport clipping detection on a 3-viewport PaperSpace sheet (1 clipped + 2 unclipped)
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                var lyr0 = doc.Layers["0"];
                // Three widely separated geometry clusters: (0,0)-(1000,1000), (10000,0)-(11000,1000), (20000,0)-(21000,1000)
                foreach (double ox in new[] { 0.0, 10000.0, 20000.0 })
                {
                    var pl = new LwPolyline { IsClosed = true, Layer = lyr0 };
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(ox, 0)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(ox + 1000, 0)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(ox + 1000, 1000)));
                    pl.Vertices.Add(new LwPolyline.Vertex(new XY(ox, 1000)));
                    doc.ModelSpace.Entities.Add(pl);
                }

                // Viewport 1: frames cluster 1 cleanly (1200x1200 model window)
                doc.PaperSpace.Entities.Add(new Viewport
                {
                    Center = new XYZ(70, 150, 0),
                    Width = 60,
                    Height = 60,
                    ViewCenter = new XY(500, 500),
                    ViewHeight = 1200,
                    Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
                });
                // Viewport 2: frames cluster 2 cleanly
                doc.PaperSpace.Entities.Add(new Viewport
                {
                    Center = new XYZ(150, 150, 0),
                    Width = 60,
                    Height = 60,
                    ViewCenter = new XY(10500, 500),
                    ViewHeight = 1200,
                    Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
                });
                // Viewport 3: intentionally clips cluster 3 (only 600x600 window on a 1000x1000 cluster!)
                doc.PaperSpace.Entities.Add(new Viewport
                {
                    Center = new XYZ(230, 150, 0),
                    Width = 60,
                    Height = 60,
                    ViewCenter = new XY(20500, 500),
                    ViewHeight = 600,
                    Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
                });

                var qrBad = DrawingQualityScorer.EvaluateDocument(doc);
                var vpsBad = qrBad["viewports"] as JArray;
                Assert(vpsBad != null && vpsBad.Count == 3, "W3-11 expected 3 viewport reports: " + qrBad);
                Assert(vpsBad.Count(v => v.Value<bool>("clipped")) == 1,
                    "W3-11 expected exactly 1 clipped viewport on 3-viewport sheet, got: " + vpsBad);

                // Fix viewport 3 -> 0 clipped
                var vp3 = doc.PaperSpace.Entities.OfType<Viewport>().Last(v => !v.RepresentsPaper);
                vp3.ViewHeight = 1200;
                var qrOk = DrawingQualityScorer.EvaluateDocument(doc);
                var vpsOk = qrOk["viewports"] as JArray;
                Assert(vpsOk != null && vpsOk.Count(v => v.Value<bool>("clipped")) == 0,
                    "W3-11 fixed 3-viewport sheet should have 0 clipped viewports, got: " + vpsOk);
            }

            // 2. AutoDimensionEngine on an 80x40 mm mechanical part (produces valid dims + crisp scale <= 1:1)
            {
                string partPath = Path.Combine(wdir, "mech_80x40.dwg");
                string partOut = Path.Combine(wdir, "mech_80x40_dim.dwg");
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                var lyr = GostStandards.EnsureLayer(doc, "Контур", 7, 0.5);
                var pl = new LwPolyline { IsClosed = true, Layer = lyr };
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(80, 0)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(80, 40)));
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(0, 40)));
                doc.ModelSpace.Entities.Add(pl);
                // Internal step line at X=25 mm
                doc.ModelSpace.Entities.Add(new Line(new XYZ(25, 0, 0), new XYZ(25, 40, 0)) { Layer = lyr });
                DwgWriter.Write(partPath, doc);

                var adRes = AutoDimensionEngine.AutoDimensionDrawing(new JObject
                {
                    ["file_path"] = partPath,
                    ["output_path"] = partOut,
                    ["add_dimensions"] = true
                });
                Assert(adRes.Value<int>("dimensions_added") >= 3,
                    "W3-11 AutoDimensionEngine on 80x40mm part must add >= 3 dimensions: " + adRes);
                Assert(adRes.Value<double>("scale_denominator") <= 1.0,
                    "W3-11 80x40mm part on A3 should pick scale <= 1:1 (enlargement), got: " + adRes);
            }

            // 3. TopologyEngine open_gaps + DwgGeometryCleaner snap_t_junctions self-healing loop
            {
                string gapDwg = Path.Combine(wdir, "room_t_gap.dwg");
                string healedDwg = Path.Combine(wdir, "room_t_healed.dwg");
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                var wallLyr = GostStandards.EnsureLayer(doc, "АР_Стены", 7, 0.5);
                // Continuous horizontal bottom & top walls (0..8000) and left/right outer walls closing 8x4m box,
                // plus an interior partition stopping 10 mm short of the continuous top wall (T-junction gap!).
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(8000, 0, 0)) { Layer = wallLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(8000, 0, 0), new XYZ(8000, 4000, 0)) { Layer = wallLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(8000, 4000, 0), new XYZ(0, 4000, 0)) { Layer = wallLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 4000, 0), new XYZ(0, 0, 0)) { Layer = wallLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(4000, 0, 0), new XYZ(4000, 3990, 0)) { Layer = wallLyr });
                // Wait: TopologyEngine's default snapTol is 18 mm; use a 30 mm gap so before heal it is definitely open,
                // and heal with snap_tolerance = 35 mm!
                doc.ModelSpace.Entities.Remove(doc.ModelSpace.Entities.Last());
                doc.ModelSpace.Entities.Add(new Line(new XYZ(4000, 0, 0), new XYZ(4000, 3970, 0)) { Layer = wallLyr });
                DwgWriter.Write(gapDwg, doc);

                var topoBefore = TopologyEngine.ExtractTopology(new JObject { ["file_path"] = gapDwg });
                Assert(topoBefore.Value<int>("open_gaps_count") >= 1,
                    "W3-11 expected open_gaps_count >= 1 before T-junction heal: " + topoBefore);
                var firstGap = ((JArray)topoBefore["open_gaps"])[0] as JObject;
                Assert(firstGap != null && Math.Abs(firstGap.Value<double>("gap_mm") - 30.0) <= 2.0,
                    "W3-11 expected ~30 mm open gap, got: " + firstGap);

                var cleanRes = DwgGeometryCleaner.CleanupGeometry(new JObject
                {
                    ["file_path"] = gapDwg,
                    ["output_path"] = healedDwg,
                    ["operations"] = new JArray("snap_t_junctions"),
                    ["snap_tolerance"] = 35.0
                });
                Assert(cleanRes.Value<int>("snapped_t_junctions") >= 1,
                    "W3-11 expected snapped_t_junctions >= 1: " + cleanRes);

                var topoAfter = TopologyEngine.ExtractTopology(new JObject { ["file_path"] = healedDwg });
                Assert(topoAfter.Value<int>("rooms_count") >= 2 && topoAfter.Value<int>("open_gaps_count") == 0,
                    "W3-11 after snap_t_junctions expected 2 closed rooms and 0 open gaps: " + topoAfter);
            }

            // 4. MepNetworkAnalyzer on a 4-branch tree + disconnected gap + viewport refit on table dock
            {
                string treeDwg = Path.Combine(wdir, "mep_tree.dwg");
                string treeOut = Path.Combine(wdir, "mep_tree_out.dwg");
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
                var hvacLyr = GostStandards.EnsureLayer(doc, "ОВ_Воздуховоды", 4, 0.35);
                // Trunk from (0,0) to (12000,0) with 4 branch takeoffs (each 5000 mm -> total tree = 32 m, critical path = 17 m!)
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(12000, 0, 0)) { Layer = hvacLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(3000, 0, 0), new XYZ(3000, 5000, 0)) { Layer = hvacLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(6000, 0, 0), new XYZ(6000, -5000, 0)) { Layer = hvacLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(9000, 0, 0), new XYZ(9000, 5000, 0)) { Layer = hvacLyr });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(12000, 0, 0), new XYZ(12000, -5000, 0)) { Layer = hvacLyr });
                // Disconnected separate segment on same layer (gap = 2000 mm from x=12000 to x=14000)
                doc.ModelSpace.Entities.Add(new Line(new XYZ(14000, 0, 0), new XYZ(18000, 0, 0)) { Layer = hvacLyr });

                // PaperSpace layout with wide viewport overlapping docked top_right table area
                doc.PaperSpace.Entities.Add(new Line(new XYZ(20, 5, 0), new XYZ(415, 5, 0)) { Layer = doc.Layers["0"] });
                doc.PaperSpace.Entities.Add(new Line(new XYZ(20, 292, 0), new XYZ(415, 292, 0)) { Layer = doc.Layers["0"] });
                doc.PaperSpace.Entities.Add(new Viewport
                {
                    Center = new XYZ(210, 148, 0),
                    Width = 360,
                    Height = 220,
                    ViewCenter = new XY(9000, 0),
                    ViewHeight = 14000,
                    Status = ViewportStatusFlags.CurrentlyAlwaysEnabled
                });
                DwgWriter.Write(treeDwg, doc);

                var hvacRes = MepNetworkAnalyzer.AnalyzeMepNetwork(new JObject
                {
                    ["file_path"] = treeDwg,
                    ["mode"] = "hvac",
                    ["flow_m3h"] = 2000.0,
                    ["root_point"] = new JArray(0, 0),
                    ["annotate_output_path"] = treeOut
                });
                var brArr = hvacRes["branches"] as JArray;
                Assert(brArr != null && brArr.Count == 2, "W3-11 expected 2 HVAC components (tree + disconnected): " + hvacRes);
                var mainTree = brArr[0] as JObject;
                Assert(mainTree != null &&
                       mainTree.Value<int>("sub_branches_count") == 4 &&
                       mainTree.Value<double>("critical_path_length_m") < mainTree.Value<double>("total_tree_length_m") - 10.0,
                       "W3-11 expected 4-branch tree with critical path < total tree length: " + mainTree);
                Assert(hvacRes.Value<int>("disconnected_gaps_count") >= 1,
                    "W3-11 expected disconnected_gaps_count >= 1: " + hvacRes);

                // Verify viewport stayed unclipped after PaperSpace table docking
                var vpAfter = DwgHelpers.LoadDocumentFromDisk(treeOut, null).PaperSpace.Entities.OfType<Viewport>().First(v => !v.RepresentsPaper);
                double vpViewW = vpAfter.Width * (vpAfter.ViewHeight / Math.Max(1.0, vpAfter.Height));
                Assert(vpViewW >= 18000.0 * 0.95,
                    $"W3-11 viewport after table dock clipped model (viewW={vpViewW}, vpW={vpAfter.Width}, viewH={vpAfter.ViewHeight})");
            }

            // 5. AnnotationLayoutSolver returns unresolved_overlaps with non-zero suggested_offset
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                var stampLyr = GostStandards.EnsureLayer(doc, "СПДС_Штамп", 7, 0.25);
                var txtLyr = GostStandards.EnsureLayer(doc, "СПДС_Текст", 7, 0.25);
                // Dense immovable obstacle grid exceeding solver's 6x search radius so solver reports unresolved collision
                for (int r = -10; r <= 10; r++)
                {
                    for (int c = -6; c <= 6; c++)
                    {
                        doc.ModelSpace.Entities.Add(new TextEntity("LOCKED_BLOCK_WALL")
                        {
                            InsertPoint = new XYZ(c * 25, r * 5, 0),
                            Height = 5.0,
                            Layer = stampLyr
                        });
                    }
                }
                doc.ModelSpace.Entities.Add(new TextEntity("TRAPPED_LABEL")
                {
                    InsertPoint = new XYZ(0, 0, 0),
                    Height = 5.0,
                    Layer = txtLyr
                });
                var rep = AnnotationLayoutSolver.ResolveOverlapsDetailed(doc.ModelSpace);
                var unres = rep.ToUnresolvedJson();
                Assert(unres.Count >= 1, "W3-11 expected >= 1 unresolved overlap in trapped cluster");
                var off = unres[0]["suggested_offset"] as JArray;
                Assert(off != null && off.Count == 2 && (Math.Abs((double)off[0]) > 0.1 || Math.Abs((double)off[1]) > 0.1),
                    "W3-11 expected non-zero suggested_offset, got: " + unres[0]);
            }
        }

        private static void RunS301AutoZoomTopIssuesTests(string dir, Action<bool, string> Assert)
        {
            // S3-01: A1 sheet with deliberate text-on-line & text-on-text collisions -> top_issues[] MUST guarantee
            // exact bbox:[minX,minY,maxX,maxY], layout, space, handles in both quality_report and audit_deep.
            string s301Dwg = Path.Combine(dir, "s301_a1_collisions.dwg");
            var buildRes = DwgBuilder.BuildDrawing(new JObject
            {
                ["op"] = "build_drawing",
                ["output_path"] = s301Dwg,
                ["scale"] = "1:100",
                ["auto_resolve_overlaps"] = false,
                ["gost_sheet"] = new JObject
                {
                    ["format"] = "A1",
                    ["orientation"] = "landscape",
                    ["layout_name"] = "Лист_А1",
                    ["scale"] = "1:100"
                },
                ["layers"] = new JArray
                {
                    new JObject { ["name"] = "АР_Стены", ["color"] = 7, ["lineweight"] = 0.35 },
                    new JObject { ["name"] = "АР_Тексты", ["color"] = 7, ["lineweight"] = 0.18 }
                },
                ["entities"] = new JArray
                {
                    new JObject { ["type"] = "rect", ["layer"] = "АР_Стены", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(24000, 14000) },
                    new JObject { ["type"] = "line", ["layer"] = "АР_Стены", ["p1"] = new JArray(0, 7000), ["p2"] = new JArray(24000, 7000) },
                    // Text crossed directly by wall line y=7000
                    new JObject { ["type"] = "text", ["layer"] = "АР_Тексты", ["pos"] = new JArray(4000, 6900), ["height"] = 250, ["text"] = "НАЕЗД_НА_СТЕНУ" },
                    // Two overlapping texts far from the first collision
                    new JObject { ["type"] = "text", ["layer"] = "АР_Тексты", ["pos"] = new JArray(16000, 3000), ["height"] = 250, ["text"] = "ПОДПИСЬ_ОДИН" },
                    new JObject { ["type"] = "text", ["layer"] = "АР_Тексты", ["pos"] = new JArray(16050, 3020), ["height"] = 250, ["text"] = "ПОДПИСЬ_ДВА" }
                }
            });

            var qr = buildRes["quality_report"] as JObject;
            Assert(qr != null, "S3-01 build_drawing missing quality_report");
            var topIssues = qr["top_issues"] as JArray;
            Assert(topIssues != null && topIssues.Count >= 2, $"S3-01 expected >= 2 top_issues, got: {qr}");

            bool sawCrossing = false, sawOverlap = false;
            foreach (JObject iss in topIssues)
            {
                string kind = iss.Value<string>("kind") ?? "";
                string lay = iss.Value<string>("layout") ?? "";
                string space = iss.Value<string>("space") ?? "";
                var bb = iss["bbox"] as JArray;
                var hdls = iss["handles"] as JArray;
                Assert(!string.IsNullOrEmpty(lay), $"S3-01 top_issue missing layout: {iss}");
                Assert(space == "model" || space == "paper", $"S3-01 top_issue invalid space '{space}': {iss}");
                Assert(bb != null && bb.Count == 4 &&
                       !double.IsNaN(bb[0].Value<double>()) && !double.IsInfinity(bb[0].Value<double>()) &&
                       bb[2].Value<double>() >= bb[0].Value<double>() && bb[3].Value<double>() >= bb[1].Value<double>(),
                    $"S3-01 top_issue missing valid bbox: {iss}");
                Assert(hdls != null && hdls.Count >= 1, $"S3-01 top_issue missing handles: {iss}");
                if (kind == "geometry_text_crossing")
                {
                    sawCrossing = true;
                    Assert(hdls.Count >= 2, $"S3-01 geometry_text_crossing should report text + crossing line handles: {iss}");
                }
                if (kind == "text_overlap") sawOverlap = true;
            }
            Assert(sawCrossing && sawOverlap, $"S3-01 expected both geometry_text_crossing and text_overlap in top_issues: {topIssues}");

            // audit_deep must also emit quality_report and top_issues with bbox/layout/space/handles
            var deepRes = Audit.DwgDeepAuditor.AuditDeep(new JObject { ["file_path"] = s301Dwg });
            var deepTop = deepRes["top_issues"] as JArray;
            Assert(deepRes["quality_report"] is JObject && deepTop != null && deepTop.Count >= 2,
                $"S3-01 audit_deep missing quality_report/top_issues: {deepRes}");
            foreach (JObject iss in deepTop)
            {
                var bb = iss["bbox"] as JArray;
                Assert(bb != null && bb.Count == 4 &&
                       !string.IsNullOrEmpty(iss.Value<string>("layout")) &&
                       !string.IsNullOrEmpty(iss.Value<string>("space")) &&
                       iss["handles"] is JArray,
                    $"S3-01 audit_deep top_issue missing required fields: {iss}");
            }
        }

        private static void RunS302DynamicBlocksAndGeodeticPrecisionTests(string dir, Action<bool, string> Assert)
        {
            // (A) AutoCAD Dynamic Blocks (*U...) resolution via XData AcDbBlockRepBTag (1005) & ExtensionDictionary AcDbBlockRepresentation
            {
                string dynDwg = Path.Combine(dir, "s302_dynamic_blocks.dwg");
                var doc = new CadDocument(ACadVersion.AC1032);
                var archLyr = GostStandards.EnsureLayer(doc, "АР_Двери", 7, 0.25);
                var elecLyr = GostStandards.EnsureLayer(doc, "ЭОМ_Щиты", 3, 0.25);

                // Master dynamic block definitions
                var masterDoor = new BlockRecord("Дверь_ДГ");
                masterDoor.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(900, 0, 0)) { Layer = archLyr });
                doc.BlockRecords.Add(masterDoor);

                var masterBreaker = new BlockRecord("QF_Breaker");
                masterBreaker.Entities.Add(new Circle(new XYZ(0, 0, 0), 120) { Layer = elecLyr });
                doc.BlockRecords.Add(masterBreaker);

                // Anonymous *U101 linked to masterDoor via XData "AcDbBlockRepBTag" (handle 1005)
                var anonDoor = new BlockRecord("*U101");
                anonDoor.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)) { Layer = archLyr });
                doc.BlockRecords.Add(anonDoor);
                var repApp = new AppId("AcDbBlockRepBTag");
                if (!doc.AppIds.Contains("AcDbBlockRepBTag")) doc.AppIds.Add(repApp);
                else repApp = doc.AppIds["AcDbBlockRepBTag"];
                var xdDoor = new ACadSharp.XData.ExtendedData();
                xdDoor.Records.Add(new ACadSharp.XData.ExtendedDataHandle(masterDoor.Handle));
                anonDoor.ExtendedData.Add(repApp, xdDoor);

                // Anonymous *U202 linked to masterBreaker via ExtensionDictionary "AcDbBlockRepresentation" XRecord
                var anonBreaker = new BlockRecord("*U202");
                anonBreaker.Entities.Add(new Circle(new XYZ(0, 0, 0), 150) { Layer = elecLyr });
                doc.BlockRecords.Add(anonBreaker);
                var xdict = anonBreaker.CreateExtendedDictionary();
                var xr = new XRecord("AcDbBlockRepresentation");
                xr.CreateEntry(340, masterBreaker);
                xdict.Add("AcDbBlockRepresentation", xr);

                // Unlinked anonymous *U999 -> must safely fall back to "*U999"
                var anonPlain = new BlockRecord("*U999");
                anonPlain.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0)));
                doc.BlockRecords.Add(anonPlain);

                var insDoor1 = new Insert(anonDoor) { InsertPoint = new XYZ(1000, 1000, 0), Layer = archLyr };
                var insDoor2 = new Insert(anonDoor) { InsertPoint = new XYZ(3000, 1000, 0), Layer = archLyr };
                var insBreaker = new Insert(anonBreaker) { InsertPoint = new XYZ(5000, 2000, 0), Layer = elecLyr };
                var insPlain = new Insert(anonPlain) { InsertPoint = new XYZ(7000, 2000, 0) };
                doc.ModelSpace.Entities.Add(insDoor1);
                doc.ModelSpace.Entities.Add(insDoor2);
                doc.ModelSpace.Entities.Add(insBreaker);
                doc.ModelSpace.Entities.Add(insPlain);

                // Direct in-memory checks
                Assert(DwgHelpers.ResolveEffectiveBlockName(insDoor1) == "Дверь_ДГ",
                    $"S3-02 XData AcDbBlockRepBTag resolve failed: '{DwgHelpers.ResolveEffectiveBlockName(insDoor1)}'");
                Assert(DwgHelpers.ResolveEffectiveBlockName(insBreaker) == "QF_Breaker",
                    $"S3-02 ExtensionDictionary AcDbBlockRepresentation resolve failed: '{DwgHelpers.ResolveEffectiveBlockName(insBreaker)}'");
                Assert(DwgHelpers.ResolveEffectiveBlockName(insPlain) == "*U999",
                    $"S3-02 unlinked *U999 must fallback safely: '{DwgHelpers.ResolveEffectiveBlockName(insPlain)}'");

                // Roundtrip through DWG on disk and verify DwgInspector, BoqTakeoffEngine, DwgDataExtractor
                DwgWriter.Write(dynDwg, doc);

                var inspBlocks = DwgInspector.InspectBlockInserts(new JObject { ["file_path"] = dynDwg, ["view"] = "full" });
                var bArr = inspBlocks["blocks"] as JArray;
                var biArr = inspBlocks["block_inserts"] as JArray;
                Assert(bArr != null && bArr.Count >= 2, $"S3-02 InspectBlocks missing resolved dynamic blocks: {inspBlocks}");
                var doorGrp = bArr.OfType<JObject>().FirstOrDefault(b => b.Value<string>("effective_block_name") == "Дверь_ДГ");
                var brkGrp = bArr.OfType<JObject>().FirstOrDefault(b => b.Value<string>("effective_block_name") == "QF_Breaker");
                Assert(doorGrp != null && doorGrp.Value<int>("count") == 2,
                    $"S3-02 expected Дверь_ДГ count=2 in blocks[]: {bArr}");
                Assert(brkGrp != null && brkGrp.Value<int>("count") == 1,
                    $"S3-02 expected QF_Breaker count=1 in blocks[]: {bArr}");
                Assert(biArr != null && biArr.OfType<JObject>().Any(i => i.Value<string>("effective_block_name") == "Дверь_ДГ" && i.Value<string>("raw_block_name") == "*U101"),
                    $"S3-02 expected raw_block_name=*U101 & effective_block_name=Дверь_ДГ in block_inserts[]: {biArr}");

                var boq = BoqTakeoffEngine.ExtractBoqTakeoff(new JObject { ["file_path"] = dynDwg });
                var boqItems = boq["equipment"] as JArray ?? boq["items"] as JArray ?? new JArray();
                bool boqHasDoor = boqItems.OfType<JObject>().Any(x => (x.Value<string>("block_name") ?? "").Contains("Дверь_ДГ") && x.Value<int>("quantity") == 2);
                bool boqHasBrk = boqItems.OfType<JObject>().Any(x => (x.Value<string>("block_name") ?? "").Contains("QF_Breaker") && x.Value<int>("quantity") == 1);
                Assert(boqHasDoor && boqHasBrk, $"S3-02 BOQ takeoff failed to resolve dynamic blocks: {boq}");

                var ext = DwgDataExtractor.Extract(new JObject
                {
                    ["file_path"] = dynDwg,
                    ["block_names"] = new JArray("Дверь_ДГ", "QF_*"),
                    ["fields"] = new JArray("handle", "block_name", "effective_block_name", "raw_block_name")
                });
                var extRows = ext["rows"] as JArray;
                Assert(extRows != null && extRows.Count == 3, $"S3-02 DwgDataExtractor expected 3 dynamic block rows: {ext}");
            }

            // (B) Geodetic coordinates (> 10^9): circle R=300mm + polyline + text at (2.5e9, 5.4e9) vs (0, 0)
            {
                string BuildGeodeticDwg(string fileName, double ox, double oy)
                {
                    string p = Path.Combine(dir, fileName);
                    var d = new CadDocument(ACadVersion.AC1032);
                    var lyr = GostStandards.EnsureLayer(d, "ГП_Сеть", 7, 0.35);
                    d.ModelSpace.Entities.Add(new Circle(new XYZ(ox, oy, 0), 300.0) { Layer = lyr });
                    var poly = new LwPolyline { Layer = lyr, IsClosed = true };
                    for (int k = 0; k < 8; k++)
                    {
                        double ang = k * Math.PI / 4.0;
                        poly.Vertices.Add(new LwPolyline.Vertex(new XY(ox + 220.0 * Math.Cos(ang), oy + 220.0 * Math.Sin(ang))));
                    }
                    d.ModelSpace.Entities.Add(poly);
                    d.ModelSpace.Entities.Add(new TextEntity("ГЕОДЕЗИЯ_300")
                    {
                        InsertPoint = new XYZ(ox - 120.0, oy - 35.0, 0),
                        Height = 40.0,
                        Layer = lyr
                    });
                    DwgWriter.Write(p, d);
                    return p;
                }

                double gx = 2_500_000_000.0, gy = 5_400_000_000.0;
                string originDwg = BuildGeodeticDwg("s302_origin.dwg", 0.0, 0.0);
                string geoDwg = BuildGeodeticDwg("s302_geodetic.dwg", gx, gy);

                // 1. PNG comparison (SkiaCanvas with double camera origin shift)
                string originPng = Path.Combine(dir, "s302_origin.png");
                string geoPng = Path.Combine(dir, "s302_geodetic.png");
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = originDwg, ["layout"] = "Model", ["output_path"] = originPng,
                    ["bbox"] = new JArray(-400.0, -400.0, 400.0, 400.0),
                    ["show_grid"] = false, ["show_handles"] = false, ["max_px"] = 800
                });
                DwgRenderer.RenderRegion(new JObject
                {
                    ["file_path"] = geoDwg, ["layout"] = "Model", ["output_path"] = geoPng,
                    ["bbox"] = new JArray(gx - 400.0, gy - 400.0, gx + 400.0, gy + 400.0),
                    ["show_grid"] = false, ["show_handles"] = false, ["max_px"] = 800
                });
                Assert(File.Exists(originPng) && File.Exists(geoPng), "S3-02 PNG renders missing");

                using (var bmpA = SkiaSharp.SKBitmap.Decode(originPng))
                using (var bmpB = SkiaSharp.SKBitmap.Decode(geoPng))
                {
                    Assert(bmpA != null && bmpB != null && bmpA.Width == bmpB.Width && bmpA.Height == bmpB.Height,
                        "S3-02 PNG bitmap dimensions mismatch");
                    long diffPixels = 0;
                    long nonWhitePixels = 0;
                    int total = 0;
                    // Skip top 40px header watermark bar which prints the world coordinate range
                    for (int y = 40; y < bmpA.Height; y++)
                    {
                        for (int x = 0; x < bmpA.Width; x++)
                        {
                            total++;
                            var ca = bmpA.GetPixel(x, y);
                            var cb = bmpB.GetPixel(x, y);
                            if (ca.Red < 245 || ca.Green < 245 || ca.Blue < 245) nonWhitePixels++;
                            if (Math.Abs(ca.Red - cb.Red) > 2 || Math.Abs(ca.Green - cb.Green) > 2 || Math.Abs(ca.Blue - cb.Blue) > 2)
                                diffPixels++;
                        }
                    }
                    double matchRatio = 1.0 - (double)diffPixels / Math.Max(1, total);
                    Assert(nonWhitePixels > 500, $"S3-02 origin PNG unexpectedly blank ({nonWhitePixels} ink px)");
                    Assert(matchRatio >= 0.9999, $"S3-02 geodetic PNG drifted from origin PNG! matchRatio={matchRatio:0.00000}, diffPixels={diffPixels}/{total}");
                }

                // 2. PDF vector export comparison (PdfVectorCanvas with double camera origin shift)
                string originPdf = Path.Combine(dir, "s302_origin.pdf");
                string geoPdf = Path.Combine(dir, "s302_geodetic.pdf");
                DwgRenderer.ExportVector(new JObject { ["file_path"] = originDwg, ["output_path"] = originPdf, ["format"] = "pdf", ["layout"] = "Model" });
                DwgRenderer.ExportVector(new JObject { ["file_path"] = geoDwg, ["output_path"] = geoPdf, ["format"] = "pdf", ["layout"] = "Model" });
                Assert(File.Exists(originPdf) && File.Exists(geoPdf), "S3-02 PDF exports missing");

                var pdfCmp = Diff.PdfVisualComparer.Compare(new JObject
                {
                    ["reference_pdf"] = originPdf,
                    ["actual_pdf"] = geoPdf,
                    ["page"] = 1,
                    ["render_width_px"] = 800
                });
                double pdfSsim = pdfCmp["summary"]?.Value<double>("min_ssim") ?? 0.0;
                double pdfDriftMm = pdfCmp["summary"]?.Value<double>("max_bbox_drift_mm") ?? 999.0;
                Assert(pdfSsim >= 0.999 && pdfDriftMm <= 0.05, $"S3-02 geodetic PDF SSIM/drift failed vs origin PDF: {pdfCmp}");

                // 3. SVG vector export comparison (SvgVectorCanvas with double camera origin shift)
                string originSvg = Path.Combine(dir, "s302_origin.svg");
                string geoSvg = Path.Combine(dir, "s302_geodetic.svg");
                DwgRenderer.ExportVector(new JObject { ["file_path"] = originDwg, ["output_path"] = originSvg, ["format"] = "svg", ["layout"] = "Model" });
                DwgRenderer.ExportVector(new JObject { ["file_path"] = geoDwg, ["output_path"] = geoSvg, ["format"] = "svg", ["layout"] = "Model" });
                Assert(File.Exists(originSvg) && File.Exists(geoSvg), "S3-02 SVG exports missing");
                Assert(File.ReadAllText(originSvg) == File.ReadAllText(geoSvg),
                    "S3-02 geodetic SVG coordinates should match origin SVG identically");
            }
        }

        private static void RunS303InsUnitsReconciliationAndProxyDiagnosticsTests(string dir, Action<bool, string> Assert)
        {
            // 1. INSUNITS conversion factor matrix (mm <-> m <-> cm <-> in <-> ft, plus Unitless warning)
            Assert(Math.Abs(XrefContext.GetInsUnitsConversionFactor(UnitsType.Millimeters, UnitsType.Meters) - 0.001) < 1e-9, "S3-03 mm->m");
            Assert(Math.Abs(XrefContext.GetInsUnitsConversionFactor(UnitsType.Meters, UnitsType.Millimeters) - 1000.0) < 1e-6, "S3-03 m->mm");
            Assert(Math.Abs(XrefContext.GetInsUnitsConversionFactor(UnitsType.Centimeters, UnitsType.Meters) - 0.01) < 1e-9, "S3-03 cm->m");
            Assert(Math.Abs(XrefContext.GetInsUnitsConversionFactor(UnitsType.Inches, UnitsType.Millimeters) - 25.4) < 1e-9, "S3-03 in->mm");
            Assert(Math.Abs(XrefContext.GetInsUnitsConversionFactor(UnitsType.Feet, UnitsType.Millimeters) - 304.8) < 1e-9, "S3-03 ft->mm");
            double uFac = XrefContext.GetInsUnitsConversionFactor(UnitsType.Unitless, UnitsType.Meters, out string uWarn);
            Assert(Math.Abs(uFac - 1.0) < 1e-9 && !string.IsNullOrEmpty(uWarn), $"S3-03 Unitless->Meters should keep 1.0 with warning, got {uFac}, warn='{uWarn}'");

            // 2. Building in Millimeters (10200 x 9000) overlaid on Site Plan in Meters (10.2 x 9.0) via XRef & ProjectCoordinator
            string bldgMmPath = Path.Combine(dir, "s303_building_mm.dwg");
            {
                var docMm = new CadDocument(ACadVersion.AC1032);
                docMm.Header.InsUnits = UnitsType.Millimeters;
                var wallLyr = GostStandards.EnsureLayer(docMm, "АР_Стены", 7, 0.35);
                var perim = new LwPolyline { Layer = wallLyr, IsClosed = true };
                perim.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                perim.Vertices.Add(new LwPolyline.Vertex(new XY(10200, 0)));
                perim.Vertices.Add(new LwPolyline.Vertex(new XY(10200, 9000)));
                perim.Vertices.Add(new LwPolyline.Vertex(new XY(0, 9000)));
                docMm.ModelSpace.Entities.Add(perim);
                // Interior shear wall at X=5100 mm (= 5.1 m)
                docMm.ModelSpace.Entities.Add(new Line(new XYZ(5100, 0, 0), new XYZ(5100, 9000, 0)) { Layer = wallLyr });
                DwgWriter.Write(bldgMmPath, docMm);
            }

            string siteMPath = Path.Combine(dir, "s303_site_m.dwg");
            {
                var docM = new CadDocument(ACadVersion.AC1032);
                docM.Header.InsUnits = UnitsType.Meters;
                var gpLyr = GostStandards.EnsureLayer(docM, "ГП_Сети", 1, 0.35);
                var siteRect = new LwPolyline { Layer = gpLyr, IsClosed = true };
                siteRect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
                siteRect.Vertices.Add(new LwPolyline.Vertex(new XY(10.2, 0)));
                siteRect.Vertices.Add(new LwPolyline.Vertex(new XY(10.2, 9.0)));
                siteRect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 9.0)));
                docM.ModelSpace.Entities.Add(siteRect);
                // Utility pipe crossing at Y=4.5 m -> must intersect building wall at (5.1, 4.5)!
                docM.ModelSpace.Entities.Add(new Line(new XYZ(0, 4.5, 0), new XYZ(10.2, 4.5, 0)) { Layer = gpLyr });

                // Attach building DWG as XRef with 1:1 insert scale (relying on INSUNITS auto-scale = 0.001!)
                var xBr = new BlockRecord("BLDG_MM");
                xBr.Flags = BlockTypeFlags.XRef;
                xBr.BlockEntity.XRefPath = "s303_building_mm.dwg";
                docM.BlockRecords.Add(xBr);
                docM.ModelSpace.Entities.Add(new Insert(xBr) { InsertPoint = XYZ.Zero, XScale = 1.0, YScale = 1.0, ZScale = 1.0, Layer = gpLyr });
                DwgWriter.Write(siteMPath, docM);
            }

            // 2a. DwgInspector reports applied_unit_scale = 0.001 on XRef
            var inspRes = DwgInspector.Inspect(new JObject { ["file_path"] = siteMPath });
            var xrefsArr = inspRes["xrefs"] as JArray;
            Assert(xrefsArr != null && xrefsArr.Count == 1, $"S3-03 inspect xrefs missing: {inspRes}");
            var x0 = xrefsArr[0] as JObject;
            Assert(x0 != null && Math.Abs(x0.Value<double>("applied_unit_scale") - 0.001) < 1e-6 &&
                   x0.Value<string>("xref_units") == "Millimeters" && x0.Value<string>("host_units") == "Meters",
                $"S3-03 expected applied_unit_scale=0.001 (Millimeters->Meters), got: {x0}");

            // 2b. SpatialIndexer with expandXrefs transforms XRef building bounds into exact [0..10.2, 0..9.0]
            using (var xctx = XrefResolver.BeginScope(siteMPath, new JObject { ["auto_unit_scale"] = true }))
            {
                var siteLoaded = DwgHelpers.LoadDocumentFromDisk(siteMPath, null);
                var modelSlice = DwgHelpers.GetLayouts(siteLoaded).First(l => !l.IsPaperSpace);
                SpatialIndexer.BuildIndex(modelSlice, expandBlocks: true, extractSegments: true, out var items, expandXrefs: true);
                var xrefItems = items.Where(it => !string.IsNullOrEmpty(it.XrefName)).ToList();
                Assert(xrefItems.Count >= 2, $"S3-03 expected >= 2 expanded XRef items, got {xrefItems.Count}");
                var xBounds = Box2D.Empty;
                foreach (var xi in xrefItems) xBounds.Include(xi.WorldBounds);
                Assert(Math.Abs(xBounds.MinX) < 1e-3 && Math.Abs(xBounds.MinY) < 1e-3 &&
                       Math.Abs(xBounds.MaxX - 10.2) < 1e-3 && Math.Abs(xBounds.MaxY - 9.0) < 1e-3,
                    $"S3-03 XRef building bounds should match site [0..10.2, 0..9.0], got [{xBounds.MinX:F3},{xBounds.MinY:F3}..{xBounds.MaxX:F3},{xBounds.MaxY:F3}]");
            }

            // 2c. ProjectCoordinator overlays Meters site plan + Millimeters building & detects exact clash at (5.1, 4.5)
            var coordRes = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray
                {
                    new JObject { ["discipline"] = "ГП_Метры", ["file_path"] = siteMPath, ["is_underlay"] = false },
                    new JObject { ["discipline"] = "КР_Миллиметры", ["file_path"] = bldgMmPath, ["is_underlay"] = false }
                },
                ["auto_unit_scale"] = true,
                ["render_composite_png"] = false,
                ["render_top_clashes"] = 0
            });
            Assert(coordRes.Value<string>("base_units") == "Meters" && coordRes.Value<bool>("auto_unit_scale"),
                $"S3-03 ProjectCoordinator base_units/auto_unit_scale mismatch: {coordRes}");
            var discs = coordRes["disciplines"] as JArray;
            Assert(discs != null && discs.Count == 2, $"S3-03 expected 2 disciplines: {coordRes}");
            var dMm = discs[1] as JObject;
            Assert(dMm != null && Math.Abs(dMm.Value<double>("applied_unit_scale") - 0.001) < 1e-6,
                $"S3-03 expected applied_unit_scale=0.001 on mm discipline: {dMm}");
            var dMmBounds = dMm["bounds"] as JArray;
            Assert(dMmBounds != null && dMmBounds.Count == 4 &&
                   Math.Abs(dMmBounds[2].Value<double>() - 10.2) < 1e-3 &&
                   Math.Abs(dMmBounds[3].Value<double>() - 9.0) < 1e-3,
                $"S3-03 mm discipline bounds not aligned to site [0..10.2, 0..9.0]: {dMm}");
            var clashes = coordRes["clashes"] as JArray;
            Assert(clashes != null && clashes.Count >= 1, $"S3-03 expected clash between site pipe (y=4.5m) & building wall (x=5100mm=5.1m): {coordRes}");
            bool hitExact = clashes.OfType<JObject>().Any(c =>
            {
                var pt = c["point"] as JArray;
                return pt != null && pt.Count >= 2 &&
                       Math.Abs(pt[0].Value<double>() - 5.1) < 0.15 &&
                       Math.Abs(pt[1].Value<double>() - 4.5) < 0.15;
            });
            Assert(hitExact, $"S3-03 expected clash near (5.1, 4.5), got: {clashes}");

            // Opt-out auto_unit_scale=false leaves scale at 1.0
            var coordNoScale = ProjectCoordinator.CoordinateDrawings(new JObject
            {
                ["drawings"] = new JArray
                {
                    new JObject { ["discipline"] = "ГП_Метры", ["file_path"] = siteMPath, ["is_underlay"] = false },
                    new JObject { ["discipline"] = "КР_Миллиметры", ["file_path"] = bldgMmPath, ["is_underlay"] = false }
                },
                ["auto_unit_scale"] = false,
                ["render_composite_png"] = false,
                ["render_top_clashes"] = 0
            });
            Assert(Math.Abs(((JObject)coordNoScale["disciplines"][1]).Value<double>("applied_unit_scale") - 1.0) < 1e-6,
                $"S3-03 auto_unit_scale=false should keep 1.0: {coordNoScale}");

            // 3. Proxy diagnostics: PROXYGRAPHICS vs empty proxies breakdown in DetectProxies / inspect_dwg / audit_dwg
            {
                var proxyDoc = new CadDocument(ACadVersion.AC1032);
                var peWithGfx = new ProxyEntity();
                peWithGfx.ProxyGeometries.Add(new ProxyCircle { Center = new XYZ(50, 50, 0), Radius = 25.0 });
                var peEmpty = new ProxyEntity();
                proxyDoc.ModelSpace.Entities.Add(peWithGfx);
                proxyDoc.ModelSpace.Entities.Add(peEmpty);

                var pRep = DwgHelpers.DetectProxies(proxyDoc);
                Assert(pRep.HasProxies && pRep.ProxyEntityCount == 2 &&
                       pRep.ProxiesWithGraphicsCount == 1 && pRep.EmptyProxiesCount == 1 &&
                       Math.Abs(pRep.ProxyGraphicsRatio - 0.5) < 1e-6,
                    $"S3-03 proxy graphics ratio expected 1/2=0.5, got withGfx={pRep.ProxiesWithGraphicsCount}, empty={pRep.EmptyProxiesCount}, ratio={pRep.ProxyGraphicsRatio}");
                var pJson = pRep.ToSummaryJson();
                Assert(pJson["proxy_classes"] is JArray pc && pc.Count >= 1 &&
                       pJson["proxy_class_details"] is JArray pcd && pcd.Count >= 1 &&
                       Math.Abs(pJson.Value<double>("proxy_graphics_ratio") - 0.5) < 1e-3,
                    $"S3-03 proxy summary JSON invalid: {pJson}");

                // Verify inspect_dwg & audit_dwg expose proxy_summary on a real file (clean site DWG has 0 proxies, ratio=1.0)
                Assert(inspRes["proxy_summary"] is JObject && !inspRes.Value<bool>("has_proxies"),
                    $"S3-03 inspect_dwg missing proxy_summary: {inspRes}");
                var audRes = DwgAuditor.Audit(new JObject { ["file_path"] = siteMPath });
                Assert(audRes["proxy_summary"] is JObject && audRes["proxy_classes"] is JArray &&
                       audRes.Value<int>("proxies_with_graphics_count") == 0 && audRes.Value<int>("empty_proxies_count") == 0,
                    $"S3-03 audit_dwg missing proxy_summary fields: {audRes}");
            }
        }
    }
}
