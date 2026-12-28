using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Diff;
using AiDwgCore.Core;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using UglyToad.PdfPig;

namespace AiDwgCore.Tests
{
    /// <summary>
    /// Synthetic drawings for defects found by comparing public drawings with the PDFs of their authors.
    /// Expected positions on paper are calculated by hand from the DXF definitions.
    /// </summary>
    internal static class CorpusPlotTests
    {
        private sealed class Seg { public double X0, Y0, X1, Y1; }

        /// <summary>Path vertices of a page in millimetres from the lower left corner of the paper.</summary>
        private static List<Seg> Strokes(string pdf, out double wMm, out double hMm)
        {
            const double k = 25.4 / 72.0;
            var res = new List<Seg>();
            using (var doc = PdfDocument.Open(pdf))
            {
                var page = doc.GetPage(1);
                wMm = page.Width * k;
                hMm = page.Height * k;
                foreach (var path in page.ExperimentalAccess.Paths)
                    foreach (var sub in path)
                        foreach (var line in sub.Commands.OfType<UglyToad.PdfPig.Core.PdfSubpath.Line>())
                            res.Add(new Seg { X0 = line.From.X * k, Y0 = line.From.Y * k, X1 = line.To.X * k, Y1 = line.To.Y * k });
            }
            return res;
        }

        private static bool HasSeg(List<Seg> segs, double x0, double y0, double x1, double y1, double tol = 0.05)
        {
            bool Eq(double a, double b) => Math.Abs(a - b) <= tol;
            return segs.Any(s => (Eq(s.X0, x0) && Eq(s.Y0, y0) && Eq(s.X1, x1) && Eq(s.Y1, y1)) ||
                                 (Eq(s.X0, x1) && Eq(s.Y0, y1) && Eq(s.X1, x0) && Eq(s.Y1, y0)));
        }

        private static string Show(List<Seg> segs) =>
            string.Join(" ", segs.Take(12).Select(s => FormattableString.Invariant($"[{s.X0:F2},{s.Y0:F2} - {s.X1:F2},{s.Y1:F2}]")));

        private static JObject Export(CadDocument doc, string dir, string name, string layout, out string pdf)
        {
            string dwg = Path.Combine(dir, name + ".dwg");
            DwgHelpers.SaveDocumentVerified(doc, dwg, overwriteExisting: true, validateGeometry: false);
            pdf = Path.Combine(dir, name + ".pdf");
            return DwgRenderer.ExportVector(new JObject
            {
                ["file_path"] = dwg, ["layout"] = layout, ["format"] = "pdf", ["output_path"] = pdf
            });
        }

        /// <summary>Draws the model space without a file (for entities the writer does not support).</summary>
        private static List<Seg> DrawModel(CadDocument doc, string dir, Box2D view, out JArray undrawn)
        {
            string pdf = Path.Combine(dir, "mem_" + Guid.NewGuid().ToString("N") + ".pdf");
            var lay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace);
            var builder = new PdfDocumentBuilder();
            int drawn = 0;
            using (var report = new DrawReport())
            using (var canvas = new PdfVectorCanvas(builder, view, view.Width, view.Height, 1.0))
            {
                DwgRenderer.RenderLayoutToCanvas(doc, lay, canvas, view, null, null, ref drawn);
                builder.AddPage("m", view.Width, view.Height, canvas.BuildContentBytes());
                undrawn = report.ToJson();
            }
            builder.Save(pdf);
            return Strokes(pdf, out _, out _);
        }

        internal static void CheckPaper(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_paper")).FullName;

            // 1. Inch sheet 11x8.5 in. The file keeps the paper unrotated and in millimetres: 215.9x279.4,
            //    margins L 6 B 13 R 7 T 14, offset (3, 5) along the paper axes, turned by 90 degrees.
            var doc = new CadDocument(ACadVersion.AC1032);
            var lay = new Layout("InchRot90", "*Paper_Space21")
            {
                TabOrder = 1, PaperUnits = PlotPaperUnits.Inches, PaperWidth = 215.9, PaperHeight = 279.4,
                PaperRotation = PlotRotation.Degrees90, PlotType = PlotType.LayoutInformation,
                PlotOriginX = 3, PlotOriginY = 5,
                NumeratorScale = 1, DenominatorScale = 1
            };
            lay.UnprintableMargin = new PaperMargin(6, 13, 7, 14);
            doc.Layouts.Add(lay);
            lay.UpdatePaperViewport();
            lay.AssociatedBlock.Entities.Add(new Line(new XYZ(1, 2, 0), new XYZ(6, 2, 0)));
            var res = Export(doc, dir, "inch90", "InchRot90", out string pdf);
            var segs = Strokes(pdf, out double w, out double h);
            check(Math.Abs(w - 279.4) < 0.1 && Math.Abs(h - 215.9) < 0.1, $"Corpus paper: {w:F1}x{h:F1} mm instead of 279.4x215.9");
            // Turned counterclockwise the left side of the sheet is the bottom side of the paper and its bottom is the
            // right side: layout zero lies at (bottom margin + Y offset, right margin + X offset) = (18, 10) mm.
            check(HasSeg(segs, 18 + 25.4, 10 + 50.8, 18 + 6 * 25.4, 10 + 50.8),
                "Corpus paper: line of the inch sheet is misplaced: " + Show(segs));
            check(res["plot_protocol"][0].Value<string>("physical_scale_ratio") == "1:1",
                "Corpus paper: an inch layout plotted 1:1 is reported as " + res["plot_protocol"][0]["physical_scale_ratio"]);

            // 2. The saved window contains nothing of the drawing: the extents are printed with a warning.
            var d2 = new CadDocument(ACadVersion.AC1032);
            var l2 = new Layout("StaleWindow", "*Paper_Space22")
            {
                TabOrder = 1, PaperUnits = PlotPaperUnits.Millimeters, PaperWidth = 297, PaperHeight = 210,
                Flags = PlotFlags.PrintLineweights, PlotType = PlotType.Window, NumeratorScale = 1, DenominatorScale = 1,
                WindowLowerLeftX = 90000, WindowLowerLeftY = 90000, WindowUpperLeftX = 90200, WindowUpperLeftY = 90100
            };
            d2.Layouts.Add(l2);
            l2.UpdatePaperViewport();
            l2.AssociatedBlock.Entities.Add(new Line(new XYZ(1000, 500, 0), new XYZ(1200, 500, 0)));
            l2.AssociatedBlock.Entities.Add(new Line(new XYZ(1000, 600, 0), new XYZ(1200, 600, 0)));
            res = Export(d2, dir, "stale", "StaleWindow", out pdf);
            segs = Strokes(pdf, out _, out _);
            // 200x100 objects at 1:1 in the middle of 297x210.
            check(HasSeg(segs, 48.5, 55, 248.5, 55) && HasSeg(segs, 48.5, 155, 248.5, 155),
                "Corpus paper: a plot window away from the drawing must fall back to extents: " + Show(segs));
            check(res["parser_warnings"].Any(t => t.ToString().Contains("окно печати")), "Corpus paper: no warning about the empty plot window");

            // 3. An object that hangs over the edge of the paper is reported.
            var d3 = new CadDocument(ACadVersion.AC1032);
            var l3 = new Layout("Over", "*Paper_Space23")
            {
                TabOrder = 1, PaperUnits = PlotPaperUnits.Millimeters, PaperWidth = 297, PaperHeight = 210,
                PlotType = PlotType.LayoutInformation, NumeratorScale = 1, DenominatorScale = 1
            };
            d3.Layouts.Add(l3);
            l3.UpdatePaperViewport();
            l3.AssociatedBlock.Entities.Add(new Line(new XYZ(10, 10, 0), new XYZ(330, 10, 0)));
            res = Export(d3, dir, "over", "Over", out pdf);
            check(res["parser_warnings"].Any(t => t.ToString().Contains("за край бумаги до 33 мм")),
                "Corpus paper: no warning for objects outside the paper: " + res["parser_warnings"]);
        }

