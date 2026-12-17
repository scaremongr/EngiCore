using System;
using System.IO;
using System.Linq;
using System.Threading;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Spatial;
using CSMath;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class PolylineSelfIntersectionTests
    {
        private static bool IsComplete(EntitySnaps.IntersectionResult r) => r.Complete;

        private static RTree2D<SpatialItem> IndexOf(params SpatialItem[] items)
        {
            var tree = new RTree2D<SpatialItem>();
            foreach (var item in items)
                tree.Insert(item.WorldBounds, item);
            return tree;
        }

        private static SpatialItem ItemOf(Entity entity, Xform2D? transform = null)
        {
            var xf = transform ?? Xform2D.Identity;
            return new SpatialItem
            {
                Entity = entity,
                WorldTransform = xf,
                WorldBounds = GeometryMath2D.ComputeEntityBounds(entity, xf)
            };
        }

        private static LwPolyline MakeLw(bool closed, params (double x, double y, double bulge)[] verts)
        {
            var pl = new LwPolyline { IsClosed = closed };
            foreach (var (x, y, bulge) in verts)
                pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y)) { Bulge = bulge });
            return pl;
        }

        private static Polyline2D MakeP2(bool closed, params (double x, double y, double bulge)[] verts)
        {
            var pl = new Polyline2D { IsClosed = closed };
            foreach (var (x, y, bulge) in verts)
                pl.Vertices.Add(new Vertex2D(new XYZ(x, y, 0)) { Bulge = bulge });
            return pl;
        }

        private static ACadSharp.Objects.SpatialFilter Filter(params XY[] points)
        {
            var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
            foreach (var p in points) filter.BoundaryPoints.Add(p);
            return filter;
        }

        internal static void CheckBasicAndClosed(Action<bool, string> check)
        {
            // 1. Open LwPolyline & Polyline2D bowtie self-crossing
            var lwBowtie = MakeLw(false, (0, 0, 0), (10, 10, 0), (10, 0, 0), (0, 10, 0));
            var p2Bowtie = MakeP2(false, (0, 0, 0), (10, 10, 0), (10, 0, 0), (0, 10, 0));
            foreach (Entity ent in new Entity[] { lwBowtie, p2Bowtie })
            {
                var item = ItemOf(ent);
                var hits = EntitySnaps.Intersections(IndexOf(item), new XY(5, 5), 10);
                check(IsComplete(hits) && hits.Points.Count == 1 && hits.Overlaps.Count == 0,
                    $"Open bowtie {ent.GetType().Name}: expected 1 point, got {hits.Points.Count}/{hits.Overlaps.Count}");
                var hit = hits.Points[0];
                check(ReferenceEquals(hit.A.Item, item) && ReferenceEquals(hit.B.Item, item) &&
                    hit.A.Segment == 0 && hit.B.Segment == 2 && !hit.Tangent &&
                    GeometryMath2D.Distance(hit.Point, new XY(5, 5)) < 1e-9,
                    $"Open bowtie {ent.GetType().Name}: wrong point or segments ({hit.A.Segment},{hit.B.Segment}) @ {hit.Point}");
            }

            // 2. Simple closed contours (including duplicate vertices and bulge circles) must have 0 self-intersections
            var closedRect = MakeLw(true, (0, 0, 0), (10, 0, 0), (10, 5, 0), (0, 5, 0));
            var closedCircle = MakeLw(true, (-10, 0, 1), (10, 0, 1));
            var closedDShape = MakeLw(true, (0, -5, 0), (0, 5, -1));
            var closedDupVerts = MakeLw(true, (0, 0, 0), (10, 0, 0), (10, 0, 0), (5, 8, 0), (0, 0, 0));
            var closedP2 = MakeP2(true, (0, 0, 0), (10, 0, 1), (10, 10, 0), (0, 10, 0));
            foreach (Entity ent in new Entity[] { closedRect, closedCircle, closedDShape, closedDupVerts, closedP2 })
            {
                var hits = EntitySnaps.Intersections(IndexOf(ItemOf(ent)), XY.Zero, 50);
                check(IsComplete(hits) && hits.Points.Count == 0 && hits.Overlaps.Count == 0,
                    $"Simple closed contour reported false self-intersection: {hits.Points.Count}/{hits.Overlaps.Count}");
            }

            // 3. Closed self-intersecting bowtie (4 segments, wrap-around vertices excluded, only 0x2 kept)
            var closedBowtie = MakeLw(true, (0, 0, 0), (10, 10, 0), (10, 0, 0), (0, 10, 0));
            var closedBowtieHits = EntitySnaps.Intersections(IndexOf(ItemOf(closedBowtie)), XY.Zero, 30);
            check(IsComplete(closedBowtieHits) && closedBowtieHits.Points.Count == 1 && closedBowtieHits.Overlaps.Count == 0 &&
                closedBowtieHits.Points[0].A.Segment == 0 && closedBowtieHits.Points[0].B.Segment == 2 &&
                GeometryMath2D.Distance(closedBowtieHits.Points[0].Point, new XY(5, 5)) < 1e-9,
                $"Closed bowtie: got {closedBowtieHits.Points.Count} hits");

            // 4. Closed figure-8 pinch vertex (V0 == V3 == (0,0)): excludes adjacent (5,0) and (2,3),
            //    but keeps all 4 non-adjacent pairs meeting at (0,0): (0,2), (0,3), (2,5), (3,5).
            var pinch8 = MakeLw(true,
                (0, 0, 0), (-5, 5, 0), (-5, -5, 0),
                (0, 0, 0), (5, 5, 0), (5, -5, 0));
            var pinchHits = EntitySnaps.Intersections(IndexOf(ItemOf(pinch8)), XY.Zero, 10);
            var pinchPairs = pinchHits.Points.Select(p => (p.A.Segment, p.B.Segment)).OrderBy(t => t).ToArray();
            check(IsComplete(pinchHits) && pinchHits.Overlaps.Count == 0 && pinchPairs.Length == 4 &&
                pinchPairs[0] == (0, 2) && pinchPairs[1] == (0, 3) &&
                pinchPairs[2] == (2, 5) && pinchPairs[3] == (3, 5) &&
                pinchHits.Points.All(p => GeometryMath2D.Distance(p.Point, XY.Zero) < 1e-9),
                $"Closed figure-8 pinch: expected 4 non-adjacent pairs, got {pinchPairs.Length}");

            // 5. Open polyline returning to V0 must report non-adjacent closure contact (0, 2)
            var openReturned = MakeLw(false, (0, 0, 0), (10, 0, 0), (5, 8, 0), (0, 0, 0));
            var openRetHits = EntitySnaps.Intersections(IndexOf(ItemOf(openReturned)), XY.Zero, 20);
            check(IsComplete(openRetHits) && openRetHits.Points.Count == 1 &&
                openRetHits.Points[0].A.Segment == 0 && openRetHits.Points[0].B.Segment == 2 &&
                GeometryMath2D.Distance(openRetHits.Points[0].Point, XY.Zero) < 1e-9,
                "Open polyline returning to V0 lost non-adjacent closure point");

            // 6. Adjacent collinear continuation vs fold-back (straight & bulge)
            var collinearCont = MakeLw(false, (0, 0, 0), (10, 0, 0), (20, 0, 0));
            var colHits = EntitySnaps.Intersections(IndexOf(ItemOf(collinearCont)), new XY(10, 0), 20);
            check(IsComplete(colHits) && colHits.Points.Count == 0 && colHits.Overlaps.Count == 0,
                "Adjacent collinear continuation produced false contact");

            var foldLine = MakeLw(false, (0, 0, 0), (10, 0, 0), (4, 0, 0));
            var foldHits = EntitySnaps.Intersections(IndexOf(ItemOf(foldLine)), new XY(7, 0), 2);
            check(IsComplete(foldHits) && foldHits.Points.Count == 0 && foldHits.Overlaps.Count == 1 &&
                foldHits.Overlaps[0].A.Segment == 0 && foldHits.Overlaps[0].B.Segment == 1,
                $"Straight fold-back: points={foldHits.Points.Count}, overlaps={foldHits.Overlaps.Count}");
            check(EntitySnaps.Intersections(IndexOf(ItemOf(foldLine)), new XY(2, 0), 1).Overlaps.Count == 0,
                "Fold-back overlap reported outside query circle");

            var foldArc = MakeLw(false, (0, 0, 1), (10, 0, -1), (0, 0, 0));
            var foldArcHits = EntitySnaps.Intersections(IndexOf(ItemOf(foldArc)), new XY(5, -5), 1);
            check(IsComplete(foldArcHits) && foldArcHits.Points.Count == 0 && foldArcHits.Overlaps.Count == 1,
                $"Arc fold-back: points={foldArcHits.Points.Count}, overlaps={foldArcHits.Overlaps.Count}");

            // 7. Adjacent line + major bulge arc: excludes shared vertex (10,0), preserves additional crossing (2.5,0)
            var lineMajorBulge = MakeLw(false, (0, 0, 0), (10, 0, -2), (10, 10, 0));
            var lmbHits = EntitySnaps.Intersections(IndexOf(ItemOf(lineMajorBulge)), new XY(5, 0), 10);
            check(IsComplete(lmbHits) && lmbHits.Points.Count == 1 && lmbHits.Overlaps.Count == 0 &&
                lmbHits.Points[0].A.Segment == 0 && lmbHits.Points[0].B.Segment == 1 && !lmbHits.Points[0].Tangent &&
                GeometryMath2D.Distance(lmbHits.Points[0].Point, new XY(2.5, 0)) < 1e-9,
                $"Line+major bulge: got {lmbHits.Points.Count} hits");

            // 8. Adjacent bulge arc + bulge arc: circles (-3,0) R=5 and (3,0) R=5 meet at (0,-4) and cross at (0,4)
            double goldenNeg = -(1.0 + Sqrt(5.0)) * 0.5;
            var arcArc = MakeLw(false, (-8, 0, goldenNeg), (0, -4, goldenNeg), (8, 0, 0));
            var aaHits = EntitySnaps.Intersections(IndexOf(ItemOf(arcArc)), XY.Zero, 10);
            check(IsComplete(aaHits) && aaHits.Points.Count == 1 && aaHits.Overlaps.Count == 0 &&
                aaHits.Points[0].A.Segment == 0 && aaHits.Points[0].B.Segment == 1 && !aaHits.Points[0].Tangent &&
                GeometryMath2D.Distance(aaHits.Points[0].Point, new XY(0, 4)) < 1e-9,
                $"Adjacent bulge+bulge: got {aaHits.Points.Count} hits");

            // 9. Smooth tangent line-to-arc and arc-to-arc joins: 0 points, 0 overlaps
            var smooth = MakeLw(false, (0, 0, 0), (10, 0, 1), (10, 10, -1), (10, 20, 0));
            var smoothHits = EntitySnaps.Intersections(IndexOf(ItemOf(smooth)), new XY(10, 10), 25);
            check(IsComplete(smoothHits) && smoothHits.Points.Count == 0 && smoothHits.Overlaps.Count == 0,
                $"Smooth tangent join produced {smoothHits.Points.Count} phantom points");

            // 10. Non-adjacent tangencies: line-to-bulge and bulge-to-bulge
            var lineTanBulge = MakeLw(false, (0, 0, 0), (10, 0, 0), (10, -5, 0), (0, -5, -1), (10, -5, 0));
            var ltbHits = EntitySnaps.Intersections(IndexOf(ItemOf(lineTanBulge)), new XY(5, 0), 2);
            check(IsComplete(ltbHits) && ltbHits.Points.Count == 1 && ltbHits.Points[0].Tangent &&
                ltbHits.Points[0].A.Segment == 0 && ltbHits.Points[0].B.Segment == 3 &&
                GeometryMath2D.Distance(ltbHits.Points[0].Point, new XY(5, 0)) < 1e-9,
                $"Non-adjacent line-bulge tangency: got {ltbHits.Points.Count}");

            var bulgeTanBulge = MakeLw(false,
                (0, 5, 1), (10, 5, 0), (10, -5, 0), (0, -5, -1), (10, -5, 0));
            var btbHits = EntitySnaps.Intersections(IndexOf(ItemOf(bulgeTanBulge)), new XY(5, 0), 2);
            check(IsComplete(btbHits) && btbHits.Points.Count == 1 && btbHits.Points[0].Tangent &&
                btbHits.Points[0].A.Segment == 0 && btbHits.Points[0].B.Segment == 3 &&
                GeometryMath2D.Distance(btbHits.Points[0].Point, new XY(5, 0)) < 1e-9,
                $"Non-adjacent bulge-bulge tangency: got {btbHits.Points.Count}");

            // 11. Adjacent coincident arcs wrapping > 360 degrees
            var arcWrap = MakeLw(false, (5, 0, 1), (-5, 0, 1 + Sqrt(2)), (0, 5, 0));
            var awHits = EntitySnaps.Intersections(IndexOf(ItemOf(arcWrap)), new XY(5 * Cos(PI / 4), 5 * Sin(PI / 4)), 1);
            check(IsComplete(awHits) && awHits.Points.Count == 0 && awHits.Overlaps.Count == 1 &&
                awHits.Overlaps[0].A.Segment == 0 && awHits.Overlaps[0].B.Segment == 1,
                $"Adjacent wrapping arcs: points={awHits.Points.Count}, overlaps={awHits.Overlaps.Count}");

            // 12. Non-adjacent overlap on closed polyline
            var nonAdjOverlap = MakeLw(true, (0, 0, 0), (10, 0, 0), (10, 4, 0), (8, 0, 0), (2, 0, 0), (0, 4, 0));
            var naoHits = EntitySnaps.Intersections(IndexOf(ItemOf(nonAdjOverlap)), new XY(5, 0), 1);
            check(IsComplete(naoHits) && naoHits.Points.Count == 0 && naoHits.Overlaps.Count == 1 &&
                naoHits.Overlaps[0].A.Segment == 0 && naoHits.Overlaps[0].B.Segment == 3,
                $"Non-adjacent overlap: points={naoHits.Points.Count}, overlaps={naoHits.Overlaps.Count}");
        }

        internal static void CheckAffineAndClips(Action<bool, string> check)
        {
            // Independent affine oracle across 64 transforms with reflection, rotation, nonuniform scale, shear,
            // and survey-scale translation.
            var rng = new Random(20261217);
            var mixedPoly = MakeLw(false,
                (-10, 0, 0),   // 0: straight (-10,0)->(10,0)
                (10, 0, 1),    // 1: smooth CCW semicircle (10,0)->(10,10)
                (10, 10, 0),   // 2: (10,10)->(10,20)
                (10, 20, 0),   // 3: (10,20)->(-2,20)
                (-2, 20, 0),   // 4: (-2,20)->(-2,-5) -> crosses seg 0 at (-2,0)
                (-2, -5, 0),   // 5: (-2,-5)->(0,-5)
                (0, -5, -1),   // 6: (0,-5)->(10,-5) bulge=-1 -> tangent to seg 0 at (5,0)
                (10, -5, 0));
            var lmbPoly = MakeLw(false, (0, 0, 0), (10, 0, -2), (10, 10, 0));
            double goldenNeg = -(1.0 + Sqrt(5.0)) * 0.5;
            var aaPoly = MakeLw(false, (-8, 0, goldenNeg), (0, -4, goldenNeg), (8, 0, 0));
            var foldPoly = MakeLw(false, (0, 0, 0), (10, 0, 0), (4, 0, 0));

            for (int i = 0; i < 64; i++)
            {
                double ang = i * 0.19;
                double sx = (i % 2 == 0 ? -1 : 1) * (1.2 + rng.NextDouble() * 3.0);
                double sy = 0.7 + rng.NextDouble() * 2.5;
                double shear = (rng.NextDouble() - 0.5) * 0.8;
                double c = Cos(ang), s = Sin(ang);
                var xf = new Xform2D
                {
                    M11 = c * sx - s * shear,
                    M12 = -s * sy,
                    M21 = s * sx + c * shear,
                    M22 = c * sy,
                    Dx = 123456.78,
                    Dy = -456789.01
                };
                double radius = 120;
                var center = xf.Apply(XY.Zero);

                var mixedHits = EntitySnaps.Intersections(IndexOf(ItemOf(mixedPoly, xf)), center, radius);
                check(IsComplete(mixedHits) && mixedHits.Overlaps.Count == 0 && mixedHits.Points.Count == 2,
                    $"Affine mixed {i}: got {mixedHits.Points.Count} pts, {mixedHits.Overlaps.Count} overlaps, unsupported={mixedHits.Unsupported}");
                var crossHit = mixedHits.Points.Single(p => !p.Tangent);
                var tanHit = mixedHits.Points.Single(p => p.Tangent);
                check(crossHit.A.Segment == 0 && crossHit.B.Segment == 4 &&
                    GeometryMath2D.Distance(crossHit.Point, xf.Apply(-2, 0)) < 1e-7,
                    $"Affine mixed {i}: crossing mismatch");
                check(tanHit.A.Segment == 0 && tanHit.B.Segment == 6 &&
                    GeometryMath2D.Distance(tanHit.Point, xf.Apply(5, 0)) < 1e-7,
                    $"Affine mixed {i}: tangency mismatch");

                var lmbHits = EntitySnaps.Intersections(IndexOf(ItemOf(lmbPoly, xf)), center, radius);
                check(IsComplete(lmbHits) && lmbHits.Points.Count == 1 && !lmbHits.Points[0].Tangent &&
                    lmbHits.Points[0].A.Segment == 0 && lmbHits.Points[0].B.Segment == 1 &&
                    GeometryMath2D.Distance(lmbHits.Points[0].Point, xf.Apply(2.5, 0)) < 1e-7,
                    $"Affine line+bulge {i}: got {lmbHits.Points.Count}");

                var aaHits = EntitySnaps.Intersections(IndexOf(ItemOf(aaPoly, xf)), center, radius);
                check(IsComplete(aaHits) && aaHits.Points.Count == 1 && !aaHits.Points[0].Tangent &&
                    aaHits.Points[0].A.Segment == 0 && aaHits.Points[0].B.Segment == 1 &&
                    GeometryMath2D.Distance(aaHits.Points[0].Point, xf.Apply(0, 4)) < 1e-7,
                    $"Affine bulge+bulge {i}: got {aaHits.Points.Count}");

                var foldHits = EntitySnaps.Intersections(IndexOf(ItemOf(foldPoly, xf)), xf.Apply(7, 0), 1.0);
                check(IsComplete(foldHits) && foldHits.Points.Count == 0 && foldHits.Overlaps.Count == 1 &&
                    foldHits.Overlaps[0].A.Segment == 0 && foldHits.Overlaps[0].B.Segment == 1,
                    $"Affine fold {i}: points={foldHits.Points.Count}, overlaps={foldHits.Overlaps.Count}");
            }

            // XCLIP tests
            var dummy = new BlockRecord("X");
            // Polyline with 2 crossings: (5,5) from segs 1x3 and (25,5) from segs 7x9; earlier seg 0 and bridge segs are outside clip.
            var twoCross = MakeLw(false,
                (-10, 0, 0), (0, 0, 0), (10, 10, 0), (10, 0, 0), (0, 10, 0),
                (0, 12, 0), (20, 12, 0), (20, 0, 0), (30, 10, 0), (30, 0, 0), (20, 10, 0));
            var clipLeft = new SpatialClip(null, new Insert(dummy) { SpatialFilter = Filter(new XY(2, 2), new XY(15, 8)) }, Xform2D.Identity);
            var itemLeft = ItemOf(twoCross);
            check(clipLeft.Apply(itemLeft), "Clip should keep left crossing");
            var leftHits = EntitySnaps.Intersections(IndexOf(itemLeft), new XY(10, 5), 30);
            check(IsComplete(leftHits) && leftHits.Points.Count == 1 &&
                leftHits.Points[0].A.Segment == 1 && leftHits.Points[0].B.Segment == 3 &&
                GeometryMath2D.Distance(leftHits.Points[0].Point, new XY(5, 5)) < 1e-9,
                $"XCLIP left crossing: count={leftHits.Points.Count}");

            // Boundary contact: crossing right on XCLIP edge x=5
            var clipBoundary = new SpatialClip(null, new Insert(dummy) { SpatialFilter = Filter(new XY(5, 2), new XY(15, 8)) }, Xform2D.Identity);
            var itemBoundary = ItemOf(twoCross);
            check(clipBoundary.Apply(itemBoundary), "Clip should keep boundary crossing");
            var bndHits = EntitySnaps.Intersections(IndexOf(itemBoundary), new XY(5, 5), 5);
            check(IsComplete(bndHits) && bndHits.Points.Count == 1 &&
                GeometryMath2D.Distance(bndHits.Points[0].Point, new XY(5, 5)) < 1e-9,
                "XCLIP boundary crossing lost");

            // Concave U-clip splitting segment 0 into 2 visible pieces [1,3] and [7,9], crossed by segments 2 and 4
            var uSplit = MakeLw(false,
                (0, 0, 0), (10, 0, 0), (10, -2, 0), (8, 2, 0), (3, -2, 0), (2, 2, 0));
            var uClip = new SpatialClip(null, new Insert(dummy)
            {
                SpatialFilter = Filter(new XY(1, -1), new XY(9, -1), new XY(9, 1), new XY(7, 1),
                    new XY(7, -0.5), new XY(3, -0.5), new XY(3, 1), new XY(1, 1))
            }, Xform2D.Identity);
            var uItem = ItemOf(uSplit);
            check(uClip.Apply(uItem) && uItem.SourceSegments.Count(s => s == 0) == 2,
                "Concave clip did not split segment 0 into 2 pieces");
            var uHits = EntitySnaps.Intersections(IndexOf(uItem), new XY(5, 0), 10);
            check(IsComplete(uHits) && uHits.Points.Count == 2 &&
                uHits.Points.Any(p => p.A.Segment == 0 && p.B.Segment == 2 && GeometryMath2D.Distance(p.Point, new XY(9, 0)) < 1e-9) &&
                uHits.Points.Any(p => p.A.Segment == 0 && p.B.Segment == 4 && GeometryMath2D.Distance(p.Point, new XY(2.5, 0)) < 1e-9),
                $"Concave XCLIP split crossings: count={uHits.Points.Count}");

            // Adjacent line+bulge where shared vertex (10,0) is clipped away, secondary crossing (2.5,0) stays inside clip
            var lmbClipItem = ItemOf(MakeLw(false, (0, 0, 0), (10, 0, -2), (10, 10, 0)));
            var clipSec = new SpatialClip(null, new Insert(dummy) { SpatialFilter = Filter(new XY(0, -5), new XY(6, 5)) }, Xform2D.Identity);
            check(clipSec.Apply(lmbClipItem), "Clipped secondary crossing missing");
            var lmbClipHits = EntitySnaps.Intersections(IndexOf(lmbClipItem), new XY(2.5, 0), 5);
            check(IsComplete(lmbClipHits) && lmbClipHits.Points.Count == 1 &&
                lmbClipHits.Points[0].A.Segment == 0 && lmbClipHits.Points[0].B.Segment == 1 &&
                GeometryMath2D.Distance(lmbClipHits.Points[0].Point, new XY(2.5, 0)) < 1e-9,
                "Clipped adjacent line+bulge secondary crossing failed");
        }

        internal static void CheckDocumentAndScale(string root, Action<bool, string> check)
        {
            // 1. DWG roundtrip with ModelSpace LwPolyline, Polyline2D, mirrored/clipped Insert, and PaperSpace Viewport
            var doc = new CadDocument();
            var modelLw = MakeLw(false, (0, 0, 0), (10, 0, -2), (10, 10, 0));
            doc.ModelSpace.Entities.Add(modelLw);

            var modelP2 = MakeP2(true, (20, 0, 0), (30, 10, 0), (30, 0, 0), (20, 10, 0));
            doc.ModelSpace.Entities.Add(modelP2);

            var blk = new BlockRecord("SELF_BLOCK");
            doc.BlockRecords.Add(blk);
            var blkPoly = MakeLw(false, (0, 0, 0), (10, 10, 0), (10, 0, 0), (0, 10, 0));
            blk.Entities.Add(blkPoly);
            // Mirror XScale=-2, YScale=1, InsertPoint=(100, 0) -> local (5,5) maps to (90,5).
            // Clip local [2,8]x[2,8] -> world [84,96]x[2,8], keeping (90,5) and clipping vertices.
            doc.ModelSpace.Entities.Add(new Insert(blk)
            {
                InsertPoint = new XYZ(100, 0, 0),
                XScale = -2,
                SpatialFilter = Filter(new XY(2, 2), new XY(8, 2), new XY(8, 8), new XY(2, 8))
            });

            // Twisted viewport in PaperSpace looking at ModelSpace (25, 5), scale 1:2, twist 90 deg, width 8, height 8 -> paper [46,54]x[36,44]
            var vp = new Viewport
            {
                Center = new XYZ(50, 40, 0),
                Width = 8,
                Height = 8,
                ViewTarget = new XYZ(25, 5, 0),
                ViewHeight = 16,
                TwistAngle = PI / 2
            };
            doc.PaperSpace.Entities.Add(vp);

            string path = Path.Combine(root, "self_cross_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            byte[] savedBytes = File.ReadAllBytes(path);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);

            var modelSlice = new LayoutSlice { Name = "Model", Block = reopened.ModelSpace };
            var modelIndex = SpatialIndexer.BuildIndex(modelSlice, true, false, out _);
            var modelHits = EntitySnaps.Intersections(modelIndex, new XY(50, 5), 60);
            check(IsComplete(modelHits) && modelHits.Points.Count == 3,
                $"DWG model self-intersections: expected 3, got {modelHits.Points.Count}, unsupported={modelHits.Unsupported}");
            check(modelHits.Points.Any(p => p.A.Item.EntityHandle == modelLw.Handle && p.A.Segment == 0 && p.B.Segment == 1 &&
                    GeometryMath2D.Distance(p.Point, new XY(2.5, 0)) < 1e-8) &&
                modelHits.Points.Any(p => p.A.Item.EntityHandle == modelP2.Handle && p.A.Segment == 0 && p.B.Segment == 2 &&
                    GeometryMath2D.Distance(p.Point, new XY(25, 5)) < 1e-8) &&
                modelHits.Points.Any(p => p.A.Item.EntityHandle == blkPoly.Handle && !string.IsNullOrEmpty(p.A.Item.InsertPath) &&
                    p.A.Segment == 0 && p.B.Segment == 2 && GeometryMath2D.Distance(p.Point, new XY(90, 5)) < 1e-8),
                "DWG self-intersection source handles, insert paths or segments mismatch");

            var view = reopened.PaperSpace.Entities.OfType<Viewport>().Single(v => v.Handle == vp.Handle);
            var vpIndex = SpatialIndexer.BuildIndex(modelSlice, true, false, out _, viewport: view);
            var vpHits = EntitySnaps.Intersections(vpIndex, new XY(50, 40), 10);
            // Only modelP2 crossing (25,5) -> paper (50,40) is inside the viewport [46,54]x[36,44];
            // modelLw (2.5,0) and blkPoly (90,5) lie outside the viewport and must be excluded.
            check(IsComplete(vpHits) && vpHits.Points.Count == 1 &&
                vpHits.Points[0].A.Item.View?.Handle == vp.Handle &&
                vpHits.Points[0].A.Item.EntityHandle == modelP2.Handle &&
                GeometryMath2D.Distance(vpHits.Points[0].Point, new XY(50, 40)) < 1e-8,
                $"Viewport self-intersection: count={vpHits.Points.Count}");

            // 2. Large 5000-segment polyline performance + linear R-tree scaling
            var huge = new LwPolyline { IsClosed = false };
            for (int i = 0; i < 4996; i++)
                huge.Vertices.Add(new LwPolyline.Vertex(new XY(i * 10.0, (i % 2 == 0) ? 0.0 : 4.0)));
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(49960, -10)));
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(15, -10)));
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(15, 15)));     // seg 4997 crosses seg 1 at (15, 2)
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(1005, 15)));
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(1005, 6)) { Bulge = -0.5 }); // seg 4999? wait: 4998=(15,15)->(1005,15), 4999=(1005,15)->(1005,6), 5000=(1005,6)->(1005,-2)
            huge.Vertices.RemoveAt(huge.Vertices.Count - 1);
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(1005, 6)));
            huge.Vertices.Add(new LwPolyline.Vertex(new XY(1005, -2)));
            huge.Vertices[huge.Vertices.Count - 2].Bulge = -0.5;          // seg 5000 crosses seg 100

            var hugeIdx = IndexOf(ItemOf(huge));
            var localHuge = EntitySnaps.Intersections(hugeIdx, new XY(15, 2), 3);
            check(IsComplete(localHuge) && localHuge.Points.Count == 1 && localHuge.TestedPairs < 100 &&
                localHuge.Points[0].A.Segment == 1 && localHuge.Points[0].B.Segment == 4997 &&
                GeometryMath2D.Distance(localHuge.Points[0].Point, new XY(15, 2)) < 1e-9,
                $"Large local query: count={localHuge.Points.Count}, pairs={localHuge.TestedPairs}");

            var globalHuge = EntitySnaps.Intersections(hugeIdx, new XY(25000, 0), 30000);
            check(IsComplete(globalHuge) && globalHuge.Points.Count == 2 && globalHuge.TestedPairs < 15000 &&
                globalHuge.Points.Any(p => p.A.Segment == 1 && p.B.Segment == 4997) &&
                globalHuge.Points.Any(p => p.A.Segment == 100 && p.B.Segment == 5000),
                $"Large global query: count={globalHuge.Points.Count}, pairs={globalHuge.TestedPairs}");

            // 3. Limits, cancellation, invalid arguments, and DWG immutability
            var tinyPairCap = EntitySnaps.Intersections(modelIndex, new XY(50, 5), 60, maxPairs: 1);
            var tinyPieceCap = EntitySnaps.Intersections(modelIndex, new XY(50, 5), 60, maxPieces: 2);
            check(tinyPairCap.Truncated && !IsComplete(tinyPairCap) &&
                tinyPieceCap.Truncated && !IsComplete(tinyPieceCap),
                "Truncation flags not set on tight search limits");

            bool cancelled = false;
            try { EntitySnaps.Intersections(modelIndex, XY.Zero, 100, cancellation: new CancellationToken(true)); }
            catch (OperationCanceledException) { cancelled = true; }
            check(cancelled, "Cancelled search did not throw OperationCanceledException");

            bool invalidRejected = false;
            try { EntitySnaps.Intersections(modelIndex, XY.Zero, -1); }
            catch (ArgumentException) { invalidRejected = true; }
            check(invalidRejected, "Negative radius accepted");

            check(savedBytes.SequenceEqual(File.ReadAllBytes(path)), "Self-intersection queries mutated DWG bytes");
        }
    }
}
