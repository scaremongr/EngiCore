"""Compare the AiCore geometry of real IFC files with ifcopenshell.

  AUDIT_IFC_SAMPLES=<dir> AUDIT_IFC_SAMPLES_OUT=<dump> run_audit.sh Ifc dumpSampleGeometry
  python -I audit_ifc_samples.py <dir> <dump> [-v]

An element is fine when volume and bounds agree or when AiCore says that it did not read it exactly.
"""
import collections
import sys

import ifcopenshell
import ifcopenshell.geom
import numpy as np


def mesh_volume(v, f):
    a, b, c = v[f[:, 0]] - v[0], v[f[:, 1]] - v[0], v[f[:, 2]] - v[0]
    return float(np.einsum("ij,ij->i", a, np.cross(b, c)).sum() / 6.0)


def is_closed(v, f):
    ids = np.unique(np.round(v, 5), axis=0, return_inverse=True)[1].reshape(-1)
    n = collections.Counter()
    for t in ids[f]:
        for i in range(3):
            a, b = int(t[i]), int(t[(i + 1) % 3])
            if a != b:
                n[(min(a, b), max(a, b))] += 1
    return all(k % 2 == 0 for k in n.values())


def main():
    src, dump = sys.argv[1], sys.argv[2]
    verbose = "-v" in sys.argv
    files, elems = {}, collections.defaultdict(list)
    for line in open(dump, encoding="utf-8"):
        p = line.rstrip("\n").split("\t")
        if p[0] == "F":
            files[p[1]] = p[2:]
        elif p[0] == "C":
            print("clash", *p[1:])
        else:
            elems[p[1]].append(p[2:])
    total = collections.Counter()
    for name in sorted(files):
        here = collections.Counter()
        try:
            model = ifcopenshell.open(f"{src}/{name}")
        except Exception as e:  # not a readable file: AiCore must refuse it too
            print(f"{name}: ifcopenshell cannot open ({type(e).__name__}); AiCore: {files[name]}")
            continue
        s = ifcopenshell.geom.settings()
        s.set("use-world-coords", True)
        s.set("mesher-linear-deflection", 0.0005)
        s.set("mesher-angular-deflection", 0.1)
        for sid, cls, acc, note, vol, *box in elems[name]:
            product = model.by_id(int(sid))
            try:
                g = ifcopenshell.geom.create_shape(s, product).geometry
                v = np.array(g.verts).reshape(-1, 3)
                f = np.array(g.faces, dtype=int).reshape(-1, 3)
            except Exception:
                v = f = np.zeros((0, 3))
            vol, box = float(vol), np.array([float(x) for x in box])
            has = len(f) > 0
            if acc == "missing_representation":
                kind = "SILENT no geometry" if has else "no geometry in both"
            elif acc != "exact_subset":
                kind = f"reported: {acc}"
            elif not has:
                kind = "reference has no mesh"
            else:
                rb = np.concatenate([v.min(0), v.max(0)])
                size = max(1e-3, float(np.max(rb[3:] - rb[:3])))
                rv = mesh_volume(v, f)
                closed = is_closed(v, f)
                box_ok = np.max(np.abs(rb - box)) <= max(0.003, 0.002 * size)
                vol_ok = abs(rv - vol) <= max(1e-6, 0.005 * abs(rv))
                kind = ("agree" if box_ok and vol_ok else "SILENT bounds" if not box_ok
                        else "SILENT volume" if closed else "volume: reference mesh is open")
                if verbose and kind.startswith(("SILENT", "volume")):
                    print(f"  {name} #{sid} {cls} {note}: volume {vol:.6g} / {rv:.6g}, bounds off by {np.max(np.abs(rb - box)):.4g}")
            if verbose and kind in ("SILENT no geometry", "reference has no mesh"):
                print(f"  {name} #{sid} {cls} {kind}: {note}")
            here[kind] += 1
        total += here
        print(f"{name} [{files[name][0]}, {files[name][1]}]: {dict(here)}")
    print("TOTAL", sum(total.values()), dict(total))


main()
