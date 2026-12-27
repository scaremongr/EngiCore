#!/usr/bin/env python3
"""Writes solids built by OpenCascade as STEP files with their exact volume, area and size. Needs the OCP package.

  python make_step_fixtures.py <dir>     # files *.step and expected.json, kept in tests/fixtures/step, read by tst_AiEng.cpp
"""
import json
import math
import os
import sys

from OCP.BRep import BRep_Builder
from OCP.BRepAlgoAPI import BRepAlgoAPI_Common, BRepAlgoAPI_Cut, BRepAlgoAPI_Fuse
from OCP.BRepBndLib import BRepBndLib
from OCP.BRepBuilderAPI import (BRepBuilderAPI_GTransform, BRepBuilderAPI_MakeEdge, BRepBuilderAPI_MakeFace, BRepBuilderAPI_MakePolygon,
                                BRepBuilderAPI_MakeWire, BRepBuilderAPI_NurbsConvert, BRepBuilderAPI_Transform)
from OCP.BRepFilletAPI import BRepFilletAPI_MakeChamfer, BRepFilletAPI_MakeFillet
from OCP.BRepGProp import BRepGProp
from OCP.BRepOffsetAPI import BRepOffsetAPI_MakePipe, BRepOffsetAPI_ThruSections
from OCP.BRepPrimAPI import (BRepPrimAPI_MakeBox, BRepPrimAPI_MakeCone, BRepPrimAPI_MakeCylinder, BRepPrimAPI_MakePrism, BRepPrimAPI_MakeRevol,
                             BRepPrimAPI_MakeSphere, BRepPrimAPI_MakeTorus)
from OCP.Bnd import Bnd_Box
from OCP.GC import GC_MakeArcOfCircle
from OCP.GProp import GProp_GProps
from OCP.Interface import Interface_Static
from OCP.STEPControl import STEPControl_AsIs, STEPControl_Writer
from OCP.TopAbs import TopAbs_EDGE, TopAbs_SOLID
from OCP.TopExp import TopExp_Explorer
from OCP.TopLoc import TopLoc_Location
from OCP.TopoDS import TopoDS, TopoDS_Compound
from OCP.gp import gp_Ax1, gp_Ax2, gp_Circ, gp_Dir, gp_Elips, gp_GTrsf, gp_Mat, gp_Pnt, gp_Trsf, gp_Vec, gp_XYZ

P, D, V = gp_Pnt, gp_Dir, gp_Vec


def box(x, y, z, at=(0, 0, 0)):
    return BRepPrimAPI_MakeBox(P(*at), x, y, z).Shape()


def cyl(r, h, at=(0, 0, 0), d=(0, 0, 1), angle=2 * math.pi):
    return BRepPrimAPI_MakeCylinder(gp_Ax2(P(*at), D(*d)), r, h, angle).Shape()


def cut(a, *tools):
    for t in tools:
        a = BRepAlgoAPI_Cut(a, t).Shape()
    return a


def fuse(a, *others):
    for t in others:
        a = BRepAlgoAPI_Fuse(a, t).Shape()
    return a


def edges(s):
    e, out = TopExp_Explorer(s, TopAbs_EDGE), []
    seen = set()
    while e.More():
        c = TopoDS.Edge_s(e.Current()) if hasattr(TopoDS, "Edge_s") else TopoDS.Edge(e.Current())
        if hash(c) not in seen:
            seen.add(hash(c))
            out.append(c)
        e.Next()
    return out


def fillet(s, r, pick=lambda i: True):
    f = BRepFilletAPI_MakeFillet(s)
    for i, e in enumerate(edges(s)):
        if pick(i):
            f.Add(r, e)
    return f.Shape()


def chamfer(s, r):
    f = BRepFilletAPI_MakeChamfer(s)
    for e in edges(s):
        f.Add(r, e)
    return f.Shape()


def polygon(points):
    p = BRepBuilderAPI_MakePolygon()
    for q in points:
        p.Add(P(*q))
    p.Close()
    return p.Wire()


def revolve(points, degrees=360):
    f = BRepBuilderAPI_MakeFace(polygon([(r, 0, z) for r, z in points])).Face()
    return BRepPrimAPI_MakeRevol(f, gp_Ax1(P(0, 0, 0), D(0, 0, 1)), math.radians(degrees)).Shape()


def circle(r, z, normal=(0, 0, 1), at=None):
    c = gp_Circ(gp_Ax2(P(*(at or (0, 0, z))), D(*normal)), r)
    return BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(c).Edge()).Wire()


def loft(wires, ruled=False):
    t = BRepOffsetAPI_ThruSections(True, ruled)
    for w in wires:
        t.AddWire(w)
    return t.Shape()


def moved(s, d=(0, 0, 0), axis=None, degrees=0):
    t = gp_Trsf()
    if axis:
        t.SetRotation(gp_Ax1(P(0, 0, 0), D(*axis)), math.radians(degrees))
    m = gp_Trsf()
    m.SetTranslation(V(*d))
    return s.Moved(TopLoc_Location(m.Multiplied(t)))


