using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using UglyToad.PdfPig;
using UglyToad.PdfPig.Content;
using UglyToad.PdfPig.Core;
using UglyToad.PdfPig.Graphics;
using UglyToad.PdfPig.Graphics.Colors;

namespace AiDwgCore.Converters
{
    /// <summary>
    /// Converts Vector PDF drawings into editable native DWG/DXF files (op: "import_vector_pdf").
    /// Uses pure managed UglyToad.PdfPig (Apache-2.0) to extract vector paths (lines, rectangles,
    /// Bezier curves -> smooth polylines/circles, solid fills) and Cyrillic text words with exact
    /// coordinates, heights, and rotations, calibrated to millimetres (or scaled to 1:1 Model Space).
    /// </summary>
    internal static class PdfToDwgConverter
    {
        private const double PtToMm = 25.4 / 72.0;

        public static JObject ImportVectorPdf(JObject req)
        {
            string pdfPath = (req.Value<string>("file_path") ?? req.Value<string>("pdf_path") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            string geometryDxf = (req.Value<string>("geometry_dxf") ?? "").Trim();
            if (geometryDxf.Length > 0) return SaveExtractedGeometry(req, geometryDxf, outputPath);
            int pageNumber = Math.Max(1, req.Value<int?>("page") ?? 1);
            double scaleDenom = Math.Max(0.01, req.Value<double?>("scale_denominator") ?? req.Value<double?>("scale") ?? 1.0);
            bool importFills = req.Value<bool?>("import_fills") ?? true;
            bool importText = req.Value<bool?>("import_text") ?? true;
            bool mergeWordsToLines = req.Value<bool?>("merge_words") ?? true;
            double bezierSegments = Math.Max(4, Math.Min(32, req.Value<int?>("bezier_segments") ?? 10));

            if (string.IsNullOrEmpty(pdfPath) || !File.Exists(pdfPath))
                throw new FileNotFoundException("PDF-файл не найден.", pdfPath);

            if (string.IsNullOrEmpty(outputPath))
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(pdfPath)) ?? Path.GetTempPath();
                outputPath = Path.Combine(dir, Path.GetFileNameWithoutExtension(pdfPath) + "_from_pdf.dwg");
            }

            var doc = new CadDocument
            {
                Header = { Version = ACadVersion.AC1032 }
            };
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            GostStandards.EnsureStandardSpdsLayers(doc);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            var lyrThick = GostStandards.EnsureLayer(doc, "PDF_Контуры_Толстые");
            var lyrThin = GostStandards.EnsureLayer(doc, "PDF_Линии_Тонкие");
            var lyrRed = GostStandards.EnsureLayer(doc, "PDF_Цвет_Красный");
            var lyrBlue = GostStandards.EnsureLayer(doc, "PDF_Цвет_Синий");
            var lyrGreen = GostStandards.EnsureLayer(doc, "PDF_Цвет_Зелёный");
            var lyrOther = GostStandards.EnsureLayer(doc, "PDF_Цвет_Прочие");
            var lyrFill = GostStandards.EnsureLayer(doc, "PDF_Заливки");
            var lyrText = GostStandards.EnsureLayer(doc, "PDF_Текст");

            lyrThick.LineWeight = LineWeightType.W50;
            lyrThin.LineWeight = LineWeightType.W18;
            lyrRed.Color = new Color(1);
            lyrBlue.Color = new Color(5);
            lyrGreen.Color = new Color(3);
            lyrOther.Color = new Color(6);
            lyrFill.Color = new Color(9);
            lyrText.Color = new Color(7);

            int totalPages = 0;
            const int pageRotationDeg = 0; // coordinates are already those of the displayed sheet
            int storedRotationDeg = 0;
            double pageWidthMm = 0, pageHeightMm = 0;
            int linesCreated = 0, polylinesCreated = 0, circlesCreated = 0, hatchesCreated = 0, textsCreated = 0;
            int skippedRasterOrClip = 0;
            int rasterImagesOnPage = 0;

            double ptScale = PtToMm * scaleDenom;

