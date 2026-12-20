using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using CSMath;
using Newtonsoft.Json.Linq;
using UglyToad.PdfPig;

namespace AiDwgCore.Tests
{
    internal static class W2PlotTests
    {
        private static void AddMarker(BlockRecord blk, double x0, double y0, double w, double h, Layer lyr = null, short colorIdx = 1)
        {
            var pl = new LwPolyline { IsClosed = true, Color = new Color(colorIdx) };
            if (lyr != null) pl.Layer = lyr;
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + w, y0)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + w, y0 + h)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0 + h)));
            blk.Entities.Add(pl);

            var ctrl = new Line(new XYZ(x0 + 20, y0 + 20, 0), new XYZ(x0 + 120, y0 + 20, 0))
            {
                Color = new Color(colorIdx),
                LineWeight = LineWeightType.W50
            };
            if (lyr != null) ctrl.Layer = lyr;
            blk.Entities.Add(ctrl);

            var l1 = new Line(new XYZ(x0 + 10, y0 + 10, 0), new XYZ(x0 + 10, y0 + 50, 0)) { Color = new Color(5) };
            var l2 = new Line(new XYZ(x0 + 10, y0 + 10, 0), new XYZ(x0 + 30, y0 + 10, 0)) { Color = new Color(5) };
            if (lyr != null) { l1.Layer = lyr; l2.Layer = lyr; }
            blk.Entities.Add(l1);
            blk.Entities.Add(l2);
        }

        private static void WriteMinimalCtb(string path, byte r, byte g, byte b, double lwMm)
        {
            var f = DwgPlotStyleTable.BuildPreset("color", 1.0, false);
            f.Description = "W2 test CTB";
            var st = f.ByAci(1);
            st.Color = unchecked((int)(0xC2000000u | ((uint)r << 16) | ((uint)g << 8) | b));
            int lwIdx = f.LineWeights.FindIndex(v => Math.Abs(v - lwMm) < 0.005);
            if (lwIdx > 0) st.Lineweight = lwIdx;
            DwgPlotStyleTable.Save(f, path);
        }

        private static void WriteMinimalStb(string path)
        {
            var f = DwgPlotStyleTable.BuildPreset("monochrome", 1.0, false);
            f.Description = "W2 test STB";
            f.Kind = "stb";
            DwgPlotStyleTable.Save(f, path);
        }

        internal static void Run(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "w2_plot_" + Guid.NewGuid().ToString("N"))).FullName;
            string ctbRed = Path.Combine(dir, "w2_red_thick.ctb");
            string ctbBlue = Path.Combine(dir, "w2_blue_thin.ctb");
            string stbPath = Path.Combine(dir, "w2_named.stb");
            WriteMinimalCtb(ctbRed, 255, 0, 0, 0.70);
            WriteMinimalCtb(ctbBlue, 0, 0, 255, 0.13);
            WriteMinimalStb(stbPath);

            // Build main multi-layout test DWG
            string dwgPath = Path.Combine(dir, "w2_suite.dwg");
            var doc = new CadDocument();
            doc.Header.Version = ACadVersion.AC1027;
            doc.Header.InsUnits = UnitsType.Millimeters;
            var noPlot = new Layer("NOPLOT_TEST") { PlotFlag = false, Color = new Color(3) };
            doc.Layers.Add(noPlot);

            // ModelSpace with configured Window + fixed scale 1:2
            var modelLay = doc.Layouts.First(l => !l.IsPaperSpace);
            modelLay.PaperWidth = 420; modelLay.PaperHeight = 297;
            modelLay.PaperUnits = PlotPaperUnits.Millimeters;
            modelLay.PlotType = PlotType.Window;
            modelLay.WindowLowerLeftX = 0; modelLay.WindowLowerLeftY = 0;
            modelLay.WindowUpperLeftX = 400; modelLay.WindowUpperLeftY = 300;
            modelLay.Flags = PlotFlags.PlotCentered | PlotFlags.PrintLineweights;
            modelLay.NumeratorScale = 1.0; modelLay.DenominatorScale = 2.0;
            modelLay.PaperSize = "ISO_A3_(420.00_x_297.00_MM)";
            AddMarker(doc.ModelSpace, 0, 0, 400, 300);

            var layWin12 = new Layout("Win_1_2", "*Paper_Space10")
            {
                TabOrder = 1, PaperWidth = 420, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.Window,
                WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 400, WindowUpperLeftY = 300,
                Flags = PlotFlags.PlotCentered | PlotFlags.PrintLineweights,
                ScaledFit = ScaledType.ScaledToFit, // default enum 0 must NOT override UseStandardScale=OFF!
                NumeratorScale = 1.0, DenominatorScale = 2.0,
                PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
            };
            doc.Layouts.Add(layWin12); layWin12.UpdatePaperViewport();
            AddMarker(layWin12.AssociatedBlock, 0, 0, 400, 300);
            layWin12.AssociatedBlock.Entities.Add(new Line(new XYZ(50, 150, 0), new XYZ(350, 150, 0)) { Layer = noPlot });

            var layWinFit = new Layout("Win_Fit", "*Paper_Space11")
            {
                TabOrder = 2, PaperWidth = 420, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.Window,
                WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 400, WindowUpperLeftY = 300,
                Flags = PlotFlags.PlotCentered | PlotFlags.UseStandardScale | PlotFlags.PrintLineweights,
                ScaledFit = ScaledType.ScaledToFit,
                PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
            };
            doc.Layouts.Add(layWinFit); layWinFit.UpdatePaperViewport();
            AddMarker(layWinFit.AssociatedBlock, 0, 0, 400, 300);

            var layShift = new Layout("Shift_25_15", "*Paper_Space12")
            {
                TabOrder = 3, PaperWidth = 420, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
                PlotOriginX = 25, PlotOriginY = 15, NumeratorScale = 1, DenominatorScale = 1,
                PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
            };
            doc.Layouts.Add(layShift); layShift.UpdatePaperViewport();
            AddMarker(layShift.AssociatedBlock, 0, 0, 420, 297);

            var layCtbR = new Layout("CTB_Red", "*Paper_Space13")
            {
                TabOrder = 4, PaperWidth = 210, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
                StyleSheet = "w2_red_thick.ctb", NumeratorScale = 1, DenominatorScale = 1,
                PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
            };
            doc.Layouts.Add(layCtbR); layCtbR.UpdatePaperViewport();
            AddMarker(layCtbR.AssociatedBlock, 0, 0, 210, 297, colorIdx: 1);

            var layCtbB = new Layout("CTB_Blue", "*Paper_Space14")
            {
                TabOrder = 5, PaperWidth = 210, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
                StyleSheet = "w2_blue_thin.ctb", NumeratorScale = 1, DenominatorScale = 1,
                PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
            };
            doc.Layouts.Add(layCtbB); layCtbB.UpdatePaperViewport();
            AddMarker(layCtbB.AssociatedBlock, 0, 0, 210, 297, colorIdx: 1);

            var layCustom = new Layout("Custom_420x1200", "*Paper_Space15")
            {
                TabOrder = 6, PaperWidth = 420, PaperHeight = 1200,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
                NumeratorScale = 1, DenominatorScale = 1
            };
            doc.Layouts.Add(layCustom); layCustom.UpdatePaperViewport();
            AddMarker(layCustom.AssociatedBlock, 0, 0, 420, 1200);

            var layA1 = new Layout("Sheet_A1", "*Paper_Space16")
            {
                TabOrder = 7, PaperWidth = 841, PaperHeight = 594,
                PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
                NumeratorScale = 1, DenominatorScale = 1,
                PaperSize = "ISO_A1_(841.00_x_594.00_MM)"
            };
            doc.Layouts.Add(layA1); layA1.UpdatePaperViewport();
            AddMarker(layA1.AssociatedBlock, 0, 0, 841, 594);

            var layRot180 = new Layout("Rot_180", "*Paper_Space17")
            {
                TabOrder = 8, PaperWidth = 210, PaperHeight = 297,
                PaperUnits = PlotPaperUnits.Millimeters, PaperRotation = PlotRotation.Degrees180,
                PlotType = PlotType.LayoutInformation, NumeratorScale = 1, DenominatorScale = 1
            };
            doc.Layouts.Add(layRot180); layRot180.UpdatePaperViewport();
            AddMarker(layRot180.AssociatedBlock, 0, 0, 210, 297);

            var layInch = new Layout("Inch_Win", "*Paper_Space18")
            {
                TabOrder = 9, PaperWidth = 11.0, PaperHeight = 8.5,
                PaperUnits = PlotPaperUnits.Inches, PlotType = PlotType.Window,
                WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 10, WindowUpperLeftY = 6,
                Flags = PlotFlags.PlotCentered | PlotFlags.PrintLineweights,
                NumeratorScale = 1.0, DenominatorScale = 2.0 // 1 inch paper = 2 drawing units
            };
            doc.Layouts.Add(layInch); layInch.UpdatePaperViewport();
            layInch.AssociatedBlock.Entities.Add(new Line(new XYZ(1, 2, 0), new XYZ(5, 2, 0)) { Color = new Color(1) }); // 4 units -> 2 inches = 50.8 mm!
            layInch.AssociatedBlock.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)) { Color = new Color(5) });

            DwgHelpers.SaveDocumentVerified(doc, dwgPath, overwriteExisting: false, validateGeometry: false);
            byte[] srcHashBefore = File.ReadAllBytes(dwgPath);

            // 1. Publish all PaperSpace sheets (merged + protocol checks)
            string mergedPdf = Path.Combine(dir, "merged.pdf");
            var res = AlbumPublisher.PublishAlbum(new JObject
            {
                ["drawings"] = new JArray { new JObject { ["file_path"] = dwgPath } },
                ["output_mode"] = "merged",
                ["output_pdf"] = mergedPdf,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            var proto = res["plot_protocol"] as JArray;
            check(proto != null && proto.Count == 9, $"W2 expected 9 plot_protocol entries, got {proto?.Count}");

            // Win_1_2: fixed scale 1:2 (units_per_mm == 2.0, NOT fit!) and NOPLOT_TEST excluded
            var pWin12 = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "Win_1_2");
            check(!pWin12.Value<bool>("is_fit") && Math.Abs(pWin12.Value<double>("units_per_mm") - 2.0) < 1e-4 &&
                  pWin12.Value<string>("physical_scale_ratio") == "1:2" &&
                  pWin12["non_plottable_layers_excluded"].Any(t => t.ToString() == "NOPLOT_TEST"),
                $"W2 Win_1_2 protocol mismatch: {pWin12}");

            // Win_Fit: fit mode (units_per_mm == 300/297)
            var pWinFit = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "Win_Fit");
            check(pWinFit.Value<bool>("is_fit") && Math.Abs(pWinFit.Value<double>("units_per_mm") - (300.0 / 297.0)) < 1e-3,
                $"W2 Win_Fit protocol mismatch: {pWinFit}");

            // CTB_Red & CTB_Blue: both loaded real .ctb files (NOT heuristic!)
            var pRed = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "CTB_Red");
            var pBlue = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "CTB_Blue");
            check(pRed.Value<string>("style_sheet_source") == "ctb_file" &&
                  pBlue.Value<string>("style_sheet_source") == "ctb_file",
                $"W2 CTB files were not loaded per sheet: red={pRed["style_sheet_source"]}, blue={pBlue["style_sheet_source"]}");

            // Rot_180: content_rotation_deg == 180
            var pRot180 = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "Rot_180");
            check(pRot180.Value<int>("content_rotation_deg") == 180, $"W2 Rot_180 content rotation mismatch: {pRot180}");

            // Inch_Win: 11x8.5" = 279.4x215.9 mm, 1"=2 units => units_per_mm = 2/25.4
            var pInch = proto.OfType<JObject>().Single(x => x.Value<string>("layout") == "Inch_Win");
            check(Math.Abs(pInch.Value<double>("page_width_mm") - 279.4) < 0.2 &&
                  Math.Abs(pInch.Value<double>("page_height_mm") - 215.9) < 0.2 &&
                  Math.Abs(pInch.Value<double>("units_per_mm") - (2.0 / 25.4)) < 1e-4,
                $"W2 Inch_Win mismatch: {pInch}");

            // Verify PDF physical sizes via PdfPig
            using (var rd = PdfDocument.Open(mergedPdf))
            {
                check(rd.NumberOfPages == 9, $"W2 merged PDF expected 9 pages, got {rd.NumberOfPages}");
                void CheckSize(int pIdx, double expW, double expH)
                {
                    var pg = rd.GetPage(pIdx);
                    double w = pg.Width * 25.4 / 72.0, h = pg.Height * 25.4 / 72.0;
                    check(Math.Abs(w - expW) <= 0.5 && Math.Abs(h - expH) <= 0.5,
                        $"W2 page {pIdx} size {w:F2}x{h:F2} != {expW}x{expH} mm");
                }
                CheckSize(1, 420, 297);
                CheckSize(2, 420, 297);
                CheckSize(3, 420, 297);
                CheckSize(4, 210, 297);
                CheckSize(5, 210, 297);
                CheckSize(6, 420, 1200);
                CheckSize(7, 841, 594);
                CheckSize(8, 210, 297);
                CheckSize(9, 279.4, 215.9);
            }

            // 2. Partial overrides preserve saved Window and unrelated settings!
            string ovScalePdf = Path.Combine(dir, "ov_scale.pdf");
            var ovScale = AlbumPublisher.PublishAlbum(new JObject
            {
                ["drawings"] = new JArray { new JObject { ["file_path"] = dwgPath, ["layout"] = "Win_1_2" } },
                ["scale"] = "1:5",
                ["output_mode"] = "merged",
                ["output_pdf"] = ovScalePdf,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            var ovProto = (JObject)ovScale["plot_protocol"][0];
            check(ovProto.Value<string>("plot_source") == "plot_settings_window" &&
                  Math.Abs(ovProto.Value<double>("page_width_mm") - 420.0) < 0.2 &&
                  Math.Abs(ovProto.Value<double>("units_per_mm") - 5.0) < 1e-4 &&
                  ovProto["overrides_applied"].Any(t => t.ToString() == "scale"),
                $"W2 partial scale override discarded saved Window/paper: {ovProto}");

            // 3. Explicit paper_format override preserves saved scale & Window
            string ovPaperPdf = Path.Combine(dir, "ov_paper.pdf");
            var ovPaper = AlbumPublisher.PublishAlbum(new JObject
            {
                ["drawings"] = new JArray { new JObject { ["file_path"] = dwgPath, ["layout"] = "Win_1_2" } },
                ["paper_format"] = "A1",
                ["output_mode"] = "merged",
                ["output_pdf"] = ovPaperPdf,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            var ovPProto = (JObject)ovPaper["plot_protocol"][0];
            check(ovPProto.Value<string>("plot_source") == "plot_settings_window" &&
                  Math.Abs(ovPProto.Value<double>("page_width_mm") - 841.0) < 0.5 &&
                  Math.Abs(ovPProto.Value<double>("units_per_mm") - 2.0) < 1e-4 &&
                  ovPProto["overrides_applied"].Any(t => t.ToString() == "paper_format"),
                $"W2 partial paper_format override discarded saved Window/scale: {ovPProto}");

            // 4. ModelSpace configured Window PlotSettings respected!
            string modelPdf = Path.Combine(dir, "model_win.pdf");
            var modelRes = AlbumPublisher.PublishAlbum(new JObject
            {
                ["drawings"] = new JArray { new JObject { ["file_path"] = dwgPath, ["layout"] = "Model" } },
                ["output_mode"] = "merged",
                ["output_pdf"] = modelPdf,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            var mProto = (JObject)modelRes["plot_protocol"][0];
            check(mProto.Value<string>("plot_source") == "plot_settings_window" &&
                  Math.Abs(mProto.Value<double>("units_per_mm") - 2.0) < 1e-4,
                $"W2 ModelSpace configured Window ignored: {mProto}");

            // 5. Strict mode blocks missing CTB, unsupported STB, and unsupported PlotType.View
            string badDepsDwg = Path.Combine(dir, "w2_bad_deps.dwg");
            var bDoc = new CadDocument();
            var lMissCtb = new Layout("MissCtb", "*Paper_Space10")
            {
                TabOrder = 1, PaperWidth = 210, PaperHeight = 297, PaperUnits = PlotPaperUnits.Millimeters,
                PlotType = PlotType.LayoutInformation, StyleSheet = "does_not_exist_123.ctb"
            };
            var lStb = new Layout("StbLay", "*Paper_Space11")
            {
                TabOrder = 2, PaperWidth = 210, PaperHeight = 297, PaperUnits = PlotPaperUnits.Millimeters,
                PlotType = PlotType.LayoutInformation, StyleSheet = "w2_named.stb"
            };
            var lView = new Layout("ViewLay", "*Paper_Space12")
            {
                TabOrder = 3, PaperWidth = 210, PaperHeight = 297, PaperUnits = PlotPaperUnits.Millimeters,
                PlotType = PlotType.View
            };
            bDoc.Layouts.Add(lMissCtb); lMissCtb.UpdatePaperViewport(); AddMarker(lMissCtb.AssociatedBlock, 0, 0, 210, 297);
            bDoc.Layouts.Add(lStb); lStb.UpdatePaperViewport(); AddMarker(lStb.AssociatedBlock, 0, 0, 210, 297);
            bDoc.Layouts.Add(lView); lView.UpdatePaperViewport(); AddMarker(lView.AssociatedBlock, 0, 0, 210, 297);
            DwgHelpers.SaveDocumentVerified(bDoc, badDepsDwg, overwriteExisting: false, validateGeometry: false);

            foreach (string badLay in new[] { "MissCtb", "StbLay", "ViewLay" })
            {
                string blockedOut = Path.Combine(dir, $"blocked_{badLay}.pdf");
                bool blocked = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["drawings"] = new JArray { new JObject { ["file_path"] = badDepsDwg, ["layout"] = badLay } },
                        ["strict"] = true,
                        ["output_pdf"] = blockedOut,
                        ["include_sheet_list"] = false,
                        ["render_contact_sheet"] = false
                    });
                }
                catch (InvalidOperationException) { blocked = true; }
                check(blocked && !File.Exists(blockedOut), $"W2 strict mode failed to block {badLay}");
            }

            // Non-strict mode produces honest diagnostic protocol instead of pretending exact print
            string nonStrictOut = Path.Combine(dir, "nonstrict_deps.pdf");
            var nsRes = AlbumPublisher.PublishAlbum(new JObject
            {
                ["drawings"] = new JArray { new JObject { ["file_path"] = badDepsDwg } },
                ["strict"] = false,
                ["output_pdf"] = nonStrictOut,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            var nsProto = nsRes["plot_protocol"] as JArray;
            check(nsProto[0].Value<string>("style_sheet_source") == "missing_file_fallback_color" &&
                  nsProto[1].Value<string>("style_sheet_source") == "stb_unsupported" &&
                  nsProto[2].Value<bool>("unsupported_plot_type"),
                $"W2 non-strict diagnostic status mismatch: {nsProto}");

            // 6. Batch folder publish (input_dir) with multiple DWGs
            string folder = Directory.CreateDirectory(Path.Combine(dir, "batch_folder")).FullName;
            File.Copy(dwgPath, Path.Combine(folder, "01_a.dwg"));
            File.Copy(badDepsDwg, Path.Combine(folder, "02_b.dwg"));
            string folderPdf = Path.Combine(dir, "folder_album.pdf");
            var fRes = AlbumPublisher.PublishAlbum(new JObject
            {
                ["input_dir"] = folder,
                ["output_pdf"] = folderPdf,
                ["include_sheet_list"] = false,
                ["render_contact_sheet"] = false
            });
            check(fRes.Value<int>("total_pages") == 12 && File.Exists(folderPdf),
                $"W2 input_dir expected 12 pages from 2 DWGs, got {fRes["total_pages"]}");

            // 7. Corrupt DWG input rejected cleanly without creating output PDF
            string corrupt = Path.Combine(dir, "corrupt.dwg");
            File.WriteAllText(corrupt, "NOT A VALID DWG FILE");
            string corruptPdf = Path.Combine(dir, "corrupt.pdf");
            bool corruptRejected = false;
            try
            {
                AlbumPublisher.PublishAlbum(new JObject
                {
                    ["drawings"] = new JArray { corrupt },
                    ["output_pdf"] = corruptPdf,
                    ["include_sheet_list"] = false,
                    ["render_contact_sheet"] = false
                });
            }
            catch { corruptRejected = true; }
            check(corruptRejected && !File.Exists(corruptPdf), "W2 corrupt DWG must be rejected cleanly");

            // 8. Source DWG unchanged byte-for-byte
            check(srcHashBefore.SequenceEqual(File.ReadAllBytes(dwgPath)), "W2 source DWG modified during publish");

            // 9. Atomicity on last-sheet failure in both 'per_layout' and 'both' modes (no partial PDFs, existing PDF preserved)
            {
                string atomicDir = Directory.CreateDirectory(Path.Combine(dir, "atomic_fail")).FullName;
                string existingKeep = Path.Combine(atomicDir, "01_Win_1_2.pdf");
                File.WriteAllText(existingKeep, "%PDF-1.4 EXISTING-KEEP");
                byte[] keepBytes = File.ReadAllBytes(existingKeep);
                string atomicMerged = Path.Combine(atomicDir, "atomic_album.pdf");
                File.WriteAllText(atomicMerged, "%PDF-1.4 EXISTING-MERGED");
                byte[] mergedBytes = File.ReadAllBytes(atomicMerged);

                foreach (string mode in new[] { "per_layout", "both" })
                {
                    bool failed = false;
                    try
                    {
                        AlbumPublisher.PublishAlbum(new JObject
                        {
                            ["drawings"] = new JArray
                            {
                                new JObject { ["file_path"] = dwgPath, ["layout"] = "Win_1_2" },
                                new JObject { ["file_path"] = badDepsDwg, ["layout"] = "MissCtb" } // last sheet fails in strict mode!
                            },
                            ["strict"] = true,
                            ["output_mode"] = mode,
                            ["output_dir"] = atomicDir,
                            ["output_pdf"] = atomicMerged,
                            ["include_sheet_list"] = false,
                            ["render_contact_sheet"] = false
                        });
                    }
                    catch (InvalidOperationException) { failed = true; }
                    check(failed, $"W2 atomic strict {mode} must fail on last sheet");
                    check(keepBytes.SequenceEqual(File.ReadAllBytes(existingKeep)),
                        $"W2 atomic {mode} corrupted pre-existing per-layout PDF");
                    check(mergedBytes.SequenceEqual(File.ReadAllBytes(atomicMerged)),
                        $"W2 atomic {mode} corrupted pre-existing merged PDF");
                    check(!Directory.GetFiles(atomicDir, ".aidwg_tmp_*").Any(),
                        $"W2 atomic {mode} leaked temp PDF files");
                    check(!File.Exists(Path.Combine(atomicDir, "02_MissCtb.pdf")),
                        $"W2 atomic {mode} created failing sheet PDF");
                }
            }

            // 10. FileBoundaryGuard checks on input_dir, folder_path, recursive, style_search_paths, and conflicting aliases
            {
                string allowedRoot = Directory.CreateDirectory(Path.Combine(dir, "bnd_allowed")).FullName;
                string forbiddenRoot = Directory.CreateDirectory(Path.Combine(dir, "bnd_forbidden")).FullName;
                File.Copy(dwgPath, Path.Combine(allowedRoot, "ok.dwg"));
                File.Copy(ctbRed, Path.Combine(allowedRoot, "w2_red_thick.ctb"));
                File.Copy(ctbBlue, Path.Combine(allowedRoot, "w2_blue_thin.ctb"));
                File.Copy(dwgPath, Path.Combine(forbiddenRoot, "secret.dwg"));

                bool blockedDir = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["input_dir"] = forbiddenRoot,
                        ["output_pdf"] = Path.Combine(dir, "bnd_bad1.pdf"),
                        ["include_sheet_list"] = false,
                        ["render_contact_sheet"] = false,
                        ["_allowed_read_roots"] = new JArray { allowedRoot }
                    });
                }
                catch (UnauthorizedAccessException) { blockedDir = true; }
                check(blockedDir, "W2 boundary guard must block forbidden input_dir");

                bool blockedStyleDir = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["input_dir"] = allowedRoot,
                        ["style_search_paths"] = new JArray { forbiddenRoot },
                        ["output_pdf"] = Path.Combine(dir, "bnd_bad2.pdf"),
                        ["include_sheet_list"] = false,
                        ["render_contact_sheet"] = false,
                        ["_allowed_read_roots"] = new JArray { allowedRoot }
                    });
                }
                catch (UnauthorizedAccessException) { blockedStyleDir = true; }
                check(blockedStyleDir, "W2 boundary guard must block forbidden style_search_paths");

                bool blockedConflict = false;
                try
                {
                    AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["input_dir"] = allowedRoot,
                        ["folder_path"] = forbiddenRoot,
                        ["output_pdf"] = Path.Combine(dir, "bnd_bad3.pdf")
                    });
                }
                catch (ArgumentException) { blockedConflict = true; }
                check(blockedConflict, "W2 conflicting input_dir and folder_path must be rejected");

                // Allowed recursive scan succeeds
                string subAllowed = Directory.CreateDirectory(Path.Combine(allowedRoot, "sub")).FullName;
                File.Copy(dwgPath, Path.Combine(subAllowed, "nested.dwg"));
                string okRecPdf = Path.Combine(dir, "bnd_ok_rec.pdf");
                var okRec = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["input_dir"] = allowedRoot,
                    ["recursive"] = true,
                    ["output_pdf"] = okRecPdf,
                    ["include_sheet_list"] = false,
                    ["render_contact_sheet"] = false,
                    ["_allowed_read_roots"] = new JArray { allowedRoot }
                });
                check(okRec.Value<int>("total_pages") == 18 && File.Exists(okRecPdf),
                    $"W2 allowed recursive input_dir expected 18 pages, got {okRec["total_pages"]}");
            }

            // 11. PC3/PMP plotter config & SHX font diagnostics (blocked in strict, explicit sheet warnings in non-strict)
            {
                string pc3ShxDwg = Path.Combine(dir, "w2_pc3_shx.dwg");
                var pDoc = new CadDocument();
                var shxStyle = new TextStyle("GOST_SHX") { Filename = "gost2304.shx" };
                pDoc.TextStyles.Add(shxStyle);

                var lPc3 = new Layout("Pc3Sheet", "*Paper_Space10")
                {
                    TabOrder = 1, PaperWidth = 210, PaperHeight = 297, PaperUnits = PlotPaperUnits.Millimeters,
                    PlotType = PlotType.LayoutInformation, SystemPrinterName = "CustomPlotter.pc3"
                };
                var lShx = new Layout("ShxSheet", "*Paper_Space11")
                {
                    TabOrder = 2, PaperWidth = 210, PaperHeight = 297, PaperUnits = PlotPaperUnits.Millimeters,
                    PlotType = PlotType.LayoutInformation
                };
                pDoc.Layouts.Add(lPc3); lPc3.UpdatePaperViewport(); AddMarker(lPc3.AssociatedBlock, 0, 0, 210, 297);
                pDoc.Layouts.Add(lShx); lShx.UpdatePaperViewport(); AddMarker(lShx.AssociatedBlock, 0, 0, 210, 297);
                lShx.AssociatedBlock.Entities.Add(new TextEntity
                {
                    InsertPoint = new XYZ(40, 40, 0), Height = 5, Value = "Тест SHX", Style = shxStyle
                });
                DwgHelpers.SaveDocumentVerified(pDoc, pc3ShxDwg, overwriteExisting: false, validateGeometry: false);

                foreach (string sLay in new[] { "Pc3Sheet", "ShxSheet" })
                {
                    string outBlock = Path.Combine(dir, $"block_{sLay}.pdf");
                    bool blocked = false;
                    try
                    {
                        AlbumPublisher.PublishAlbum(new JObject
                        {
                            ["drawings"] = new JArray { new JObject { ["file_path"] = pc3ShxDwg, ["layout"] = sLay } },
                            ["strict"] = true,
                            ["output_pdf"] = outBlock,
                            ["include_sheet_list"] = false,
                            ["render_contact_sheet"] = false
                        });
                    }
                    catch (InvalidOperationException) { blocked = true; }
                    check(blocked && !File.Exists(outBlock), $"W2 strict mode failed to block {sLay}");
                }

                string nonStrictPc3 = Path.Combine(dir, "nonstrict_pc3_shx.pdf");
                var nsPc3 = AlbumPublisher.PublishAlbum(new JObject
                {
                    ["drawings"] = new JArray { new JObject { ["file_path"] = pc3ShxDwg } },
                    ["strict"] = false,
                    ["output_pdf"] = nonStrictPc3,
                    ["include_sheet_list"] = false,
                    ["render_contact_sheet"] = false
                });
                var psArr = nsPc3["plot_protocol"] as JArray;
                var p0 = psArr.OfType<JObject>().Single(x => x.Value<string>("layout") == "Pc3Sheet");
                var p1 = psArr.OfType<JObject>().Single(x => x.Value<string>("layout") == "ShxSheet");
                check(p0["missing_dependencies"].Any(d => d.ToString().StartsWith("pc3_unsupported:")) &&
                      p0["warnings"].Any(w => w.ToString().Contains("Pc3Sheet") && w.ToString().Contains("CustomPlotter.pc3")),
                    $"W2 PC3 warning missing sheet/file details: {p0}");
                check(p1["missing_dependencies"].Any(d => d.ToString().StartsWith("shx_substituted:")) &&
                      p1["warnings"].Any(w => w.ToString().Contains("ShxSheet") && w.ToString().Contains("gost2304.shx")),
                    $"W2 SHX warning missing sheet/font details: {p1}");
            }

            // 12. Explicit 90° and 270° rotation overrides swap page dimensions cleanly
            {
                string r90Pdf = Path.Combine(dir, "rot90_ov.pdf");
                string r270Pdf = Path.Combine(dir, "rot270_ov.pdf");
                foreach (var (deg, path) in new[] { (90, r90Pdf), (270, r270Pdf) })
                {
                    var rr = AlbumPublisher.PublishAlbum(new JObject
                    {
                        ["drawings"] = new JArray { new JObject { ["file_path"] = dwgPath, ["layout"] = "CTB_Red" } },
                        ["rotation_deg"] = deg,
                        ["output_pdf"] = path,
                        ["include_sheet_list"] = false,
                        ["render_contact_sheet"] = false
                    });
                    var rp = (JObject)rr["plot_protocol"][0];
                    check(rp.Value<int>("content_rotation_deg") == deg &&
                          Math.Abs(rp.Value<double>("page_width_mm") - 297.0) < 0.5 &&
                          Math.Abs(rp.Value<double>("page_height_mm") - 210.0) < 0.5,
                        $"W2 rotation_deg={deg} failed: {rp}");
                }
            }
        }
    }
}