def compound(*shapes):
    b, c = BRep_Builder(), TopoDS_Compound()
    b.MakeCompound(c)
    for s in shapes:
        b.Add(c, s)
    return c


def stretched(s, x, y, z):
    g = gp_GTrsf(gp_Mat(x, 0, 0, 0, y, 0, 0, 0, z), gp_XYZ(0, 0, 0))
    return BRepBuilderAPI_GTransform(s, g, True).Shape()


def pipe():
    arc = GC_MakeArcOfCircle(P(0, 0, 0), P(30, 0, 40), P(100, 0, 60)).Value()
    path = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(arc).Edge()).Wire()
    tangent = V()
    q = P()
    arc.D1(arc.FirstParameter(), q, tangent)
    c = gp_Circ(gp_Ax2(P(0, 0, 0), D(tangent)), 8)
    face = BRepBuilderAPI_MakeFace(BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(c).Edge()).Wire()).Face()
    return BRepOffsetAPI_MakePipe(path, face).Shape()


def elliptic_prism():
    e = gp_Elips(gp_Ax2(P(0, 0, 0), D(0, 0, 1)), 40, 15)
    f = BRepBuilderAPI_MakeFace(BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(e).Edge()).Wire()).Face()
    return BRepPrimAPI_MakePrism(f, V(5, 0, 30)).Shape()


def assembly():
    bolt = fuse(cyl(4, 30), cyl(7, 5, (0, 0, 30)))
    plate = cut(box(60, 40, 8), cyl(4, 8, (15, 20, 0)), cyl(4, 8, (45, 20, 0)))
    unit = compound(plate, moved(bolt, (15, 20, -22)), moved(bolt, (45, 20, -22)))
    return compound(moved(unit, (0, 0, 0), (0, 0, 1), 30), moved(unit, (100, 50, 20), (1, 1, 0), 75), moved(plate, (-80, 0, 0), (0, 1, 0), 90))


