using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Xml;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;
using UglyToad.PdfPig;

namespace AiDwgCore.Tests
{
    internal static class RenderParityTests
    {
        public static void CheckPngSvgPdfParity(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad13_parity_" + Guid.NewGuid().ToString("N"))).FullName;
            string dwgPath = Path.Combine(dir, "parity_vpfreeze.dwg");
            string lightPng = Path.Combine(dir, "parity_light.png");
            string darkPng = Path.Combine(dir, "parity_dark.png");
            string limitedPng = Path.Combine(dir, "parity_limited.png");

            var doc = new CadDocument();
            var layA = new Layer("LAYER_A") { Color = new Color(1), LineWeight = (LineWeightType)50 };
            var layB = new Layer("LAYER_B") { Color = new Color(0, 140, 220), LineWeight = (LineWeightType)50 };
            doc.Layers.Add(layA);
            doc.Layers.Add(layB);

            // Model lines intersecting at (50, 0) + MText label
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0))
            {
                Layer = layA,
                Color = Color.ByLayer,
                LineWeight = LineWeightType.ByLayer
            });
            doc.ModelSpace.Entities.Add(new Line(new XYZ(50, -50, 0), new XYZ(50, 50, 0))
            {
                Layer = layB,
                Color = Color.ByLayer,
                LineWeight = LineWeightType.ByLayer
            });
            doc.ModelSpace.Entities.Add(new MText("VALVE_TAG")
            {
                InsertPoint = new XYZ(10, 20, 0),
                Height = 8.0,
                Layer = layB
            });

            // PaperSpace Layout1: VP1 freezes LAYER_A and rotates 30 deg; VP2 shows both unrotated
            var vp1 = new Viewport
            {
                Center = new XYZ(60, 100, 0),
                Width = 80,
                Height = 80,
                ViewTarget = new XYZ(50, 0, 0),
                ViewHeight = 120,
                TwistAngle = Math.PI / 6.0
            };
            vp1.FrozenLayers.Add(layA);
            var vp2 = new Viewport
            {
                Center = new XYZ(170, 100, 0),
                Width = 80,
                Height = 80,
                ViewTarget = new XYZ(50, 0, 0),
                ViewHeight = 120,
                TwistAngle = 0.0
            };
            doc.PaperSpace.Entities.Add(vp1);
            doc.PaperSpace.Entities.Add(vp2);

            DwgHelpers.SaveDocument(doc, dwgPath, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(dwgPath, null);
            var paperLay = reopened.Layouts.First(l => l.IsPaperSpace);
            var paperSlice = new LayoutSlice { Name = paperLay.Name, IsPaperSpace = true, Block = paperLay.AssociatedBlock };
            var sheetView = new Box2D(0, 40, 230, 160);

            // 1. Light & Dark PNG parity + VPFreeze spatial pixel check
            foreach (bool dark in new[] { false, true })
            {
                string targetPng = dark ? darkPng : lightPng;
                using (var canvas = new SkiaCanvas(920, 480, sheetView, 0,
                    bgColor: dark ? new RgbColor(0, 0, 0) : RgbColor.White))
                {
                    int drawn = 0;
                    DwgRenderer.RenderLayoutToCanvas(reopened, paperSlice, canvas, sheetView, null, null, ref drawn);
                    canvas.SavePng(targetPng);

                    using (var bmp = SKBitmap.Decode(targetPng))
                    {
                        check(bmp != null, $"CAD13 failed to decode PNG: {targetPng}");
                        var corner = bmp.GetPixel(5, 5);
                        if (dark)
                            check(SkiaCanvas.GetBrightness(corner) < 0.1f, $"CAD13 dark background failed: corner={corner}");
                        else
                            check(SkiaCanvas.GetBrightness(corner) > 0.9f, $"CAD13 light background failed: corner={corner}");

                        // Verify VP1 region [20..100, 60..140] has NO red (#C31C1C) LAYER_A pixels and HAS blue LAYER_B pixels
                        var vp1TL = canvas.WorldToScreen(22, 138);
                        var vp1BR = canvas.WorldToScreen(98, 62);
                        int xMin1 = Math.Max(0, (int)Math.Min(vp1TL.X, vp1BR.X));
                        int xMax1 = Math.Min(bmp.Width - 1, (int)Math.Max(vp1TL.X, vp1BR.X));
                        int yMin1 = Math.Max(0, (int)Math.Min(vp1TL.Y, vp1BR.Y));
                        int yMax1 = Math.Min(bmp.Height - 1, (int)Math.Max(vp1TL.Y, vp1BR.Y));
                        int redInVp1 = 0, blueInVp1 = 0;
                        for (int px = xMin1; px <= xMax1; px += 2)
                        {
                            for (int py = yMin1; py <= yMax1; py += 2)
                            {
                                var c = bmp.GetPixel(px, py);
                                if (c.Red > 160 && c.Green < 60 && c.Blue < 60) redInVp1++;
                                if (c.Blue > 170 && c.Red < 40 && c.Green > 90) blueInVp1++;
                            }
                        }
                        check(redInVp1 == 0 && blueInVp1 > 0,
                            $"CAD13 VPFreeze parity failed in VP1 (dark={dark}): redInVp1={redInVp1}, blueInVp1={blueInVp1}");

                        // Verify VP2 region [130..210, 60..140] HAS red LAYER_A pixels
                        var vp2TL = canvas.WorldToScreen(132, 138);
                        var vp2BR = canvas.WorldToScreen(208, 62);
                        int xMin2 = Math.Max(0, (int)Math.Min(vp2TL.X, vp2BR.X));
                        int xMax2 = Math.Min(bmp.Width - 1, (int)Math.Max(vp2TL.X, vp2BR.X));
                        int yMin2 = Math.Max(0, (int)Math.Min(vp2TL.Y, vp2BR.Y));
                        int yMax2 = Math.Min(bmp.Height - 1, (int)Math.Max(vp2TL.Y, vp2BR.Y));
                        int redInVp2 = 0, blueInVp2 = 0;
                        for (int px = xMin2; px <= xMax2; px += 2)
                        {
                            for (int py = yMin2; py <= yMax2; py += 2)
                            {
                                var c = bmp.GetPixel(px, py);
                                if (c.Red > 160 && c.Green < 60 && c.Blue < 60) redInVp2++;
                                if (c.Blue > 170 && c.Red < 40 && c.Green > 90) blueInVp2++;
                            }
                        }
                        check(redInVp2 > 0 && blueInVp2 > 0,
                            $"CAD13 VP2 missing red or blue layer (dark={dark}): redInVp2={redInVp2}, blueInVp2={blueInVp2}");
                    }
                }
            }

            // 2. Vector Export parity (SVG + independent PdfPig validation)
            var export = DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = dwgPath,
                ["format"] = "both",
                ["layout"] = paperLay.Name,
                ["output_dir"] = dir
            });

            string svgPath = (string)export["svg_paths"][0];
            string pdfPath = (string)export["pdf_path"];
            check(File.Exists(svgPath) && File.Exists(pdfPath), "CAD13 ExportVector did not produce SVG and PDF files");

            var svg = new XmlDocument { XmlResolver = null };
            svg.Load(svgPath);
            var svgStrokes = svg.GetElementsByTagName("polyline").Cast<XmlElement>().ToList();
            int svgRedCount = svgStrokes.Count(el => string.Equals(el.GetAttribute("stroke"), "#C31C1C", StringComparison.OrdinalIgnoreCase));
            int svgBlueCount = svgStrokes.Count(el => string.Equals(el.GetAttribute("stroke"), "#008CDC", StringComparison.OrdinalIgnoreCase));
            check(svgRedCount == 1 && svgBlueCount == 2,
                $"CAD13 SVG VPFreeze parity mismatch: redStrokes={svgRedCount} (exp 1), blueStrokes={svgBlueCount} (exp 2)");

            using (var pdf = PdfDocument.Open(pdfPath))
            {
                check(pdf.NumberOfPages == 1, $"CAD13 expected 1 PDF page, got {pdf.NumberOfPages}");
                var pdfPaths = pdf.GetPage(1).ExperimentalAccess.Paths.Where(p => p.IsStroked).ToList();
                var pdfColors = pdfPaths.Select(p =>
                {
                    var rgb = p.StrokeColor.ToRGBValues();
                    return $"{(int)Math.Round(255 * rgb.r):X2}{(int)Math.Round(255 * rgb.g):X2}{(int)Math.Round(255 * rgb.b):X2}";
                }).ToList();
                int pdfRedCount = pdfColors.Count(c => c == "C31C1C");
                int pdfBlueCount = pdfColors.Count(c => c == "008CDC");
                string textContent = pdf.GetPage(1).Text;
                check(pdfRedCount == 1 && pdfBlueCount == 2 && textContent.Contains("VALVE_TAG"),
                    $"CAD13 PDF parity mismatch: red={pdfRedCount}, blue={pdfBlueCount}, text='{textContent}'");
            }

            // 3. Entity limit truncation reporting
            var limRes = DwgRenderer.Render(new JObject
            {
                ["file_path"] = dwgPath,
                ["layout"] = paperLay.Name,
                ["output_path"] = limitedPng,
                ["max_entities"] = 2
            });
            check(limRes.Value<bool>("limit_reached") &&
                  limRes.Value<int>("skipped_count") > 0 &&
                  limRes.Value<bool>("complete") == false,
                $"CAD13 low max_entities must report incomplete render: {limRes}");
        }
    }
}
