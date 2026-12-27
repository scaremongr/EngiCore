#!/usr/bin/env python3
"""OpenCascade side of tst_AuditStep.cpp. Needs the OCP package.

  AUDIT_STEP_DUMP=<dir> run_audit.sh Step ; python audit_step_occ.py <dir>

1. Fixtures written by the test: valid closed solids with the volume used as the expected value.
2. Files exported by the engine: as written, and after adding the PLANE that AP214 requires for each face.
"""
import re
import sys

import numpy as np
from OCP.BRepBndLib import BRepBndLib
from OCP.BRepCheck import BRepCheck_Analyzer
from OCP.BRepGProp import BRepGProp
from OCP.Bnd import Bnd_Box
from OCP.GProp import GProp_GProps
from OCP.IFSelect import IFSelect_RetDone
from OCP.STEPControl import STEPControl_Reader
from OCP.TopAbs import TopAbs_SOLID
from OCP.TopExp import TopExp_Explorer

# file: (volume mm3, solids, bounding box size)
FIXTURES = {
    "box_same_sense_f": (60000, 1, (100, 60, 10)),
    "plate": (60000, 1, (100, 60, 10)),
    "plate_window": (52000, 1, (100, 60, 10)),
    "angle": (36000, 1, (100, 100, 10)),
    "plate_round_hole": (60000 - np.pi * 4000, 1, (100, 60, 10)),
    "cylinder_only": (np.pi * 20000, 1, (40, 40, 50)),
    "asm_with_cylinder": (60000 + np.pi * 20000, 2, (120, 80, 50)),
    "asm_with_void": (116000, 2, (100, 60, 40)),
    "asm_instances": (180000, 3, (600, 300, 60)),
    "cube_foot": (304.8 ** 3, 1, (304.8,) * 3),
    "cube_inch_si_first": (25.4 ** 3, 1, (25.4,) * 3),
    "colour_red": (60000, 1, (100, 60, 10)),
    "colour_rgb": (60000, 1, (100, 60, 10)),
    "no_material": (60000, 1, (100, 60, 10)),
    "wrapped_name": (60000, 1, (100, 60, 10)),
}
EXPORTS = {"box": (60000, 1, (100, 60, 10)), "assembly": (65000, 2, (100, 60, 60))}


def measure(path):
    reader = STEPControl_Reader()
    if reader.ReadFile(path) != IFSelect_RetDone:
        return None
    reader.TransferRoots()
    shape = reader.OneShape()
    if shape is None or shape.IsNull():
        return None
    volume = GProp_GProps()
    BRepGProp.VolumeProperties_s(shape, volume)
    solids, it = 0, TopExp_Explorer(shape, TopAbs_SOLID)
    while it.More():
        solids += 1
        it.Next()
    box = Bnd_Box()
    BRepBndLib.AddOptimal_s(shape, box, False, False)
    size = (0, 0, 0)
    if not box.IsVoid():
        lo, hi = box.CornerMin(), box.CornerMax()
        size = (hi.X() - lo.X(), hi.Y() - lo.Y(), hi.Z() - lo.Z())
    return volume.Mass(), solids, size, BRepCheck_Analyzer(shape).IsValid()


def check(path, want):
    got = measure(path)
    ok = (got is not None and got[3] and got[1] == want[1] and abs(got[0] - want[0]) <= 1e-6 * want[0]
          and all(abs(a - b) < 1e-3 for a, b in zip(got[2], want[2])))
    shown = "unreadable" if got is None else f"vol={got[0]:.3f} solids={got[1]} size={[round(float(v), 3) for v in got[2]]} valid={got[3]}"
    return ok, shown


def add_planes(text):
    """FACE('',(bound)) -> FACE_SURFACE('',(bound),plane,.T.) for triangular POLY_LOOP faces."""
    points = {int(a): np.array([float(v) for v in b.split(",")])
              for a, b in re.findall(r"#(\d+)=CARTESIAN_POINT\('',\(([^)]*)\)\)", text)}
    loops = {int(a): [int(v[1:]) for v in b.split(",")] for a, b in re.findall(r"#(\d+)=POLY_LOOP\('',\(([^)]*)\)\)", text)}
    bounds = {int(a): int(b) for a, b in re.findall(r"#(\d+)=FACE_OUTER_BOUND\('',#(\d+),\.T\.\)", text)}
    next_id = [max(int(i) for i in re.findall(r"^#(\d+)=", text, re.M)) + 1]

    def face(m):
        loop = loops[bounds[int(m[2])]]
        a, b, c = (points[i] for i in loop[:3])
        n = np.cross(b - a, c - a)
        i = next_id[0]
        next_id[0] += 4
        fmt = lambda v: ",".join(f"{x:.12f}" for x in v / np.linalg.norm(v))
        return (f"#{i}=DIRECTION('',({fmt(n)}));\n#{i+1}=DIRECTION('',({fmt(b - a)}));\n"
                f"#{i+2}=AXIS2_PLACEMENT_3D('',#{loop[0]},#{i},#{i+1});\n#{i+3}=PLANE('',#{i+2});\n"
                f"#{m[1]}=FACE_SURFACE('',(#{m[2]}),#{i+3},.T.);")
    return re.sub(r"#(\d+)=FACE\('',\(#(\d+)\)\);", face, text)


def main():
    folder = sys.argv[1]
    failed = 0
    for name, want in FIXTURES.items():
        ok, shown = check(f"{folder}/{name}.step", want)
        failed += not ok
        print(f"{'OK  ' if ok else 'FAIL'} fixture {name}: {shown}", flush=True)
    for name, want in EXPORTS.items():
        path = f"{folder}/export_{name}.step"
        ok, shown = check(path, want)
        print(f"{'OK  ' if ok else 'FAIL'} engine export {name}: {shown}", flush=True)
        with open(path, encoding="utf-8") as f:
            text = add_planes(f.read())
        with open(path + ".planes.step", "w", encoding="utf-8") as f:
            f.write(text)
        ok, shown = check(path + ".planes.step", want)
        print(f"{'OK  ' if ok else 'FAIL'} engine export {name} with planes added: {shown}", flush=True)
    return failed


if __name__ == "__main__":
    sys.exit(main())