def shapes():
    ball = BRepPrimAPI_MakeSphere(20).Shape()
    ring = BRepPrimAPI_MakeTorus(40, 10).Shape()
    plate = box(100, 60, 10)
    cone = BRepPrimAPI_MakeCone(20, 0, 35).Shape()
    yield "box", plate
    yield "cylinder", cyl(20, 50)
    yield "cylinder_quarter", cyl(20, 50, angle=math.pi / 2)
    yield "cylinder_three_quarters", cyl(20, 50, angle=1.5 * math.pi)
    yield "cylinder_oblique_ends", cut(cyl(20, 80), moved(box(200, 200, 100, (-100, -100, 0)), (0, 0, 60), (1, 0, 0), 30))
    yield "cylinder_needle", cyl(0.5, 2000)
    yield "cone_apex", cone
    yield "cone_frustum", BRepPrimAPI_MakeCone(20, 8, 35).Shape()
    yield "cone_flat", BRepPrimAPI_MakeCone(200, 199, 0.5).Shape()
    yield "cone_apex_half", cut(cone, box(100, 100, 100, (-50, 0, -10)))
    yield "cone_apex_three_quarters", cut(cone, box(100, 100, 100, (0, 0, -10)))
    yield "sphere", ball
    yield "sphere_cap", BRepAlgoAPI_Common(ball, box(60, 60, 60, (-30, -30, 12))).Shape()
    yield "sphere_most", cut(ball, box(60, 60, 60, (-30, -30, 12)))
    yield "sphere_octant", BRepAlgoAPI_Common(ball, box(60, 60, 60)).Shape()
    yield "sphere_drilled", cut(ball, cyl(6, 60, (0, 0, -30)))
    yield "sphere_drilled_across", cut(ball, cyl(6, 60, (-30, 3, 2), (1, 0, 0)))
    yield "sphere_dents", cut(ball, moved(ball, (30, 0, 0)), moved(ball, (0, 30, 5)), moved(ball, (0, -5, -31)))
    yield "torus", ring
    yield "torus_half", cut(ring, box(200, 200, 200, (0, -100, -100)))
    yield "torus_upper", cut(ring, box(200, 200, 100, (-100, -100, -100)))
    yield "torus_drilled", cut(ring, cyl(4, 100, (40, 0, -50)))
    yield "plate_holes", cut(plate, *[cyl(3 + i % 3, 10, (12 + 19 * i, 15 + 15 * j, 0)) for i in range(5) for j in range(3)])
    yield "plate_countersunk", cut(plate, cyl(5, 10, (50, 30, 0)), BRepPrimAPI_MakeCone(gp_Ax2(P(50, 30, 5), D(0, 0, 1)), 5, 10, 5).Shape())
    yield "shaft_cross_hole", cut(cyl(20, 100), cyl(6, 60, (0, -30, 50), (0, 1, 0)))
    yield "shaft_cross_holes", cut(cyl(20, 100), *[cyl(4, 25, (0, 0, 15 + 12 * i), (math.cos(i), math.sin(i), 0)) for i in range(6)])
    yield "pipe_tee", cut(fuse(cyl(20, 100), cyl(15, 60, (0, 0, 50), (1, 0, 0))), cyl(16, 100), cyl(11, 60, (0, 0, 50), (1, 0, 0)))
    yield "box_fillets", fillet(plate, 3)
    yield "box_fillets_vertical", fillet(plate, 8, lambda i: i in (0, 2, 4, 6))
    yield "box_chamfers", chamfer(plate, 2)
    yield "cylinder_fillets", fillet(cyl(20, 50), 4)
    yield "tee_fillet", fillet(fuse(box(80, 80, 10, (-40, -40, 0)), cyl(15, 40, (0, 0, 10))), 3)
    yield "revolved_ring", revolve([(10, 0), (30, 0), (25, 20), (12, 15)])
    yield "revolved_120", revolve([(10, 0), (30, 0), (25, 20), (12, 15)], 120)
    yield "revolved_300_axis", revolve([(0, 0), (30, 0), (12, 25), (0, 40)], 300)
    yield "loft_smooth", loft([circle(20, 0), circle(8, 30), circle(25, 70)])
    yield "loft_ruled", loft([polygon([(0, 0, 0), (40, 0, 0), (40, 30, 0), (0, 30, 0)]), polygon([(10, 5, 50), (30, 10, 50), (25, 25, 50), (5, 20, 50)])], True)
    yield "pipe_bent", pipe()
    yield "elliptic_prism", elliptic_prism()
    yield "ellipsoid", stretched(ball, 2.0, 1.0, 0.5)
    yield "nurbs_cylinder_drilled", BRepBuilderAPI_NurbsConvert(cut(cyl(20, 100), cyl(6, 60, (0, -30, 50), (0, 1, 0)))).Shape()
    yield "nurbs_sphere", BRepBuilderAPI_NurbsConvert(ball).Shape()
    yield "nurbs_cone", BRepBuilderAPI_NurbsConvert(cone).Shape()
    yield "nurbs_torus", BRepBuilderAPI_NurbsConvert(ring).Shape()
    yield "nurbs_fillets", BRepBuilderAPI_NurbsConvert(fillet(plate, 3)).Shape()
    yield "hollow", cut(box(40, 40, 40), BRepPrimAPI_MakeSphere(P(20, 20, 20), 12).Shape(), box(3, 3, 3, (2, 2, 2)))
    yield "far_away", BRepBuilderAPI_Transform(cut(plate, cyl(5, 10, (50, 30, 0))), moved(plate, (5e6, 7e6, 1e5), (1, 2, 3), 40).Location().Transformation(), True).Shape()
    yield "assembly_nested", assembly()


def measure(s):
    v, a = GProp_GProps(), GProp_GProps()
    BRepGProp.VolumeProperties_s(s, v, 1e-7)
    BRepGProp.SurfaceProperties_s(s, a, 1e-7)
    b = Bnd_Box()
    BRepBndLib.AddOptimal_s(s, b, False, False)
    lo, hi = b.CornerMin(), b.CornerMax()
    n, e = 0, TopExp_Explorer(s, TopAbs_SOLID)
    while e.More():
        n += 1
        e.Next()
    return {"volume": v.Mass(), "area": a.Mass(), "solids": n, "min": [lo.X(), lo.Y(), lo.Z()], "max": [hi.X(), hi.Y(), hi.Z()]}


def main():
    folder = sys.argv[1]
    os.makedirs(folder, exist_ok=True)
    expected = {}
    for name, shape in shapes():
        w = STEPControl_Writer()
        Interface_Static.SetCVal_s("write.step.unit", "INCH" if name == "revolved_ring" else "MM")
        Interface_Static.SetCVal_s("write.step.assembly", "1" if name == "assembly_nested" else "0")
        Interface_Static.SetIVal_s("write.surfacecurve.mode", 0)
        w.Transfer(shape, STEPControl_AsIs)
        path = os.path.join(folder, name + ".step")
        w.Write(path)
        with open(path, encoding="latin-1") as f:
            lines = [line.rstrip() for line in f]
        with open(path, "w", encoding="latin-1", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        expected[name] = measure(shape)
        # OpenCascade cuts the box of these two short (-19.83 for a ball of radius 20).
        if name in ("ellipsoid", "nurbs_sphere"):
            r = (40, 20, 10) if name == "ellipsoid" else (20, 20, 20)
            expected[name].update(min=[-x for x in r], max=list(r))
    with open(os.path.join(folder, "expected.json"), "w", encoding="utf-8") as f:
        json.dump(expected, f, indent=1)
    print(len(expected), "files")


if __name__ == "__main__":
    main()
