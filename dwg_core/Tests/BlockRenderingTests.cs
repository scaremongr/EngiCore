using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Xml;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using SkiaSharp;

namespace AiDwgCore.Tests
{
    internal static class BlockRenderingTests
    {
        internal static void CheckContrast(Action<bool, string> check)
        {
            var doc = new CadDocument();
            var model = new LayoutSlice { Name = "Model", Block = doc.ModelSpace };
            var view = new Box2D(0, 0, 40, 40);
            var inks = new[] { new Color(7), new Color(255), new Color(248, 249, 250), new Color(0, 0, 0) };
            for (int i = 0; i < inks.Length; i++)
                doc.ModelSpace.Entities.Add(new Line(new XYZ(5, 5 + 10 * i, 0), new XYZ(35, 5 + 10 * i, 0))
                    { Color = inks[i], LineWeight = (LineWeightType)70 });
            var failures = new System.Collections.Generic.List<string>();
            foreach (bool dark in new[] { false, true })
            foreach (string style in new[] { "color", "monochrome" })
            using (new DwgRenderer.PlotStyleScope(new JObject { ["plot_style"] = style }))
            using (var canvas = new SkiaCanvas(400, 400, view, 0,
                bgColor: dark ? new RgbColor(0, 0, 0) : RgbColor.White))
            {
                int drawn = 0;
                DwgRenderer.RenderLayoutToCanvas(doc, model, canvas, view, null, null, ref drawn);
                for (int i = 0; i < inks.Length; i++)
                {
                    var p = canvas.WorldToScreen(20, 5 + i * 10);
                    var color = canvas.RawBitmap.GetPixel((int)p.X, (int)p.Y);
                    if (dark ? SkiaCanvas.GetBrightness(color) < .75 : SkiaCanvas.GetBrightness(color) > .25)
                        failures.Add($"dark={dark} {style} line={i}");
                }
            }
            check(failures.Count == 0, "Low contrast: " + string.Join(", ", failures));
        }

        internal static void Run(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "styles_" + Guid.NewGuid().ToString("N"))).FullName;
            string path = Path.Combine(dir, "nested.dwg");
            var doc = new CadDocument();
            var host = new Layer("HOST") { Color = new Color(5), LineWeight = (LineWeightType)50 };
            var local = new Layer("LOCAL") { Color = new Color(3), LineWeight = (LineWeightType)35 };
            var dashed = GostStandards.EnsureDashedLineType(doc, "DASHED", "Test", new[] { 4.0, -1.5 });
            doc.Layers.Add(host);
            doc.Layers.Add(local);
            var symbol = new BlockRecord("SYMBOL");
            doc.BlockRecords.Add(symbol);
            void AddLine(double y, Layer layer, Color color, LineWeightType weight)
            {
                symbol.Entities.Add(new Line(new XYZ(0, y, 0), new XYZ(30, y, 0))
                    { Layer = layer, Color = color, LineWeight = weight });
            }
            AddLine(0, local, Color.ByBlock, LineWeightType.ByBlock);
            symbol.Entities[0].LineType = LineType.ByBlock;
            AddLine(5, doc.Layers["0"], Color.ByLayer, LineWeightType.ByLayer);
            AddLine(10, local, Color.ByLayer, LineWeightType.ByLayer);
            AddLine(15, local, new Color(12, 34, 56), (LineWeightType)30);
            var wrapper = new BlockRecord("WRAPPER");
            doc.BlockRecords.Add(wrapper);
            wrapper.Entities.Add(new Insert(symbol) { Color = Color.ByBlock, LineWeight = LineWeightType.ByBlock,
                LineType = LineType.ByBlock });
            doc.ModelSpace.Entities.Add(new Insert(wrapper)
                { Layer = host, Color = new Color(1), LineWeight = (LineWeightType)70, LineType = dashed });
            doc.ModelSpace.Entities.Add(new Insert(wrapper)
                { Layer = host, Color = new Color(77, 88, 99), LineWeight = (LineWeightType)90,
                    InsertPoint = new XYZ(0, 25, 0) });
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            var colors = new[] { "C31C1C", "1844B9", "128230", "0C2238", "4D5863", "1844B9", "128230", "0C2238" };
            var widths = new[] { .70, .50, .35, .30, .90, .50, .35, .30 };
            var export = DwgRenderer.ExportVector(new JObject
                { ["file_path"] = path, ["format"] = "both", ["layout"] = "Model", ["output_dir"] = dir });
            var svg = new XmlDocument { XmlResolver = null };
            svg.Load((string)export["svg_paths"][0]);
            var strokes = svg.GetElementsByTagName("polyline").Cast<XmlElement>().ToList();
            check(strokes.Count == 8, "SVG missing nested strokes");
            using (var pdf = UglyToad.PdfPig.PdfDocument.Open((string)export["pdf_path"]))
            {
                var paths = pdf.GetPage(1).ExperimentalAccess.Paths.Where(p => p.IsStroked).ToList();
                check(paths.Count == 8, "PDF missing nested strokes");
                for (int i = 0; i < colors.Length; i++)
                {
                    string stroke = strokes[i].GetAttribute("stroke").ToUpperInvariant();
                    check(strokes[i].HasAttribute("stroke-dasharray") == (i == 0), $"Unexpected dash pattern at {i}");
                    double width = double.Parse(strokes[i].GetAttribute("stroke-width"), CultureInfo.InvariantCulture);
                    var rgb = paths[i].StrokeColor.ToRGBValues();
                    string pdfColor = $"{(int)Math.Round(255 * rgb.r):X2}{(int)Math.Round(255 * rgb.g):X2}{(int)Math.Round(255 * rgb.b):X2}";
                    double pdfWidth = paths[i].LineWidth * 25.4 / 72;
                    check(stroke == "#" + colors[i] && Math.Abs(width - widths[i]) < .001 &&
                        pdfColor == colors[i] && Math.Abs(pdfWidth - widths[i]) < .001,
                        $"Stroke {i}: SVG {stroke} {width}, PDF {pdfColor} {pdfWidth}, expected {colors[i]} {widths[i]}");
                }
            }

            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);
            var model = new LayoutSlice { Name = "Model", Block = reopened.ModelSpace };
            var view = new Box2D(-5, -5, 35, 45);
            using (var canvas = new SkiaCanvas(800, 1000, view, 0))
            {
                int drawn = 0;
                DwgRenderer.RenderLayoutToCanvas(reopened, model, canvas, view, null, null, ref drawn);
                string png = Path.Combine(dir, "nested.png");
                canvas.SavePng(png);
                using (var bitmap = SKBitmap.Decode(png))
                {
                    check(bitmap != null, $"Failed to decode PNG {png}");
                    for (int i = 0; i < colors.Length; i++)
                    {
                        var pixel = canvas.WorldToScreen(2, i % 4 * 5 + i / 4 * 25);
                        var color = bitmap.GetPixel((int)pixel.X, (int)pixel.Y);
                        string hex = $"{color.Red:X2}{color.Green:X2}{color.Blue:X2}";
                        check(hex == colors[i], $"PNG stroke {i}: {color} ({hex})");
                    }
                }
            }
            using (var canvas = new SvgVectorCanvas(view, 40, 50))
            {
                int drawn = 0;
                DwgRenderer.RenderLayoutToCanvas(reopened, model, canvas, view, null, null, ref drawn, new RgbColor(42, 43, 44));
                check(drawn == 8 && canvas.BuildSvgXml().ToUpperInvariant().Split(new[] { "#2A2B2C" },
                    StringSplitOptions.None).Length == 9, "Forced diff color must override all nested colors");
            }
        }
    }
}
