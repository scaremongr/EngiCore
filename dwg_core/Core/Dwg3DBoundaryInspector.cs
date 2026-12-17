using System;
using System.Collections.Generic;
using ACadSharp;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Core
{
    internal sealed class Cad3DBoundaryReport
    {
        public int NonZeroZCount;
        public int TiltedNormalCount;
        public int Polyline3DCount;
        public int Face3DCount;
        public int MeshCount;
        public int Acis3DCount;
        public int ProxyCount;
        public bool Has3DGeometry;
        public bool SafeFor2DMutation;
        public List<string> RefusalReasons = new List<string>();
        public Dictionary<string, int> EntityTypeMatrix = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
    }

    /// <summary>
    /// CAD16 3D boundary inspector: classifies Z elevations, tilted UCS/extrusion normals,
    /// 3D polylines/faces/meshes, ACIS solids/surfaces, and proxy objects without silently flattening 3D data.
    /// </summary>
    internal static class Dwg3DBoundaryInspector
    {
        private const double ZeroTol = 1e-6;

        public static Cad3DBoundaryReport Inspect(CadDocument doc)
        {
            var rep = new Cad3DBoundaryReport();
            if (doc == null)
            {
                rep.SafeFor2DMutation = false;
                rep.RefusalReasons.Add("Документ отсутствует.");
                return rep;
            }

            var proxies = DwgHelpers.DetectProxies(doc);
            rep.ProxyCount = proxies.ProxyEntityCount + proxies.UnknownEntityCount + proxies.ComplexTableCount;

            void CountType(string name)
            {
                rep.EntityTypeMatrix.TryGetValue(name, out int cur);
                rep.EntityTypeMatrix[name] = cur + 1;
            }

            bool IsTiltedNormal(XYZ n)
            {
                // World XY normal is (0,0,1); allow flipped mirrored normal (0,0,-1) unless tilted out of XY plane
                return Math.Abs(n.X) > ZeroTol || Math.Abs(n.Y) > ZeroTol;
            }

            var visitedBlocks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            void ScanEntities(IEnumerable<Entity> entities)
            {
                if (entities == null) return;
                foreach (var ent in entities)
                {
                    if (ent == null) continue;
                    CountType(ent.GetType().Name);

                    switch (ent)
                    {
                        case Polyline3D p3:
                            rep.Polyline3DCount++;
                            if (p3.Vertices != null)
                            {
                                foreach (var v in p3.Vertices)
                                {
                                    if (Math.Abs(v.Location.Z) > ZeroTol) { rep.NonZeroZCount++; break; }
                                }
                            }
                            break;
                        case Face3D f3:
                            rep.Face3DCount++;
                            if (Math.Abs(f3.FirstCorner.Z) > ZeroTol || Math.Abs(f3.SecondCorner.Z) > ZeroTol ||
                                Math.Abs(f3.ThirdCorner.Z) > ZeroTol || Math.Abs(f3.FourthCorner.Z) > ZeroTol)
                                rep.NonZeroZCount++;
                            break;
                        case Mesh _:
                        case PolyfaceMesh _:
                        case PolygonMesh _:
                            rep.MeshCount++;
                            break;
                        case Solid3D _:
                        case CadBody _:
                        case Region _:
                        case Surface _:
                            rep.Acis3DCount++;
                            break;
                        case Line ln:
                            if (Math.Abs(ln.StartPoint.Z) > ZeroTol || Math.Abs(ln.EndPoint.Z) > ZeroTol)
                                rep.NonZeroZCount++;
                            if (IsTiltedNormal(ln.Normal)) rep.TiltedNormalCount++;
                            break;
                        case LwPolyline lp:
                            if (Math.Abs(lp.Elevation) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(lp.Normal)) rep.TiltedNormalCount++;
                            break;
                        case Arc arc:
                            if (Math.Abs(arc.Center.Z) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(arc.Normal)) rep.TiltedNormalCount++;
                            break;
                        case Circle cir:
                            if (Math.Abs(cir.Center.Z) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(cir.Normal)) rep.TiltedNormalCount++;
                            break;
                        case Ellipse ell:
                            if (Math.Abs(ell.Center.Z) > ZeroTol || Math.Abs(ell.MajorAxisEndPoint.Z) > ZeroTol)
                                rep.NonZeroZCount++;
                            if (IsTiltedNormal(ell.Normal)) rep.TiltedNormalCount++;
                            break;
                        case TextEntity te:
                            if (Math.Abs(te.InsertPoint.Z) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(te.Normal)) rep.TiltedNormalCount++;
                            break;
                        case MText mt:
                            if (Math.Abs(mt.InsertPoint.Z) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(mt.Normal)) rep.TiltedNormalCount++;
                            break;
                        case Insert ins:
                            if (Math.Abs(ins.InsertPoint.Z) > ZeroTol) rep.NonZeroZCount++;
                            if (IsTiltedNormal(ins.Normal)) rep.TiltedNormalCount++;
                            break;
                    }
                }
            }

            foreach (var br in doc.BlockRecords)
            {
                if (br == null || string.IsNullOrEmpty(br.Name) || !visitedBlocks.Add(br.Name))
                    continue;
                ScanEntities(br.Entities);
            }

            rep.Has3DGeometry = rep.NonZeroZCount > 0 || rep.TiltedNormalCount > 0 ||
                                rep.Polyline3DCount > 0 || rep.Face3DCount > 0 ||
                                rep.MeshCount > 0 || rep.Acis3DCount > 0;

            if (rep.Polyline3DCount > 0) rep.RefusalReasons.Add($"Обнаружены Polyline3D ({rep.Polyline3DCount})");
            if (rep.Face3DCount > 0) rep.RefusalReasons.Add($"Обнаружены 3DFACE ({rep.Face3DCount})");
            if (rep.MeshCount > 0) rep.RefusalReasons.Add($"Обнаружены 3D-сети ({rep.MeshCount})");
            if (rep.Acis3DCount > 0) rep.RefusalReasons.Add($"Обнаружены ACIS-тела/поверхности ({rep.Acis3DCount})");
            if (rep.TiltedNormalCount > 0) rep.RefusalReasons.Add($"Обнаружена наклонная плоскость/UCS Normal ({rep.TiltedNormalCount})");
            if (rep.ProxyCount > 0) rep.RefusalReasons.Add($"Обнаружены прокси или сложные объекты ({rep.ProxyCount})");

            rep.SafeFor2DMutation = rep.RefusalReasons.Count == 0;
            return rep;
        }
    }
}
