using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Spatial;
using CSMath;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class CurveEditingTests
    {
        private static CurvePiece2D LinePiece(double x1, double y1, double x2, double y2) =>
            new CurvePiece2D(new XY(x1, y1), new XY(x2, y2));

        private static CurvePiece2D ArcPiece(double cx, double cy, double r, double startDeg = 0, double sweepDeg = 360) =>
            new CurvePiece2D(new XY(cx, cy), r, startDeg * (PI / 180.0), sweepDeg * (PI / 180.0));

        internal static void CheckTrimAndExtend(Action<bool, string> check)
        {
            // 1. Trim line by line, line by circle, arc by line, full circle by 2 lines
            var line = LinePiece(0, 0, 10, 0);
            var cut1 = LinePiece(3, -2, 3, 2);
            var cut2 = LinePiece(7, -2, 7, 2);

            var trimMid = CurveEditing2D.Trim(line, new[] { cut1, cut2 }, new XY(5, 0));
            check(trimMid.Success &&
                GeometryMath2D.Distance(trimMid.Piece.A, new XY(3, 0)) < 1e-9 &&
                GeometryMath2D.Distance(trimMid.Piece.B, new XY(7, 0)) < 1e-9,
                $"Trim middle failed: {trimMid.Error}");

            var trimLeft = CurveEditing2D.Trim(line, new[] { cut1, cut2 }, new XY(1, 0));
            check(trimLeft.Success &&
                GeometryMath2D.Distance(trimLeft.Piece.A, new XY(0, 0)) < 1e-9 &&
                GeometryMath2D.Distance(trimLeft.Piece.B, new XY(3, 0)) < 1e-9,
                $"Trim left failed: {trimLeft.Error}");

            var circleCutter = ArcPiece(5, 0, 2);
            var trimByCircle = CurveEditing2D.Trim(line, new[] { circleCutter }, new XY(5, 0));
            check(trimByCircle.Success &&
                GeometryMath2D.Distance(trimByCircle.Piece.A, new XY(3, 0)) < 1e-9 &&
                GeometryMath2D.Distance(trimByCircle.Piece.B, new XY(7, 0)) < 1e-9,
                $"Trim by circle failed: {trimByCircle.Error}");

            var arc = ArcPiece(0, 0, 5, 0, 180);
            var trimArc = CurveEditing2D.Trim(arc, new[] { LinePiece(0, -1, 0, 6) }, new XY(4, 3));
            check(trimArc.Success && trimArc.Piece.IsArc &&
                Abs(trimArc.Piece.Length - 2.5 * PI) < 1e-9 &&
                GeometryMath2D.Distance(trimArc.Piece.A, new XY(5, 0)) < 1e-9 &&
                GeometryMath2D.Distance(trimArc.Piece.B, new XY(0, 5)) < 1e-9,
                $"Trim arc failed: {trimArc.Error}");

            var circle = ArcPiece(0, 0, 5);
            var trimCircle = CurveEditing2D.Trim(circle,
                new[] { LinePiece(3, -5, 3, 5) }, new XY(5, 0));
            check(trimCircle.Success && trimCircle.Piece.IsArc && !trimCircle.Piece.Full &&
                GeometryMath2D.Distance(trimCircle.Piece.Closest(new XY(5, 0)), new XY(5, 0)) < 1e-9 &&
                GeometryMath2D.Distance(trimCircle.Piece.Closest(new XY(-5, 0)), new XY(-5, 0)) > 1.0,
                $"Trim full circle failed: {trimCircle.Error}");

            // Trim error & ambiguity checks
            check(!CurveEditing2D.Trim(line, new[] { LinePiece(0, 5, 10, 5) }, new XY(5, 0)).Success,
                "Trim with no intersection succeeded");
            check(!CurveEditing2D.Trim(circle, new[] { LinePiece(5, -5, 5, 5) }, new XY(0, 5)).Success,
                "Trim full circle with 1 tangent cut succeeded");
            check(!CurveEditing2D.Trim(line, new[] { cut1 }, new XY(3, 0)).Success,
                "Trim with ambiguous keepPoint on cut succeeded");
            check(!CurveEditing2D.Trim(line, new[] { LinePiece(2, 0, 8, 0) }, new XY(5, 0)).Success,
                "Trim with overlapping cutter succeeded");

            // 2. Extend line to line, line to circle (nearest of 2 hits), open arc CW & CCW
            var extLine = LinePiece(0, 0, 5, 0);
            var extToLine = CurveEditing2D.Extend(extLine, new[] { LinePiece(12, -4, 12, 4), LinePiece(20, -4, 20, 4) }, new XY(5, 0));
            check(extToLine.Success &&
                GeometryMath2D.Distance(extToLine.Piece.A, XY.Zero) < 1e-9 &&
                GeometryMath2D.Distance(extToLine.Piece.B, new XY(12, 0)) < 1e-9 &&
                GeometryMath2D.Distance(extToLine.HitPoint, new XY(12, 0)) < 1e-9,
                $"Extend line to line failed: {extToLine.Error}");

            var extToCircle = CurveEditing2D.Extend(extLine, new[] { ArcPiece(10, 0, 2) }, new XY(4.9, 0.1));
            check(extToCircle.Success &&
                GeometryMath2D.Distance(extToCircle.HitPoint, new XY(8, 0)) < 1e-9 &&
                GeometryMath2D.Distance(extToCircle.Piece.B, new XY(8, 0)) < 1e-9,
                $"Extend line to circle failed: {extToCircle.Error}");

            var openArcCcw = ArcPiece(0, 0, 5, 0, 90);
            var extArcEnd = CurveEditing2D.Extend(openArcCcw, new[] { LinePiece(-6, 0, -2, 0) }, new XY(0, 5));
            check(extArcEnd.Success && Abs(extArcEnd.Piece.Length - 5 * PI) < 1e-9 &&
                GeometryMath2D.Distance(extArcEnd.HitPoint, new XY(-5, 0)) < 1e-9,
                $"Extend CCW arc end failed: {extArcEnd.Error}");

            var openArcCw = ArcPiece(0, 0, 5, 90, -90);
            var extArcStart = CurveEditing2D.Extend(openArcCw, new[] { LinePiece(-6, 0, -2, 0) }, new XY(0, 5));
            check(extArcStart.Success && Abs(extArcStart.Piece.Length - 5 * PI) < 1e-9 &&
                GeometryMath2D.Distance(extArcStart.HitPoint, new XY(-5, 0)) < 1e-9,
                $"Extend CW arc start failed: {extArcStart.Error}");

            // Extend error checks
            check(!CurveEditing2D.Extend(circle, new[] { cut1 }, new XY(5, 0)).Success,
                "Extend on full circle succeeded");
            check(!CurveEditing2D.Extend(extLine, new[] { LinePiece(0, 5, 20, 5) }, new XY(5, 0)).Success,
                "Extend to parallel boundary succeeded");
            check(!CurveEditing2D.Extend(extLine, new[] { cut1 }, new XY(2.5, 3)).Success,
                "Extend with equidistant endpoint hint succeeded");
        }

        internal static void CheckFilletAndChamfer(Action<bool, string> check)
        {
            void VerifyTangency(CurvePiece2D curve, CurvePiece2D arc, XY expectedPt, string label)
            {
                var c = CurveIntersections2D.Find(curve, arc);
                check(c.Count == 1 && c.Tangent && GeometryMath2D.Distance(c.First, expectedPt) < 1e-7,
                    $"{label}: expected single tangent at {expectedPt}, got count={c.Count}, tangent={c.Tangent}");
            }

            // 1. Line-Line fillets: 90 deg, acute 60 deg, obtuse 120 deg, r=0 sharp corner, survey coords
            var f90 = CurveEditing2D.Fillet(LinePiece(0, 0, 12, 0), LinePiece(0, 0, 0, 10),
                3, new XY(10, 0), new XY(0, 8));
            check(f90.Success && f90.FilletArc.HasValue &&
                GeometryMath2D.Distance(f90.FilletArc.Value.Center, new XY(3, 3)) < 1e-9 &&
                GeometryMath2D.Distance(f90.TangentA, new XY(3, 0)) < 1e-9 &&
                GeometryMath2D.Distance(f90.TangentB, new XY(0, 3)) < 1e-9 &&
                Abs(f90.FilletArc.Value.Length - 1.5 * PI) < 1e-9,
                $"90-deg fillet failed: {f90.Error}");
            VerifyTangency(f90.First, f90.FilletArc.Value, f90.TangentA, "f90-A");
            VerifyTangency(f90.Second, f90.FilletArc.Value, f90.TangentB, "f90-B");

            // Limit radius test on 90-deg corner (shorter leg length = 10 -> max radius < 10)
            check(CurveEditing2D.Fillet(LinePiece(0, 0, 12, 0), LinePiece(0, 0, 0, 10),
                10 - 1e-4, new XY(11, 0), new XY(0, 9)).Success, "Limit radius just below max failed");
            check(!CurveEditing2D.Fillet(LinePiece(0, 0, 12, 0), LinePiece(0, 0, 0, 10),
                10 + 1e-4, new XY(11, 0), new XY(0, 9)).Success, "Radius exceeding segment length succeeded");

            // Acute 60-deg corner at survey coordinates with rotation
            const double ox = 123456.78, oy = -456789.01;
            double ang = 0.37;
            var xf = new Xform2D { M11 = Cos(ang), M12 = -Sin(ang), M21 = Sin(ang), M22 = Cos(ang), Dx = ox, Dy = oy };
            var legA = new CurvePiece2D(xf.Apply(0, 0), xf.Apply(20, 0));
            var legB = new CurvePiece2D(xf.Apply(0, 0), xf.Apply(10, 10 * Sqrt(3)));
            var f60 = CurveEditing2D.Fillet(legA, legB, 2, xf.Apply(15, 0), xf.Apply(8, 8 * Sqrt(3)));
            check(f60.Success && f60.FilletArc.HasValue &&
                Abs(GeometryMath2D.Distance(f60.FilletArc.Value.Center, f60.TangentA) - 2) < 1e-8 &&
                Abs(GeometryMath2D.Distance(f60.FilletArc.Value.Center, f60.TangentB) - 2) < 1e-8 &&
                Abs(f60.FilletArc.Value.Length - 2 * (2 * PI / 3)) < 1e-8,
                $"Acute 60-deg survey fillet failed: {f60.Error}");
            VerifyTangency(f60.First, f60.FilletArc.Value, f60.TangentA, "f60-A");
            VerifyTangency(f60.Second, f60.FilletArc.Value, f60.TangentB, "f60-B");

            // Obtuse 120-deg corner
            var f120 = CurveEditing2D.Fillet(LinePiece(-15, 0, 0, 0), LinePiece(0, 0, 10, 10 * Sqrt(3)),
                2, new XY(-10, 0), new XY(5, 5 * Sqrt(3)));
            check(f120.Success && f120.FilletArc.HasValue &&
                Abs(f120.FilletArc.Value.Length - 2 * (PI / 3)) < 1e-8,
                $"Obtuse 120-deg fillet failed: {f120.Error}");

            // Radius 0 sharp corner join
            var f0 = CurveEditing2D.Fillet(LinePiece(2, 0, 10, 0), LinePiece(0, 3, 0, 10),
                0, new XY(8, 0), new XY(0, 8));
            check(f0.Success && !f0.FilletArc.HasValue &&
                GeometryMath2D.Distance(f0.First.B, XY.Zero) < 1e-9 &&
                GeometryMath2D.Distance(f0.Second.B, XY.Zero) < 1e-9,
                $"Zero-radius corner fillet failed: {f0.Error}");

            // 2. Line-Arc fillet (external and internal tangency)
            var laExt = CurveEditing2D.Fillet(LinePiece(-10, 0, 20, 0), ArcPiece(10, 6, 4),
                2, new XY(-5, 0), new XY(10, 10));
            check(laExt.Success && laExt.FilletArc.HasValue &&
                GeometryMath2D.Distance(laExt.FilletArc.Value.Center, new XY(10 - Sqrt(20), 2)) < 1e-8,
                $"Line-Arc external fillet failed: {laExt.Error}");
            VerifyTangency(laExt.First, laExt.FilletArc.Value, laExt.TangentA, "laExt-A");
            VerifyTangency(laExt.Second, laExt.FilletArc.Value, laExt.TangentB, "laExt-B");

            var laInt = CurveEditing2D.Fillet(LinePiece(-10, 0, 30, 0), ArcPiece(15, 4, 5),
                2, new XY(13, 0), new XY(10, 4));
            check(laInt.Success && laInt.FilletArc.HasValue &&
                GeometryMath2D.Distance(laInt.FilletArc.Value.Center, new XY(15 - Sqrt(5), 2)) < 1e-8,
                $"Line-Arc internal fillet failed: {laInt.Error}");
            VerifyTangency(laInt.First, laInt.FilletArc.Value, laInt.TangentA, "laInt-A");
            VerifyTangency(laInt.Second, laInt.FilletArc.Value, laInt.TangentB, "laInt-B");

            // 3. Arc-Arc fillet (external and internal tangency)
            var aaExt = CurveEditing2D.Fillet(ArcPiece(-5, 0, 4), ArcPiece(5, 0, 4),
                3, new XY(-5, 4), new XY(5, 4));
            check(aaExt.Success && aaExt.FilletArc.HasValue &&
                GeometryMath2D.Distance(aaExt.FilletArc.Value.Center, new XY(0, Sqrt(24))) < 1e-8,
                $"Arc-Arc external fillet failed: {aaExt.Error}");
            VerifyTangency(aaExt.First, aaExt.FilletArc.Value, aaExt.TangentA, "aaExt-A");
            VerifyTangency(aaExt.Second, aaExt.FilletArc.Value, aaExt.TangentB, "aaExt-B");

            var aaInt = CurveEditing2D.Fillet(ArcPiece(0, 0, 10), ArcPiece(4, 0, 3),
                2, new XY(6, 8), new XY(4, 3));
            check(aaInt.Success && aaInt.FilletArc.HasValue &&
                Abs(GeometryMath2D.Distance(aaInt.FilletArc.Value.Center, aaInt.TangentA) - 2) < 1e-8 &&
                Abs(GeometryMath2D.Distance(aaInt.FilletArc.Value.Center, aaInt.TangentB) - 2) < 1e-8,
                $"Arc-Arc internal fillet failed: {aaInt.Error}");
            VerifyTangency(aaInt.First, aaInt.FilletArc.Value, aaInt.TangentA, "aaInt-A");
            VerifyTangency(aaInt.Second, aaInt.FilletArc.Value, aaInt.TangentB, "aaInt-B");

            // 4. Chamfer (asymmetric, symmetric, sharp, limit rejection)
            var ch = CurveEditing2D.Chamfer(LinePiece(0, 0, 10, 0), LinePiece(0, 0, 0, 10),
                3, 4, new XY(8, 0), new XY(0, 8));
            check(ch.Success && ch.ChamferLine.HasValue &&
                GeometryMath2D.Distance(ch.PointA, new XY(3, 0)) < 1e-9 &&
                GeometryMath2D.Distance(ch.PointB, new XY(0, 4)) < 1e-9 &&
                Abs(ch.ChamferLine.Value.Length - 5) < 1e-9,
                $"Asymmetric chamfer failed: {ch.Error}");

            var ch0 = CurveEditing2D.Chamfer(LinePiece(2, 0, 10, 0), LinePiece(0, 3, 0, 10),
                0, 0, new XY(8, 0), new XY(0, 8));
            check(ch0.Success && !ch0.ChamferLine.HasValue &&
                GeometryMath2D.Distance(ch0.First.B, XY.Zero) < 1e-9,
                "Zero-distance chamfer failed");

            check(!CurveEditing2D.Chamfer(LinePiece(0, 0, 10, 0), LinePiece(0, 0, 0, 10),
                10.1, 2, new XY(8, 0), new XY(0, 8)).Success,
                "Chamfer exceeding segment length succeeded");

            // Invalid/error cases
            check(!CurveEditing2D.Fillet(LinePiece(0, 0, 10, 0), LinePiece(0, 2, 10, 2), 1, new XY(5, 0), new XY(5, 2)).Success,
                "Parallel fillet succeeded");
            check(!CurveEditing2D.Fillet(ArcPiece(0, 0, 5), ArcPiece(0, 0, 2), 1, new XY(5, 0), new XY(2, 0)).Success,
                "Concentric arc fillet succeeded");
            check(!CurveEditing2D.Fillet(LinePiece(0, 0, 10, 0), LinePiece(0, 0, 0, 10), -1, new XY(5, 0), new XY(0, 5)).Success,
                "Negative radius fillet succeeded");
            check(!CurveEditing2D.Fillet(LinePiece(-5, 0, 5, 0), LinePiece(0, -5, 0, 5), 1, XY.Zero, new XY(0, 3)).Success,
                "Ambiguous keepPoint at corner succeeded");
        }

        internal static void CheckRoundtrip(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "cad07_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "source.dwg");
            string edited = Path.Combine(dir, "edited.dwg");

            var doc = new CadDocument();
            var lyr = new Layer("PIPING") { Color = new Color(3) };
            doc.Layers.Add(lyr);

            var l1 = new Line(new XYZ(0, 0, 12.5), new XYZ(15, 0, 12.5)) { Layer = lyr, Color = new Color(1) };
            var l2 = new Line(new XYZ(0, 0, 12.5), new XYZ(0, 12, 12.5)) { Layer = lyr, Color = new Color(1) };
            var cutter = new Line(new XYZ(10, -3, 12.5), new XYZ(10, 5, 12.5)) { Layer = lyr };
            var extTarget = new Line(new XYZ(20, 0, 12.5), new XYZ(25, 0, 12.5)) { Layer = lyr };
            var extWall = new Line(new XYZ(30, -5, 12.5), new XYZ(30, 5, 12.5)) { Layer = lyr };
            var arc = new Arc
            {
                Center = new XYZ(50, 6, 12.5),
                Radius = 4,
                StartAngle = PI,
                EndAngle = 2 * PI,
                Layer = lyr,
                Color = new Color(5)
            };
            var arcLine = new Line(new XYZ(35, 0, 12.5), new XYZ(60, 0, 12.5)) { Layer = lyr, Color = new Color(5) };

            foreach (var e in new Entity[] { l1, l2, cutter, extTarget, extWall, arc, arcLine })
                doc.ModelSpace.Entities.Add(e);

            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] sourceBytes = File.ReadAllBytes(source);
            var loaded = DwgHelpers.LoadDocumentFromDisk(source, null);

            var loadedEntities = loaded.ModelSpace.Entities.ToList();
            CurvePiece2D Extract(Entity e)
            {
                check(CurveEditing2D.FromEntity(e, out var p), "Failed to extract CurvePiece2D from DWG entity");
                return p;
            }
            var pL1 = Extract(loadedEntities[0]);
            var pL2 = Extract(loadedEntities[1]);
            var pCut = Extract(loadedEntities[2]);
            var pExt = Extract(loadedEntities[3]);
            var pWall = Extract(loadedEntities[4]);
            var pArc = Extract(loadedEntities[5]);
            var pArcLine = Extract(loadedEntities[6]);

            var trimRes = CurveEditing2D.Trim(pL1, new[] { pCut }, new XY(5, 0));
            check(trimRes.Success, "DWG trim failed");
            var filletCorner = CurveEditing2D.Fillet(trimRes.Piece, pL2, 2.5, new XY(5, 0), new XY(0, 8));
            check(filletCorner.Success && filletCorner.FilletArc.HasValue, "DWG corner fillet failed");

            var extRes = CurveEditing2D.Extend(pExt, new[] { pWall }, new XY(25, 0));
            check(extRes.Success, "DWG extend failed");

            var chamferRes = CurveEditing2D.Chamfer(extRes.Piece, pWall, 2, 3, new XY(25, 0), new XY(30, -3));
            check(chamferRes.Success && chamferRes.ChamferLine.HasValue, "DWG chamfer failed");

            var arcFillet = CurveEditing2D.Fillet(pArcLine, pArc, 2, new XY(40, 0), new XY(50, 2));
            check(arcFillet.Success && arcFillet.FilletArc.HasValue, "DWG line-arc fillet failed");

            var outDoc = new CadDocument();
            outDoc.Layers.Add(new Layer("PIPING") { Color = new Color(3) });
            var outLayer = outDoc.Layers["PIPING"];
            foreach (var ent in new[]
            {
                CurveEditing2D.ToEntity(filletCorner.First, loadedEntities[0]),
                CurveEditing2D.ToEntity(filletCorner.Second, loadedEntities[1]),
                CurveEditing2D.ToEntity(filletCorner.FilletArc.Value, loadedEntities[0]),
                CurveEditing2D.ToEntity(chamferRes.First, loadedEntities[3]),
                CurveEditing2D.ToEntity(chamferRes.Second, loadedEntities[4]),
                CurveEditing2D.ToEntity(chamferRes.ChamferLine.Value, loadedEntities[3]),
                CurveEditing2D.ToEntity(arcFillet.First, loadedEntities[6]),
                CurveEditing2D.ToEntity(arcFillet.Second, loadedEntities[5]),
                CurveEditing2D.ToEntity(arcFillet.FilletArc.Value, loadedEntities[5])
            })
            {
                ent.Layer = outLayer;
                outDoc.ModelSpace.Entities.Add(ent);
            }

            DwgHelpers.SaveDocument(outDoc, edited, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(edited, null);

            var arcs = reopened.ModelSpace.Entities.OfType<Arc>().ToList();
            var lines = reopened.ModelSpace.Entities.OfType<Line>().ToList();
            check(arcs.Count == 3 && lines.Count == 6 &&
                arcs.All(a => Abs(a.Center.Z - 12.5) < 1e-8 && a.Layer.Name == "PIPING") &&
                lines.All(l => Abs(l.StartPoint.Z - 12.5) < 1e-8 && l.Layer.Name == "PIPING"),
                $"Reopened edited DWG entity/metadata mismatch: arcs={arcs.Count}, lines={lines.Count}");

            var rCornerArc = Extract(arcs.Single(a => Abs(a.Radius - 2.5) < 1e-6));
            var rLegA = Extract(lines.Single(l => Abs(l.StartPoint.Y) < 1e-6 && l.EndPoint.X < 15));
            var cornerTouch = CurveIntersections2D.Find(rLegA, rCornerArc);
            check(cornerTouch.Count == 1 && cornerTouch.Tangent &&
                GeometryMath2D.Distance(cornerTouch.First, new XY(2.5, 0)) < 1e-7,
                "Reopened corner fillet tangency lost");

            check(sourceBytes.SequenceEqual(File.ReadAllBytes(source)), "CurveEditingTests mutated source DWG");
        }

        internal static void CheckPolylineEdits(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad07_poly_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "poly_src.dwg");
            string edited = Path.Combine(dir, "poly_edited.dwg");

            // 1. Open LwPolyline with straight + semicircle bulge + straight, trim at two cutters (closed + open)
            var poly = new LwPolyline { IsClosed = false, Elevation = 4.25 };
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = 0.0 });
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)) { Bulge = 1.0 }); // CCW semicircle radius 5, center (15,0) -> ends (20,0)
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = 0.0 });
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(30, 0)) { Bulge = 0.0 });

            var cutter = new Line(new XYZ(15, -10, 0), new XYZ(15, 2, 0));
            var trimRes = CurveEditing2D.TrimPolyline(poly, new Entity[] { cutter }, new XY(5, 0));
            check(trimRes.Success && trimRes.Polyline != null,
                $"CAD07 TrimPolyline open+bulge failed: {trimRes.Error}");
            // Kept piece starts at (0,0), goes through (10,0) and quarter arc (bulge = tan(-pi/8) or tan(pi/8) CCW +pi/2 -> tan(pi/8)) to (15,-5)
            var tLast = trimRes.Polyline.Vertices[trimRes.Polyline.Vertices.Count - 1].Location;
            check(GeometryMath2D.Distance(tLast, new XY(15, -5)) < 1e-6 &&
                  Abs(trimRes.Polyline.Vertices[1].Bulge - Tan(PI / 8.0)) < 1e-7 &&
                  Abs(trimRes.Polyline.Elevation - 4.25) < 1e-9,
                $"CAD07 TrimPolyline bulge split mismatch: end={tLast}, bulge={trimRes.Polyline.Vertices[1].Bulge}");

            // Closed rectangle trimmed by two vertical lines keeps right fragment
            var rect = new LwPolyline { IsClosed = true };
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)));
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(20, 10)));
            rect.Vertices.Add(new LwPolyline.Vertex(new XY(0, 10)));
            var rc1 = new Line(new XYZ(10, -2, 0), new XYZ(10, 12, 0));
            var closedTrim = CurveEditing2D.TrimPolyline(rect, new Entity[] { rc1 }, new XY(20, 5));
            check(closedTrim.Success && !closedTrim.Polyline.IsClosed &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineLength(closedTrim.Polyline) - 30.0) < 1e-6,
                $"CAD07 closed polyline trim mismatch: len={GeometryMath2D.ComputeExactLwPolylineLength(closedTrim.Polyline)}");

            // 2. Extend open polyline with trailing arc segment
            var openExt = new LwPolyline { IsClosed = false };
            openExt.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            openExt.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)) { Bulge = 1.0 }); // ends (20,0) center (15,0) r=5? No, bottom semicircle passes (15,-5)
            // Half-circle bulge=+1 goes from (10,0)->(20,0) bottom half; shrink to quarter arc bulge=tan(pi/8) from (10,0) to (15,-5)
            openExt.Vertices[1].Bulge = Tan(PI / 8.0);
            openExt.Vertices.Add(new LwPolyline.Vertex(new XY(15, -5)));
            var wallY0 = new Line(new XYZ(18, 0, 0), new XYZ(25, 0, 0));
            var extRes = CurveEditing2D.ExtendPolyline(openExt, new Entity[] { wallY0 }, new XY(15, -5));
            check(extRes.Success &&
                  GeometryMath2D.Distance(extRes.Polyline.Vertices.Last().Location, new XY(20, 0)) < 1e-6 &&
                  Abs(extRes.Polyline.Vertices[1].Bulge - 1.0) < 1e-6,
                $"CAD07 ExtendPolyline arc end mismatch: err={extRes.Error}");
            check(!CurveEditing2D.ExtendPolyline(rect, new Entity[] { wallY0 }, new XY(20, 5)).Success,
                "CAD07 closed polyline extend must fail");

            // 3. FilletPolylineVertex (including wrapped vertex 0 on closed rect) and ChamferPolylineVertex
            var filletRect = CurveEditing2D.FilletPolylineVertex(rect, 0, 3.0);
            check(filletRect.Success && filletRect.Polyline.IsClosed && filletRect.Polyline.Vertices.Count == 5,
                $"CAD07 FilletPolylineVertex on vertex 0 failed: {filletRect.Error}");
            double expectedLen = 60.0 - 6.0 + 0.5 * PI * 3.0; // perimeter 60 - 2*3 + quarter circle R=3
            check(Abs(GeometryMath2D.ComputeExactLwPolylineLength(filletRect.Polyline) - expectedLen) < 1e-6,
                $"CAD07 FilletPolylineVertex length mismatch: {GeometryMath2D.ComputeExactLwPolylineLength(filletRect.Polyline)} != {expectedLen}");

            // Oversized fillet radius fails without mutating input rect
            check(!CurveEditing2D.FilletPolylineVertex(rect, 1, 15.0).Success && rect.Vertices.Count == 4,
                "CAD07 oversized polyline fillet must fail without mutating input");

            var chamferRect = CurveEditing2D.ChamferPolylineVertex(rect, 2, 2.0, 4.0);
            check(chamferRect.Success && chamferRect.Polyline.Vertices.Count == 5,
                $"CAD07 ChamferPolylineVertex failed: {chamferRect.Error}");
            double expectedChamferLen = 60.0 - 6.0 + Sqrt(20.0);
            check(Abs(GeometryMath2D.ComputeExactLwPolylineLength(chamferRect.Polyline) - expectedChamferLen) < 1e-6,
                $"CAD07 ChamferPolylineVertex length mismatch");

            // 4. DWG Save & Reopen verification preserving exact bulges & Z
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(poly);
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] srcBytes = File.ReadAllBytes(source);

            var outDoc = new CadDocument();
            outDoc.ModelSpace.Entities.Add(filletRect.Polyline);
            outDoc.ModelSpace.Entities.Add(trimRes.Polyline);
            DwgHelpers.SaveDocument(outDoc, edited, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(edited, null);
            var rPolys = reopened.ModelSpace.Entities.OfType<LwPolyline>().ToList();
            check(rPolys.Count == 2 && rPolys.Any(p => p.IsClosed && p.Vertices.Any(v => Abs(v.Bulge) > 0.1)),
                "CAD07 polyline edits failed DWG reopen check");
            check(srcBytes.SequenceEqual(File.ReadAllBytes(source)), "CAD07 polyline test mutated source DWG");
        }
    }
}