        internal static void CheckExtrusionAndViews(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_ocs")).FullName;

            // Mirrored objects have the extrusion direction (0,0,-1). Their object axes are X' = -X, Y' = Y,
            // so everything stored at x' lies at x = -x' in the drawing.
            var doc = new CadDocument(ACadVersion.AC1032);
            var blk = new BlockRecord("MIR");
            blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(30, 10, 0)));
            doc.BlockRecords.Add(blk);
            var down = new XYZ(0, 0, -1);
            doc.ModelSpace.Entities.Add(new Insert(blk) { InsertPoint = new XYZ(-100, 20, 0), Normal = down });
            var pl = new LwPolyline { Normal = down };
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(-20, 50)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(-60, 80)));
            doc.ModelSpace.Entities.Add(pl);
            var segs = DrawModel(doc, dir, new Box2D(0, 0, 200, 100), out var lost);
            check(HasSeg(segs, 100, 20, 70, 30), "Corpus OCS: mirrored block is misplaced: " + Show(segs));
            check(HasSeg(segs, 20, 50, 60, 80), "Corpus OCS: mirrored polyline is misplaced: " + Show(segs));
            check(lost.Count == 0, "Corpus OCS: unexpected undrawn entities " + lost);
            var box = GeometryMath2D.ComputeEntityBounds(doc.ModelSpace.Entities.OfType<Insert>().First(), Xform2D.Identity);
            check(Math.Abs(box.MinX - 70) < 1e-6 && Math.Abs(box.MaxX - 100) < 1e-6, $"Corpus OCS: bounds {box.MinX}..{box.MaxX}, expected 70..100");

            // Front view: direction (0,-1,0) shows world X to the right and Z up.
            var front = new Viewport
            {
                Center = new XYZ(50, 40, 0), Width = 80, Height = 60, ViewHeight = 120,
                ViewDirection = new XYZ(0, -1, 0), ViewTarget = new XYZ(10, 5, 0), ViewCenter = new XY(20, 30)
            };
            check(Xform2D.TryFromViewport(front, out var xf, out _), "Corpus view: front viewport rejected");
            // scale 0.5; screen (x - 10, z) minus the view centre (20, 30)
            var p = xf.Apply(new XYZ(40, 999, 50));
            check(Math.Abs(p.X - (50 + 0.5 * (30 - 20))) < 1e-9 && Math.Abs(p.Y - (40 + 0.5 * (50 - 30))) < 1e-9,
                $"Corpus view: front view gives {p.X},{p.Y}, expected 55,50");
            // South-west isometric: X and Y axes go down at 30 degrees, a unit along any axis is sqrt(2/3) long.
            front.ViewDirection = new XYZ(-1, -1, 1);
            front.ViewTarget = new XYZ(0, 0, 0);
            front.ViewCenter = new XY(0, 0);
            Xform2D.TryFromViewport(front, out xf, out _);
            var o = xf.Apply(new XYZ(0, 0, 0));
            var x1 = xf.Apply(new XYZ(1, 0, 0));
            var y1 = xf.Apply(new XYZ(0, 1, 0));
            var z1 = xf.Apply(new XYZ(0, 0, 1));
            double u = 0.5 * Math.Sqrt(2.0 / 3.0), c30 = Math.Sqrt(3) / 2;
            check(Math.Abs(x1.X - o.X - u * c30) < 1e-9 && Math.Abs(x1.Y - o.Y - u * 0.5) < 1e-9 &&
                  Math.Abs(y1.X - o.X + u * c30) < 1e-9 && Math.Abs(y1.Y - o.Y - u * 0.5) < 1e-9 &&
                  Math.Abs(z1.X - o.X) < 1e-9 && Math.Abs(z1.Y - o.Y - u) < 1e-9, "Corpus view: isometric axes are wrong");
        }

        /// <summary>A quarter of a disc of radius 10 moved by (50, 20): two straight edges and one arc.</summary>
        private const string QuarterDiscSat =
            "106 12 1 0          \n" +
            "body $-1 $1 $-1 $2 #\n" +
            "lump $-1 $-1 $-1 $0 #\n" +
            "transform $-1 1 0 0 0 1 0 0 0 1 50 20 0 1 no_rotate no_reflect no_shear #\n" +
            "point $-1 0 0 0 #\n" +
            "point $-1 10 0 0 #\n" +
            "point $-1 0 10 0 #\n" +
            "vertex $-1 $9 $3 #\n" +
            "vertex $-1 $9 $4 #\n" +
            "vertex $-1 $10 $5 #\n" +
            "edge $-1 $6 $7 $-1 $12 0 #\n" +
            "edge $-1 $7 $8 $-1 $13 0 #\n" +
            "edge $-1 $8 $6 $-1 $14 0 #\n" +
            "straight-curve $-1 0 0 0 1 0 0 I I #\n" +
            "ellipse-curve $-1 0 0 0 0 0 1 10 0 0 1 I I #\n" +
            "straight-curve $-1 0 10 0 0 -1 0 I I #\n";

        internal static void CheckSolids(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_solids")).FullName;
            var doc = new CadDocument(ACadVersion.AC1014);
            doc.ModelSpace.Entities.Add(new Region { AcisData = Encoding.ASCII.GetBytes(QuarterDiscSat) });
            doc.ModelSpace.Entities.Add(new Solid3D());
            var segs = DrawModel(doc, dir, new Box2D(0, 0, 100, 60), out var lost);
            check(HasSeg(segs, 50, 20, 60, 20) && HasSeg(segs, 50, 30, 50, 20), "Corpus solids: straight edges not drawn: " + Show(segs));
            // Middle of the arc at 45 degrees; the arc length is a quarter of the circle.
            double mx = 50 + 10 * Math.Sqrt(0.5), my = 20 + 10 * Math.Sqrt(0.5);
            check(segs.Any(s => Math.Abs(s.X0 - mx) < 0.05 && Math.Abs(s.Y0 - my) < 0.05), "Corpus solids: arc edge not drawn: " + Show(segs));
            double len = segs.Where(s => s.X0 > 50.01 && s.Y0 > 20.01 || s.X1 > 50.01 && s.Y1 > 20.01).Sum(s => Math.Sqrt(Math.Pow(s.X1 - s.X0, 2) + Math.Pow(s.Y1 - s.Y0, 2)));
            check(Math.Abs(len - 5 * Math.PI) < 0.1, $"Corpus solids: arc length {len:F2}, expected {5 * Math.PI:F2}");
            check(lost.Count == 1 && lost[0].Value<string>("type") == "Solid3D" && lost[0].Value<int>("count") == 1 &&
                  lost[0].Value<string>("reason") == "no_readable_geometry",
                "Corpus solids: a solid without geometry must be reported: " + lost);

            // A solid without geometry in a file: every result is marked as incomplete and names it.
            string dxf = Path.Combine(dir, "lost.dxf");
            File.WriteAllText(dxf, string.Join("\n",
                "0", "SECTION", "2", "HEADER", "9", "$ACADVER", "1", "AC1015", "0", "ENDSEC",
                "0", "SECTION", "2", "ENTITIES",
                "0", "LINE", "5", "A1", "100", "AcDbEntity", "8", "0", "100", "AcDbLine", "10", "0", "20", "0", "30", "0", "11", "100", "21", "50", "31", "0",
                "0", "3DSOLID", "5", "A2", "100", "AcDbEntity", "8", "0", "100", "AcDbModelerGeometry", "70", "1", "100", "AcDb3dSolid",
                "0", "ENDSEC", "0", "EOF", ""));
            var res = DwgRenderer.ExportVector(new JObject { ["file_path"] = dxf, ["format"] = "pdf", ["output_path"] = Path.Combine(dir, "lost.pdf") });
            check(res.Value<bool>("complete") == false && res["undrawn_entities"].Count() == 1 &&
                  res["parser_warnings"].Any(t => t.ToString().Contains("Solid3D")),
                "Corpus solids: an undrawn solid must make the export incomplete: " + res["undrawn_entities"]);
            var png = DwgRenderer.Render(new JObject { ["file_path"] = dxf, ["output_dir"] = dir });
            check(png.Value<bool>("complete") == false && png["undrawn_entities"].Count() == 1, "Corpus solids: PNG result must name the undrawn solid");
        }

        private sealed class Mark { public string Ch; public double X, Y, Size; }

        private static List<Mark> Letters(string pdf)
        {
            const double k = 25.4 / 72.0;
            using (var doc = PdfDocument.Open(pdf))
                return doc.GetPage(1).Letters.Where(l => !string.IsNullOrWhiteSpace(l.Value))
                    .Select(l => new Mark { Ch = l.Value, X = l.StartBaseLine.X * k, Y = l.StartBaseLine.Y * k, Size = l.PointSize }).ToList();
        }

        internal static void CheckText(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_text")).FullName;
            bool Near(double a, double b, double tol = 0.03) => Math.Abs(a - b) <= tol;

            // An inch sheet: the text is 0.05 in high, small numbers must not be raised to some minimum height.
            var doc = new CadDocument(ACadVersion.AC1032);
            var lay = new Layout("T", "*Paper_Space31")
            {
                TabOrder = 1, PaperUnits = PlotPaperUnits.Inches, PaperWidth = 279.4, PaperHeight = 215.9,
                PlotType = PlotType.LayoutInformation, NumeratorScale = 1, DenominatorScale = 1
            };
            doc.Layouts.Add(lay);
            lay.UpdatePaperViewport();
            void Add(double x, double y, double h, double w, string value) => lay.AssociatedBlock.Entities.Add(new MText
            {
                InsertPoint = new XYZ(x, y, 0), Height = h, RectangleWidth = w, Value = value, AttachmentPoint = AttachmentPointType.TopLeft
            });
            const double H = 0.05;
            Add(1, 8, H, 3, "\\pxi-3,l3,t3;A.\tB\\PC.\tD");             // multiples of the text height
            Add(1, 7, H, 3, "\\pi-0.2,l0.2;E.\tF G");                     // drawing units, the left indent is the tab stop
            Add(1, 6, 0.5, 3, "\\C7;K");                                   // ten times higher than the others
            Add(1, 5, H, 0.1, "\\C7;QWRTUIOP\\P\\PZ");                 // long word in a narrow box, an empty line
            Add(1, 4, 0.1, 3, "V{\\H0.7x;\\S1/2;}");                     // fraction as AutoCAD writes it
            Add(1, 3, 0.1, 3, "\\C7;\\U+22058");                          // diameter sign missing in common fonts
            lay.AssociatedBlock.Entities.Add(new TextEntity { InsertPoint = new XYZ(1, 2, 0), Height = 0.1, Value = "%%uX%%uY" });
            Export(doc, dir, "text", "T", out string pdf);
            var ls = Letters(pdf);
            Mark L(string ch) => ls.First(l => l.Ch == ch);
            const double mm = 25.4;
            check(Near(L("A").X, 1 * mm) && Near(L("B").X, (1 + 3 * H) * mm) && Near(L("D").X, (1 + 3 * H) * mm),
                $"Corpus text: hanging indent: A {L("A").X:F2} B {L("B").X:F2} D {L("D").X:F2}, expected 25.40 29.21 29.21");
            check(Near(L("A").Y, (8 - H) * mm) && Near(L("A").Y - L("C").Y, 5.0 / 3.0 * H * mm),
                $"Corpus text: line pitch {L("A").Y - L("C").Y:F3} mm, expected {5.0 / 3.0 * H * mm:F3}");
            check(Near(L("E").X, 1 * mm) && Near(L("F").X, 1.2 * mm), $"Corpus text: indent in drawing units: {L("F").X:F2}, expected 30.48");
            check(Near(L("K").Size / L("A").Size, 10.0, 0.05), $"Corpus text: height ratio {L("K").Size / L("A").Size:F2}, expected 10");
            string word = "QWRTUIOP";
            check(word.All(c => Near(L(c.ToString()).Y, L("Q").Y)) && Near(L("Q").Y - L("Z").Y, 2 * 5.0 / 3.0 * H * mm),
                "Corpus text: a long word must stay on one line and the empty line must be kept");
            check(Near(L("1").Size / L("V").Size, 0.7, 0.01) && L("1").Y > L("2").Y, $"Corpus text: fraction digit is {L("1").Size / L("V").Size:F2} of the text, expected 0.70");
            check(ls.Any(l => l.Ch == "Ø" || l.Ch == "\u2205") && ls.All(l => l.Ch != "?"), "Corpus text: diameter sign U+2205 is lost");
            var under = Strokes(pdf, out _, out _).Where(s => Near(s.Y0, s.Y1) && s.Y0 < 2 * mm && s.Y0 > 1.9 * mm).ToList();
            check(under.Count == 1 && Near(under[0].X0, 1 * mm) && Near(under[0].X1, L("Y").X, 0.1),
                "Corpus text: %%u must underline X only: " + Show(under));
        }

        internal static void CheckLinetypeAndSvg(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_lt")).FullName;
            foreach (bool paperScaling in new[] { true, false })
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.Header.PaperSpaceLineTypeScaling = paperScaling
                    ? ACadSharp.Header.SpaceLineTypeScaling.Normal : ACadSharp.Header.SpaceLineTypeScaling.Viewport;
                var lt = new LineType("DASHX");
                lt.AddSegment(new LineType.Segment { Length = 8 });
                lt.AddSegment(new LineType.Segment { Length = -4 });
                doc.LineTypes.Add(lt);
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)) { LineType = lt });
                var lay = new Layout("L", "*Paper_Space41")
                {
                    TabOrder = 1, PaperUnits = PlotPaperUnits.Millimeters, PaperWidth = 210, PaperHeight = 297,
                    PaperRotation = PlotRotation.Degrees180, PlotType = PlotType.LayoutInformation, NumeratorScale = 1, DenominatorScale = 1
                };
                doc.Layouts.Add(lay);
                lay.UpdatePaperViewport();
                lay.AssociatedBlock.Entities.Add(new Viewport
                {
                    Center = new XYZ(100, 100, 0), Width = 120, Height = 100, ViewHeight = 1000, ViewCenter = new XY(500, 0),
                    ViewDirection = new XYZ(0, 0, 1)
                });
                string name = "lt_" + paperScaling;
                Export(doc, dir, name, "L", out string pdf);
                // Scale 1:10. PSLTSCALE 1 keeps 8 and 4 mm on paper, PSLTSCALE 0 gives 0.8 and 0.4 mm.
                double expected = paperScaling ? 8.0 : 0.8;
                using (var rd = PdfDocument.Open(pdf))
                {
                    var dashes = rd.GetPage(1).ExperimentalAccess.Paths
                        .Where(p => p.LineDashPattern.HasValue && p.LineDashPattern.Value.Array.Count > 0)
                        .Select(p => (double)p.LineDashPattern.Value.Array[0] * 25.4 / 72.0).ToList();
                    check(dashes.Count == 1 && Math.Abs(dashes[0] - expected) < 0.01,
                        $"Corpus linetype: PSLTSCALE {(paperScaling ? 1 : 0)} gives dashes {string.Join(",", dashes)} mm, expected {expected}");
                }
                if (!paperScaling) continue;
                string svg = Path.Combine(dir, "turned.svg");
                DwgRenderer.ExportVector(new JObject { ["file_path"] = Path.Combine(dir, name + ".dwg"), ["layout"] = "L", ["format"] = "svg", ["output_path"] = svg });
                check(File.ReadAllText(svg).Contains("matrix(-1 0 0 -1 210 297)"), "Corpus SVG: a sheet turned by 180 degrees must be turned as in the PDF");
            }
        }

        internal static void CheckHatchPatterns(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_hatch")).FullName;
            Hatch Make(HatchPattern.Line line, HatchStyleType style, params double[][] boxes)
            {
                var pat = new HatchPattern("P");
                pat.Lines.Add(line);
                var h = new Hatch { Pattern = pat, PatternType = HatchPatternType.Custom, PatternScale = 1, Style = style, LineWeight = LineWeightType.W50 };
                foreach (var b in boxes)
                {
                    var path = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External | BoundaryPathFlags.Polyline };
                    path.Edges.Add(new Hatch.BoundaryPath.Polyline(new[]
                    {
                        new XYZ(b[0], b[1], 0), new XYZ(b[2], b[1], 0), new XYZ(b[2], b[3], 0), new XYZ(b[0], b[3], 0)
                    }, true));
                    h.Paths.Add(path);
                }
                return h;
            }

            List<Seg> Draw(Hatch h)
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.ModelSpace.Entities.Add(h);
                var view = Box2D.Empty;
                view.Include(new XY(0, 0));
                view.Include(new XY(100, 400));
                var segs = DrawModel(doc, dir, view, out var undrawn);
                check(undrawn.Count == 0, "Corpus hatch: " + undrawn);
                return segs;
            }

            // Rows at y = 0.5 + 2k, every next row starts 3 further: 200 rows, 10 or 11 dashes of 4 with gaps of 2.
            var dashed = new HatchPattern.Line { Angle = 0, BasePoint = new XY(0, 0.5), Offset = new XY(3, 2) };
            dashed.DashLengths.AddRange(new[] { 4.0, -2.0 });
            var s = Draw(Make(dashed, HatchStyleType.Normal, new[] { 0.0, 0, 60, 400 }));
            check(s.Count == 100 * 10 + 100 * 11, "Corpus hatch: expected 2100 dashes, got " + s.Count);
            check(HasSeg(s, 0, 0.5, 4, 0.5) && HasSeg(s, 6, 0.5, 10, 0.5) && HasSeg(s, 0, 2.5, 1, 2.5) && HasSeg(s, 3, 2.5, 7, 2.5) &&
                  HasSeg(s, 57, 398.5, 60, 398.5), "Corpus hatch: stagger or dash length lost: " + Show(s));

            // Nested outlines 0..90, 20..70, 40..50 on the row y = 45.
            foreach (var (style, expected) in new[]
                     {
                         (HatchStyleType.Normal, new[] { 0.0, 20, 40, 50, 70, 90 }),
                         (HatchStyleType.Outer, new[] { 0.0, 20, 70, 90 }),
                         (HatchStyleType.Ignore, new[] { 0.0, 90 })
                     })
            {
                var plain = new HatchPattern.Line { Angle = 0, BasePoint = new XY(0, 0), Offset = new XY(0, 5) };
                var row = Draw(Make(plain, style, new[] { 0.0, 0, 90, 90 }, new[] { 20.0, 20, 70, 70 }, new[] { 40.0, 40, 50, 50 }))
                    .Where(x => Math.Abs(x.Y0 - 45) < 0.01).ToList();
                bool ok = row.Count == expected.Length / 2;
                for (int i = 0; i + 1 < expected.Length; i += 2) ok &= HasSeg(row, expected[i], 45, expected[i + 1], 45);
                check(ok, $"Corpus hatch: islands with style {style}: {Show(row)}");
            }

            // One path holds a square and a triangle; the edges are shuffled and partly reversed.
            var mixed = new Hatch { IsSolid = true, Pattern = HatchPattern.Solid };
            var edges = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External };
            foreach (var e in new[]
                     {
                         new[] { 10.0, 10, 30, 10 }, new[] { 30.0, 30, 30, 10 }, new[] { 60.0, 60, 80, 60 },
                         new[] { 10.0, 30, 10, 10 }, new[] { 70.0, 80, 80, 60 }, new[] { 30.0, 30, 10, 30 }, new[] { 60.0, 60, 70, 80 }
                     })
                edges.Edges.Add(new Hatch.BoundaryPath.Line { Start = new XY(e[0], e[1]), End = new XY(e[2], e[3]) });
            mixed.Paths.Add(edges);
            s = Draw(mixed);
            check(s.All(q => (q.X0 < 45) == (q.X1 < 45)) && s.Count >= 5 && HasSeg(s, 10, 10, 30, 10) && HasSeg(s, 60, 60, 80, 60),
                "Corpus hatch: two outlines of one path are joined: " + Show(s));
            check(Math.Abs(Spatial.BoqTakeoffEngine.ComputeHatchArea(mixed) - 600) < 1e-6, "Corpus hatch: area of two outlines " + Spatial.BoqTakeoffEngine.ComputeHatchArea(mixed));

            // The builder must not apply scale and angle twice: 45 + 45 degrees, rows 2.8 * 10 apart.
            var built = Builder.PrimitiveBuilder.BuildHatchFromRings(
                new List<XY> { new XY(0, 0), new XY(500, 0), new XY(500, 500), new XY(0, 500) }, null, "ANSI31", 10.0, 45.0).Pattern.Lines[0];
            double pitch = Math.Abs(built.Offset.Y * Math.Cos(built.Angle) - built.Offset.X * Math.Sin(built.Angle));
            check(Math.Abs(built.Angle - Math.PI / 2) < 1e-9 && Math.Abs(pitch - 28) < 1e-6,
                FormattableString.Invariant($"Corpus hatch: built ANSI31 x10 +45 has angle {built.Angle * 180 / Math.PI} and pitch {pitch}"));
        }

        internal static void CheckWidePolylines(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_wide")).FullName;
            var doc = new CadDocument(ACadVersion.AC1032);
            // Small units in a block enlarged 100 times: an arrow head 10 x 4 and an angle 2 wide.
            var blk = new BlockRecord("WIDE");
            doc.BlockRecords.Add(blk);
            var arrow = new LwPolyline();
            arrow.Vertices.Add(new LwPolyline.Vertex(new XY(0.1, 0.1)) { StartWidth = 0.04, EndWidth = 0 });
            arrow.Vertices.Add(new LwPolyline.Vertex(new XY(0.2, 0.1)));
            var angle = new LwPolyline { ConstantWidth = 0.02 };
            foreach (var p in new[] { new XY(0.2, 0.2), new XY(0.4, 0.2), new XY(0.4, 0.4) }) angle.Vertices.Add(new LwPolyline.Vertex(p));
            blk.Entities.Add(arrow);
            blk.Entities.Add(angle);
            doc.ModelSpace.Entities.Add(new Insert(blk) { XScale = 100, YScale = 100, ZScale = 100 });

            var old = new Polyline2D { StartWidth = 3, EndWidth = 3, Flags = PolylineFlags.SplineFit };
            old.Vertices.Add(new Vertex2D { Location = new XYZ(50, 90, 0), Flags = VertexFlags.SplineFrameControlPoint });
            old.Vertices.Add(new Vertex2D { Location = new XYZ(50, 60, 0), Flags = VertexFlags.SplineVertexFromSplineFitting });
            old.Vertices.Add(new Vertex2D { Location = new XYZ(80, 60, 0), Flags = VertexFlags.SplineVertexFromSplineFitting });
            doc.ModelSpace.Entities.Add(old);

            var view = Box2D.Empty;
            view.Include(new XY(0, 0));
            view.Include(new XY(100, 100));
            var s = DrawModel(doc, dir, view, out _);
            check(HasSeg(s, 10, 12, 20, 10) && HasSeg(s, 20, 10, 10, 8), "Corpus wide polyline: arrow head is not a triangle: " + Show(s));
            bool Corner(double x, double y) => s.Any(q => Math.Abs(q.X1 - x) < 0.05 && Math.Abs(q.Y1 - y) < 0.05);
            check(HasSeg(s, 20, 21, 40, 21) && Corner(41, 19), "Corpus wide polyline: width or outer corner lost: " + Show(s));
            check(HasSeg(s, 50, 61.5, 80, 61.5) && s.All(q => q.Y0 < 65 && q.Y1 < 65), "Corpus wide polyline: old polyline: " + Show(s));
        }

        internal static void CheckMultiLeaderLanding(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_mleader")).FullName;
            foreach (int attachment in new[] { 1, 6 })
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                var ml = new MultiLeader { ContentType = LeaderContentType.MText, EnableLanding = true, EnableDogleg = true };
                var c = ml.ContextData;
                c.HasTextContents = true;
                c.TextLabel = "NOTE";
                c.TextHeight = 5;
                c.TextLocation = new XYZ(20, 60, 0);
                c.TextAttachmentPoint = TextAttachmentPointType.Left;
                c.TextRightAttachment = c.TextLeftAttachment = (TextAttachmentType)attachment;
                var leader = new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderRoot
                {
                    ConnectionPoint = new XYZ(60, 54, 0), Direction = new XYZ(-1, 0, 0), LandingDistance = 2
                };
                leader.Lines.Add(new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderLine { Points = { new XYZ(80, 20, 0) } });
                c.LeaderRoots.Add(leader);
                doc.ModelSpace.Entities.Add(ml);
                var view = Box2D.Empty;
                view.Include(new XY(0, 0));
                view.Include(new XY(100, 100));
                var s = DrawModel(doc, dir, view, out _);
                bool under = s.Any(q => Math.Abs(q.Y0 - 54) < 0.05 && Math.Abs(q.Y1 - 54) < 0.05 &&
                                        Math.Abs(Math.Max(q.X0, q.X1) - 58) < 0.05 && Math.Abs(Math.Min(q.X0, q.X1) - 20) < 1);
                check(under == (attachment == 6), $"Corpus multileader: attachment {attachment}, line under the text: {under}: {Show(s)}");
            }
        }

        /// <summary>Objects "ByBlock" in the picture of a dimension take the linetype and width of the dimension, not of its layer.</summary>
        internal static void CheckByBlockInDimension(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_byblock")).FullName;
            var doc = new CadDocument(ACadVersion.AC1032);
            var dashed = new LineType("DASHX");
            dashed.AddSegment(new LineType.Segment { Length = 3 });
            dashed.AddSegment(new LineType.Segment { Length = -3 });
            doc.LineTypes.Add(dashed);
            var layer = new Layer("DASHED") { LineType = dashed, LineWeight = LineWeightType.W18 };
            doc.Layers.Add(layer);
            var picture = new BlockRecord("*D77");
            picture.Entities.Add(new Line(new XYZ(10, 50, 0), new XYZ(90, 50, 0)) { Layer = layer, LineType = doc.LineTypes["ByBlock"], LineWeight = LineWeightType.ByBlock });
            doc.ModelSpace.Entities.Add(new DimensionAligned(new XYZ(10, 40, 0), new XYZ(90, 40, 0))
            {
                DefinitionPoint = new XYZ(90, 50, 0), Block = picture, Layer = layer, LineType = doc.LineTypes["Continuous"], LineWeight = LineWeightType.W100
            });
            Export(doc, dir, "dim", "Model", out string pdf);
            using (var rd = PdfDocument.Open(pdf))
            {
                var paths = rd.GetPage(1).ExperimentalAccess.Paths.Where(p => p.IsStroked).ToList();
                check(paths.Count == 1 && !(paths[0].LineDashPattern?.Array.Count > 0) && Math.Abs((double)paths[0].LineWidth * 25.4 / 72 - 1.0) < 0.02,
                    "Corpus ByBlock: " + string.Join("; ", paths.Select(p => $"dash {p.LineDashPattern?.Array.Count} width {p.LineWidth}")));
            }
        }

        /// <summary>A model without paper settings: the sheet is chosen by the units and named, a sheet that is too small is reported.</summary>
        internal static void CheckMissingPaper(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_nopaper")).FullName;
            JObject Plot(bool imperial, double width, JObject more, out double w, out double h)
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                if (imperial)
                {
                    doc.Header.MeasurementUnits = ACadSharp.Header.MeasurementUnits.English;
                    doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Feet;
                }
                var lay = DwgHelpers.GetLayouts(doc).First(l => !l.IsPaperSpace).LayoutObj;
                lay.PaperWidth = lay.PaperHeight = 0;
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(width, 100, 0)));
                string dwg = Path.Combine(dir, "np.dwg"), pdf = Path.Combine(dir, "np.pdf");
                DwgHelpers.SaveDocumentVerified(doc, dwg, overwriteExisting: true, validateGeometry: false);
                var req = new JObject { ["file_path"] = dwg, ["layout"] = "Model", ["format"] = "pdf", ["output_path"] = pdf };
                req.Merge(more);
                var res = DwgRenderer.ExportVector(req);
                Strokes(pdf, out w, out h);
                return res;
            }
            string Text(JObject r) => r.ToString(Newtonsoft.Json.Formatting.None);

            var res1 = Plot(true, 200, new JObject(), out double w1, out double h1);
            check(Math.Abs(w1 - 431.8) < 0.1 && Math.Abs(h1 - 279.4) < 0.1 && Text(res1).Contains("нет настроек бумаги"), $"Corpus paper: imperial fallback {w1}x{h1}");
            Plot(false, 200, new JObject(), out double w2, out double h2);
            check(Math.Abs(w2 - 420) < 0.1 && Math.Abs(h2 - 297) < 0.1, $"Corpus paper: metric fallback {w2}x{h2}");
            Plot(false, 5000, new JObject { ["scale"] = "1:1" }, out double w3, out _);
            check(w3 >= 5000, $"Corpus paper: a drawing larger than any standard sheet is cut to {w3} mm");
            var res4 = Plot(false, 5000, new JObject { ["scale"] = "1:1", ["paper_format"] = "A1" }, out _, out _);
            check(Text(res4).Contains("не помещается"), "Corpus paper: no warning about a cut drawing: " + Text(res4));
        }

        internal static void CheckRenamedModelSpace(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_dxf")).FullName;
            var doc = new CadDocument(ACadVersion.AC1015);
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(200, 100, 0)));
            doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(100, 50, 0), Radius = 20 });
            string dxf = Path.Combine(dir, "u.dxf");
            ACadSharp.IO.DxfWriter.Write(dxf, doc);
            string text = File.ReadAllText(dxf).Replace("\r\n", "\n");
            // The record and its block get the anonymous name, the true name goes to the extended data.
            text = System.Text.RegularExpressions.Regex.Replace(text, @"\*Model_Space", "*U", System.Text.RegularExpressions.RegexOptions.IgnoreCase);
            // R14 files have no layouts.
            text = System.Text.RegularExpressions.Regex.Replace(text, @"(AcDbBlockTableRecord\n  2\n\*U\n)340\n\w+\n", "$1");
            text = System.Text.RegularExpressions.Regex.Replace(text, @"  0\nSECTION\n  2\nOBJECTS\n[\s\S]*?  0\nENDSEC\n", "");
            int name = text.IndexOf("AcDbBlockTableRecord\n  2\n*U\n", StringComparison.Ordinal);
            check(name > 0, "Corpus DXF: test file layout changed");
            int end = text.IndexOf("\n  0\nBLOCK_RECORD\n", name, StringComparison.Ordinal) + 1;
            text = text.Insert(end, "1001\nACAD\n1000\n*MODEL_SPACE\n");
            File.WriteAllText(dxf, text);
            var warnings = new List<string>();
            var back = DwgHelpers.LoadDocumentFromDisk(dxf, warnings);
            check(back.ModelSpace.Entities.Count() == 2 && warnings.Any(w => w.Contains("model space")),
                $"Corpus DXF: {back.ModelSpace.Entities.Count()} objects of 2 in the model space: " + string.Join("; ", warnings));
        }

        /// <summary>A stray object may be left out of the picture, but not silently; a drawing smaller than one unit fills the picture.</summary>
        internal static void CheckPictureBounds(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_bounds")).FullName;
            var doc = new CadDocument(ACadVersion.AC1032);
            for (int i = 0; i < 12; i++) doc.ModelSpace.Entities.Add(new Line(new XYZ(i, 0, 0), new XYZ(i, 10, 0)));
            doc.ModelSpace.Entities.Add(new Line(new XYZ(90000, 90000, 0), new XYZ(90001, 90000, 0)));
            var res = Export(doc, dir, "stray", "Model", out _);
            check(res.ToString().Contains("далеко от остального"), "Corpus bounds: a stray object is dropped silently (export)");
            res = DwgRenderer.Render(new JObject { ["file_path"] = Path.Combine(dir, "stray.dwg"), ["output_dir"] = dir });
            check(res["parser_warnings"].ToString().Contains("далеко от остального"), "Corpus bounds: a stray object is dropped silently (picture)");

            var small = DwgRenderer.NormalizeAndPadBounds(new Box2D(0, 0, 0.4, 0.3), 0.05);
            check(small.Width < 0.5 && small.Height < 0.4, $"Corpus bounds: 0.4 x 0.3 is shown in a field of {small.Width} x {small.Height}");
            var flat = DwgRenderer.NormalizeAndPadBounds(new Box2D(0, 5, 0.4, 5), 0.05);
            check(flat.IsValid && flat.Height > 0.01 && flat.Height < 0.2, $"Corpus bounds: a horizontal line gets the height {flat.Height}");
        }

        internal static void CheckPdfComparer(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_compare")).FullName;

            // One page of 300 x 200 pt, or the same visible page stored turned by 90 degrees.
            string Pdf(string name, string content, bool turned = false, string box = null)
            {
                if (turned) content = "0 1 -1 0 200 0 cm " + content;
                var objects = new[]
                {
                    "<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Kids[3 0 R]/Count 1>>",
                    $"<</Type/Page/Parent 2 0 R/MediaBox[{box ?? (turned ? "0 0 200 300" : "0 0 300 200")}]/Rotate {(turned ? 90 : 0)}/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>>>>>",
                    $"<</Length {content.Length}>>stream\n{content}\nendstream", "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>"
                };
                string s = "%PDF-1.4\n", xref = "";
                for (int i = 0; i < objects.Length; i++)
                {
                    xref += $"{s.Length:D10} 00000 n \n";
                    s += $"{i + 1} 0 obj{objects[i]}endobj\n";
                }
                int at = s.Length;
                s += $"xref\n0 6\n0000000000 65535 f \n{xref}trailer<</Size 6/Root 1 0 R>>\nstartxref\n{at}\n%%EOF";
                string path = Path.Combine(dir, name + ".pdf");
                File.WriteAllText(path, s, System.Text.Encoding.ASCII);
                return path;
            }
            string Word(string w, int x, int y) => $"BT /F1 10 Tf {x} {y} Td ({w}) Tj ET ";
            JObject Cmp(string a, string r) => PdfVisualComparer.Compare(new JObject { ["actual_pdf"] = a, ["reference_pdf"] = r, ["rasterizer"] = "pdfpig" });
            string Fails(JObject r) => string.Join(",", r["failures"].Select(x => x.ToString()));

            const string box100 = "2 w 20 20 200 100 re S ";
            string plain = Pdf("plain", box100 + Word("ALPHA", 30, 150));
            var res = Cmp(plain, Pdf("turned", box100 + Word("ALPHA", 30, 150), turned: true));
            var page = res["pages"][0];
            check(page["ref_page_mm"].Values<double>().SequenceEqual(new[] { 105.83, 70.56 }) && page.Value<double>("content_bbox_delta_mm") < 0.1 &&
                  !Fails(res).Contains("page_size") && !Fails(res).Contains("ssim"), "Corpus compare: a page with /Rotate is turned twice: " + page.ToString(Newtonsoft.Json.Formatting.None));

            // The same line widths written under a scaling matrix, as AutoCAD does.
            res = Cmp(plain, Pdf("scaled", "q 0.1 0 0 0.1 0 0 cm 20 w 200 200 2000 1000 re S Q " + Word("ALPHA", 30, 150)));
            check(res["summary"].Value<double>("min_ssim") > 0.999, "Corpus compare: line width ignores the matrix: ssim " + res["summary"]["min_ssim"]);

            // A turned page as an underlay at 1:1 in millimetres.
            foreach (string file in new[] { Path.Combine(dir, "turned.pdf"), Path.Combine(dir, "missing.pdf") })
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                doc.ModelSpace.Entities.Add(new PdfUnderlay(new ACadSharp.Objects.PdfUnderlayDefinition { Name = "U", File = file, Page = "1" })
                {
                    XScale = 25.4, YScale = 25.4, ZScale = 25.4,
                    Flags = UnderlayDisplayFlags.ShowUnderlay
                });
                var view = Box2D.Empty;
                view.Include(new XY(0, 0));
                view.Include(new XY(120, 120));
                var s = DrawModel(doc, dir, view, out var undrawn);
                if (file.EndsWith("missing.pdf", StringComparison.Ordinal))
                    check(undrawn.ToString().Contains("underlay_file_not_found"), "Corpus underlay: a missing file is not reported");
                else
                    check(HasSeg(s, 7.06, 7.06, 77.61, 7.06) && HasSeg(s, 77.61, 7.06, 77.61, 42.33) && undrawn.Count == 0, "Corpus underlay: turned page: " + Show(s));
            }

            res = Cmp(plain, Pdf("notext", box100 + "30 150 40 7 re f"));
            check(res["summary"]["min_text_recall"].Type == JTokenType.Null && !res["summary"].Value<bool>("text_comparable") &&
                  res["warnings"].Any() && !Fails(res).Contains("text"), "Corpus compare: reference without text: " + Fails(res));

            res = Cmp(plain, Pdf("wide", box100 + Word("ALPHA", 30, 150), box: "0 0 330 200"));
            check(!res.Value<bool>("passed") && Fails(res).Contains("page_size") && Math.Abs(res["summary"].Value<double>("max_page_size_delta_mm") - 10.58) < 0.01,
                "Corpus compare: page size mismatch is not named: " + Fails(res));

            // In file order the first reference word would take the only close word (20 and 209 pt instead of 1 and 190).
            res = Cmp(Pdf("a2", Word("N", 40, 50) + Word("N", 250, 50)), Pdf("r2", Word("N", 60, 50) + Word("N", 41, 50)));
            check(Math.Abs(res["pages"][0].Value<double>("mean_bbox_drift_mm") - (1 + 190) / 2.0 * 25.4 / 72) < 0.01, "Corpus compare: pairing " + res["pages"][0]["mean_bbox_drift_mm"]);
        }

        internal static void CheckAttributesAndLayouts(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_attr")).FullName;
            var doc = new CadDocument(ACadVersion.AC1032);
            var blk = new BlockRecord("ATT");
            blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(80, 0, 0)));
            doc.BlockRecords.Add(blk);
            var ins = new Insert(blk) { InsertPoint = new XYZ(10, 10, 0) };
            ins.Attributes.Add(new AttributeEntity { Tag = "A", Value = "SHOWN", Height = 5, InsertPoint = new XYZ(10, 20, 0) });
            ins.Attributes.Add(new AttributeEntity { Tag = "B", Value = "SECRET", Height = 5, InsertPoint = new XYZ(10, 30, 0), Flags = AttributeFlags.Hidden });
            doc.ModelSpace.Entities.Add(ins);
            doc.ModelSpace.Entities.Add(new AttributeDefinition { Tag = "LOOSETAG", Value = "DEFAULTVALUE", Prompt = "p", Height = 5, InsertPoint = new XYZ(10, 45, 0) });
            var tagBlk = new BlockRecord("TAGBLK");
            var shownDef = new AttributeDefinition { Tag = "M1", Prompt = "p", Value = "-", Height = 5, InsertPoint = new XYZ(0, 0, 0) };
            var hiddenDef = new AttributeDefinition { Tag = "M2", Prompt = "p", Value = "-", Height = 5, InsertPoint = new XYZ(0, -8, 0), Flags = AttributeFlags.Hidden };
            tagBlk.Entities.Add(shownDef);
            tagBlk.Entities.Add(hiddenDef);
            doc.BlockRecords.Add(tagBlk);
            var tagged = new MultiLeader { ContentType = LeaderContentType.Block };
            tagged.ContextData.HasContentsBlock = true;
            tagged.ContextData.BlockContent = tagBlk;
            tagged.ContextData.BlockContentLocation = new XYZ(50, 40, 0);
            tagged.ContextData.BlockContentScale = new XYZ(1, 1, 1);
            tagged.BlockAttributes.Add(new MultiLeader.BlockAttribute { AttributeDefinition = shownDef, Text = "MARKSEEN" });
            tagged.BlockAttributes.Add(new MultiLeader.BlockAttribute { AttributeDefinition = hiddenDef, Text = "MARKHID" });
            doc.ModelSpace.Entities.Add(tagged);
            var res = Export(doc, dir, "attr", "Model", out string pdf);
            string text;
            using (var rd = PdfDocument.Open(pdf)) text = rd.GetPage(1).Text;
            check(text.Contains("SHOWN") && !text.Contains("SECRET"), "Corpus attributes: hidden attribute printed: " + text);
            check(text.Contains("MARKSEEN") && !text.Contains("MARKHID"), "Corpus attributes: hidden attribute of a multileader block printed: " + text);
            check(text.Contains("LOOSETAG") && !text.Contains("DEFAULTVALUE"), "Corpus attributes: a loose definition prints its tag: " + text);

            // Large drawings go through a spatial index: nothing without a computable size may get lost in it.
            var big = new CadDocument(ACadVersion.AC1032);
            for (int i = 0; i < 150; i++) big.ModelSpace.Entities.Add(new Line(new XYZ(i, 0, 0), new XYZ(i, 5, 0)));
            big.ModelSpace.Entities.Add(new AttributeDefinition { Tag = "BIGTAG", Value = "V", Prompt = "p", Height = 5, InsertPoint = new XYZ(10, 45, 0) });
            Export(big, dir, "big", "Model", out string bigPdf);
            using (var rd = PdfDocument.Open(bigPdf)) text = rd.GetPage(1).Text;
            check(text.Contains("BIGTAG"), "Corpus attributes: a loose definition is lost in a large drawing: " + text);
            big.ModelSpace.Entities.Add(new Solid3D());
            var view = Box2D.Empty;
            view.Include(new XY(0, 0));
            view.Include(new XY(160, 60));
            DrawModel(big, dir, view, out var lost);
            check(lost.ToString().Contains("Solid3D"), "Corpus index: an object without geometry is not reported in a large drawing: " + lost);

            // An unused sheet does not make the preview incomplete.
            var png = DwgRenderer.Render(new JObject { ["file_path"] = Path.Combine(dir, "attr.dwg"), ["output_dir"] = dir });
            check(png.Value<bool>("complete") && png.Value<int>("skipped_count") == 0, "Corpus layouts: empty layouts are counted as lost: " + png["skipped_count"]);
        }

        /// <summary>Curves are smooth on paper at any radius, and small ones do not waste points.</summary>
        internal static void CheckCurveAccuracy(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_curves")).FullName;
            var view = Box2D.Empty;
            view.Include(new XY(0, 0));
            view.Include(new XY(300, 300));

            // A circle of 100 mm: chords within 0.01 mm need at least pi / acos(1 - 0.01 / 100) = 222.1 steps.
            void Round(string name, double r, Action<CadDocument> add)
            {
                var doc = new CadDocument(ACadVersion.AC1032);
                add(doc);
                var s = DrawModel(doc, dir, view, out _);
                double worst = 0, inner = r - 0.5, outer = r + 0.5;
                foreach (var q in s)
                {
                    double d0 = Math.Sqrt((q.X0 - 150) * (q.X0 - 150) + (q.Y0 - 150) * (q.Y0 - 150)), d1 = Math.Sqrt((q.X1 - 150) * (q.X1 - 150) + (q.Y1 - 150) * (q.Y1 - 150));
                    if (d0 < inner || d0 > outer || d1 < inner || d1 > outer) continue;
                    double mx = (q.X0 + q.X1) / 2 - 150, my = (q.Y0 + q.Y1) / 2 - 150;
                    worst = Math.Max(worst, Math.Abs(Math.Sqrt(mx * mx + my * my) - r));
                }
                int most = (int)(3 * Math.PI / Math.Acos(1 - 0.01 / r)) + 8;
                check(s.Count > 0 && worst < 0.0115 && s.Count <= most,
                    FormattableString.Invariant($"Corpus curves: {name} R={r} is off by {worst:F4} mm with {s.Count} chords (up to {most})"));
            }
            XYZ c = new XYZ(150, 150, 0);
            foreach (double r in new[] { 100.0, 2.0 })
            {
                Round("circle", r, d => d.ModelSpace.Entities.Add(new Circle { Center = c, Radius = r }));
                Round("arc", r, d => d.ModelSpace.Entities.Add(new Arc { Center = c, Radius = r, StartAngle = 1, EndAngle = 5 }));
                Round("ellipse", r, d => d.ModelSpace.Entities.Add(new Ellipse { Center = c, MajorAxisEndPoint = new XYZ(r, 0, 0), RadiusRatio = 1, StartParameter = 0, EndParameter = 2 * Math.PI }));
                Round("polyline arc", r, d => d.ModelSpace.Entities.Add(TwoHalfCircles(r, 0)));
                Round("solid hatch", r, d => d.ModelSpace.Entities.Add(ArcHatch(150, 150, r, false)));
                Round("block scaled 50 times", r, d =>
                {
                    var blk = new BlockRecord("UNIT");
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = r / 50 });
                    d.BlockRecords.Add(blk);
                    d.ModelSpace.Entities.Add(new Insert(blk) { InsertPoint = c, XScale = 50, YScale = 50, ZScale = 50 });
                });
                // Cubic Bezier quarters of a circle differ from it by 0.00027 R; a tenth of the tolerance is left for R = 2 only.
                if (r < 10)
                    Round("spline", r, d =>
                    {
                        const double k = 0.5522847498;
                        var s = new Spline { Degree = 3 };
                        foreach (var (x, y) in new[] { (1.0, 0.0), (1, k), (k, 1), (0, 1), (-k, 1), (-1, k), (-1, 0), (-1, -k), (-k, -1), (0, -1), (k, -1), (1, -k), (1, 0) })
                            s.ControlPoints.Add(new XYZ(150 + r * x, 150 + r * y, 0));
                        foreach (double u in new[] { 0.0, 0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 4 }) s.Knots.Add(u);
                        d.ModelSpace.Entities.Add(s);
                    });
            }

            // A wide polyline: both edges of the ring 100 +- 10 mm.
            var ringDoc = new CadDocument(ACadVersion.AC1032);
            ringDoc.ModelSpace.Entities.Add(TwoHalfCircles(100, 20));
            double off = DrawModel(ringDoc, dir, view, out _).Select(q => Math.Sqrt(Math.Pow((q.X0 + q.X1) / 2 - 150, 2) + Math.Pow((q.Y0 + q.Y1) / 2 - 150, 2)))
                .Where(d => d > 85).Min(d => -Math.Abs(d - 100)) + 10;
            check(Math.Abs(off) < 0.0115, FormattableString.Invariant($"Corpus curves: outer edge of a wide polyline is off by {off:F4} mm"));
        }

        private static LwPolyline TwoHalfCircles(double r, double width)
        {
            var pl = new LwPolyline { IsClosed = true, ConstantWidth = width };
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(150 - r, 150)) { Bulge = 1 });
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(150 + r, 150)) { Bulge = 1 });
            return pl;
        }

        /// <summary>Two arcs, the second drawn against the outline, and an optional square island of 10 x 10.</summary>
        private static Hatch ArcHatch(double x, double y, double r, bool island)
        {
            var h = new Hatch { IsSolid = true, Pattern = HatchPattern.Solid };
            var path = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External };
            path.Edges.Add(new Hatch.BoundaryPath.Arc { Center = new XY(x, y), Radius = r, StartAngle = 0, EndAngle = Math.PI, CounterClockWise = true });
            // Clockwise angles are stored measured clockwise: from 0 to pi along the lower half.
            path.Edges.Add(new Hatch.BoundaryPath.Arc { Center = new XY(x, y), Radius = r, StartAngle = 0, EndAngle = Math.PI, CounterClockWise = false });
            h.Paths.Add(path);
            if (island)
            {
                var hole = new Hatch.BoundaryPath();
                hole.Edges.Add(new Hatch.BoundaryPath.Polyline
                {
                    IsClosed = true,
                    Vertices = { new XYZ(x - 5, y - 5, 0), new XYZ(x + 5, y - 5, 0), new XYZ(x + 5, y + 5, 0), new XYZ(x - 5, y + 5, 0) }
                });
                h.Paths.Add(hole);
            }
            return h;
        }

        /// <summary>Lengths and areas of arcs by formula, not by their chords.</summary>
        internal static void CheckCurveMeasures(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "corpus_measures")).FullName;
            var doc = new CadDocument(ACadVersion.AC1032);
            Layer L(string name) { var l = new Layer(name); doc.Layers.Add(l); return l; }
            void Add(Entity e, string layer) { e.Layer = L(layer); doc.ModelSpace.Entities.Add(e); }
            // Far from the origin, as in survey coordinates.
            const double X = 500000, Y = 200000;
            Add(ArcHatch(X, Y, 100, false), "H_CIRCLE");
            Add(ArcHatch(X, Y, 100, true), "H_ISLAND");
            var rounded = new Hatch { IsSolid = true, Pattern = HatchPattern.Solid };
            var rp = new Hatch.BoundaryPath { Flags = BoundaryPathFlags.External };
            // A stadium: 200 x 100 with half circles at both ends.
            rp.Edges.Add(new Hatch.BoundaryPath.Polyline { IsClosed = true, Vertices = { new XYZ(0, 0, 0), new XYZ(200, 0, 1), new XYZ(200, 100, 0), new XYZ(0, 100, 1) } });
            rounded.Paths.Add(rp);
            Add(rounded, "H_STADIUM");
            var old = new Polyline2D { IsClosed = true };
            foreach (var (x, y, bulge) in new[] { (0.0, 0.0, 0.0), (200, 0, 1), (200, 100, 0), (0, 100, 1) })
                old.Vertices.Add(new Vertex2D { Location = new XYZ(x, y, 0), Bulge = bulge });
            Add(old, "P_STADIUM");
            Add(new Arc { Center = new XYZ(0, 0, 0), Radius = 100, StartAngle = 0, EndAngle = Math.PI / 2 }, "A_QUARTER");
            Add(new Circle { Center = new XYZ(0, 0, 0), Radius = 100 }, "C_FULL");
            Add(new Ellipse { Center = new XYZ(0, 0, 0), MajorAxisEndPoint = new XYZ(100, 0, 0), RadiusRatio = 0.5, StartParameter = 0, EndParameter = 2 * Math.PI }, "E_FULL");

            string dwg = Path.Combine(dir, "measures.dwg");
            DwgHelpers.SaveDocumentVerified(doc, dwg, overwriteExisting: true, validateGeometry: false);
            void Same(string what, double got, double want, double rel = 1e-6) => check(Math.Abs(got - want) <= rel * want,
                FormattableString.Invariant($"Corpus measures: {what} is {got:R}, expected {want:R}"));

            var rows = (JArray)DwgDataExtractor.Extract(new JObject { ["file_path"] = dwg, ["fields"] = new JArray("layer", "length", "area", "is_closed") })["rows"];
            JToken Row(string layer) => rows.First(r => (string)r["layer"] == layer);
            const double Circle = Math.PI * 1e4, Stadium = 200 * 100 + Math.PI * 2500, StadiumLength = 400 + Math.PI * 100;
            Same("area of a circular hatch", (double)Row("H_CIRCLE")["area"], Circle);
            Same("area of a circular hatch with an island", (double)Row("H_ISLAND")["area"], Circle - 100);
            Same("area of a hatch with bulges", (double)Row("H_STADIUM")["area"], Stadium);
            Same("area of an old polyline", (double)Row("P_STADIUM")["area"], Stadium);
            Same("length of an old polyline", (double)Row("P_STADIUM")["length"], StadiumLength);
            Same("length of an arc", (double)Row("A_QUARTER")["length"], 50 * Math.PI);
            // A quarter of the circle without the triangle between the radii and the chord.
            Same("area of an arc closed by its chord", (double)Row("A_QUARTER")["area"], 2500 * Math.PI - 5000);
            check(!(bool)Row("A_QUARTER")["is_closed"], "Corpus measures: an arc is reported as closed");
            // Perimeter of an ellipse with half axes 100 and 50: 4 a E(m = 0.75) = 400 * 1.21105602756846.
            Same("length of an ellipse", (double)Row("E_FULL")["length"], 484.422411027384, 1e-5);

            var boq = BoqTakeoffEngine.ExtractBoqTakeoff(new JObject { ["file_path"] = dwg, ["unit_to_meters"] = 1.0 }).ToString();
            var linear = JObject.Parse(boq).Descendants().OfType<JObject>().Where(o => o["layer"] != null && o["raw_length_m"] != null).ToList();
            double Taken(string layer) => (double?)linear.FirstOrDefault(o => (string)o["layer"] == layer)?["raw_length_m"] ?? -1;
            Same("takeoff length of a circle", Taken("C_FULL"), Math.Round(200 * Math.PI, 2));
            Same("takeoff length of an old polyline", Taken("P_STADIUM"), Math.Round(StadiumLength, 2));

            var layers = (JArray)DwgInspector.Inspect(new JObject { ["file_path"] = dwg })["layers"];
            JToken Lay(string name) => layers.First(l => (string)l["name"] == name);
            Same("inspected length of an old polyline", (double)Lay("P_STADIUM")["total_length"], Math.Round(StadiumLength, 3));
            Same("inspected area of an old polyline", (double)Lay("P_STADIUM")["total_area"], Math.Round(Stadium, 3));
        }
    }
}
