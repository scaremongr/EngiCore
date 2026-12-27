"""Independent reference for tst_AuditIfc: IfcOpenShell geometry (OpenCascade) and schema validation.

Usage: python -I audit_ifc_reference.py <dir with the *.ifc files dumped by AUDIT_IFC_DUMP> [name part] [--rules]
--rules also checks the WHERE rules of the schema (slow).
Prints per element: volume m3, world bounds m; per file: number and samples of schema errors.
"""
import glob
import os
import sys
from collections import Counter

import ifcopenshell
import ifcopenshell.geom
import ifcopenshell.validate


def volume(verts, faces):
    v = 0.0
    for i in range(0, len(faces), 3):
        a, b, c = (verts[3 * faces[i + k]:3 * faces[i + k] + 3] for k in range(3))
        v += (a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]))
    return abs(v / 6.0)


def main():
    part = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] != "--rules" else ""
    settings = ifcopenshell.geom.settings()
    settings.set("use-world-coords", True)
    for path in sorted(glob.glob(os.path.join(sys.argv[1], "*.ifc"))):
        name = os.path.basename(path)
        if part not in name or name.startswith(("malformed", "deep_chain", "truncated")):
            continue
        ifcopenshell.get_log()  # drop messages of the previous file
        try:
            f = ifcopenshell.open(path)
        except Exception as e:  # noqa: BLE001 - report and go on
            print(f"== {name}: cannot open: {e}")
            continue
        log = ifcopenshell.validate.json_logger()
        ifcopenshell.validate.validate(f, log, express_rules="--rules" in sys.argv)
        msgs = Counter(str(s["message"]).splitlines()[0][:150] for s in log.statements)
        print(f"== {name} {f.schema} schema errors: {sum(msgs.values())}")
        # Wrong attribute counts are padded by the parser: validate() cannot see them, only the open log can (VAL016).
        opened = Counter(line.split("] ")[-1].split(" for instance")[0] for line in ifcopenshell.get_log().splitlines() if "VAL" in line)
        for m, c in opened.items():
            print(f"   !open {c}x {m}")
        for m, c in msgs.most_common(8):
            print(f"   !{c}x {m}")
        for p in f.by_type("IfcProduct"):
            if not p.Representation or p.is_a("IfcOpeningElement"):
                continue
            try:
                g = ifcopenshell.geom.create_shape(settings, p).geometry
            except Exception as e:  # noqa: BLE001
                print(f"   #{p.id()} {p.is_a()} no geometry: {str(e)[:80]}")
                continue
            v = list(g.verts)
            b = [f"{min(v[k::3]):.4f}..{max(v[k::3]):.4f}" for k in range(3)]
            print(f"   #{p.id()} {p.is_a()} {p.Name} V={volume(v, list(g.faces)):.6f} " + " ".join(b))


main()