            using (var pdf = PdfDocument.Open(pdfPath))
            {
                totalPages = pdf.NumberOfPages;
                if (pageNumber > totalPages)
                    throw new ArgumentOutOfRangeException(nameof(pageNumber), $"В PDF всего {totalPages} стр., запрошена стр. {pageNumber}.");

                Page page = pdf.GetPage(pageNumber);
                PdfRectangle crop = page.CropBox.Bounds;
                if (crop.Width <= 0 || crop.Height <= 0)
                    crop = page.MediaBox.Bounds;
                // PdfPig returns boxes, paths and letters already turned by /Rotate, but not scaled by /UserUnit.
                storedRotationDeg = ((page.Rotation.Value % 360) + 360) % 360;
                if (page.Dictionary.TryGet(UglyToad.PdfPig.Tokens.NameToken.Create("UserUnit"), out var userUnitToken) &&
                    userUnitToken is UglyToad.PdfPig.Tokens.NumericToken userUnit && userUnit.Double > 0)
                    ptScale *= userUnit.Double;
                double visualWidthPt = crop.Width;
                double visualHeightPt = crop.Height;
                pageWidthMm = visualWidthPt * PtToMm;
                pageHeightMm = visualHeightPt * PtToMm;
                rasterImagesOnPage = page.NumberOfImages;
                double pageAreaScaled = (visualWidthPt * ptScale) * (visualHeightPt * ptScale);

                // 1. Vector paths extraction
                var paths = page.ExperimentalAccess.Paths;
                if (paths != null)
                {
                    foreach (var p in paths)
                    {
                        if (p == null) continue;
                        if (p.IsClipping)
                        {
                            skippedRasterOrClip++;
                            continue;
                        }
                        if (!p.IsStroked && !p.IsFilled) continue;

                        double lwMm = p.LineWidth * PtToMm;
                        var strokeColor = p.StrokeColor ?? p.FillColor;
                        Layer targetLayer = ChooseLayerByStyle(strokeColor, lwMm, lyrThick, lyrThin, lyrRed, lyrBlue, lyrGreen, lyrOther);

                        foreach (var sub in p)
                        {
                            if (sub?.Commands == null || sub.Commands.Count == 0) continue;

                            bool isClosed = false;
                            var pts = FlattenSubpath(sub, crop, pageRotationDeg, ptScale, (int)bezierSegments, out isClosed, out bool isExactCircle, out XY circleCenter, out double circleRadius);
                            if (pts.Count < 2) continue;

                            if (p.IsStroked)
                            {
                                if (isExactCircle && circleRadius > 0.05)
                                {
                                    var c = new Circle
                                    {
                                        Center = new XYZ(circleCenter.X, circleCenter.Y, 0),
                                        Radius = circleRadius,
                                        Layer = targetLayer
                                    };
                                    ApplyExplicitColorIfNeeded(c, strokeColor);
                                    doc.Entities.Add(c);
                                    circlesCreated++;
                                }
                                else if (!isClosed && pts.Count == 2)
                                {
                                    if (GeometryMath2D.Distance(pts[0], pts[1]) > 1e-4)
                                    {
                                        var ln = new Line(
                                            new XYZ(pts[0].X, pts[0].Y, 0),
                                            new XYZ(pts[1].X, pts[1].Y, 0))
                                        {
                                            Layer = targetLayer
                                        };
                                        ApplyExplicitColorIfNeeded(ln, strokeColor);
                                        doc.Entities.Add(ln);
                                        linesCreated++;
                                    }
                                }
                                else
                                {
                                    var pl = new LwPolyline
                                    {
                                        IsClosed = isClosed,
                                        Layer = targetLayer
                                    };
                                    foreach (var pt in pts)
                                        pl.Vertices.Add(new LwPolyline.Vertex(pt));
                                    ApplyExplicitColorIfNeeded(pl, strokeColor);
                                    doc.Entities.Add(pl);
                                    polylinesCreated++;
                                }
                            }

                            if (importFills && p.IsFilled && pts.Count >= 3)
                            {
                                // Skip white/near-white background fills or huge full-page background rects
                                if (!IsWhiteOrBackground(p.FillColor))
                                {
                                    double polyArea = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(pts));
                                    if (polyArea > 0.08 * scaleDenom * scaleDenom && polyArea < pageAreaScaled * 0.45)
                                    {
                                        var h = PrimitiveBuilder.BuildHatchFromRings(pts, null, "SOLID", 1.0);
                                        if (h != null)
                                        {
                                            h.Layer = lyrFill;
                                            ApplyExplicitColorIfNeeded(h, p.FillColor);
                                            doc.Entities.Add(h);
                                            hatchesCreated++;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // 2. Vector text extraction (preserving Cyrillic, height, CropBox offset, and /Rotate)
                if (importText)
                {
                    var words = page.GetWords()?.Where(w => !string.IsNullOrWhiteSpace(w.Text)).ToList() ?? new List<Word>();
                    var textRuns = mergeWordsToLines
                        ? MergeWordsIntoLines(words, crop, pageRotationDeg, ptScale)
                        : words.Select(w => WordToRun(w, crop, pageRotationDeg, ptScale)).Where(r => r != null).ToList();

                    foreach (var run in textRuns)
                    {
                        var te = new TextEntity
                        {
                            Value = run.Text,
                            InsertPoint = new XYZ(run.X, run.Y, 0),
                            AlignmentPoint = new XYZ(run.X, run.Y, 0),
                            Height = Math.Max(0.5 * scaleDenom, run.Height),
                            Rotation = run.RotationRad,
                            WidthFactor = 0.85,
                            Style = textStyle,
                            Layer = lyrText
                        };
                        doc.Entities.Add(te);
                        textsCreated++;
                    }
                }
            }

            DwgHelpers.SaveDocument(doc, outputPath);

            int totalEntities = linesCreated + polylinesCreated + circlesCreated + hatchesCreated + textsCreated;
            bool likelyScannedRaster = (totalEntities < 15 && rasterImagesOnPage > 0);

            return new JObject
            {
                ["saved"] = true,
                ["engine"] = "AiDwgCore Vector PDF -> DWG (PdfPig + ACadSharp)",
                ["source_pdf"] = pdfPath,
                ["output_path"] = outputPath,
                ["page_imported"] = pageNumber,
                ["total_pdf_pages"] = totalPages,
                ["page_rotation_deg"] = storedRotationDeg,
                ["page_width_mm"] = Math.Round(pageWidthMm, 2),
                ["page_height_mm"] = Math.Round(pageHeightMm, 2),
                ["scale_denominator"] = scaleDenom,
                ["entities_created"] = totalEntities,
                ["lines_created"] = linesCreated,
                ["polylines_created"] = polylinesCreated,
                ["circles_created"] = circlesCreated,
                ["hatches_created"] = hatchesCreated,
                ["texts_created"] = textsCreated,
                ["raster_images_on_page"] = rasterImagesOnPage,
                ["likely_scanned_raster"] = likelyScannedRaster,
                ["warning"] = likelyScannedRaster
                    ? "Страница PDF почти не содержит векторных примитивов и содержит растровое изображение (вероятно, это скан). Для сканов рекомендуется OCR/визуальный анализ."
                    : ""
            };
        }

        /// <summary>
        /// Saves geometry already read from the PDF (an exchange DXF in model millimetres) as DWG:
        /// closed fills become solid hatches.
        /// </summary>
        private static JObject SaveExtractedGeometry(JObject req, string dxfPath, string outputPath)
        {
            if (string.IsNullOrEmpty(outputPath)) throw new ArgumentException("Не указан output_path.");
            var warnings = new List<string>();
            var exchange = DwgHelpers.LoadDocument(dxfPath, warnings);
            // A new document has every table a DWG needs; layers and line types come along with the entities.
            var doc = new CadDocument { Header = { Version = ACadVersion.AC1032 } };
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;
            doc.Header.LineTypeScale = exchange.Header.LineTypeScale;
            double pageArea = req.Value<double?>("page_area") ?? 0.0;
            var style = new TextStyle("PDF_Arial") { Filename = "arial.ttf" };
            doc.TextStyles.Add(style);

            int lines = 0, polylines = 0, circles = 0, arcs = 0, hatches = 0, texts = 0;
            foreach (var ent in exchange.Entities.ToList())
            {
                exchange.Entities.Remove(ent);
                if (ent is TextEntity text) text.Style = style;
                if (ent.Layer?.Name == "PDF_Заливки" && ent is LwPolyline ring && ring.IsClosed && ring.Vertices.Count >= 3)
                {
                    var pts = ring.Vertices.Select(v => v.Location).ToList();
                    double area = Math.Abs(GeometryMath2D.ComputePolygonSignedArea(pts));
                    var hatch = area > 1e-6 && (pageArea <= 0.0 || area < pageArea * 0.45)
                        ? PrimitiveBuilder.BuildHatchFromRings(pts, null, "SOLID", 1.0) : null;
                    if (hatch != null)
                    {
                        hatch.Layer = ring.Layer;
                        hatch.Color = ring.Color;
                        doc.Entities.Add(hatch);
                        hatches++;
                        continue;
                    }
                }
                doc.Entities.Add(ent);
                switch (ent)
                {
                    case Arc _: arcs++; break;
                    case Circle _: circles++; break;
                    case Line _: lines++; break;
                    case LwPolyline _: polylines++; break;
                    case TextEntity _: texts++; break;
                }
            }
            DwgHelpers.SaveDocument(doc, outputPath);
            return new JObject
            {
                ["saved"] = true,
                ["engine"] = "AiCore PDF geometry -> AiDwgCore DWG",
                ["output_path"] = outputPath,
                ["entities_created"] = lines + polylines + circles + arcs + hatches + texts,
                ["lines_created"] = lines,
                ["polylines_created"] = polylines,
                ["circles_created"] = circles,
                ["arcs_created"] = arcs,
                ["hatches_created"] = hatches,
                ["texts_created"] = texts
            };
        }

        private sealed class ExtractedTextRun
        {
            public string Text;
            public double X;
            public double Y;
            public double EndX;
            public double EndY;
            public double Height;
            public double RotationRad;
        }

        private static XY TransformPdfPoint(double px, double py, PdfRectangle crop, int rotDeg, double scale)
        {
            double lx = px - crop.Left;
            double ly = py - crop.Bottom;
            double cw = crop.Width;
            double ch = crop.Height;
            double vx, vy;
            switch (rotDeg)
            {
                case 90:
                    // PDF /Rotate 90 is 90 deg clockwise: (x, y) -> (y, cw - x)
                    vx = ly;
                    vy = cw - lx;
                    break;
                case 180:
                    vx = cw - lx;
                    vy = ch - ly;
                    break;
                case 270:
                    // 270 deg clockwise (= 90 deg CCW): (x, y) -> (ch - y, x)
                    vx = ch - ly;
                    vy = lx;
                    break;
                default:
                    vx = lx;
                    vy = ly;
                    break;
            }
            return new XY(vx * scale, vy * scale);
        }

        private static ExtractedTextRun WordToRun(Word w, PdfRectangle crop, int rotDeg, double ptScale)
        {
            if (w == null || string.IsNullOrWhiteSpace(w.Text)) return null;
            var letters = w.Letters;
            var pStart = TransformPdfPoint(w.BoundingBox.Left, w.BoundingBox.Bottom, crop, rotDeg, ptScale);
            var pEnd = TransformPdfPoint(w.BoundingBox.Right, w.BoundingBox.Bottom, crop, rotDeg, ptScale);
            double x = pStart.X;
            double y = pStart.Y;
            double endX = pEnd.X;
            double endY = pEnd.Y;
            double h = Math.Max(w.BoundingBox.Height * ptScale * 0.82, 1.0);
            double rot = Math.Atan2(endY - y, endX - x);

            if (letters != null && letters.Count > 0)
            {
                var first = letters[0];
                var last = letters[letters.Count - 1];
                var sPt = TransformPdfPoint(first.StartBaseLine.X, first.StartBaseLine.Y, crop, rotDeg, ptScale);
                var ePt = TransformPdfPoint(last.EndBaseLine.X, last.EndBaseLine.Y, crop, rotDeg, ptScale);
                x = sPt.X;
                y = sPt.Y;
                endX = ePt.X;
                endY = ePt.Y;

                double dx = endX - x;
                double dy = endY - y;
                if (dx * dx + dy * dy > 1e-4)
                    rot = Math.Atan2(dy, dx);
                else
                {
                    double baseRot = w.TextOrientation == TextOrientation.Rotate90 ? Math.PI * 0.5
                                   : (w.TextOrientation == TextOrientation.Rotate270 ? -Math.PI * 0.5 : 0.0);
                    rot = baseRot - rotDeg * Math.PI / 180.0;
                }

                // Normalize angle to (-PI, PI] and snap tiny noise to orthogonal axes
                while (rot <= -Math.PI) rot += 2.0 * Math.PI;
                while (rot > Math.PI) rot -= 2.0 * Math.PI;
                if (Math.Abs(rot) < 0.02) rot = 0;
                else if (Math.Abs(rot - Math.PI * 0.5) < 0.02) rot = Math.PI * 0.5;
                else if (Math.Abs(rot + Math.PI * 0.5) < 0.02) rot = -Math.PI * 0.5;
                else if (Math.Abs(Math.Abs(rot) - Math.PI) < 0.02) rot = Math.PI;

                double ps = first.PointSize > 0.5 ? first.PointSize : first.FontSize;
                if (ps > 0.5)
                    h = ps * ptScale * 0.72;
            }

            return new ExtractedTextRun
            {
                Text = w.Text.Trim(),
                X = x,
                Y = y,
                EndX = endX,
                EndY = endY,
                Height = h,
                RotationRad = rot
            };
        }

        private static List<ExtractedTextRun> MergeWordsIntoLines(List<Word> words, PdfRectangle crop, int rotDeg, double ptScale)
        {
            var raw = words.Select(w => WordToRun(w, crop, rotDeg, ptScale)).Where(r => r != null).ToList();
            if (raw.Count < 2) return raw;

            // Group horizontal/vertical runs along same baseline
            var merged = new List<ExtractedTextRun>();
            var used = new bool[raw.Count];

            // Order by angle bucket, then baseline perpendicular coord, then along-line coord
            var ordered = raw
                .Select((r, idx) => new { Run = r, Idx = idx })
                .OrderBy(o => Math.Round(o.Run.RotationRad, 2))
                .ThenBy(o =>
                {
                    double nx = -Math.Sin(o.Run.RotationRad), ny = Math.Cos(o.Run.RotationRad);
                    return Math.Round((o.Run.X * nx + o.Run.Y * ny) / Math.Max(0.5, o.Run.Height * 0.45));
                })
                .ThenBy(o =>
                {
                    double ux = Math.Cos(o.Run.RotationRad), uy = Math.Sin(o.Run.RotationRad);
                    return o.Run.X * ux + o.Run.Y * uy;
                })
                .ToList();

            ExtractedTextRun current = null;
            foreach (var item in ordered)
            {
                var r = item.Run;
                if (current == null)
                {
                    current = r;
                    continue;
                }

                bool sameAngle = Math.Abs(current.RotationRad - r.RotationRad) < 0.03;
                bool sameHeight = Math.Abs(current.Height - r.Height) <= Math.Max(current.Height, r.Height) * 0.30;
                double ux = Math.Cos(current.RotationRad), uy = Math.Sin(current.RotationRad);
                double nx = -uy, ny = ux;

                double perpDiff = Math.Abs((r.X - current.X) * nx + (r.Y - current.Y) * ny);
                double alongGap = (r.X - current.EndX) * ux + (r.Y - current.EndY) * uy;

                if (sameAngle && sameHeight &&
                    perpDiff <= current.Height * 0.42 &&
                    alongGap >= -current.Height * 0.4 &&
                    alongGap <= current.Height * 1.45)
                {
                    current.Text = current.Text + " " + r.Text;
                    current.EndX = r.EndX;
                    current.EndY = r.EndY;
                }
                else
                {
                    merged.Add(current);
                    current = r;
                }
            }
            if (current != null) merged.Add(current);
            return merged;
        }

        private static List<XY> FlattenSubpath(
            PdfSubpath sub,
            PdfRectangle crop,
            int rotDeg,
            double scale,
            int bezierSteps,
            out bool isClosed,
            out bool isExactCircle,
            out XY circleCenter,
            out double circleRadius)
        {
            isClosed = false;
            isExactCircle = false;
            circleCenter = XY.Zero;
            circleRadius = 0;

            var pts = new List<XY>();
            int bezierCount = 0;

            void AddPt(XY p)
            {
                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], p) > 1e-4)
                    pts.Add(p);
            }

            foreach (var cmd in sub.Commands)
            {
                if (cmd is PdfSubpath.Move mv)
                {
                    AddPt(TransformPdfPoint(mv.Location.X, mv.Location.Y, crop, rotDeg, scale));
                }
                else if (cmd is PdfSubpath.Line ln)
                {
                    if (pts.Count == 0)
                        AddPt(TransformPdfPoint(ln.From.X, ln.From.Y, crop, rotDeg, scale));
                    AddPt(TransformPdfPoint(ln.To.X, ln.To.Y, crop, rotDeg, scale));
                }
                else if (cmd is PdfSubpath.CubicBezierCurve cb)
                {
                    bezierCount++;
                    var p0 = TransformPdfPoint(cb.StartPoint.X, cb.StartPoint.Y, crop, rotDeg, scale);
                    var p1 = TransformPdfPoint(cb.FirstControlPoint.X, cb.FirstControlPoint.Y, crop, rotDeg, scale);
                    var p2 = TransformPdfPoint(cb.SecondControlPoint.X, cb.SecondControlPoint.Y, crop, rotDeg, scale);
                    var p3 = TransformPdfPoint(cb.EndPoint.X, cb.EndPoint.Y, crop, rotDeg, scale);

                    if (pts.Count == 0) AddPt(p0);
                    for (int s = 1; s <= bezierSteps; s++)
                    {
                        double t = (double)s / bezierSteps;
                        double mt = 1.0 - t;
                        double x = mt * mt * mt * p0.X + 3 * mt * mt * t * p1.X + 3 * mt * t * t * p2.X + t * t * t * p3.X;
                        double y = mt * mt * mt * p0.Y + 3 * mt * mt * t * p1.Y + 3 * mt * t * t * p2.Y + t * t * t * p3.Y;
                        AddPt(new XY(x, y));
                    }
                }
                else if (cmd is PdfSubpath.Close)
                {
                    isClosed = true;
                }
            }

            if (pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) <= Math.Max(0.05, 0.02 * scale))
            {
                isClosed = true;
                pts.RemoveAt(pts.Count - 1);
            }

            // Detect 4-quadrant Bezier circles (standard PDF circle encoding!) -> native CAD Circle
            if (isClosed && bezierCount == 4 && pts.Count >= 16)
            {
                var box = Box2D.Empty;
                foreach (var p in pts) box.Include(p);
                double w = box.Width, h = box.Height;
                if (w > 0.1 && Math.Abs(w - h) / Math.Max(w, h) < 0.02)
                {
                    var center = box.Center;
                    double r = (w + h) * 0.25;
                    double maxErr = pts.Max(p => Math.Abs(GeometryMath2D.Distance(p, center) - r));
                    if (maxErr <= Math.Max(0.05, r * 0.025))
                    {
                        isExactCircle = true;
                        circleCenter = center;
                        circleRadius = r;
                    }
                }
            }

            return pts;
        }

        private static bool TryExtractRgb(IColor col, out byte r, out byte g, out byte b)
        {
            r = g = b = 0;
            if (col == null) return false;
            try
            {
                var rgb = col.ToRGBValues();
                r = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.r * 255.0)));
                g = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.g * 255.0)));
                b = (byte)Math.Max(0, Math.Min(255, (int)Math.Round(rgb.b * 255.0)));
                return true;
            }
            catch
            {
                return false;
            }
        }

        private static bool IsWhiteOrBackground(IColor col)
        {
            if (!TryExtractRgb(col, out byte r, out byte g, out byte b)) return false;
            return r > 245 && g > 245 && b > 245;
        }

        private static Layer ChooseLayerByStyle(
            IColor col,
            double lwMm,
            Layer thick,
            Layer thin,
            Layer red,
            Layer blue,
            Layer green,
            Layer other)
        {
            if (TryExtractRgb(col, out byte r, out byte g, out byte b))
            {
                int max = Math.Max(r, Math.Max(g, b));
                int min = Math.Min(r, Math.Min(g, b));
                if (max - min > 45)
                {
                    if (r > g + 40 && r > b + 40) return red;
                    if (b > r + 40 && b > g + 20) return blue;
                    if (g > r + 30 && g > b + 30) return green;
                    return other;
                }
            }
            return lwMm >= 0.35 ? thick : thin;
        }

        private static void ApplyExplicitColorIfNeeded(Entity ent, IColor col)
        {
            if (!TryExtractRgb(col, out byte r, out byte g, out byte b)) return;
            // Only apply explicit TrueColor when non-black/non-dark-gray
            if (r < 45 && g < 45 && b < 45) return;
            if (r > 240 && g > 240 && b > 240) return;
            ent.Color = new Color(r, g, b);
        }
    }
}
