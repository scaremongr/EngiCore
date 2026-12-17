using System;
using System.Collections.Generic;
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
    internal static class PolylineEditingTests
    {
        public static void CheckBreakJoinAndVertexBulge(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad08_poly_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "src.dwg");
            string roundtrip = Path.Combine(dir, "roundtrip.dwg");

            // 1. Circle break (2 pts) -> Join back to closed 2-bulge circle
            var cir = new Circle { Center = new XYZ(20, 30, 5), Radius = 10 };
            check(!PolylineEditing2D.Break(cir, new XY(30, 30)).Success, "Single-point break on Circle must fail");
            var cBreak = PolylineEditing2D.Break(cir, new XY(30, 30), new XY(10, 30));
            check(cBreak.Success && cBreak.Pieces.Count == 2 && cBreak.Pieces.All(p => p is Arc),
                $"Circle 2-point break failed: {cBreak.Error}");
            var cJoin = PolylineEditing2D.Join(cBreak.Pieces);
            check(cJoin.Success && cJoin.Polyline.IsClosed &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineLength(cJoin.Polyline) - 2.0 * PI * 10.0) < 1e-6 &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineArea(cJoin.Polyline) - PI * 100.0) < 1e-4,
                $"Rejoined circle geometry mismatch: {cJoin.Error}");

            // 2. Mixed straight + bulge closed LwPolyline: Break (2 pts) -> reverse 2nd piece -> Join -> exact length/area preserved
            var contour = new LwPolyline { IsClosed = true, Elevation = 2.5 };
            contour.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            contour.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = 1.0 }); // CCW semicircle (20,0)->(20,10) r=5
            contour.Vertices.Add(new LwPolyline.Vertex(new XY(20, 10)));
            contour.Vertices.Add(new LwPolyline.Vertex(new XY(0, 10)));
            double origLen = GeometryMath2D.ComputeExactLwPolylineLength(contour);
            double origArea = GeometryMath2D.ComputeExactLwPolylineArea(contour);

            var pBreak = PolylineEditing2D.Break(contour, new XY(10, 0), new XY(10, 10));
            check(pBreak.Success && pBreak.Pieces.Count == 2 && pBreak.Pieces.All(e => e is LwPolyline lp && !lp.IsClosed),
                $"Closed contour break failed: {pBreak.Error}");

            // Join should work even when one piece is reversed!
            var p2 = (LwPolyline)pBreak.Pieces[1];
            var p2Rev = new LwPolyline { IsClosed = false };
            for (int i = p2.Vertices.Count - 1; i >= 0; i--)
            {
                double b = i > 0 ? -p2.Vertices[i - 1].Bulge : 0.0;
                p2Rev.Vertices.Add(new LwPolyline.Vertex(p2.Vertices[i].Location) { Bulge = b });
            }

            var pJoin = PolylineEditing2D.Join(new[] { pBreak.Pieces[0], p2Rev });
            check(pJoin.Success && pJoin.Polyline.IsClosed &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineLength(pJoin.Polyline) - origLen) < 1e-6 &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineArea(pJoin.Polyline) - origArea) < 1e-4,
                $"Contour break->reverse->join failed: len={GeometryMath2D.ComputeExactLwPolylineLength(pJoin.Polyline)} vs {origLen}");

            // Disjoint join must fail explicitly
            var disjoint = new Line(new XYZ(500, 0, 0), new XYZ(510, 0, 0));
            check(!PolylineEditing2D.Join(new Entity[] { pBreak.Pieces[0], disjoint }).Success,
                "Disjoint join must fail");

            // 3. Vertex & bulge editing (InsertVertex on arc preserves arc length!, MoveVertex, DeleteVertex, SetSegmentBulge)
            var vInsOnArc = PolylineEditing2D.InsertVertex(contour, 1, new XY(25, 5)); // exact midpoint of semicircle (20,0)->(20,10)
            check(vInsOnArc.Success && vInsOnArc.Polyline.Vertices.Count == 5 &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineLength(vInsOnArc.Polyline) - origLen) < 1e-6,
                "InsertVertex on bulge arc did not preserve exact curve length");

            var vMove = PolylineEditing2D.MoveVertex(vInsOnArc.Polyline, 0, new XY(-5, 0));
            check(vMove.Success && GeometryMath2D.Distance(vMove.Polyline.Vertices[0].Location, new XY(-5, 0)) < 1e-9,
                "MoveVertex failed");

            var vDel = PolylineEditing2D.DeleteVertex(vMove.Polyline, 2);
            check(vDel.Success && vDel.Polyline.Vertices.Count == 4, "DeleteVertex failed");

            // Cannot delete below minimum vertex count
            var tri = new LwPolyline { IsClosed = true };
            tri.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            tri.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)));
            tri.Vertices.Add(new LwPolyline.Vertex(new XY(0, 10)));
            check(!PolylineEditing2D.DeleteVertex(tri, 0).Success, "DeleteVertex below 3 on closed must fail");

            var setBulge = PolylineEditing2D.SetSegmentBulge(tri, 0, 0.5);
            check(setBulge.Success && Abs(setBulge.Polyline.Vertices[0].Bulge - 0.5) < 1e-9 &&
                  !PolylineEditing2D.SetSegmentBulge(tri, 99, 0.5).Success,
                "SetSegmentBulge validation failed");

            // DWG Roundtrip check
            var doc = new CadDocument();
            doc.ModelSpace.Entities.Add(contour);
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] srcBytes = File.ReadAllBytes(source);

            var outDoc = new CadDocument();
            outDoc.ModelSpace.Entities.Add(cJoin.Polyline);
            outDoc.ModelSpace.Entities.Add(pJoin.Polyline);
            DwgHelpers.SaveDocument(outDoc, roundtrip, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(roundtrip, null);
            var rp = reopened.ModelSpace.Entities.OfType<LwPolyline>().ToList();
            check(rp.Count == 2 && rp.All(p => p.IsClosed) &&
                  Abs(GeometryMath2D.ComputeExactLwPolylineLength(rp[1]) - origLen) < 1e-5,
                "CAD08 Break/Join DWG reopen check failed");
            check(srcBytes.SequenceEqual(File.ReadAllBytes(source)), "CAD08 mutated source DWG");
        }

        public static void CheckAlignExplodeContoursAndProvenance(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad08_ops_" + Guid.NewGuid().ToString("N"))).FullName;
            string roundtrip = Path.Combine(dir, "cad08_ops.dwg");

            // 1. Align (rotate 90 deg + scale 2x + translate)
            var alLine = new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0));
            var alArc = new Arc { Center = new XYZ(5, 0, 0), Radius = 2, StartAngle = 0, EndAngle = PI };
            var aligned = PolylineEditing2D.Align(
                new Entity[] { alLine, alArc },
                new XY(0, 0), new XY(100, 50),
                new XY(10, 0), new XY(100, 70),
                uniformScale: true);
            check(aligned.Success && aligned.Entities.Count == 2, $"Align failed: {aligned.Error}");
            var outLn = (Line)aligned.Entities[0];
            var outArc = (Arc)aligned.Entities[1];
            check(GeometryMath2D.Distance(new XY(outLn.StartPoint.X, outLn.StartPoint.Y), new XY(100, 50)) < 1e-6 &&
                  GeometryMath2D.Distance(new XY(outLn.EndPoint.X, outLn.EndPoint.Y), new XY(100, 70)) < 1e-6 &&
                  Abs(outArc.Radius - 4.0) < 1e-6 &&
                  GeometryMath2D.Distance(new XY(outArc.Center.X, outArc.Center.Y), new XY(100, 60)) < 1e-6,
                "Align geometry transform mismatch");
            check(!PolylineEditing2D.Align(new[] { alLine }, XY.Zero, XY.Zero, XY.Zero, new XY(1, 0)).Success,
                "Degenerate Align src points must fail");

            // 2. ExplodeInsert: refusal on semantic loss + ByBlock color/layer inheritance + non-uniform arc->Ellipse
            var blk = new BlockRecord("VALVE");
            var lByBlock = new Line(XYZ.Zero, new XYZ(10, 0, 0)) { Color = Color.ByBlock };
            var cir = new Circle { Center = new XYZ(5, 0, 0), Radius = 2 };
            blk.Entities.Add(lByBlock);
            blk.Entities.Add(cir);

            var insWithAttr = new Insert(blk) { InsertPoint = new XYZ(20, 30, 0), Color = new Color(1) };
            insWithAttr.Attributes.Add(new AttributeEntity { Tag = "ID", Value = "V1" });
            var blocked = PolylineEditing2D.ExplodeInsert(insWithAttr, allowSemanticLoss: false);
            check(!blocked.Success && blocked.RequiresSemanticLossConsent && blocked.SemanticLossReasons.Count > 0,
                "ExplodeInsert must refuse attributes when allowSemanticLoss=false");

            var allowed = PolylineEditing2D.ExplodeInsert(insWithAttr, allowSemanticLoss: true);
            check(allowed.Success && allowed.Entities.Count == 2 &&
                  allowed.Entities[0].Color.Index == 1,
                $"ExplodeInsert ByBlock inheritance failed: {allowed.Error}");

            var nonUnif = new Insert(blk) { XScale = 2.0, YScale = 1.0 };
            var refusedNu = PolylineEditing2D.ExplodeInsert(nonUnif, allowSemanticLoss: false);
            check(!refusedNu.Success && refusedNu.RequiresSemanticLossConsent,
                "ExplodeInsert must refuse non-uniform circular transform without consent");
            var allowedNu = PolylineEditing2D.ExplodeInsert(nonUnif, allowSemanticLoss: true);
            check(allowedNu.Success && allowedNu.Entities[1] is Ellipse ell && Abs(ell.RadiusRatio - 0.5) < 1e-6,
                "ExplodeInsert non-uniform Circle->Ellipse failed");

            // 3. BooleanContoursByHandle (with hole) + ProvenanceMap + Affected Dimensions
            var doc = new CadDocument();
            var rectOuter = new LwPolyline { IsClosed = true };
            rectOuter.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            rectOuter.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)));
            rectOuter.Vertices.Add(new LwPolyline.Vertex(new XY(20, 20)));
            rectOuter.Vertices.Add(new LwPolyline.Vertex(new XY(0, 20)));

            var rectHole = new LwPolyline { IsClosed = true };
            rectHole.Vertices.Add(new LwPolyline.Vertex(new XY(5, 5)));
            rectHole.Vertices.Add(new LwPolyline.Vertex(new XY(15, 5)));
            rectHole.Vertices.Add(new LwPolyline.Vertex(new XY(15, 15)));
            rectHole.Vertices.Add(new LwPolyline.Vertex(new XY(5, 15)));

            var dim = new DimensionAligned
            {
                FirstPoint = new XYZ(0, 0, 0),
                SecondPoint = new XYZ(20, 0, 0),
                DefinitionPoint = new XYZ(20, -4, 0)
            };

            doc.ModelSpace.Entities.Add(rectOuter);
            doc.ModelSpace.Entities.Add(rectHole);
            doc.ModelSpace.Entities.Add(dim);
            DwgHelpers.SaveDocument(doc, roundtrip, overwriteExisting: false);
            var reloaded = DwgHelpers.LoadDocumentFromDisk(roundtrip, null);

            var rPolys = reloaded.ModelSpace.Entities.OfType<LwPolyline>().ToList();
            var boolRes = PolylineEditing2D.BooleanContoursByHandle(
                reloaded.ModelSpace, rPolys[0].Handle, rPolys[1].Handle, PolyBoolOp.Subtract);
            check(boolRes.Success && boolRes.Outers.Count == 1 && boolRes.Holes.Count == 1 &&
                  Abs(boolRes.TotalArea - 300.0) < 1e-4,
                $"BooleanContoursByHandle hole test failed: area={boolRes.TotalArea}, err={boolRes.Error}");

            var prov = new PolylineEditing2D.EditProvenanceMap();
            prov.Record(rPolys[0].Handle, "boolean_subtract", boolRes.Outers[0], boolRes.Holes[0]);
            check(prov.TryGet(rPolys[0].Handle, out var rec) && rec.Operation == "boolean_subtract",
                "ProvenanceMap missing recorded source handle");

            var affDims = PolylineEditing2D.FindAffectedDimensions(reloaded.ModelSpace, new[] { rPolys[0].Handle });
            check(affDims.Count == 1 && affDims[0].LinkedEntityHandle == rPolys[0].Handle,
                $"Expected 1 affected dimension referencing outer contour, got {affDims.Count}");
        }
    }
}
