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
    internal static class KeyPointSnapTests
    {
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

        private static ACadSharp.Objects.SpatialFilter Filter(double x1, double y1, double x2, double y2)
        {
            var filter = new ACadSharp.Objects.SpatialFilter { Origin = XYZ.Zero, Normal = XYZ.AxisZ };
            filter.BoundaryPoints.Add(new XY(x1, y1));
            filter.BoundaryPoints.Add(new XY(x2, y2));
            return filter;
        }

        internal static void CheckSnaps(Action<bool, string> check)
        {
            var line = ItemOf(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
            var arc = ItemOf(new Arc { Center = new XYZ(0, 0, 0), Radius = 5, StartAngle = 0, EndAngle = PI });
            var circle = ItemOf(new Circle { Center = new XYZ(20, 0, 0), Radius = 5 });
            var fullOval = ItemOf(new Ellipse
            {
                Center = new XYZ(40, 0, 0),
                MajorAxisEndPoint = new XYZ(5, 0, 0),
                RadiusRatio = 0.4,
                StartParameter = 0,
                EndParameter = 2 * PI
            });

            var lineHits = EntitySnaps.KeyPoints(IndexOf(line), new XY(5, 0), 10);
            check(lineHits.Complete && lineHits.Candidates.Count == 3 &&
                lineHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Endpoint) == 2 &&
                lineHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint) == 1 &&
                GeometryMath2D.Distance(lineHits.Candidates[0].Point, new XY(5, 0)) < 1e-9 &&
                lineHits.ClosestCount == 1,
                $"Line keypoints mismatch: {lineHits.Candidates.Count}");

            var arcHits = EntitySnaps.KeyPoints(IndexOf(arc), new XY(0, 0), 10);
            check(arcHits.Complete && arcHits.Candidates.Count == 4 &&
                arcHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Endpoint) == 2 &&
                arcHits.Candidates.Single(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint).Point.Y == 5 &&
                arcHits.Candidates.Single(c => c.Kind == EntitySnaps.KeyPointKind.Center).Point.Equals(XY.Zero),
                $"Arc keypoints mismatch: {arcHits.Candidates.Count}");

            var circleHits = EntitySnaps.KeyPoints(IndexOf(circle, fullOval), new XY(30, 0), 20);
            check(circleHits.Complete && circleHits.Candidates.Count == 2 &&
                circleHits.Candidates.All(c => c.Kind == EntitySnaps.KeyPointKind.Center),
                "Full circle/ellipse must report Center only");

            // Closed LwPolyline with duplicate closing vertex & bulge segment
            var poly = new LwPolyline { IsClosed = true };
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 20)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(10, 20)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(10, 30)) { Bulge = 1 });
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 30)));
            poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 20)));
            var polyHits = EntitySnaps.KeyPoints(IndexOf(ItemOf(poly)), new XY(5, 25), 20);
            check(polyHits.Complete &&
                polyHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Endpoint) == 4 &&
                polyHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint) == 4 &&
                polyHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Center) == 1 &&
                GeometryMath2D.Distance(polyHits.Candidates.Single(c => c.Kind == EntitySnaps.KeyPointKind.Center).Point, new XY(5, 30)) < 1e-9 &&
                polyHits.Candidates.Any(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint && c.Segment == 2 &&
                    GeometryMath2D.Distance(c.Point, new XY(5, 35)) < 1e-9),
                $"Polyline keypoints mismatch: {polyHits.Candidates.Count}");

            // Closed 2-vertex circle polyline
            var polyCircle = new LwPolyline { IsClosed = true };
            polyCircle.Vertices.Add(new LwPolyline.Vertex(new XY(-10, 0)) { Bulge = 1 });
            polyCircle.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)) { Bulge = 1 });
            var pcHits = EntitySnaps.KeyPoints(IndexOf(ItemOf(polyCircle)), XY.Zero, 15);
            check(pcHits.Complete &&
                pcHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Endpoint) == 2 &&
                pcHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint) == 2 &&
                pcHits.Candidates.Count(c => c.Kind == EntitySnaps.KeyPointKind.Center) == 2,
                $"2-vertex bulge circle keypoints mismatch: {pcHits.Candidates.Count}");

            // Distant shallow arc center whose bbox is outside the query circle
            var farArc = ItemOf(new Arc { Center = XYZ.Zero, Radius = 100, StartAngle = 0, EndAngle = PI / 6 });
            var farCenter = EntitySnaps.KeyPoints(IndexOf(farArc), XY.Zero, 1.0, EntitySnaps.KeyPointKind.Center);
            check(farCenter.Complete && farCenter.Candidates.Count == 1 &&
                farCenter.Candidates[0].Kind == EntitySnaps.KeyPointKind.Center &&
                GeometryMath2D.Distance(farCenter.Candidates[0].Point, XY.Zero) < 1e-9,
                "Center of distant partial arc missed");

            // Tied ClosestCount
            var hLine = ItemOf(new Line(new XYZ(-10, 0, 0), new XYZ(10, 0, 0)));
            var vLine = ItemOf(new Line(new XYZ(0, -10, 0), new XYZ(0, 10, 0)));
            var tied = EntitySnaps.KeyPoints(IndexOf(hLine, vLine), XY.Zero, 15, EntitySnaps.KeyPointKind.Midpoint);
            check(tied.Complete && tied.Candidates.Count == 2 && tied.ClosestCount == 2,
                $"Tied midpoints: count={tied.Candidates.Count}, closest={tied.ClosestCount}");

            // XCLIP filtering: clip edges must NOT produce synthetic endpoints or midpoints
            var dummy = new BlockRecord("C");
            var clipMid = new SpatialClip(null, new Insert(dummy) { SpatialFilter = Filter(2, -2, 8, 2) }, Xform2D.Identity);
            var clippedLine = ItemOf(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
            check(clipMid.Apply(clippedLine), "Clip should keep interior span");
            var clMidHits = EntitySnaps.KeyPoints(IndexOf(clippedLine), new XY(5, 0), 10);
            check(clMidHits.Complete && clMidHits.Candidates.Count == 1 &&
                clMidHits.Candidates[0].Kind == EntitySnaps.KeyPointKind.Midpoint &&
                GeometryMath2D.Distance(clMidHits.Candidates[0].Point, new XY(5, 0)) < 1e-9,
                $"Clipped line synthesized false endpoints: {clMidHits.Candidates.Count}");

            var clipLeft = new SpatialClip(null, new Insert(dummy) { SpatialFilter = Filter(0, -2, 4, 2) }, Xform2D.Identity);
            var clippedLeftLine = ItemOf(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
            check(clipLeft.Apply(clippedLeftLine), "Clip should keep left span");
            var clLeftHits = EntitySnaps.KeyPoints(IndexOf(clippedLeftLine), new XY(2, 0), 10);
            check(clLeftHits.Complete && clLeftHits.Candidates.Count == 1 &&
                clLeftHits.Candidates[0].Kind == EntitySnaps.KeyPointKind.Endpoint &&
                GeometryMath2D.Distance(clLeftHits.Candidates[0].Point, XY.Zero) < 1e-9,
                $"Clipped left line exposed hidden midpoint or end: {clLeftHits.Candidates.Count}");

            var insHidden = new SpatialItem
            {
                Entity = new Insert(dummy) { InsertPoint = new XYZ(0, 0, 0) },
                WorldTransform = Xform2D.Identity,
                WorldBounds = new Box2D(-1, -1, 1, 1),
                Clip = clipMid
            };
            var insVisible = new SpatialItem
            {
                Entity = new Insert(dummy) { InsertPoint = new XYZ(5, 0, 0) },
                WorldTransform = Xform2D.Identity,
                WorldBounds = new Box2D(4, -1, 6, 1),
                Clip = clipMid
            };
            var insHits = EntitySnaps.KeyPoints(IndexOf(insHidden, insVisible), new XY(5, 0), 10, EntitySnaps.KeyPointKind.Insertion);
            check(insHits.Complete && insHits.Candidates.Count == 1 &&
                GeometryMath2D.Distance(insHits.Candidates[0].Point, new XY(5, 0)) < 1e-9,
                "Clipped insert point visibility mismatch");

            // Unsupported, truncated, cancelled, invalid
            var spline = new Spline();
            spline.ControlPoints.Add(new XYZ(0, 0, 0));
            spline.ControlPoints.Add(new XYZ(5, 5, 0));
            spline.ControlPoints.Add(new XYZ(10, 0, 0));
            var splItem = ItemOf(spline);
            var unsup = EntitySnaps.KeyPoints(IndexOf(splItem), new XY(5, 2), 10);
            check(!unsup.Complete && unsup.Unsupported == 1 && unsup.Candidates.Count == 0,
                "Spline must be flagged unsupported");

            var trunc = EntitySnaps.KeyPoints(IndexOf(line, arc), XY.Zero, 20, maxPieces: 1);
            check(trunc.Truncated && !trunc.Complete, "Truncation flag not set");

            bool cancelled = false;
            try { EntitySnaps.KeyPoints(IndexOf(line), XY.Zero, 20, cancellation: new CancellationToken(true)); }
            catch (OperationCanceledException) { cancelled = true; }
            check(cancelled, "Cancelled keypoint search did not throw");

            bool invalid = false;
            try { EntitySnaps.KeyPoints(IndexOf(line), XY.Zero, -1); }
            catch (ArgumentException) { invalid = true; }
            check(invalid, "Negative radius accepted in KeyPoints");
        }

        internal static void CheckEllipticMidpoints(Action<bool, string> check)
        {
            // Native 5:1 elliptic quadrant: arc-length midpoint must differ significantly from parametric midpoint.
            var oval = new Ellipse
            {
                Center = XYZ.Zero,
                MajorAxisEndPoint = new XYZ(10, 0, 0),
                RadiusRatio = 0.2,
                StartParameter = 0,
                EndParameter = PI * 0.5
            };
            var ovalCurve = VisibleCurve2D.Extract(oval, Xform2D.Identity).Single();
            var ovalMid = ovalCurve.Midpoint();
            var paramMid = ovalCurve.AtAngle(PI * 0.25);
            check(GeometryMath2D.Distance(ovalMid, paramMid) > 0.3,
                "Test sanity: 5:1 elliptic quadrant parametric midpoint should differ from arc-length midpoint");

            XY OracleMidpoint(VisibleCurve2D curve, out double totalLength)
            {
                const int steps = 16384;
                var lengths = new double[steps + 1];
                var prev = curve.A;
                for (int i = 1; i <= steps; i++)
                {
                    var cur = i == steps ? curve.B : curve.AtAngle(curve.Start + curve.Sweep * i / steps);
                    lengths[i] = lengths[i - 1] + GeometryMath2D.Distance(prev, cur);
                    prev = cur;
                }
                totalLength = lengths[steps];
                double half = 0.5 * totalLength;
                int idx = Array.BinarySearch(lengths, half);
                if (idx >= 0) return curve.AtAngle(curve.Start + curve.Sweep * idx / steps);
                int hi = ~idx;
                int lo = Max(0, hi - 1);
                double frac = (half - lengths[lo]) / Max(1e-18, lengths[hi] - lengths[lo]);
                double angle = curve.Start + curve.Sweep * (lo + frac) / steps;
                return curve.AtAngle(angle);
            }

            var oracleOval = OracleMidpoint(ovalCurve, out double ovalLen);
            check(GeometryMath2D.Distance(ovalMid, oracleOval) < 1e-6 * ovalLen,
                $"Native ellipse midpoint error: {GeometryMath2D.Distance(ovalMid, oracleOval)}");

            var rng = new Random(20261218);
            var arcEnt = new Arc { Center = new XYZ(1, -2, 0), Radius = 4, StartAngle = 0.3, EndAngle = 2.4 };
            var bulgePoly = new LwPolyline();
            bulgePoly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = -0.8 });
            bulgePoly.Vertices.Add(new LwPolyline.Vertex(new XY(8, 4)));

            for (int i = 0; i < 32; i++)
            {
                double ang = i * 0.21;
                double sx = (i % 2 == 0 ? -1 : 1) * (1.1 + rng.NextDouble() * 3.5);
                double sy = 0.6 + rng.NextDouble() * 2.8;
                double shear = (rng.NextDouble() - 0.5) * 0.9;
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
                foreach (Entity e in new Entity[] { arcEnt, bulgePoly })
                {
                    var curve = VisibleCurve2D.Extract(e, xf).Single();
                    var mid = curve.Midpoint();
                    var expected = OracleMidpoint(curve, out double totalLen);
                    double err = GeometryMath2D.Distance(mid, expected);
                    check(err < 1e-6 * totalLen,
                        $"Affine midpoint {i}/{e.GetType().Name}: err={err}, len={totalLen}");
                }
            }
        }

        internal static void CheckDocumentAndViewport(string root, Action<bool, string> check)
        {
            var doc = new CadDocument();
            var line = new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0));
            doc.ModelSpace.Entities.Add(line);

            var blk = new BlockRecord("KP_BLK");
            doc.BlockRecords.Add(blk);
            var blkPoly = new LwPolyline();
            blkPoly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = 1 });
            blkPoly.Vertices.Add(new LwPolyline.Vertex(new XY(4, 0)));
            blk.Entities.Add(blkPoly);

            // Mirror XScale=-2, InsertPoint=(40, 4) -> local (0,0)->(40,4), local (4,0)->(32,4), midpoint (2,-2)->(36,2), center (2,0)->(36,4).
            // Clip local [1, 5] x [-3, 3] -> world [30, 38] x [1, 7]: keeps (32,4) endpoint, (36,2) midpoint, (36,4) center, hides (40,4) endpoint and insert point.
            var clippedIns = new Insert(blk)
            {
                InsertPoint = new XYZ(40, 4, 0),
                XScale = -2,
                SpatialFilter = Filter(1, -3, 5, 3)
            };
            doc.ModelSpace.Entities.Add(clippedIns);

            var minsert = new Insert(blk)
            {
                InsertPoint = new XYZ(100, 0, 0),
                RowCount = 2,
                ColumnCount = 2,
                RowSpacing = 20,
                ColumnSpacing = 20
            };
            doc.ModelSpace.Entities.Add(minsert);

            // Viewport centered on ModelSpace (5, 5), ViewHeight=20, Width=10, Height=10 -> scale=0.5, Twist=90 deg, Paper Center=(50,40), PaperBounds=[45,55]x[35,45].
            // Line (0,0)->(10,0): (0,0) -> (52.5, 37.5), (5,0) -> (52.5, 40), (10,0) -> (52.5, 42.5) (all inside).
            // Clipped insert (16, 2) -> (51.5, 45.5) outside PaperBounds!
            var vp = new Viewport
            {
                Center = new XYZ(50, 40, 0),
                Width = 10,
                Height = 10,
                ViewTarget = new XYZ(5, 5, 0),
                ViewHeight = 20,
                TwistAngle = PI / 2
            };
            doc.PaperSpace.Entities.Add(vp);

            string path = Path.Combine(root, "keypoints_" + Guid.NewGuid().ToString("N") + ".dwg");
            DwgHelpers.SaveDocument(doc, path, overwriteExisting: false);
            byte[] bytes = File.ReadAllBytes(path);
            var reopened = DwgHelpers.LoadDocumentFromDisk(path, null);

            var modelSlice = new LayoutSlice { Name = "Model", Block = reopened.ModelSpace };
            var modelIndex = SpatialIndexer.BuildIndex(modelSlice, true, false, out _);
            var modelHits = EntitySnaps.KeyPoints(modelIndex, new XY(35, 3), 10);
            check(modelHits.Complete &&
                modelHits.Candidates.Any(c => c.Item.EntityHandle == blkPoly.Handle &&
                    c.Kind == EntitySnaps.KeyPointKind.Endpoint &&
                    GeometryMath2D.Distance(c.Point, new XY(32, 4)) < 1e-8) &&
                !modelHits.Candidates.Any(c => c.Item.EntityHandle == blkPoly.Handle &&
                    c.Kind == EntitySnaps.KeyPointKind.Endpoint &&
                    GeometryMath2D.Distance(c.Point, new XY(40, 4)) < 1e-8) &&
                modelHits.Candidates.Any(c => c.Item.EntityHandle == blkPoly.Handle &&
                    c.Kind == EntitySnaps.KeyPointKind.Midpoint &&
                    GeometryMath2D.Distance(c.Point, new XY(36, 2)) < 1e-8) &&
                modelHits.Candidates.Any(c => c.Item.EntityHandle == blkPoly.Handle &&
                    c.Kind == EntitySnaps.KeyPointKind.Center &&
                    GeometryMath2D.Distance(c.Point, new XY(36, 4)) < 1e-8),
                "ModelSpace clipped block keypoints mismatch");

            var minsertHits = EntitySnaps.KeyPoints(modelIndex, new XY(122, 20), 6, EntitySnaps.KeyPointKind.Endpoint | EntitySnaps.KeyPointKind.Center);
            check(minsertHits.Complete && minsertHits.Candidates.Any(c =>
                c.Item.InsertPath.Contains("[1,1]") && c.Kind == EntitySnaps.KeyPointKind.Center &&
                GeometryMath2D.Distance(c.Point, new XY(122, 20)) < 1e-8),
                "MINSERT keypoint occurrence path mismatch");

            var view = reopened.PaperSpace.Entities.OfType<Viewport>().Single(v => v.Handle == vp.Handle);
            var vpIndex = SpatialIndexer.BuildIndex(modelSlice, true, false, out _, viewport: view);
            var vpHits = EntitySnaps.KeyPoints(vpIndex, new XY(50, 40), 10);
            check(vpHits.Complete && vpHits.Candidates.Count == 3 &&
                vpHits.Candidates.All(c => c.ViewportHandle == vp.Handle && c.Item.EntityHandle == line.Handle) &&
                vpHits.Candidates.Any(c => c.Kind == EntitySnaps.KeyPointKind.Midpoint &&
                    GeometryMath2D.Distance(c.Point, new XY(52.5, 40)) < 1e-8 &&
                    GeometryMath2D.Distance(c.SourcePoint, new XY(5, 0)) < 1e-8),
                $"Viewport keypoints mismatch: count={vpHits.Candidates.Count}");

            check(bytes.SequenceEqual(File.ReadAllBytes(path)), "KeyPoint queries mutated source DWG");
        }
    }
}
