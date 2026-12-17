using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Core;
using CSMath;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class Cad3DBoundaryTests
    {
        public static void CheckBoundaryMatrix(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad16_3d_" + Guid.NewGuid().ToString("N"))).FullName;
            string flatDwg = Path.Combine(dir, "flat_2d.dwg");
            string mixed3DDwg = Path.Combine(dir, "mixed_3d.dwg");

            // 1. Pure 2D drawing -> SafeFor2DMutation == true
            var doc2D = new CadDocument();
            doc2D.ModelSpace.Entities.Add(new Line(XYZ.Zero, new XYZ(100, 0, 0)));
            doc2D.ModelSpace.Entities.Add(new Circle { Center = new XYZ(50, 50, 0), Radius = 20 });
            DwgHelpers.SaveDocument(doc2D, flatDwg, overwriteExisting: false);
            var rep2D = Dwg3DBoundaryInspector.Inspect(DwgHelpers.LoadDocumentFromDisk(flatDwg, null));
            check(rep2D.SafeFor2DMutation && !rep2D.Has3DGeometry && rep2D.RefusalReasons.Count == 0,
                $"CAD16 pure 2D document must be safe for 2D mutation: reasons={string.Join(";", rep2D.RefusalReasons)}");

            // 2. 3D + elevated Z + tilted UCS normal -> Z preserved verbatim, SafeFor2DMutation == false
            var doc3D = new CadDocument();
            doc3D.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 12.5), new XYZ(100, 0, 37.25)));

            var elevPoly = new LwPolyline { Elevation = 5.5, IsClosed = false };
            elevPoly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 10)));
            elevPoly.Vertices.Add(new LwPolyline.Vertex(new XY(40, 10)));
            doc3D.ModelSpace.Entities.Add(elevPoly);

            var p3d = new Polyline3D();
            p3d.Vertices.Add(new Vertex3D(new XYZ(0, 0, 10.0)));
            p3d.Vertices.Add(new Vertex3D(new XYZ(25, 15, 25.5)));
            p3d.Vertices.Add(new Vertex3D(new XYZ(50, 0, 42.0)));
            doc3D.ModelSpace.Entities.Add(p3d);

            var f3d = new Face3D
            {
                FirstCorner = new XYZ(10, 10, 2.0),
                SecondCorner = new XYZ(20, 10, 2.0),
                ThirdCorner = new XYZ(20, 20, 8.5),
                FourthCorner = new XYZ(10, 20, 8.5)
            };
            doc3D.ModelSpace.Entities.Add(f3d);

            doc3D.ModelSpace.Entities.Add(new Circle
            {
                Center = new XYZ(50, 50, 10),
                Radius = 15,
                Normal = new XYZ(0, 1, 0)
            });

            DwgHelpers.SaveDocument(doc3D, mixed3DDwg, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(mixed3DDwg, null);

            // Verify exact Z coordinate preservation (no silent flattening!)
            var rLine = reopened.ModelSpace.Entities.OfType<Line>().Single();
            var rLw = reopened.ModelSpace.Entities.OfType<LwPolyline>().Single();
            var rP3 = reopened.ModelSpace.Entities.OfType<Polyline3D>().Single();
            var rF3 = reopened.ModelSpace.Entities.OfType<Face3D>().Single();

            check(Abs(rLine.StartPoint.Z - 12.5) < 1e-6 && Abs(rLine.EndPoint.Z - 37.25) < 1e-6 &&
                  Abs(rLw.Elevation - 5.5) < 1e-6 &&
                  Abs(rP3.Vertices.Last().Location.Z - 42.0) < 1e-6 &&
                  Abs(rF3.ThirdCorner.Z - 8.5) < 1e-6,
                "CAD16 3D Z coordinates were silently flattened or altered during DWG roundtrip");

            var rep3D = Dwg3DBoundaryInspector.Inspect(reopened);
            check(!rep3D.SafeFor2DMutation && rep3D.Has3DGeometry &&
                  rep3D.Polyline3DCount == 1 && rep3D.Face3DCount == 1 &&
                  rep3D.TiltedNormalCount == 1 && rep3D.NonZeroZCount >= 4 &&
                  rep3D.RefusalReasons.Count >= 3,
                $"CAD16 3D classification mismatch: p3={rep3D.Polyline3DCount}, f3={rep3D.Face3DCount}, tilt={rep3D.TiltedNormalCount}, z={rep3D.NonZeroZCount}");
        }
    }
}
