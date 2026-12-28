#!/usr/bin/env python3
"""OpenCascade side of tst_AuditStep.cpp. Needs the OCP package.

  AUDIT_STEP_DUMP=<dir> run_audit.sh Step ; python audit_step_occ.py <dir>

1. Fixtures written by the test: valid closed solids with the volume used as the expected value.
2. Files exported by the engine.
"""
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
NGON24 = 12 * np.sin(np.pi / 12)  # area of the regular 24-gon of radius 1
EXPORTS = {
    "box": (60000, 1, (100, 60, 10)),
    "assembly": (65000, 2, (100, 60, 60)),
    "hollow": (56000, 1, (40, 40, 40)),
    "drilled": (60000 - NGON24 * (1000 + 125), 1, (100, 60, 10)),
    "row": (3000, 3, (70, 10, 10)),
}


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


def main():
    folder = sys.argv[1]
    failed = 0
    for name, want in FIXTURES.items():
        ok, shown = check(f"{folder}/{name}.step", want)
        failed += not ok
        print(f"{'OK  ' if ok else 'FAIL'} fixture {name}: {shown}", flush=True)
    for name, want in EXPORTS.items():
        ok, shown = check(f"{folder}/export_{name}.step", want)
        failed += not ok
        print(f"{'OK  ' if ok else 'FAIL'} engine export {name}: {shown}", flush=True)
    return failed


if __name__ == "__main__":
    sys.exit(main())
