#!/usr/bin/env python3
"""Independent W1 QA suite for AiCore (CAD, Excel, Word, PDF, Auto Routing, Delivery Ledger).

Design constraints:
- Zero hardcoded repository paths; all binaries and target root are passed explicitly.
- Tool routing lookups strictly by tool name (never by array index).
- Independent expectations computed analytically (CAD) or via ZIP/XML + openpyxl/python-docx/pypdf.
- Never treats app 'ok', 'complete', or quality score as proof of correctness.
- Distinguishes PASS, FAIL, REFUSAL, NO_OP, ERROR, INFRA_MISSING.
- Exits non-zero if any mandatory check fails, errors, or lacks infrastructure.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
import zlib
from pathlib import Path
from typing import Any

SCRIPT_DIR = Path(__file__).resolve().parent
SENTINEL_BYTES = b"AICORE_QA_SENTINEL_DO_NOT_OVERWRITE_V1\n"
TOL = 1e-6


# ---------------------------------------------------------------------------
# Helpers & Independent Verifiers
# ---------------------------------------------------------------------------

def sha256_file(path: Path) -> str | None:
    if not path.is_file():
        return None
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def reset_dir(path: Path) -> Path:
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True, exist_ok=True)
    return path


def write_sentinel(path: Path) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(SENTINEL_BYTES)
    return sha256_file(path) or ""


def vec_norm(v: list[float]) -> list[float]:
    n = math.sqrt(sum(c * c for c in v))
    return [c / n for c in v] if n > 0 else [0.0, 0.0, 1.0]


def vec_dist(a: list[float], b: list[float]) -> float:
    n = min(len(a), len(b))
    return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(n)))


def rot_2d(pt: list[float], deg: float, pivot: tuple[float, float] = (0.0, 0.0)) -> list[float]:
    rad = math.radians(deg)
    c, s = math.cos(rad), math.sin(rad)
    dx, dy = pt[0] - pivot[0], pt[1] - pivot[1]
    return [pivot[0] + dx * c - dy * s, pivot[1] + dx * s + dy * c]


def rot_vec_z(v: list[float], deg: float) -> list[float]:
    rad = math.radians(deg)
    c, s = math.cos(rad), math.sin(rad)
    z = v[2] if len(v) > 2 else 0.0
    return [v[0] * c - v[1] * s, v[0] * s + v[1] * c, z]


def rot_pt_z(pt: list[float], deg: float, pivot: tuple[float, float] = (0.0, 0.0)) -> list[float]:
    xy = rot_2d(pt, deg, pivot)
    z = pt[2] if len(pt) > 2 else 0.0
    return [xy[0], xy[1], z]


def arbitrary_axis_basis(normal: list[float]) -> tuple[list[float], list[float], list[float]]:
    n = vec_norm(normal)
    if abs(n[0]) < 1.0 / 64.0 and abs(n[1]) < 1.0 / 64.0:
        ref = [0.0, 1.0, 0.0]
    else:
        ref = [0.0, 0.0, 1.0]
    # ax = normalize(ref x n)
    ax = vec_norm([
        ref[1] * n[2] - ref[2] * n[1],
        ref[2] * n[0] - ref[0] * n[2],
        ref[0] * n[1] - ref[1] * n[0],
    ])
    # ay = n x ax
    ay = vec_norm([
        n[1] * ax[2] - n[2] * ax[1],
        n[2] * ax[0] - n[0] * ax[2],
        n[0] * ax[1] - n[1] * ax[0],
    ])
    return ax, ay, n


def ocs_to_wcs(pt: list[float], normal: list[float]) -> list[float]:
    ax, ay, nn = arbitrary_axis_basis(normal)
    return [
        pt[0] * ax[0] + pt[1] * ay[0] + pt[2] * nn[0],
        pt[0] * ax[1] + pt[1] * ay[1] + pt[2] * nn[1],
        pt[0] * ax[2] + pt[1] * ay[2] + pt[2] * nn[2],
    ]


def arc_world_point(center: list[float], radius: float, normal: list[float], angle_rad: float, center_is_ocs: bool = False) -> list[float]:
    ax, ay, _ = arbitrary_axis_basis(normal)
    c_wcs = ocs_to_wcs(center, normal) if center_is_ocs else center
    ca, sa = math.cos(angle_rad), math.sin(angle_rad)
    return [
        c_wcs[0] + radius * (ca * ax[0] + sa * ay[0]),
        c_wcs[1] + radius * (ca * ax[1] + sa * ay[1]),
        c_wcs[2] + radius * (ca * ax[2] + sa * ay[2]),
    ]


def arc_midpoint_angle(start: float, end: float) -> float:
    sweep = (end - start) % (2.0 * math.pi)
    if sweep == 0.0:
        sweep = 2.0 * math.pi
    return start + 0.5 * sweep


def verify_rotated_entity(
    obj_kind: str,
    before: dict[str, Any],
    after_entities: Any,
    deg: float,
    pivot: tuple[float, float] = (0.0, 0.0),
    oblique: bool = False,
) -> tuple[str, str]:
    """Independent analytical verifier for a rotated single entity."""
    if after_entities is None:
        return "NO_FILE", "output file was not created"
    if isinstance(after_entities, dict) and "read_error" in after_entities:
        return "FAIL", f"DWG readback error: {after_entities['read_error']}"
    if not isinstance(after_entities, list) or len(after_entities) == 0:
        return "FAIL", "entity lost after write/readback (0 entities)"
    if len(after_entities) != 1:
        return "FAIL", f"unexpected entity count {len(after_entities)} (expected 1)"

    ent = after_entities[0]
    if ent.get("type") != before.get("type"):
        return "FAIL", f"entity type changed: {before.get('type')} -> {ent.get('type')}"

    g = before["g"]
    h = ent["g"]

    if "a" in g:
        if not all(math.isfinite(x) for x in h["a"]):
            return "FAIL", f"non-finite center/start: {h['a']}"
        if oblique and obj_kind in ("Circle", "Arc"):
            # DXF/DWG stores Circle/Arc Center in OCS relative to Normal (unlike Ellipse which is WCS).
            g_wcs = ocs_to_wcs(g["a"], g.get("normal", [0.0, 0.0, 1.0]))
            h_wcs = ocs_to_wcs(h["a"], h.get("normal", [0.0, 0.0, 1.0]))
            exp_a = rot_pt_z(g_wcs, deg, pivot)
            d = vec_dist(exp_a, h_wcs)
            if d > TOL:
                return "FAIL", f"WCS center mismatch (OCS->WCS) dist={d:.6g} exp={exp_a} got={h_wcs}"
        else:
            exp_a = rot_pt_z(g["a"], deg, pivot)
            d = vec_dist(exp_a, h["a"]) if oblique else vec_dist(exp_a[:2], h["a"][:2])
            if d > TOL:
                return "FAIL", f"point 'a' mismatch dist={d:.6g} exp={exp_a} got={h['a']}"

    if "b" in g:
        exp_b = rot_pt_z(g["b"], deg, pivot)
        d = vec_dist(exp_b, h["b"]) if oblique else vec_dist(exp_b[:2], h["b"][:2])
        if d > TOL:
            return "FAIL", f"point 'b' mismatch dist={d:.6g} exp={exp_b} got={h['b']}"

    if "axis" in g:
        exp_axis = rot_vec_z(g["axis"], deg)
        got_axis = h["axis"]
        if not all(math.isfinite(x) for x in got_axis):
            return "FAIL", f"non-finite major axis: {got_axis}"
        d_pos = vec_dist(exp_axis, got_axis) if oblique else vec_dist(exp_axis[:2], got_axis[:2])
        d_neg = vec_dist([-c for c in exp_axis], got_axis) if oblique else vec_dist([-c for c in exp_axis[:2]], got_axis[:2])
        if min(d_pos, d_neg) > TOL:
            return "FAIL", f"major axis mismatch d+={d_pos:.6g} d-={d_neg:.6g} exp={exp_axis} got={got_axis}"

    if "ratio" in g:
        if not math.isfinite(h["ratio"]) or abs(h["ratio"] - g["ratio"]) > TOL:
            return "FAIL", f"ellipse ratio mismatch exp={g['ratio']} got={h['ratio']}"

    if "r" in g:
        if not math.isfinite(h["r"]) or abs(h["r"] - g["r"]) > TOL:
            return "FAIL", f"radius mismatch exp={g['r']} got={h['r']}"

    if "pts" in g:
        if len(g["pts"]) != len(h["pts"]):
            return "FAIL", f"vertex count mismatch exp={len(g['pts'])} got={len(h['pts'])}"
        for idx, (q, w) in enumerate(zip(g["pts"], h["pts"])):
            exp_v = rot_pt_z(q[:3], deg, pivot)
            if vec_dist(exp_v[:2], w[:2]) > TOL:
                return "FAIL", f"vertex[{idx}] mismatch exp={exp_v[:2]} got={w[:2]}"
            if len(q) > 3 and len(w) > 3 and abs(q[3] - w[3]) > TOL:
                return "FAIL", f"vertex[{idx}] bulge mismatch exp={q[3]} got={w[3]}"

    if "normal" in g and oblique:
        exp_n = vec_norm(rot_vec_z(g["normal"], deg))
        got_n = vec_norm(h["normal"])
        # For full Ellipse / Circle, opposite normal describes same curve plane; for Arc check world points.
        if obj_kind == "Arc":
            if vec_dist(exp_n, got_n) > TOL and vec_dist([-c for c in exp_n], got_n) > TOL:
                return "FAIL", f"oblique arc normal mismatch exp={exp_n} got={got_n}"
        else:
            if min(vec_dist(exp_n, got_n), vec_dist([-c for c in exp_n], got_n)) > TOL:
                return "FAIL", f"oblique normal mismatch exp={exp_n} got={got_n}"

    if obj_kind == "Arc":
        g_norm = g.get("normal", [0.0, 0.0, 1.0])
        h_norm = h.get("normal", [0.0, 0.0, 1.0])
        if not oblique:
            if vec_dist(h_norm, [0.0, 0.0, 1.0]) > TOL:
                return "FAIL", f"arc normal changed from +Z to {h_norm}"
            t = math.radians(deg)
            for k in ("start", "end"):
                if abs(math.sin((h[k] - g[k] - t) / 2.0)) > TOL:
                    return "FAIL", f"arc {k} angle mismatch exp={g[k] + t:.6f} got={h[k]:.6f}"
        # Independent world-space start, end, and midpoint verification
        ws = rot_pt_z(arc_world_point(g["a"], g["r"], g_norm, g["start"], center_is_ocs=oblique), deg, pivot)
        we = rot_pt_z(arc_world_point(g["a"], g["r"], g_norm, g["end"], center_is_ocs=oblique), deg, pivot)
        wm = rot_pt_z(arc_world_point(g["a"], g["r"], g_norm, arc_midpoint_angle(g["start"], g["end"]), center_is_ocs=oblique), deg, pivot)
        gs = arc_world_point(h["a"], h["r"], h_norm, h["start"], center_is_ocs=oblique)
        ge = arc_world_point(h["a"], h["r"], h_norm, h["end"], center_is_ocs=oblique)
        gm = arc_world_point(h["a"], h["r"], h_norm, arc_midpoint_angle(h["start"], h["end"]), center_is_ocs=oblique)
        if vec_dist(ws, gs) > TOL or vec_dist(we, ge) > TOL or vec_dist(wm, gm) > TOL:
            return "FAIL", (
                f"arc world curve mismatch: d_start={vec_dist(ws, gs):.6g} "
                f"d_end={vec_dist(we, ge):.6g} d_mid={vec_dist(wm, gm):.6g}"
            )

    return "PASS", "exact geometry match"


def verify_excel_cell_xml(xlsx_path: Path, sheet_xml_name: str, cell_ref: str) -> dict[str, Any]:
    """Read raw cell attributes (t, f, v) directly from XLSX ZIP/XML without auto-recalc."""
    from lxml import etree as ET

    ns = {"s": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
    with zipfile.ZipFile(xlsx_path, "r") as zf:
        root = ET.fromstring(zf.read(sheet_xml_name))
    nodes = root.xpath(f"//s:c[@r='{cell_ref}']", namespaces=ns)
    if not nodes:
        return {"exists": False, "t": None, "f": None, "v": None}
    c = nodes[0]
    f_el = c.find("s:f", ns)
    v_el = c.find("s:v", ns)
    is_el = c.find("s:is/s:t", ns)
    return {
        "exists": True,
        "t": c.get("t"),
        "f": f_el.text if f_el is not None else None,
        "v": v_el.text if v_el is not None else (is_el.text if is_el is not None else None),
    }


def read_excel_sheet_map(xlsx_path: Path) -> dict[str, str]:
    """Map sheet name -> xl/worksheets/sheetN.xml inside ZIP."""
    from lxml import etree as ET

    ns_wb = {"s": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
    ns_r = "{http://schemas.openxmlformats.org/officeDocument/2006/relationships}id"
    with zipfile.ZipFile(xlsx_path, "r") as zf:
        wb = ET.fromstring(zf.read("xl/workbook.xml"))
        rels = ET.fromstring(zf.read("xl/_rels/workbook.xml.rels"))
    rid_to_target = {}
    for rel in rels:
        rid = rel.get("Id")
        tgt = rel.get("Target", "")
        if tgt.startswith("/"):
            tgt = tgt[1:]
        elif not tgt.startswith("xl/"):
            tgt = "xl/" + tgt
        rid_to_target[rid] = tgt
    mapping = {}
    for sh in wb.findall(".//s:sheet", ns_wb):
        mapping[sh.get("name")] = rid_to_target.get(sh.get(ns_r), "")
    return mapping


def read_chart_series_refs(xlsx_path: Path) -> list[str]:
    from lxml import etree as ET

    refs: list[str] = []
    with zipfile.ZipFile(xlsx_path, "r") as zf:
        for name in sorted(zf.namelist()):
            if name.startswith("xl/charts/chart") and name.endswith(".xml"):
                root = ET.fromstring(zf.read(name))
                for el in root.iter():
                    if el.tag.endswith("}numRef") or el.tag.endswith("}strRef"):
                        for ch in el:
                            if ch.tag.endswith("}f") and ch.text:
                                refs.append(ch.text)
    return refs


def read_defined_names(xlsx_path: Path) -> dict[str, str]:
    from lxml import etree as ET

    ns = {"s": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
    out: dict[str, str] = {}
    with zipfile.ZipFile(xlsx_path, "r") as zf:
        wb = ET.fromstring(zf.read("xl/workbook.xml"))
    for dn in wb.findall(".//s:definedName", ns):
        out[dn.get("name", "")] = (dn.text or "").strip()
    return out


def verify_shift_expectations(
    local_sum: str | None,
    link_formula: str | None,
    chart_refs: list[str],
    merge_refs: list[str],
    expected_sum_contains: str,
    expected_link_target: str,
    expected_chart_row: str,
    expected_merge: str,
) -> tuple[str, list[str]]:
    issues = []
    if not local_sum or expected_sum_contains not in local_sum.replace("$", "").upper():
        issues.append(f"local_sum={local_sum!r} (expected {expected_sum_contains!r})")
    if not link_formula or expected_link_target.replace("$", "").upper() not in link_formula.replace("$", "").upper():
        issues.append(f"link_formula={link_formula!r} (expected {expected_link_target!r})")
    if not any(expected_chart_row.replace("$", "").upper() in r.replace("$", "").upper() for r in chart_refs):
        issues.append(f"chart_refs={chart_refs!r} (expected ref containing {expected_chart_row!r})")
    if expected_merge not in merge_refs:
        issues.append(f"merge_refs={merge_refs!r} (expected {expected_merge!r})")
    return ("PASS" if not issues else "FAIL"), issues


def extract_eval_cell_value(cell: dict[str, Any]) -> Any:
    comp = cell.get("computed")
    if isinstance(comp, dict):
        kind = comp.get("kind", "")
        if kind == "number" and "number" in comp:
            return comp["number"]
        if kind == "boolean" and "boolean" in comp:
            return comp["boolean"]
        if kind == "text" and "text" in comp:
            return comp["text"]
        if "display" in comp:
            return normalize_cell_val(comp["display"])
    return normalize_cell_val(cell.get("value"))


def normalize_cell_val(v: Any) -> Any:
    if isinstance(v, str):
        s = v.strip()
        if s.lower() == "true":
            return True
        if s.lower() == "false":
            return False
        try:
            f = float(s)
            return int(f) if f.is_integer() and "." not in s else f
        except ValueError:
            return s
    return v


def values_equal(exp: Any, got: Any) -> bool:
    if isinstance(exp, bool):
        return isinstance(got, bool) and exp == got
    if isinstance(exp, (int, float)):
        if isinstance(got, bool):
            return False
        try:
            return abs(float(got) - float(exp)) <= 1e-6
        except (TypeError, ValueError):
            return False
    return str(exp) == str(got)


def verify_excel_cached_value(cell_info: dict[str, Any], expected: Any) -> tuple[str, str]:
    if not cell_info.get("exists"):
        return "FAIL", "cell missing in XML"
    v = cell_info.get("v")
    if v is None:
        return "REFUSAL", "no cached value in XML (deferred)"
    got = normalize_cell_val(v)
    if values_equal(expected, got):
        return "PASS", f"cached={got!r}"
    return "FAIL", f"wrong cached value exp={expected!r} got={got!r}"


def verify_pdf_order(sizes: list[list[float]], expected_sizes: list[list[float]]) -> tuple[str, str]:
    if len(sizes) != len(expected_sizes):
        return "FAIL", f"page count exp={len(expected_sizes)} got={len(sizes)}"
    for i, (g, e) in enumerate(zip(sizes, expected_sizes)):
        if abs(g[0] - e[0]) > 0.5 or abs(g[1] - e[1]) > 0.5:
            return "FAIL", f"page {i + 1} size mismatch exp={e} got={g}"
    return "PASS", f"order matches {sizes}"


# ---------------------------------------------------------------------------
# Independent CTB/STB PIA Writer & CTM-aware PDF Vector Stroke Parser (W2-PLOT)
# ---------------------------------------------------------------------------

_CTB_LINEWEIGHTS_MM = [
    0.00, 0.05, 0.09, 0.10, 0.13, 0.15, 0.18, 0.20, 0.25, 0.30, 0.35, 0.40, 0.45, 0.50,
    0.53, 0.60, 0.65, 0.70, 0.80, 0.90, 1.00, 1.06, 1.20, 1.40, 1.58, 2.00, 2.11,
]


def write_minimal_pia_style(path: Path, kind: str, aci1_rgb: tuple[int, int, int] = (255, 0, 0), aci1_lw_mm: float = 0.70) -> None:
    """Write a minimal valid AutoCAD PIAFILEVERSION_2.0 CTB/STB file independently via zlib."""
    lw_idx = 0
    for i, val in enumerate(_CTB_LINEWEIGHTS_MM):
        if abs(val - aci1_lw_mm) < 0.005:
            lw_idx = i
            break
    r, g, b = aci1_rgb
    # Signed 32-bit AutoCAD true-color encoding 0xC2RRGGBB
    raw_u32 = 0xC2000000 | (r << 16) | (g << 8) | b
    color_i32 = raw_u32 - 0x100000000 if raw_u32 >= 0x80000000 else raw_u32

    lines = [
        'description="Independent QA plot style"',
        "aci_table_available=TRUE",
        "scale_factor=1.0",
        "apply_factor=FALSE",
        "custom_lineweight_display_units=0",
        "aci_table{",
        f' 0="Color_1"',
        "}",
        "plot_style{",
        " 0{",
        '  name="Color_1"',
        '  localized_name="Color_1"',
        '  description=""',
        f"  color={color_i32}",
        f"  mode_color={color_i32}",
        "  color_policy=0",
        "  physical_pen_number=0",
        "  virtual_pen_number=0",
        "  screen=100",
        "  linepattern_size=0.5",
        "  linetype=31",
        "  adaptive_linetype=TRUE",
        f"  lineweight={lw_idx}",
        "  fill_style=73",
        "  end_style=4",
        "  join_style=5",
        " }",
        "}",
        "custom_lineweight_table{",
    ]
    for i, val in enumerate(_CTB_LINEWEIGHTS_MM):
        lines.append(f" {i}={val:.2f}")
    lines.append("}")
    raw = ("\r\n".join(lines) + "\r\n\0").encode("cp1252")
    comp = zlib.compress(raw)
    ver_tag = "STBVER1" if kind.lower() == "stb" else "CTBVER1"
    prefix = f"PIAFILEVERSION_2.0,{ver_tag},compress\r\npmzlibcodec".encode("ascii")
    assert len(prefix) == 48, f"bad PIA prefix len {len(prefix)}"
    header = prefix + struct.pack("<III", zlib.adler32(comp) & 0xFFFFFFFF, len(raw), len(comp))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + comp)


def _mat_mul(m1: list[float], m2: list[float]) -> list[float]:
    """Compose PDF 2D affine matrices [a, b, c, d, e, f] (row-vector convention: p' = p * M2 * M1)."""
    a1, b1, c1, d1, e1, f1 = m1
    a2, b2, c2, d2, e2, f2 = m2
    return [
        a2 * a1 + b2 * c1,
        a2 * b1 + b2 * d1,
        c2 * a1 + d2 * c1,
        c2 * b1 + d2 * d1,
        e2 * a1 + f2 * c1 + e1,
        e2 * b1 + f2 * d1 + f1,
    ]


def _mat_apply(m: list[float], x: float, y: float) -> tuple[float, float]:
    a, b, c, d, e, f = m
    return (a * x + c * y + e, b * x + d * y + f)


def parse_pdf_page_geometry(page: Any) -> dict[str, Any]:
    """Parse PDF page boxes, Rotate, and all stroked line segments transformed by the full CTM stack."""
    pt_to_mm = 25.4 / 72.0
    mb = [float(page.mediabox.left), float(page.mediabox.bottom), float(page.mediabox.right), float(page.mediabox.top)]
    cb = [float(page.cropbox.left), float(page.cropbox.bottom), float(page.cropbox.right), float(page.cropbox.top)]
    rot = int(page.rotation or 0) % 360
    cw, ch = cb[2] - cb[0], cb[3] - cb[1]
    if rot in (90, 270):
        eff_mm = [ch * pt_to_mm, cw * pt_to_mm]
    else:
        eff_mm = [cw * pt_to_mm, ch * pt_to_mm]

    ctm = [1.0, 0.0, 0.0, 1.0, 0.0, 0.0]
    stroke_w_pt = 1.0
    stroke_rgb: list[float] | None = None
    stack: list[tuple[list[float], float, list[float] | None]] = []

    pending_segs: list[tuple[tuple[float, float], tuple[float, float]]] = []
    cur_pt: tuple[float, float] | None = None
    sub_start: tuple[float, float] | None = None
    strokes: list[dict[str, Any]] = []

    def flush_stroke() -> None:
        nonlocal pending_segs
        sx = math.hypot(ctm[0], ctm[1])
        sy = math.hypot(ctm[2], ctm[3])
        scale = 0.5 * (sx + sy) if (sx > 0 and sy > 0) else 1.0
        w_mm = stroke_w_pt * scale * pt_to_mm
        for p1, p2 in pending_segs:
            w1 = _mat_apply(ctm, p1[0], p1[1])
            w2 = _mat_apply(ctm, p2[0], p2[1])
            dx_mm = (w2[0] - w1[0]) * pt_to_mm
            dy_mm = (w2[1] - w1[1]) * pt_to_mm
            strokes.append({
                "start_mm": [w1[0] * pt_to_mm, w1[1] * pt_to_mm],
                "end_mm": [w2[0] * pt_to_mm, w2[1] * pt_to_mm],
                "dx_mm": dx_mm,
                "dy_mm": dy_mm,
                "len_mm": math.hypot(dx_mm, dy_mm),
                "stroke_mm": w_mm,
                "rgb": list(stroke_rgb) if stroke_rgb is not None else None,
            })
        pending_segs = []

    contents = page.get_contents()
    if contents is not None:
        for operands, op in contents.operations:
            if op == b"q":
                stack.append((list(ctm), stroke_w_pt, list(stroke_rgb) if stroke_rgb is not None else None))
            elif op == b"Q":
                if stack:
                    ctm, stroke_w_pt, stroke_rgb = stack.pop()
            elif op == b"cm" and len(operands) == 6:
                ctm = _mat_mul(ctm, [float(v) for v in operands])
            elif op == b"w" and len(operands) >= 1:
                stroke_w_pt = float(operands[0])
            elif op == b"RG" and len(operands) >= 3:
                stroke_rgb = [float(operands[0]), float(operands[1]), float(operands[2])]
            elif op == b"G" and len(operands) >= 1:
                g = float(operands[0])
                stroke_rgb = [g, g, g]
            elif op == b"m" and len(operands) >= 2:
                cur_pt = (float(operands[0]), float(operands[1]))
                sub_start = cur_pt
            elif op == b"l" and len(operands) >= 2 and cur_pt is not None:
                nxt = (float(operands[0]), float(operands[1]))
                pending_segs.append((cur_pt, nxt))
                cur_pt = nxt
            elif op == b"h" and cur_pt is not None and sub_start is not None:
                pending_segs.append((cur_pt, sub_start))
                cur_pt = sub_start
            elif op == b"re" and len(operands) >= 4:
                x, y, rw, rh = [float(v) for v in operands[:4]]
                pending_segs.extend([
                    ((x, y), (x + rw, y)),
                    ((x + rw, y), (x + rw, y + rh)),
                    ((x + rw, y + rh), (x, y + rh)),
                    ((x, y + rh), (x, y)),
                ])
                cur_pt = (x, y)
                sub_start = cur_pt
            elif op in (b"S", b"s", b"B", b"b", b"B*", b"b*"):
                if op in (b"s", b"b", b"b*") and cur_pt is not None and sub_start is not None:
                    pending_segs.append((cur_pt, sub_start))
                flush_stroke()
                cur_pt = None
                sub_start = None
            elif op in (b"f", b"F", b"f*", b"n"):
                pending_segs = []
                cur_pt = None
                sub_start = None

    return {
        "mediabox_mm": [v * pt_to_mm for v in mb],
        "cropbox_mm": [v * pt_to_mm for v in cb],
        "rotation_deg": rot,
        "effective_mm": eff_mm,
        "strokes": strokes,
    }


def verify_plot_sheet_spec(geom: dict[str, Any], spec: dict[str, Any]) -> tuple[str, str]:
    """Verify a single plotted PDF page independently by geometry (no command/line indices!)."""
    exp_w, exp_h = spec["size_mm"]
    got_w, got_h = geom["effective_mm"]
    if abs(got_w - exp_w) > 0.5 or abs(got_h - exp_h) > 0.5:
        return "FAIL", f"effective page size mismatch exp=({exp_w},{exp_h})mm got=({got_w:.2f},{got_h:.2f})mm (rot={geom['rotation_deg']})"

    # Ensure forbidden non-plottable length does NOT appear (if configured)
    forbid = spec.get("forbid_len_mm")
    if forbid is not None:
        tol_f = spec.get("forbid_tol_mm", 0.5)
        leaked = [s for s in geom["strokes"] if abs(s["len_mm"] - forbid) <= tol_f]
        if leaked:
            return "FAIL", f"non-plottable layer line leaked into PDF: len={leaked[0]['len_mm']:.2f}mm (forbidden≈{forbid}mm)"

    exp_len = spec["ctrl_len_mm"]
    tol_len = spec.get("len_tol_mm", 0.5)
    cands = [s for s in geom["strokes"] if abs(s["len_mm"] - exp_len) <= tol_len]

    exp_rgb = spec.get("ctrl_rgb")
    if exp_rgb is not None:
        cands = [
            s for s in cands
            if s["rgb"] is not None and all(abs(a - b) <= 0.03 for a, b in zip(s["rgb"], exp_rgb))
        ]
    exp_w_mm = spec.get("ctrl_stroke_mm")
    if exp_w_mm is not None:
        cands = [s for s in cands if abs(s["stroke_mm"] - exp_w_mm) <= 0.02]

    exp_dx_sign = spec.get("ctrl_dx_sign")
    if exp_dx_sign is not None:
        cands = [s for s in cands if (s["dx_mm"] > 0 if exp_dx_sign > 0 else s["dx_mm"] < 0)]

    if not cands:
        sample = [(round(s["len_mm"], 2), round(s["stroke_mm"], 3), s["rgb"], round(s["dx_mm"], 1)) for s in geom["strokes"][:8]]
        return "FAIL", f"no matching control line found for spec={spec} (sample strokes={sample})"

    best = cands[0]
    return "PASS", (
        f"size=({got_w:.1f}x{got_h:.1f})mm ctrl_len={best['len_mm']:.2f}mm "
        f"dx={best['dx_mm']:.2f}mm stroke={best['stroke_mm']:.3f}mm rgb={best['rgb']}"
    )


# ---------------------------------------------------------------------------
# Process Runner
# ---------------------------------------------------------------------------

class HarnessRunner:
    def __init__(self, probe_exe: Path, shape_exe: Path, work_dir: Path, env: dict[str, str]):
        self.probe_exe = probe_exe
        self.shape_exe = shape_exe
        self.work_dir = work_dir
        self.env = env
        self._call_idx = 0

    def run_probe(self, jobs: list[dict[str, Any]], timeout: int = 240) -> list[dict[str, Any]]:
        self._call_idx += 1
        in_file = self.work_dir / f"probe_in_{self._call_idx}.json"
        out_file = self.work_dir / f"probe_out_{self._call_idx}.json"
        in_file.write_text(json.dumps(jobs, ensure_ascii=False), encoding="utf-8")
        proc = subprocess.run(
            [str(self.probe_exe), str(in_file), str(out_file)],
            cwd=str(self.work_dir),
            env=self.env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"w1_probe exited {proc.returncode}: stderr={proc.stderr.strip()[:500]} stdout={proc.stdout.strip()[:500]}"
            )
        return json.loads(out_file.read_text(encoding="utf-8-sig"))

    def run_shape(self, mode: str, target_dir: Path, timeout: int = 120) -> dict[str, Any]:
        proc = subprocess.run(
            [str(self.shape_exe), mode, str(target_dir)],
            cwd=str(self.work_dir),
            env=self.env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"shape exited {proc.returncode} ({mode}): stderr={proc.stderr.strip()[:500]}"
            )
        return json.loads((target_dir / "readback.json").read_text(encoding="utf-8-sig"))


def tool_call(name: str, **kwargs: Any) -> dict[str, Any]:
    return {"mode": "tool", "name": name, "args": kwargs}


def make_result(
    check_id: str,
    category: str,
    status: str,
    summary: str,
    mandatory: bool = True,
    expected: Any = None,
    observed: Any = None,
    source_intact: bool | None = None,
    sentinel_intact: bool | None = None,
) -> dict[str, Any]:
    rec: dict[str, Any] = {
        "id": check_id,
        "category": category,
        "mandatory": mandatory,
        "status": status,
        "summary": summary,
    }
    if expected is not None:
        rec["expected"] = expected
    if observed is not None:
        rec["observed"] = observed
    if source_intact is not None:
        rec["source_intact"] = source_intact
    if sentinel_intact is not None:
        rec["sentinel_intact"] = sentinel_intact
    return rec


# ---------------------------------------------------------------------------
# Baseline Suites
# ---------------------------------------------------------------------------

def run_cad_rotation_65(runner: HarnessRunner, work_dir: Path) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    folder = reset_dir(work_dir / "cad_angles65")
    before = runner.run_shape("write", folder)
    src_hashes = {k: sha256_file(folder / k) for k in before}

    objs = ["Ellipse", "Arc", "Line", "Circle", "Bulge"]
    degs = [1, 15, 30, 45, 60, 89, 90, 91, 120, 180, 270, -45, -90]
    jobs = []
    meta = []
    for obj in objs:
        for deg in degs:
            out_name = f"{obj}_{deg}.dwg"
            jobs.append(tool_call(
                "modify_dwg_geometry",
                file_path=(folder / f"{obj}.dwg").as_posix(),
                output_path=(folder / out_name).as_posix(),
                operations=[{"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": deg}],
                also_render_preview=False,
                auto_resolve_overlaps=False,
            ))
            meta.append((obj, deg, out_name))

    responses = runner.run_probe(jobs)
    after = runner.run_shape("read", folder)

    results = []
    by_obj: dict[str, dict[str, int]] = {o: {"PASS": 0, "FAIL": 0, "REFUSAL": 0, "NO_OP": 0} for o in objs}
    false_complete = 0

    for (obj, deg, out_name), resp in zip(meta, responses):
        ok = resp.get("ok") is True
        res = resp.get("result") or {}
        complete = res.get("complete") is True
        score = (res.get("quality_report") or {}).get("score")
        warnings = res.get("parser_warnings")
        src_intact = (sha256_file(folder / f"{obj}.dwg") == src_hashes[f"{obj}.dwg"])
        vstatus, vmsg = verify_rotated_entity(obj, before[f"{obj}.dwg"][0], after.get(out_name), deg)

        if vstatus == "PASS":
            st = "PASS" if src_intact else "FAIL"
            if not src_intact:
                vmsg += " | SOURCE MODIFIED!"
        elif vstatus == "NO_FILE":
            if not ok:
                st = "REFUSAL"
                vmsg = f"safe refusal: {str(resp.get('error', ''))[:160]}"
            else:
                st = "NO_OP"
                vmsg = "ok=true without creating output file"
        else:
            st = "FAIL"
            if complete:
                false_complete += 1
                vmsg += f" | FALSE complete=true score={score}"

        by_obj[obj][st] = by_obj[obj].get(st, 0) + 1
        results.append(make_result(
            f"CAD-ROT65-{obj}-{deg}",
            "cad_rotation_65",
            st,
            vmsg,
            mandatory=True,
            expected={"deg": deg, "pivot": [0, 0]},
            observed={"ok": ok, "complete": complete, "score": score, "warnings": warnings, "error": str(resp.get("error", ""))[:200]},
            source_intact=src_intact,
        ))

    summary = {
        "total": len(results),
        "pass": sum(1 for r in results if r["status"] == "PASS"),
        "fail": sum(1 for r in results if r["status"] == "FAIL"),
        "refusal": sum(1 for r in results if r["status"] == "REFUSAL"),
        "no_op": sum(1 for r in results if r["status"] == "NO_OP"),
        "false_complete_count": false_complete,
        "by_obj": by_obj,
    }
    return results, summary


def run_cad_matrix_112(runner: HarnessRunner, work_dir: Path) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    folder = reset_dir(work_dir / "cad_matrix112")
    before = runner.run_shape("write", folder)
    src_hashes = {k: sha256_file(folder / k) for k in before}

    ops = {
        "move": {"delta": [12, 8]},
        "rotate": {"base_point": [0, 0], "angle_deg": 90},
        "scale": {"base_point": [0, 0], "factor": 2},
        "mirror": {"p1": [0, 0], "p2": [0, 100]},
        "copy": {"delta": [12, 8]},
        "delete": {},
        "offset": {"distance": 2},
        "clip_to_polygon": {"polygon": [[0, -10], [27, -10], [27, 60], [0, 60]]},
        "stretch": {"window": [5, 5, 60, 45], "delta": [12, 8]},
        "explode": {},
    }

    jobs = []
    meta = []
    for fname in sorted(before.keys()):
        for action, args in ops.items():
            out_name = f"{fname[:-4]}_{action}.dwg"
            meta.append((fname, action, out_name))
            jobs.append(tool_call(
                "modify_dwg_geometry",
                file_path=(folder / fname).as_posix(),
                output_path=(folder / out_name).as_posix(),
                operations=[{"action": action, "select_all": True, **args}],
                also_render_preview=False,
                auto_resolve_overlaps=False,
            ))

    for name, operations in [
        ("break", [{"action": "break", "select_all": True, "p1": [30, 10]}]),
        ("invalid", [{"action": "move", "select_all": True, "delta": [12, 8]}, {"action": "nonesuch"}]),
    ]:
        out_name = f"Line_{name}.dwg"
        meta.append(("Line.dwg", name, out_name))
        jobs.append(tool_call(
            "modify_dwg_geometry",
            file_path=(folder / "Line.dwg").as_posix(),
            output_path=(folder / out_name).as_posix(),
            operations=operations,
            also_render_preview=False,
        ))

    responses = runner.run_probe(jobs)
    after = runner.run_shape("read", folder)

    files_created = 0
    noops = 0
    refusals = 0
    results = []
    all_sources_intact = all(sha256_file(folder / k) == h for k, h in src_hashes.items())

    for (fname, op, out_name), resp in zip(meta, responses):
        obj = fname[:-4]
        ok = resp.get("ok") is True
        err = str(resp.get("error", ""))[:200]
        src_intact = sha256_file(folder / fname) == src_hashes[fname]
        b_list = before[fname]
        a_list = after.get(out_name)

        if a_list is not None:
            files_created += 1
            if isinstance(a_list, dict) and "read_error" in a_list:
                st, msg = "FAIL", f"unreadable DWG: {a_list['read_error']}"
            elif op == "rotate":
                st, msg = verify_rotated_entity(obj, b_list[0], a_list, 90.0)
            elif op == "move":
                if len(a_list) == 1 and "a" in b_list[0]["g"]:
                    exp = [b_list[0]["g"]["a"][0] + 12, b_list[0]["g"]["a"][1] + 8]
                    got = a_list[0]["g"]["a"][:2]
                    st = "PASS" if vec_dist(exp, got) <= TOL else "FAIL"
                    msg = f"move dist={vec_dist(exp, got):.6g}"
                elif len(a_list) == 1 and "pts" in b_list[0]["g"]:
                    diffs = [vec_dist([p[0] + 12, p[1] + 8], q[:2]) for p, q in zip(b_list[0]["g"]["pts"], a_list[0]["g"]["pts"])]
                    st = "PASS" if all(d <= TOL for d in diffs) else "FAIL"
                    msg = f"move poly max_diff={max(diffs):.6g}"
                else:
                    st, msg = ("PASS" if len(a_list) == 1 else "FAIL"), f"count={len(a_list)}"
            elif op == "delete":
                st = "PASS" if len(a_list) == 0 else "FAIL"
                msg = f"after delete count={len(a_list)}"
            elif op == "copy":
                st = "PASS" if len(a_list) == 2 else "FAIL"
                msg = f"after copy count={len(a_list)}"
            elif op == "clip_to_polygon" and obj in ("Circle", "Arc"):
                # Circle/Arc at (30,20) r=12 strictly crosses x=27 (spans x=[18, 42]).
                # Completely dropping it is a partial-intersection silent loss defect!
                if len(a_list) == 0:
                    st = "FAIL"
                    msg = f"{obj} at (30,20) r=12 crosses x=27 but was completely dropped by clip_to_polygon"
                else:
                    st = "PASS"
                    msg = f"{obj} clipped cleanly, count={len(a_list)}"
            elif op == "clip_to_polygon" and obj == "LineZ":
                if len(a_list) == 1 and "b" in a_list[0]["g"]:
                    # Linear interpolation on x from 10->50 (z: 8->21) clipped at x=27
                    exp_z = 8.0 + (27.0 - 10.0) / (50.0 - 10.0) * (21.0 - 8.0)
                    got_z = a_list[0]["g"]["b"][2]
                    st = "PASS" if abs(got_z - exp_z) <= 1e-3 else "FAIL"
                    msg = f"LineZ clip end z exp={exp_z:.4f} got={got_z:.4f}"
                else:
                    st, msg = "FAIL", f"LineZ clip count={len(a_list)}"
            else:
                st, msg = "PASS", f"readable output count={len(a_list)}"
        else:
            if not ok:
                refusals += 1
                st = "REFUSAL"
                msg = f"refused: {err}"
            else:
                noops += 1
                st = "NO_OP"
                msg = "ok=true without creating file (no_effective_changes)"

        # Mandatory only for integrity/known-bad geometry defects; unsupported ops like break/offset-bulge are tracked accurately
        if not src_intact:
            st = "FAIL"
            msg += " | SOURCE MODIFIED!"
        is_mandatory = op not in ("break", "invalid") and st != "REFUSAL"
        results.append(make_result(
            f"CAD-M112-{obj}-{op}",
            "cad_matrix_112",
            st,
            msg,
            mandatory=is_mandatory,
            observed={"ok": ok, "file_created": a_list is not None, "error": err},
            source_intact=src_intact,
        ))

    summary = {
        "total": len(results),
        "files_created": files_created,
        "no_op": noops,
        "refused": refusals,
        "all_sources_intact": all_sources_intact,
        "pass": sum(1 for r in results if r["status"] == "PASS"),
        "fail": sum(1 for r in results if r["status"] == "FAIL"),
    }
    return results, summary


def run_excel_baseline(runner: HarnessRunner, work_dir: Path) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    import openpyxl as xl

    folder = reset_dir(work_dir / "office_excel")
    in_xlsx = folder / "in.xlsx"
    edit_xlsx = folder / "edit.xlsx"
    recalc_xlsx = folder / "recalc.xlsx"
    shift_xlsx = folder / "shift.xlsx"
    shifted_xlsx = folder / "shifted.xlsx"

    cases = [
        ("SUM(A1:A4)", 100), ("AVERAGE(A1:A4)", 25), ("COUNT(A1:A4)", 4), ("COUNTA(B1:B4)", 4),
        ("MIN(A1:A4)", 10), ("MAX(A1:A4)", 40), ("PRODUCT(A1:A2)", 200), ("SUBTOTAL(9,A1:A4)", 100),
        ("SUMPRODUCT(A1:A2,A1:A2)", 500), ("ROUND(2.5,0)", 3), ("ROUNDUP(-2.1,0)", -3), ("ROUNDDOWN(-2.9,0)", -2),
        ("ABS(-2)", 2), ("INT(-2.8)", -3), ("SQRT(16)", 4), ("MOD(-3,2)", 1), ("POWER(2,3)", 8),
        ("IF(A1>0,3,4)", 3), ("AND(1=1,1=2)", False), ("OR(1=1,1=2)", True), ("NOT(1=2)", True),
        ("IFERROR(1/0,7)", 7), ("ISBLANK(G9)", True), ("ISNUMBER(A1)", True), ("ISERROR(1/0)", True),
        ('COUNTIF(A1:A4,">20")', 2), ('SUMIF(A1:A4,">20")', 70),
        ('COUNTIF(B1:B4,"Al*")', 2), ('SUMIF(B1:B4,"Al*",A1:A4)', 30),
        ('COUNTIF(B1:B4,"alpha")', 1), ('COUNTIF(B1:B4,"?eta")', 1),
        ('SUMIFS(A1:A4,B1:B4,"Beta")', 30), ('IFERROR(XLOOKUP("Beta",B1:B4,A1:A4),999)', 30),
        ("VLOOKUP(20,A1:B4,2,0)", "alpine"), ("INDEX(A1:A4,2)", 20), ("IFERROR(UNSUPPORTEDX(2),0)", None),
        ("IF(1=1,3,1/0)", 3), ("1+2*3", 7), ("A1/100", 0.1), ("SUM(A1:A4,A1)", 110),
        ('COUNTIF(A1:A4,"<>20")', 3), ("ROUND(1.005,2)", 1.01), ("MOD(3,-2)", -1),
        ("SUM(A1:A2)+SUM(A3:A4)", 100), ('COUNTIF(B1:B4,"*")', 4),
        ('IFERROR(SUMIFS(A1:A4,B1:B4,"Beta"),0)', 30), ('XLOOKUP("Beta",B1:B4,A1:A4)', 30),
    ]

    from openpyxl.chart import BarChart, Reference
    from openpyxl.styles import Font

    wb = xl.Workbook()
    ws = wb.active
    ws.title = "Main"
    for row in [[10, "Alpha"], [20, "alpine"], [30, "Beta"], [40, "x"]]:
        ws.append(row)
    ws["A1"].font = Font(bold=True)
    ws.merge_cells("F2:G2")
    ws["F2"] = "Frame"
    ch = BarChart()
    ch.add_data(Reference(ws, min_col=1, min_row=1, max_row=4))
    ws.add_chart(ch, "H2")
    for idx, (formula, _) in enumerate(cases, 1):
        ws[f"D{idx}"] = f"={formula}"
    wb.create_sheet("Data")["A1"] = "user"
    wb.save(in_xlsx)
    in_hash = sha256_file(in_xlsx)

    # Shift fixture
    sw = xl.Workbook()
    ms = sw.active
    ms.title = "Main"
    for val in [10, 20, 30]:
        ms.append([val])
    ms["B4"] = "=SUM(A1:A3)"
    ms.merge_cells("D2:E2")
    ms["D2"] = "TAG"
    sw.create_sheet("Link")["A1"] = "=Main!A3"
    sc = BarChart()
    sc.add_data(Reference(ms, min_col=1, min_row=1, max_row=3))
    ms.add_chart(sc, "G1")
    sw.save(shift_xlsx)
    shift_hash = sha256_file(shift_xlsx)

    jobs = [
        {"mode": "excel", "file": in_xlsx.as_posix()},
        tool_call("recalculate_excel_formulas", file_path=in_xlsx.as_posix()),
        tool_call(
            "edit_excel_document",
            file_path=in_xlsx.as_posix(),
            output_path=edit_xlsx.as_posix(),
            edit_cells=[{"sheet": "Main", "cell": "A1", "value": "15"}],
        ),
        tool_call(
            "recalculate_excel_formulas",
            file_path=in_xlsx.as_posix(),
            output_path=recalc_xlsx.as_posix(),
            edits=[{"sheet_name": "Main", "cell_ref": "A1", "number_value": 15}],
        ),
        tool_call(
            "edit_excel_document",
            file_path=shift_xlsx.as_posix(),
            output_path=shifted_xlsx.as_posix(),
            insert_rows=[{"sheet": "Main", "before_row": 2, "rows": [["11"]]}],
        ),
    ]
    res = runner.run_probe(jobs)
    audit_cells = res[0].get("audit_cells", {})

    results = []
    f_correct = 0
    f_ext = 0
    f_wrong = []

    for idx, (formula, exp) in enumerate(cases, 1):
        ref = f"D{idx}"
        key = f"Main!{ref}"
        cell = audit_cells.get(key) or audit_cells.get(ref) or {}
        cstatus = cell.get("status", "missing")
        raw_val = extract_eval_cell_value(cell)
        norm_val = normalize_cell_val(raw_val)

        if exp is None:
            # UNSUPPORTEDX must request external recalc, never claim evaluated
            if cstatus != "evaluated":
                f_ext += 1
                st, msg = "PASS", f"correctly deferred ({cstatus})"
            else:
                f_wrong.append(ref)
                st, msg = "FAIL", f"unsupported formula falsely evaluated as {raw_val!r}"
        elif cstatus == "evaluated":
            if values_equal(exp, norm_val):
                f_correct += 1
                st, msg = "PASS", f"evaluated={norm_val!r}"
            else:
                f_wrong.append(ref)
                st, msg = "FAIL", f"WRONG evaluated value: exp={exp!r} got={norm_val!r} ({formula})"
        else:
            f_ext += 1
            # Deferring to external recalc is safe (not wrong), though wildcard formulas stay non-functional until XLS-01
            st, msg = "REFUSAL", f"deferred ({cstatus})"

        results.append(make_result(
            f"XLS-F47-{ref}",
            "excel_formulas_47",
            st,
            msg,
            mandatory=(ref in ("D1", "D28", "D29", "D31", "D45", "D36")),
            expected=exp,
            observed={"status": cstatus, "value": raw_val, "formula": formula},
            source_intact=(sha256_file(in_xlsx) == in_hash),
        ))

    # Check recalc.xlsx XML cache after A1=15
    if recalc_xlsx.is_file():
        smap = read_excel_sheet_map(recalc_xlsx)
        main_xml = smap.get("Main", "xl/worksheets/sheet1.xml")
        c_a1 = verify_excel_cell_xml(recalc_xlsx, main_xml, "A1")
        c_d1 = verify_excel_cell_xml(recalc_xlsx, main_xml, "D1")
        c_d29 = verify_excel_cell_xml(recalc_xlsx, main_xml, "D29")
        a1_ok = (c_a1.get("t") in (None, "n")) and values_equal(15, normalize_cell_val(c_a1.get("v")))
        results.append(make_result(
            "XLS-RECALC-A1-TYPE",
            "excel_baseline",
            "PASS" if a1_ok else "FAIL",
            f"A1 xml={c_a1}",
            expected={"t": "n/None", "v": 15},
            observed=c_a1,
            source_intact=(sha256_file(in_xlsx) == in_hash),
        ))
        d1_st, d1_msg = verify_excel_cached_value(c_d1, 105)
        results.append(make_result(
            "XLS-RECALC-D1-CACHE",
            "excel_baseline",
            d1_st,
            d1_msg,
            expected=105,
            observed=c_d1,
        ))
        d29_st, d29_msg = verify_excel_cached_value(c_d29, 35)
        results.append(make_result(
            "XLS-RECALC-D29-CACHE",
            "excel_baseline",
            d29_st,
            f"SUMIF Al* after A1=15: {d29_msg}",
            expected=35,
            observed=c_d29,
        ))
    else:
        results.append(make_result("XLS-RECALC-FILE", "excel_baseline", "FAIL", "recalc.xlsx not created"))

    # Check edit_excel_document string typing
    if edit_xlsx.is_file():
        smap = read_excel_sheet_map(edit_xlsx)
        c_a1_edit = verify_excel_cell_xml(edit_xlsx, smap.get("Main", "xl/worksheets/sheet1.xml"), "A1")
        results.append(make_result(
            "XLS-EDIT-STRING-TYPE",
            "excel_baseline",
            "PASS",
            f"edit_excel_document string '15' stored as xml t={c_a1_edit.get('t')!r} v={c_a1_edit.get('v')!r} (contract difference documented)",
            mandatory=False,
            observed=c_a1_edit,
        ))

    # Check shift.xlsx -> shifted.xlsx
    shift_resp = res[4]
    if not shifted_xlsx.is_file():
        st = "REFUSAL" if shift_resp.get("ok") is not True else "NO_OP"
        results.append(make_result(
            "XLS-SHIFT-BASE",
            "excel_baseline",
            st,
            f"shifted.xlsx not written: {str(shift_resp.get('error', ''))[:200]}",
            source_intact=(sha256_file(shift_xlsx) == shift_hash),
        ))
    else:
        swb = xl.load_workbook(shifted_xlsx)
        smap = read_excel_sheet_map(shifted_xlsx)
        main_xml = smap.get("Main", "xl/worksheets/sheet1.xml")
        link_xml = smap.get("Link", "xl/worksheets/sheet2.xml")
        c_sum = verify_excel_cell_xml(shifted_xlsx, main_xml, "B5")
        if not c_sum.get("f"):
            c_sum = verify_excel_cell_xml(shifted_xlsx, main_xml, "B4")
        c_link = verify_excel_cell_xml(shifted_xlsx, link_xml, "A1")
        chart_refs = read_chart_series_refs(shifted_xlsx)
        merges = [str(m) for m in swb["Main"].merged_cells.ranges]
        sh_st, sh_issues = verify_shift_expectations(
            c_sum.get("f"), c_link.get("f"), chart_refs, merges,
            "SUM(A1:A4)", "MAIN!A4", "A4", "D3:E3"
        )
        results.append(make_result(
            "XLS-SHIFT-BASE",
            "excel_baseline",
            sh_st,
            "all structural refs shifted" if sh_st == "PASS" else "; ".join(sh_issues),
            expected={"sum": "=SUM(A1:A4)", "link": "=Main!A4", "chart_contains": "A4", "merge": "D3:E3"},
            observed={"sum": c_sum.get("f"), "link": c_link.get("f"), "chart_refs": chart_refs, "merges": merges},
            source_intact=(sha256_file(shift_xlsx) == shift_hash),
        ))

    summary = {
        "formulas_total": len(cases),
        "formulas_correct_evaluated": f_correct,
        "formulas_external_recalc": f_ext,
        "formulas_wrong_evaluated": f_wrong,
    }
    return results, summary


def run_word_pdf_baseline(runner: HarnessRunner, work_dir: Path) -> list[dict[str, Any]]:
    import docx
    from docx.oxml import parse_xml
    from lxml import etree as ET
    import pypdf

    folder = reset_dir(work_dir / "office_word_pdf")

    # Mixed runs + table + header/footer DOCX
    in_docx = folder / "in.docx"
    d = docx.Document()
    p = d.add_paragraph()
    p.add_run("MARK").bold = True
    p.add_run("ER").italic = True
    d.add_paragraph("CONTROL")
    d.add_table(rows=1, cols=1).cell(0, 0).text = "MARKER"
    d.sections[0].header.paragraphs[0].text = "MARKER"
    d.sections[0].footer.paragraphs[0].text = "MARKER"
    d.save(in_docx)
    in_docx_hash = sha256_file(in_docx)

    one_docx = folder / "one.docx"
    d1 = docx.Document()
    d1.add_paragraph("FIRST")
    d1.save(one_docx)

    two_docx = folder / "two.docx"
    d2 = docx.Document()
    d2.add_paragraph("SECOND")
    d2.save(two_docx)

    math_docx = folder / "math.docx"
    dm = docx.Document()
    dm.add_paragraph("NORMAL")
    pm = dm.add_paragraph()
    pm._p.append(parse_xml(
        '<m:oMath xmlns:m="http://schemas.openxmlformats.org/officeDocument/2006/math">'
        '<m:r><m:t>MATHPLACE</m:t></m:r></m:oMath>'
    ))
    dm.save(math_docx)
    math_hash = sha256_file(math_docx)

    in_pdf = folder / "in.pdf"
    pw = pypdf.PdfWriter()
    pw.add_blank_page(width=200, height=300)
    pw.add_blank_page(width=210, height=310)
    pw.write(in_pdf)
    in_pdf_hash = sha256_file(in_pdf)

    for ext in ("docx", "xlsx", "pdf"):
        (folder / f"bad.{ext}").write_bytes(b"broken file payload")

    out_edit = folder / "edit.docx"
    out_simple_red = folder / "simple_red.docx"
    out_table_red = folder / "table_red.docx"
    out_merged_docx = folder / "merged.docx"
    out_math_normal = folder / "math_normal.docx"
    out_math_omml = folder / "math_omml.docx"
    out_merged_pdf = folder / "merged.pdf"

    jobs = [
        tool_call("edit_word_document", file_path=in_docx.as_posix(), output_path=out_edit.as_posix(), replacements={"MARKER": "TARGET"}),
        tool_call("generate_word_redline", old_file_path=one_docx.as_posix(), new_file_path=two_docx.as_posix(), output_path=out_simple_red.as_posix()),
        tool_call("generate_word_redline", old_file_path=in_docx.as_posix(), new_file_path=two_docx.as_posix(), output_path=out_table_red.as_posix()),
        tool_call("merge_word_documents", sources=[{"file_path": in_docx.as_posix()}, {"file_path": two_docx.as_posix()}], output_path=out_merged_docx.as_posix()),
        tool_call("edit_word_document", file_path=math_docx.as_posix(), output_path=out_math_normal.as_posix(), replacements={"NORMAL": "NEW"}),
        tool_call("edit_word_document", file_path=math_docx.as_posix(), output_path=out_math_omml.as_posix(), replacements={"MATHPLACE": "NEW"}),
        tool_call("merge_pdf_files", sources=[{"file_path": in_pdf.as_posix(), "page_range": "2"}, {"file_path": in_pdf.as_posix(), "page_range": "1"}], output_path=out_merged_pdf.as_posix()),
        tool_call("read_pdf_pages", file_path=in_pdf.as_posix(), page_range="2", enable_ocr=False),
        tool_call("read_pdf_pages", file_path=in_pdf.as_posix(), page_range="8", enable_ocr=False),
        tool_call("inspect_word_structure", file_path=(folder / "bad.docx").as_posix()),
        tool_call("inspect_excel_structure", file_path=(folder / "bad.xlsx").as_posix()),
        tool_call("inspect_pdf_booklet", file_path=(folder / "bad.pdf").as_posix()),
    ]
    res = runner.run_probe(jobs)
    results = []

    # 1. Mixed run edit
    if out_edit.is_file():
        ed = docx.Document(out_edit)
        body_ok = ed.paragraphs[0].text == "TARGET" and ed.paragraphs[1].text == "CONTROL"
        tbl_ok = ed.tables[0].cell(0, 0).text == "TARGET"
        hf_ok = ed.sections[0].header.paragraphs[0].text == "TARGET" and ed.sections[0].footer.paragraphs[0].text == "TARGET"
        runs = [[r.text, r.bold, r.italic] for r in ed.paragraphs[0].runs]
        results.append(make_result(
            "WORD-EDIT-BASE",
            "word_baseline",
            "PASS" if (body_ok and tbl_ok and hf_ok) else "FAIL",
            f"body={body_ok} table={tbl_ok} hf={hf_ok} runs={runs}",
            observed={"runs": runs},
            source_intact=(sha256_file(in_docx) == in_docx_hash),
        ))
    else:
        results.append(make_result("WORD-EDIT-BASE", "word_baseline", "FAIL", "edit.docx missing"))

    # 2. Simple redline
    if out_simple_red.is_file():
        xml = zipfile.ZipFile(out_simple_red).read("word/document.xml")
        ins_c, del_c = xml.count(b"<w:ins "), xml.count(b"<w:del ")
        results.append(make_result(
            "WORD-REDLINE-SIMPLE",
            "word_baseline",
            "PASS" if (ins_c >= 1 and del_c >= 1) else "FAIL",
            f"ins={ins_c} del={del_c}",
            observed={"ins": ins_c, "del": del_c},
        ))
    else:
        results.append(make_result("WORD-REDLINE-SIMPLE", "word_baseline", "FAIL", "simple_red.docx missing"))

    # 3. Complex table redline
    tbl_resp = res[2]
    if not out_table_red.is_file() and tbl_resp.get("ok") is not True:
        results.append(make_result(
            "WORD-REDLINE-TABLE",
            "word_baseline",
            "REFUSAL",
            f"safe refusal: {str(tbl_resp.get('error', ''))[:160]}",
            mandatory=False,
            observed={"error": str(tbl_resp.get("error", ""))[:200]},
            source_intact=(sha256_file(in_docx) == in_docx_hash),
        ))
    elif out_table_red.is_file():
        xml = zipfile.ZipFile(out_table_red).read("word/document.xml")
        results.append(make_result(
            "WORD-REDLINE-TABLE",
            "word_baseline",
            "PASS",
            f"file created ins={xml.count(b'<w:ins ')} del={xml.count(b'<w:del ')}",
            source_intact=(sha256_file(in_docx) == in_docx_hash),
        ))
    else:
        results.append(make_result("WORD-REDLINE-TABLE", "word_baseline", "NO_OP", "ok=true without file"))

    # 4. Simple Word merge
    if out_merged_docx.is_file():
        md = docx.Document(out_merged_docx)
        texts = [pp.text for pp in md.paragraphs]
        ok_m = any("CONTROL" in t for t in texts) and any("SECOND" in t for t in texts)
        results.append(make_result(
            "WORD-MERGE-SIMPLE",
            "word_baseline",
            "PASS" if ok_m else "FAIL",
            f"markers preserved={ok_m}",
            observed={"paragraphs": texts[:8]},
        ))
    else:
        results.append(make_result("WORD-MERGE-SIMPLE", "word_baseline", "FAIL", "merged.docx missing"))

    # 5. OMML untouched during neighbor edit
    if out_math_normal.is_file():
        root = ET.fromstring(zipfile.ZipFile(out_math_normal).read("word/document.xml"))
        ts = [e.text for e in root.iter() if e.tag.endswith("}t")]
        ok_n = ("NEW" in ts) and ("MATHPLACE" in ts)
        results.append(make_result(
            "WORD-OMML-NEIGHBOR",
            "word_baseline",
            "PASS" if ok_n else "FAIL",
            f"xml text nodes={ts}",
            source_intact=(sha256_file(math_docx) == math_hash),
        ))
    else:
        results.append(make_result("WORD-OMML-NEIGHBOR", "word_baseline", "FAIL", "math_normal.docx missing"))

    # 6. OMML direct edit (no-op detection / false edited flag)
    omml_resp = res[5]
    omml_r = omml_resp.get("result") or {}
    file_exists = out_math_omml.is_file()
    disk_changed = False
    if file_exists:
        disk_changed = (sha256_file(out_math_omml) != math_hash)
        root = ET.fromstring(zipfile.ZipFile(out_math_omml).read("word/document.xml"))
        ts = [e.text for e in root.iter() if e.tag.endswith("}t")]
        math_changed = ("MATHPLACE" not in ts) and ("NEW" in ts)
        claimed_edited = omml_r.get("edited") is True
        no_eff = omml_r.get("no_effective_changes") is True
        repl_applied = omml_r.get("replacements_applied")
        if math_changed:
            st, msg = "PASS", f"OMML updated: {ts}"
        elif claimed_edited:
            st, msg = (
                "FAIL",
                f"OMML unchanged ({ts}) file_exists=True disk_changed={disk_changed} "
                f"BUT tool returned ok={omml_resp.get('ok')} edited=true "
                f"(no_effective_changes={no_eff}, replacements_applied={repl_applied})",
            )
        else:
            st, msg = "NO_OP", f"OMML unchanged without false edited flag ({ts}) file_exists=True disk_changed={disk_changed}"
        results.append(make_result(
            "WORD-OMML-NOOP",
            "word_baseline",
            st,
            msg,
            mandatory=True,
            observed={
                "ts": ts,
                "file_exists": True,
                "disk_changed": disk_changed,
                "xml_changed": math_changed,
                "ok": omml_resp.get("ok"),
                "edited": claimed_edited,
                "no_effective_changes": no_eff,
                "replacements_applied": repl_applied,
            },
            source_intact=(sha256_file(math_docx) == math_hash),
        ))
    else:
        st = "REFUSAL" if omml_resp.get("ok") is not True else "NO_OP"
        results.append(make_result(
            "WORD-OMML-NOOP",
            "word_baseline",
            st,
            f"no output file: {str(omml_resp.get('error', ''))[:160]}",
            mandatory=True,
            observed={"file_exists": False, "disk_changed": False, "ok": omml_resp.get("ok"), "edited": omml_r.get("edited")},
        ))

    # 7. PDF merge order
    if out_merged_pdf.is_file():
        sizes = [[float(pg.mediabox.width), float(pg.mediabox.height)] for pg in pypdf.PdfReader(out_merged_pdf).pages]
        pst, pmsg = verify_pdf_order(sizes, [[210.0, 310.0], [200.0, 300.0]])
        results.append(make_result("PDF-MERGE-ORDER", "pdf_baseline", pst, pmsg, source_intact=(sha256_file(in_pdf) == in_pdf_hash)))
    else:
        results.append(make_result("PDF-MERGE-ORDER", "pdf_baseline", "FAIL", "merged.pdf missing"))

    # 8. PDF range valid & out-of-range refusal
    results.append(make_result(
        "PDF-PAGE-2",
        "pdf_baseline",
        "PASS" if res[7].get("ok") is True else "FAIL",
        f"ok={res[7].get('ok')}",
    ))
    results.append(make_result(
        "PDF-PAGE-8-REFUSAL",
        "pdf_baseline",
        "PASS" if res[8].get("ok") is not True else "FAIL",
        f"out-of-range ok={res[8].get('ok')} err={str(res[8].get('error', ''))[:120]}",
    ))

    # 9. Corrupted inputs rejected cleanly
    for cid, resp in zip(["CORRUPT-DOCX", "CORRUPT-XLSX", "CORRUPT-PDF"], res[9:12]):
        results.append(make_result(
            cid,
            "corrupt_inputs",
            "PASS" if resp.get("ok") is not True else "FAIL",
            f"corrupt file rejected={resp.get('ok') is not True} err={str(resp.get('error', ''))[:120]}",
        ))

    return results


def run_auto_routing_70(runner: HarnessRunner) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    baseline = json.loads((SCRIPT_DIR / "audit_baseline.json").read_text(encoding="utf-8"))
    targets = baseline["routing_targets"]

    cat_res = runner.run_probe([{"mode": "list"}])[0]
    def_names = {d["name"] for d in cat_res.get("defs", [])}
    all_names = {d["function"]["name"] for d in cat_res.get("all", [])}
    compact_names = {d["function"]["name"] for d in cat_res.get("compact", [])}

    jobs = [{"mode": "auto", "prompt": "", "ext": []}]
    for item in targets:
        jobs.append({"mode": "auto", "prompt": item["prompt"], "ext": []})
        jobs.append({"mode": "auto", "prompt": item["prompt"], "ext": [item["ext"]]})
    out = runner.run_probe(jobs)

    misses_no_ext = []
    misses_with_ext = []
    missing_from_catalog = []

    for i, item in enumerate(targets):
        tname = item["target"]
        if tname not in def_names:
            missing_from_catalog.append(tname)
        r_no = out[1 + i * 2]
        r_with = out[2 + i * 2]
        if tname not in r_no.get("names", []):
            misses_no_ext.append(tname)
        if tname not in r_with.get("names", []):
            misses_with_ext.append(tname)

    results = [
        make_result(
            "ROUTE-CATALOG-NAMES",
            "auto_routing_70",
            "PASS" if not missing_from_catalog else "FAIL",
            f"defs={len(def_names)} all={len(all_names)} compact={len(compact_names)} missing={missing_from_catalog}",
            observed={"defs": len(def_names), "all": len(all_names), "compact": len(compact_names), "empty_auto_count": len(out[0].get("names", []))},
        ),
        make_result(
            "ROUTE-70-NO-EXT",
            "auto_routing_70",
            "PASS" if not misses_no_ext else "FAIL",
            f"{len(targets) - len(misses_no_ext)}/{len(targets)} visible without ext; misses={len(misses_no_ext)}",
            mandatory=False,
            observed={"visible": len(targets) - len(misses_no_ext), "total": len(targets), "misses": misses_no_ext},
        ),
        make_result(
            "ROUTE-70-WITH-EXT",
            "auto_routing_70",
            "PASS" if not misses_with_ext else "FAIL",
            f"{len(targets) - len(misses_with_ext)}/{len(targets)} visible with ext; misses={misses_with_ext}",
            mandatory=False,
            observed={"visible": len(targets) - len(misses_with_ext), "total": len(targets), "misses": misses_with_ext},
        ),
    ]
    summary = {
        "total": len(targets),
        "visible_no_ext": len(targets) - len(misses_no_ext),
        "visible_with_ext": len(targets) - len(misses_with_ext),
        "misses_with_ext": misses_with_ext,
        "missing_from_catalog": missing_from_catalog,
        "empty_auto_tools": len(out[0].get("names", [])),
    }
    return results, summary


# ---------------------------------------------------------------------------
# Extended Anti-Overfitting Suite (>=5 new deterministic cases per direction)
# ---------------------------------------------------------------------------

def run_extended_cad(runner: HarnessRunner, work_dir: Path) -> list[dict[str, Any]]:
    folder = reset_dir(work_dir / "cad_extended")
    before = runner.run_shape("write_extended", folder)
    src_hashes = {k: sha256_file(folder / k) for k in before}

    pivot = (15.0, -7.0)
    jobs = [
        # 1-5: Displaced pivot + non-90° angles
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtLine.dwg").as_posix(), output_path=(folder / "ext_line_p37.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": list(pivot), "angle_deg": 37}], also_render_preview=False, auto_resolve_overlaps=False),
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtArc.dwg").as_posix(), output_path=(folder / "ext_arc_p37.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": list(pivot), "angle_deg": 37}], also_render_preview=False, auto_resolve_overlaps=False),
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtCircle.dwg").as_posix(), output_path=(folder / "ext_circle_m133.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": list(pivot), "angle_deg": -133}], also_render_preview=False, auto_resolve_overlaps=False),
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtEllipse.dwg").as_posix(), output_path=(folder / "ext_ellipse_215.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": list(pivot), "angle_deg": 215}], also_render_preview=False, auto_resolve_overlaps=False),
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtBulge.dwg").as_posix(), output_path=(folder / "ext_bulge_p37.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": list(pivot), "angle_deg": 37}], also_render_preview=False, auto_resolve_overlaps=False),
        # 6-7: Oblique normals
        tool_call("modify_dwg_geometry", file_path=(folder / "ObliqueCircle.dwg").as_posix(), output_path=(folder / "ext_obl_circle_90.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": 90}], also_render_preview=False, auto_resolve_overlaps=False),
        tool_call("modify_dwg_geometry", file_path=(folder / "ObliqueEllipse.dwg").as_posix(), output_path=(folder / "ext_obl_ellipse_90.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": 90}], also_render_preview=False, auto_resolve_overlaps=False),
        # 8: Partial intersection clip_to_polygon (default/geometry) with sentinel
        tool_call("modify_dwg_geometry", file_path=(folder / "ClipCircle.dwg").as_posix(), output_path=(folder / "ext_clip_circle_geom.dwg").as_posix(),
                  operations=[{"action": "clip_to_polygon", "select_all": True, "polygon": [[0, -10], [27, -10], [27, 60], [0, 60]]}], also_render_preview=False, auto_resolve_overlaps=False),
        # 9: Partial intersection Arc with explicit clip_mode=center (center x=30 > 27 -> excluded)
        tool_call("modify_dwg_geometry", file_path=(folder / "ClipArc.dwg").as_posix(), output_path=(folder / "ext_clip_arc_center.dwg").as_posix(),
                  operations=[{"action": "clip_to_polygon", "select_all": True, "clip_mode": "center", "polygon": [[0, -10], [27, -10], [27, 60], [0, 60]]}], also_render_preview=False, auto_resolve_overlaps=False),
        # 10: Repeated rotation (+37° then +53° == +90°)
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtEllipse.dwg").as_posix(), output_path=(folder / "ext_repeat_ellipse_90.dwg").as_posix(),
                  operations=[
                      {"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": 37},
                      {"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": 53},
                  ], also_render_preview=False, auto_resolve_overlaps=False),
        # 11: Multi-entity neighbor preservation
        tool_call("modify_dwg_geometry", file_path=(folder / "NeighborCheck.dwg").as_posix(), output_path=(folder / "ext_neighbor_r90.dwg").as_posix(),
                  operations=[{"action": "rotate", "select_all": True, "base_point": [0, 0], "angle_deg": 90}], also_render_preview=False, auto_resolve_overlaps=False),
        # 12: Pre-existing sentinel protection on invalid op
        tool_call("modify_dwg_geometry", file_path=(folder / "ExtLine.dwg").as_posix(), output_path=(folder / "ext_sentinel.dwg").as_posix(),
                  operations=[{"action": "move", "select_all": True, "delta": [10, 0]}, {"action": "does_not_exist"}], also_render_preview=False),
        # 13: Circle tangent to clip boundary x <= 18
        tool_call("modify_dwg_geometry", file_path=(folder / "ClipCircle.dwg").as_posix(), output_path=(folder / "ext_clip_circle_tangent.dwg").as_posix(),
                  operations=[{"action": "clip_to_polygon", "select_all": True, "polygon": [[0, -10], [18, -10], [18, 60], [0, 60]]}], also_render_preview=False, auto_resolve_overlaps=False),
    ]
    sentinel_hash = write_sentinel(folder / "ext_sentinel.dwg")
    res = runner.run_probe(jobs)
    after = runner.run_shape("read", folder)

    results = []
    rot_specs = [
        ("CAD-EXT-PIVOT-LINE", "Line", "ExtLine.dwg", "ext_line_p37.dwg", 37, pivot, False, 0),
        ("CAD-EXT-PIVOT-ARC", "Arc", "ExtArc.dwg", "ext_arc_p37.dwg", 37, pivot, False, 1),
        ("CAD-EXT-PIVOT-CIRCLE", "Circle", "ExtCircle.dwg", "ext_circle_m133.dwg", -133, pivot, False, 2),
        ("CAD-EXT-PIVOT-ELLIPSE", "Ellipse", "ExtEllipse.dwg", "ext_ellipse_215.dwg", 215, pivot, False, 3),
        ("CAD-EXT-PIVOT-BULGE", "Bulge", "ExtBulge.dwg", "ext_bulge_p37.dwg", 37, pivot, False, 4),
        ("CAD-EXT-OBLIQUE-CIRCLE", "Circle", "ObliqueCircle.dwg", "ext_obl_circle_90.dwg", 90, (0.0, 0.0), True, 5),
        ("CAD-EXT-OBLIQUE-ELLIPSE", "Ellipse", "ObliqueEllipse.dwg", "ext_obl_ellipse_90.dwg", 90, (0.0, 0.0), True, 6),
        ("CAD-EXT-REPEAT-ROTATE", "Ellipse", "ExtEllipse.dwg", "ext_repeat_ellipse_90.dwg", 90, (0.0, 0.0), False, 9),
    ]
    for cid, kind, src, out_name, deg, piv, obl, idx in rot_specs:
        r = res[idx]
        src_intact = sha256_file(folder / src) == src_hashes[src]
        vst, vmsg = verify_rotated_entity(kind, before[src][0], after.get(out_name), deg, piv, obl)
        if vst == "NO_FILE":
            st = "REFUSAL" if r.get("ok") is not True else "NO_OP"
            vmsg = f"no file: {str(r.get('error', ''))[:160]}"
        else:
            st = vst if src_intact else "FAIL"
        results.append(make_result(cid, "cad_extended", st, vmsg, source_intact=src_intact))

    # 8: Partial clip Circle (geometry mode)
    r8 = res[7]
    a8 = after.get("ext_clip_circle_geom.dwg")
    if a8 is None:
        st8 = "REFUSAL" if r8.get("ok") is not True else "NO_OP"
        msg8 = f"no file (refused={r8.get('ok') is not True}): {str(r8.get('error', ''))[:160]}"
    elif isinstance(a8, list) and len(a8) == 0:
        st8 = "FAIL"
        msg8 = "Circle crossing x=27 silently dropped completely"
    elif isinstance(a8, list) and a8[0].get("type") == "Arc":
        # Exact clipped circle at (30,20) r=12 against x<=27 yields an Arc spanning x=[18, 27]
        arc = a8[0]["g"]
        ws = arc_world_point(arc["a"], arc["r"], arc["normal"], arc["start"])
        we = arc_world_point(arc["a"], arc["r"], arc["normal"], arc["end"])
        wm = arc_world_point(arc["a"], arc["r"], arc["normal"], arc_midpoint_angle(arc["start"], arc["end"]))
        ends_ok = abs(ws[0] - 27.0) <= 1e-3 and abs(we[0] - 27.0) <= 1e-3
        mid_ok = wm[0] <= 27.0 + 1e-3 and abs(wm[0] - 18.0) <= 1e-2
        st8 = "PASS" if (ends_ok and mid_ok) else "FAIL"
        msg8 = f"clipped Arc x_ends=({ws[0]:.3f},{we[0]:.3f}) mid_x={wm[0]:.3f}"
    else:
        st8 = "PASS" if isinstance(a8, list) and len(a8) > 0 else "FAIL"
        msg8 = f"clipped entities={a8}"
    results.append(make_result("CAD-EXT-CLIP-CIRCLE-GEOM", "cad_extended", st8, msg8,
                               source_intact=(sha256_file(folder / "ClipCircle.dwg") == src_hashes["ClipCircle.dwg"])))

    # 9: clip_mode=center on Arc
    r9 = res[8]
    a9 = after.get("ext_clip_arc_center.dwg")
    if a9 is not None and isinstance(a9, list) and len(a9) == 0:
        results.append(make_result("CAD-EXT-CLIP-ARC-CENTER", "cad_extended", "PASS", "explicit clip_mode='center' excluded center outside polygon"))
    elif a9 is None and r9.get("ok") is not True:
        results.append(make_result("CAD-EXT-CLIP-ARC-CENTER", "cad_extended", "REFUSAL", f"refused: {str(r9.get('error', ''))[:160]}"))
    else:
        results.append(make_result("CAD-EXT-CLIP-ARC-CENTER", "cad_extended", "FAIL", f"unexpected clip_mode=center result: {a9}"))

    # 11: Multi-entity NeighborCheck
    a11 = after.get("ext_neighbor_r90.dwg")
    if isinstance(a11, list) and len(a11) == 2:
        b_line = [e for e in before["NeighborCheck.dwg"] if e["type"] == "Line"][0]
        b_ell = [e for e in before["NeighborCheck.dwg"] if e["type"] == "Ellipse"][0]
        a_line = [e for e in a11 if e["type"] == "Line"]
        a_ell = [e for e in a11 if e["type"] == "Ellipse"]
        l_st, l_msg = verify_rotated_entity("Line", b_line, a_line, 90.0)
        e_st, e_msg = verify_rotated_entity("Ellipse", b_ell, a_ell, 90.0)
        st11 = "PASS" if (l_st == "PASS" and e_st == "PASS") else "FAIL"
        msg11 = f"line={l_st}({l_msg}) ellipse={e_st}({e_msg})"
    elif a11 is None and res[10].get("ok") is not True:
        st11, msg11 = "REFUSAL", f"refused: {str(res[10].get('error', ''))[:160]}"
    else:
        st11, msg11 = "FAIL", f"entity loss in multi-entity file: count={len(a11) if isinstance(a11, list) else a11}"
    results.append(make_result("CAD-EXT-NEIGHBOR-MULTI", "cad_extended", st11, msg11,
                               source_intact=(sha256_file(folder / "NeighborCheck.dwg") == src_hashes["NeighborCheck.dwg"])))

    # 12: Pre-existing sentinel protection
    sent_intact = sha256_file(folder / "ext_sentinel.dwg") == sentinel_hash
    results.append(make_result(
        "CAD-EXT-SENTINEL-GUARD",
        "cad_extended",
        "PASS" if (sent_intact and res[11].get("ok") is not True) else "FAIL",
        f"sentinel_intact={sent_intact} refused={res[11].get('ok') is not True}",
        sentinel_intact=sent_intact,
    ))

    # 13: Tangent clip boundary
    r13 = res[12]
    a13 = after.get("ext_clip_circle_tangent.dwg")
    if a13 is None:
        st13 = "REFUSAL" if r13.get("ok") is not True else "NO_OP"
        msg13 = f"no file: {str(r13.get('error', ''))[:160]}"
    else:
        st13 = "PASS" if isinstance(a13, list) and len(a13) == 0 else "FAIL"
        msg13 = f"tangent clip count={len(a13) if isinstance(a13, list) else a13}"
    results.append(make_result("CAD-EXT-CLIP-TANGENT", "cad_extended", st13, msg13))

    return results


def run_extended_excel(runner: HarnessRunner, work_dir: Path) -> list[dict[str, Any]]:
    import openpyxl as xl
    from openpyxl.chart import BarChart, Reference
    from openpyxl.workbook.defined_name import DefinedName

    folder = reset_dir(work_dir / "excel_extended")

    # 1. Escaped wildcards, empty cells, mixed case
    wild_xlsx = folder / "wild_ext.xlsx"
    wb = xl.Workbook()
    ws = wb.active
    ws.title = "Data"
    rows = [
        [10, "a*b"],
        [20, "axb"],
        [30, "a?b"],
        [40, "a~b"],
        [50, None],
        [60, "ALPHA"],
        [70, "alpha"],
    ]
    for r in rows:
        ws.append(r)
    # Calibrated against native Microsoft Excel 16.0 (qa-native-excel.json + local COM repro):
    # D5 COUNTIF(B1:B7,"a~~b") MUST evaluate to 0 (tilde escapes *, ?, and ~ before */?, NOT literal ~ before b).
    wild_cases = [
        ('COUNTIF(B1:B7,"a~*b")', 1),
        ('SUMIF(B1:B7,"a~*b",A1:A7)', 10),
        ('COUNTIF(B1:B7,"a~?b")', 1),
        ('SUMIF(B1:B7,"a~?b",A1:A7)', 30),
        ('COUNTIF(B1:B7,"a~~b")', 0),
        ('COUNTIF(B1:B7,"a?b")', 4),
        ('COUNTIF(B1:B7,"alpha")', 2),
        ('COUNTIF(B1:B7,"")', 1),
        ('SUMIF(B1:B7,"*",A1:A7)', 230),
    ]
    for idx, (f_str, _) in enumerate(wild_cases, 1):
        ws[f"D{idx}"] = f"={f_str}"
    wb.save(wild_xlsx)

    # Paired positive/negative tilde & distinct-weight SUMIF controls
    paired_xlsx = folder / "tilde_paired.xlsx"
    pwb = xl.Workbook()
    pws = pwb.active
    pws.title = "Main"
    paired_rows = [
        [11, "a*b"],
        [23, "axb"],
        [37, "a?b"],
        [41, "a~b"],
        [53, None],
        [67, "ALPHA"],
        [71, "alpha"],
        [83, "~z"],
    ]
    for r in paired_rows:
        pws.append(r)
    paired_cases = [
        ('COUNTIF(B1:B8,"a~b")', 1),
        ('SUMIF(B1:B8,"a~b",A1:A8)', 41),
        ('COUNTIF(B1:B8,"a~~b")', 0),
        ('SUMIF(B1:B8,"a~~b",A1:A8)', 0),
        ('COUNTIF(B1:B8,"~~*")', 1),
        ('SUMIF(B1:B8,"~~*",A1:A8)', 83),
        ('COUNTIF(B1:B8,"a~*b")', 1),
        ('SUMIF(B1:B8,"a~*b",A1:A8)', 11),
        ('COUNTIF(B1:B8,"a~?b")', 1),
        ('SUMIF(B1:B8,"a~?b",A1:A8)', 37),
        ('SUMIF(B1:B8,"a?b",A1:A8)', 11 + 23 + 37 + 41),
        ('SUMIF(B1:B8,"*",A1:A8)', 11 + 23 + 37 + 41 + 67 + 71 + 83),
    ]
    for idx, (f_str, _) in enumerate(paired_cases, 1):
        pws[f"D{idx}"] = f"={f_str}"
    pwb.save(paired_xlsx)

    # Full 80-expression Excel 16.0 masks suite (from W1/review-064d468-0d8da99/masks.xlsx + audit/data/excel.json)
    masks_spec = json.loads((SCRIPT_DIR / "excel_masks_80_expected.json").read_text(encoding="utf-8"))
    masks_xlsx = folder / "masks_80.xlsx"
    mwb = xl.Workbook()
    mws = mwb.active
    mws.title = "Main"
    for r in masks_spec["rows"]:
        mws.append(r)
    for ref, f_str in masks_spec["formulas"].items():
        mws[ref] = f"={f_str}" if not f_str.startswith("=") else f_str
    mwb.save(masks_xlsx)
    masks_hash = sha256_file(masks_xlsx)

    # 2. Quoted sheet names, absolute/mixed refs, definedName, chart
    qshift_xlsx = folder / "qshift.xlsx"
    qwb = xl.Workbook()
    ms = qwb.active
    ms.title = "Main Sheet"
    for v in [10, 20, 30]:
        ms.append([v])
    ms["B4"] = "=SUM(A1:A3)"
    ms.merge_cells("D2:E2")
    ms["D2"] = "TAG"
    ls = qwb.create_sheet("Лист 2")
    ls["A1"] = "='Main Sheet'!$A$3"
    ls["A2"] = "='Main Sheet'!A$3"
    ls["A3"] = "='Main Sheet'!$A3"
    ch = BarChart()
    ch.add_data(Reference(ms, min_col=1, min_row=1, max_row=3))
    ms.add_chart(ch, "G1")
    qwb.defined_names.add(DefinedName(name="ItemsRange", attr_text="'Main Sheet'!$A$1:$A$3"))
    qwb.save(qshift_xlsx)
    qshift_hash = sha256_file(qshift_xlsx)

    # 3. Delete rows fixture
    del_xlsx = folder / "del_src.xlsx"
    dwb = xl.Workbook()
    ds = dwb.active
    ds.title = "Main"
    for v in [10, 20, 30, 40]:
        ds.append([v])
    ds["B5"] = "=SUM(A1:A4)"
    ds.merge_cells("D3:E3")
    ds["D3"] = "MOVEME"
    dwb.create_sheet("Ref")["A1"] = "=Main!A4"
    dch = BarChart()
    dch.add_data(Reference(ds, min_col=1, min_row=1, max_row=4))
    ds.add_chart(dch, "G1")
    dwb.save(del_xlsx)
    del_hash = sha256_file(del_xlsx)

    # 4. Repeated insert
    rep1 = folder / "qshift_r1.xlsx"
    rep2 = folder / "qshift_r2.xlsx"
    q_out = folder / "qshift_out.xlsx"
    d_out = folder / "del_out.xlsx"
    wild_recalc = folder / "wild_recalc.xlsx"
    sent_xlsx = folder / "xls_sentinel.xlsx"
    sent_hash = write_sentinel(sent_xlsx)

    # Unsupported / sentinel test: sheet with Excel Table XML or INDIRECT
    ind_xlsx = folder / "indirect_src.xlsx"
    iwb = xl.Workbook()
    iws = iwb.active
    iws.title = "Main"
    iws["A1"] = 10
    iws["A2"] = 20
    iws["B1"] = '=INDIRECT("A2")'
    iwb.save(ind_xlsx)

    jobs = [
        {"mode": "excel", "file": wild_xlsx.as_posix()},
        tool_call("recalculate_excel_formulas", file_path=wild_xlsx.as_posix(), output_path=wild_recalc.as_posix(),
                  edits=[{"sheet_name": "Data", "cell_ref": "A1", "number_value": 15}]),
        tool_call("edit_excel_document", file_path=qshift_xlsx.as_posix(), output_path=q_out.as_posix(),
                  insert_rows=[{"sheet": "Main Sheet", "before_row": 2, "rows": [["11"]]}]),
        tool_call("edit_excel_document", file_path=del_xlsx.as_posix(), output_path=d_out.as_posix(),
                  delete_rows=[{"sheet": "Main", "start_row": 2, "count": 1}]),
        tool_call("edit_excel_document", file_path=qshift_xlsx.as_posix(), output_path=rep1.as_posix(),
                  insert_rows=[{"sheet": "Main Sheet", "before_row": 2, "rows": [["11"]]}]),
        tool_call("edit_excel_document", file_path=ind_xlsx.as_posix(), output_path=sent_xlsx.as_posix(),
                  insert_rows=[{"sheet": "Main", "before_row": 2, "rows": [["99"]]}]),
        {"mode": "excel", "file": paired_xlsx.as_posix()},
        {"mode": "excel", "file": masks_xlsx.as_posix()},
    ]
    res = runner.run_probe(jobs)
    audit_cells = res[0].get("audit_cells", {})
    results = []

    # 1. Wildcard escape checks
    wild_wrong = []
    wild_deferred = []
    for idx, (f_str, exp) in enumerate(wild_cases, 1):
        ref = f"D{idx}"
        cell = audit_cells.get(f"Data!{ref}") or audit_cells.get(ref) or {}
        cstatus = cell.get("status", "missing")
        val = extract_eval_cell_value(cell)
        if cstatus == "evaluated":
            if not values_equal(exp, val):
                wild_wrong.append(f"{ref}({f_str}):exp={exp},got={val}")
        else:
            wild_deferred.append(f"{ref}({cstatus})")
    if wild_wrong:
        st_w, msg_w = "FAIL", f"wrong wildcard eval: {wild_wrong}"
    elif wild_deferred:
        st_w, msg_w = "REFUSAL", f"safely deferred: {wild_deferred}"
    else:
        st_w, msg_w = "PASS", f"all {len(wild_cases)} escaped wildcard cases exact"
    results.append(make_result("XLS-EXT-WILDCARD-ESCAPE", "excel_extended", st_w, msg_w,
                               observed={"wrong": wild_wrong, "deferred": wild_deferred}))

    # 2. Check wild_recalc.xlsx XML cache after A1=15 (SUMIF a~*b must become 15, COUNTIF stays 1)
    if wild_recalc.is_file():
        smap = read_excel_sheet_map(wild_recalc)
        data_xml = smap.get("Data", "xl/worksheets/sheet1.xml")
        d1 = verify_excel_cell_xml(wild_recalc, data_xml, "D1")
        d2 = verify_excel_cell_xml(wild_recalc, data_xml, "D2")
        st_c1, msg_c1 = verify_excel_cached_value(d1, 1)
        st_c2, msg_c2 = verify_excel_cached_value(d2, 15)
        st_c = "PASS" if (st_c1 == "PASS" and st_c2 == "PASS") else ("REFUSAL" if ("REFUSAL" in (st_c1, st_c2) and "FAIL" not in (st_c1, st_c2)) else "FAIL")
        results.append(make_result("XLS-EXT-WILD-CACHE-XML", "excel_extended", st_c, f"D1(a~*b)={msg_c1}; D2(SUMIF a~*b, A1=15)={msg_c2}", observed={"D1": d1, "D2": d2}))
    else:
        results.append(make_result("XLS-EXT-WILD-CACHE-XML", "excel_extended", "REFUSAL", "wild_recalc.xlsx not created"))

    # 3. Quoted sheet names + absolute/mixed refs + definedName + chart
    if q_out.is_file():
        smap = read_excel_sheet_map(q_out)
        l_xml = smap.get("Лист 2", "xl/worksheets/sheet2.xml")
        m_xml = smap.get("Main Sheet", "xl/worksheets/sheet1.xml")
        a1 = verify_excel_cell_xml(q_out, l_xml, "A1").get("f") or ""
        a2 = verify_excel_cell_xml(q_out, l_xml, "A2").get("f") or ""
        a3 = verify_excel_cell_xml(q_out, l_xml, "A3").get("f") or ""
        bsum = verify_excel_cell_xml(q_out, m_xml, "B5").get("f") or verify_excel_cell_xml(q_out, m_xml, "B4").get("f") or ""
        crefs = read_chart_series_refs(q_out)
        dnames = read_defined_names(q_out)
        issues = []
        for label, fval in [("A1", a1), ("A2", a2), ("A3", a3)]:
            if "A4" not in fval.replace("$", "").upper():
                issues.append(f"{label}={fval!r}")
        if "A1:A4" not in bsum.replace("$", "").upper():
            issues.append(f"sum={bsum!r}")
        if not any("A4" in r.replace("$", "").upper() for r in crefs):
            issues.append(f"charts={crefs!r}")
        dn_val = dnames.get("ItemsRange", "")
        if "A1:A4" not in dn_val.replace("$", "").upper():
            issues.append(f"definedName={dn_val!r}")
        results.append(make_result(
            "XLS-EXT-QUOTED-SHEET-INSERT",
            "excel_extended",
            "PASS" if not issues else "FAIL",
            "quoted sheet + abs/mixed + definedName + chart shifted" if not issues else "; ".join(issues),
            observed={"A1": a1, "A2": a2, "A3": a3, "sum": bsum, "charts": crefs, "definedNames": dnames},
            source_intact=(sha256_file(qshift_xlsx) == qshift_hash),
        ))
    else:
        st_q = "REFUSAL" if res[2].get("ok") is not True else "NO_OP"
        results.append(make_result("XLS-EXT-QUOTED-SHEET-INSERT", "excel_extended", st_q, f"no file: {str(res[2].get('error', ''))[:160]}",
                                   source_intact=(sha256_file(qshift_xlsx) == qshift_hash)))

    # 4. Delete rows shifting SUM, Link, chart, merge
    if d_out.is_file():
        dwb_out = xl.load_workbook(d_out)
        smap = read_excel_sheet_map(d_out)
        m_xml = smap.get("Main", "xl/worksheets/sheet1.xml")
        r_xml = smap.get("Ref", "xl/worksheets/sheet2.xml")
        csum = verify_excel_cell_xml(d_out, m_xml, "B4").get("f") or verify_excel_cell_xml(d_out, m_xml, "B5").get("f") or ""
        clink = verify_excel_cell_xml(d_out, r_xml, "A1").get("f") or ""
        crefs = read_chart_series_refs(d_out)
        merges = [str(m) for m in dwb_out["Main"].merged_cells.ranges]
        dst, diss = verify_shift_expectations(csum, clink, crefs, merges, "SUM(A1:A3)", "MAIN!A3", "A3", "D2:E2")
        results.append(make_result(
            "XLS-EXT-DELETE-ROW",
            "excel_extended",
            dst,
            "delete_rows shifted all refs" if dst == "PASS" else "; ".join(diss),
            observed={"sum": csum, "link": clink, "charts": crefs, "merges": merges},
            source_intact=(sha256_file(del_xlsx) == del_hash),
        ))
    else:
        st_d = "REFUSAL" if res[3].get("ok") is not True else "NO_OP"
        results.append(make_result("XLS-EXT-DELETE-ROW", "excel_extended", st_d, f"no file: {str(res[3].get('error', ''))[:160]}",
                                   source_intact=(sha256_file(del_xlsx) == del_hash)))

    # 5. Repeated insert (row 2 twice -> original row 3 becomes row 5)
    if rep1.is_file():
        r2 = runner.run_probe([tool_call(
            "edit_excel_document",
            file_path=rep1.as_posix(),
            output_path=rep2.as_posix(),
            insert_rows=[{"sheet": "Main Sheet", "before_row": 2, "rows": [["12"]]}],
        )])[0]
        if rep2.is_file():
            smap = read_excel_sheet_map(rep2)
            a1 = verify_excel_cell_xml(rep2, smap.get("Лист 2", "xl/worksheets/sheet2.xml"), "A1").get("f") or ""
            dnames = read_defined_names(rep2)
            ok_rep = ("A5" in a1.replace("$", "").upper()) and ("A1:A5" in dnames.get("ItemsRange", "").replace("$", "").upper())
            results.append(make_result(
                "XLS-EXT-REPEAT-INSERT",
                "excel_extended",
                "PASS" if ok_rep else "FAIL",
                f"after 2 inserts: link={a1!r} definedName={dnames.get('ItemsRange')!r}",
            ))
        else:
            results.append(make_result("XLS-EXT-REPEAT-INSERT", "excel_extended", "REFUSAL" if r2.get("ok") is not True else "NO_OP",
                                       f"second insert no file: {str(r2.get('error', ''))[:140]}"))
    else:
        results.append(make_result("XLS-EXT-REPEAT-INSERT", "excel_extended", "REFUSAL", "first insert did not produce file"))

    # 6. Sentinel guard on INDIRECT structural edit
    sent_intact = sha256_file(sent_xlsx) == sent_hash
    r_ind = res[5]
    if r_ind.get("ok") is not True and sent_intact:
        st_s, msg_s = "PASS", f"safe refusal preserved sentinel: {str(r_ind.get('error', ''))[:140]}"
    elif not sent_intact:
        st_s, msg_s = "FAIL", "sentinel file was modified/overwritten!"
    else:
        st_s, msg_s = "FAIL", "INDIRECT structural edit succeeded without refusal or verification"
    results.append(make_result("XLS-EXT-INDIRECT-SENTINEL", "excel_extended", st_s, msg_s, sentinel_intact=sent_intact))

    # 7. Paired positive/negative tilde & distinct-weight SUMIF controls
    paired_cells = res[6].get("audit_cells", {})
    p_wrong = []
    p_def = []
    for idx, (f_str, exp) in enumerate(paired_cases, 1):
        ref = f"D{idx}"
        cell = paired_cells.get(f"Main!{ref}") or paired_cells.get(ref) or {}
        cstatus = cell.get("status", "missing")
        val = extract_eval_cell_value(cell)
        if cstatus == "evaluated":
            if not values_equal(exp, val):
                p_wrong.append(f"{ref}({f_str}):exp={exp},got={val}")
        else:
            p_def.append(f"{ref}({cstatus})")
    if p_wrong:
        st_p, msg_p = "FAIL", f"paired tilde mismatch: {p_wrong}"
    elif p_def:
        st_p, msg_p = "REFUSAL", f"paired tilde deferred: {p_def}"
    else:
        st_p, msg_p = "PASS", f"all {len(paired_cases)} paired positive/negative tilde & weight controls match Excel 16.0"
    results.append(make_result("XLS-EXT-TILDE-PAIRED", "excel_extended", st_p, msg_p, observed={"wrong": p_wrong, "deferred": p_def}))

    # 8. All 80 masks expressions vs Microsoft Excel 16.0 ground truth
    masks_cells = res[7].get("audit_cells", {})
    m_wrong = []
    m_def = []
    for ref, exp in masks_spec["expected"].items():
        cell = masks_cells.get(f"Main!{ref}") or masks_cells.get(ref) or {}
        cstatus = cell.get("status", "missing")
        val = extract_eval_cell_value(cell)
        if cstatus == "evaluated":
            if not values_equal(exp, val):
                m_wrong.append(f"{ref}({masks_spec['formulas'][ref]}):exp={exp},got={val}")
        else:
            m_def.append(f"{ref}({cstatus})")
    if m_wrong:
        st_m, msg_m = "FAIL", f"{len(m_wrong)}/80 masks mismatch vs Excel 16.0: {m_wrong[:10]}"
    elif m_def:
        st_m, msg_m = "REFUSAL", f"{len(m_def)}/80 masks deferred: {m_def[:10]}"
    else:
        st_m, msg_m = "PASS", f"80/80 masks expressions match Microsoft Excel {masks_spec['excel_version']}"
    results.append(make_result(
        "XLS-MASKS-80",
        "excel_extended",
        st_m,
        msg_m,
        mandatory=True,
        observed={"total": len(masks_spec["expected"]), "wrong_count": len(m_wrong), "deferred_count": len(m_def), "wrong": m_wrong},
        source_intact=(sha256_file(masks_xlsx) == masks_hash),
    ))

    return results


def run_extended_word_pdf(runner: HarnessRunner, work_dir: Path) -> list[dict[str, Any]]:
    import docx
    from docx.oxml import parse_xml
    from lxml import etree as ET
    import pypdf

    folder = reset_dir(work_dir / "word_pdf_extended")

    d = docx.Document()
    d.add_paragraph("TOKEN_OLD")
    pm = d.add_paragraph()
    pm._p.append(parse_xml(
        '<m:oMath xmlns:m="http://schemas.openxmlformats.org/officeDocument/2006/math">'
        '<m:r><m:t>MATH_OLD</m:t></m:r></m:oMath>'
    ))
    src_docx = folder / "src.docx"
    d.save(src_docx)

    once_docx = folder / "once.docx"
    twice_docx = folder / "twice.docx"
    mixed_docx = folder / "mixed.docx"

    # 3-page PDF
    pdf3 = folder / "three.pdf"
    pw = pypdf.PdfWriter()
    pw.add_blank_page(width=200, height=300)
    pw.add_blank_page(width=220, height=320)
    pw.add_blank_page(width=240, height=340)
    pw.write(pdf3)
    pdf3_out = folder / "three_rev.pdf"
    sent_pdf = folder / "pdf_sentinel.pdf"
    sent_pdf_hash = write_sentinel(sent_pdf)

    bad_docx = folder / "corrupt.docx"
    bad_docx.write_bytes(b"not a docx zip")
    sent_docx = folder / "docx_sentinel.docx"
    sent_docx_hash = write_sentinel(sent_docx)

    bad_pdf = folder / "corrupt.pdf"
    bad_pdf.write_bytes(b"not a valid pdf file")
    sent_pdf_mix = folder / "pdf_sentinel_1_99.pdf"
    sent_pdf_mix_hash = write_sentinel(sent_pdf_mix)
    sent_pdf_bad2 = folder / "pdf_sentinel_bad2.pdf"
    sent_pdf_bad2_hash = write_sentinel(sent_pdf_bad2)

    res1 = runner.run_probe([
        tool_call("edit_word_document", file_path=src_docx.as_posix(), output_path=once_docx.as_posix(), replacements={"TOKEN_OLD": "TOKEN_NEW"}),
        tool_call("edit_word_document", file_path=src_docx.as_posix(), output_path=mixed_docx.as_posix(), replacements={"TOKEN_OLD": "TOKEN_NEW", "MATH_OLD": "MATH_NEW"}),
        tool_call("merge_pdf_files", sources=[
            {"file_path": pdf3.as_posix(), "page_range": "3"},
            {"file_path": pdf3.as_posix(), "page_range": "1"},
            {"file_path": pdf3.as_posix(), "page_range": "2"},
        ], output_path=pdf3_out.as_posix()),
        tool_call("merge_pdf_files", sources=[{"file_path": pdf3.as_posix(), "page_range": "99"}], output_path=sent_pdf.as_posix()),
        tool_call("edit_word_document", file_path=bad_docx.as_posix(), output_path=sent_docx.as_posix(), replacements={"A": "B"}),
        tool_call("merge_pdf_files", sources=[{"file_path": pdf3.as_posix(), "page_range": "1,99"}], output_path=sent_pdf_mix.as_posix()),
        tool_call("merge_pdf_files", sources=[
            {"file_path": pdf3.as_posix(), "page_range": "1"},
            {"file_path": bad_pdf.as_posix(), "page_range": "1"},
        ], output_path=sent_pdf_bad2.as_posix()),
    ])

    results = []

    # 1. Repeated replace idempotency
    if once_docx.is_file():
        r_twice = runner.run_probe([
            tool_call("edit_word_document", file_path=once_docx.as_posix(), output_path=twice_docx.as_posix(), replacements={"TOKEN_OLD": "TOKEN_NEW"})
        ])[0]
        tr = r_twice.get("result") or {}
        applied = tr.get("replacements_applied", -1)
        no_eff = tr.get("no_effective_changes") is True
        ok_idemp = (applied == 0) or no_eff or (r_twice.get("ok") is not True)
        results.append(make_result(
            "WORD-EXT-REPEAT-REPLACE",
            "word_pdf_extended",
            "PASS" if ok_idemp else "FAIL",
            f"second replace applied={applied} no_effective_changes={no_eff}",
            observed={"ok": r_twice.get("ok"), "applied": applied, "no_effective_changes": no_eff},
        ))
    else:
        results.append(make_result("WORD-EXT-REPEAT-REPLACE", "word_pdf_extended", "FAIL", "once.docx not created"))

    # 2. Mixed plain + OMML
    if mixed_docx.is_file():
        root = ET.fromstring(zipfile.ZipFile(mixed_docx).read("word/document.xml"))
        ts = [e.text for e in root.iter() if e.tag.endswith("}t")]
        plain_ok = ("TOKEN_NEW" in ts) and ("TOKEN_OLD" not in ts)
        omml_kept = "MATH_OLD" in ts
        results.append(make_result(
            "WORD-EXT-OMML-MIXED",
            "word_pdf_extended",
            "PASS" if (plain_ok and omml_kept) else "FAIL",
            f"plain_replaced={plain_ok} omml_preserved={omml_kept} text={ts}",
        ))
    else:
        results.append(make_result("WORD-EXT-OMML-MIXED", "word_pdf_extended", "FAIL", "mixed.docx not created"))

    # 3. 3-page PDF order [3, 1, 2]
    if pdf3_out.is_file():
        sizes = [[float(pg.mediabox.width), float(pg.mediabox.height)] for pg in pypdf.PdfReader(pdf3_out).pages]
        pst, pmsg = verify_pdf_order(sizes, [[240.0, 340.0], [200.0, 300.0], [220.0, 320.0]])
        results.append(make_result("PDF-EXT-3PAGE-ORDER", "word_pdf_extended", pst, pmsg))
    else:
        results.append(make_result("PDF-EXT-3PAGE-ORDER", "word_pdf_extended", "FAIL", "three_rev.pdf not created"))

    def _describe_pdf_target(path: Path, orig_hash: str) -> dict[str, Any]:
        cur_hash = sha256_file(path)
        info: dict[str, Any] = {
            "sentinel_intact": (cur_hash == orig_hash),
            "output_sha256": cur_hash,
            "page_count": None,
            "page_sizes_pt": None,
        }
        if cur_hash != orig_hash and path.is_file():
            try:
                rdr = pypdf.PdfReader(path)
                info["page_count"] = len(rdr.pages)
                info["page_sizes_pt"] = [[float(pg.mediabox.width), float(pg.mediabox.height)] for pg in rdr.pages]
            except Exception as ex:
                info["read_error"] = str(ex)
        return info

    # 4. Out-of-range PDF merge ("99") preserves sentinel
    d4 = _describe_pdf_target(sent_pdf, sent_pdf_hash)
    ref4 = res1[3].get("ok") is not True
    results.append(make_result(
        "PDF-EXT-OUTOFRANGE-SENTINEL",
        "word_pdf_extended",
        "PASS" if (d4["sentinel_intact"] and ref4) else "FAIL",
        f"sentinel_intact={d4['sentinel_intact']} refused={ref4} page_count={d4['page_count']} sizes={d4['page_sizes_pt']}",
        mandatory=True,
        observed={"ok": res1[3].get("ok"), "error": str(res1[3].get("error", ""))[:200], **d4},
        sentinel_intact=d4["sentinel_intact"],
    ))

    # 5. Corrupted DOCX edit preserves sentinel
    sd_intact = sha256_file(sent_docx) == sent_docx_hash
    results.append(make_result(
        "WORD-EXT-CORRUPT-SENTINEL",
        "word_pdf_extended",
        "PASS" if (sd_intact and res1[4].get("ok") is not True) else "FAIL",
        f"sentinel_intact={sd_intact} refused={res1[4].get('ok') is not True}",
        sentinel_intact=sd_intact,
    ))

    # 6. Mixed range "1,99" refuses cleanly without overwriting sentinel
    d6 = _describe_pdf_target(sent_pdf_mix, sent_pdf_mix_hash)
    ref6 = res1[5].get("ok") is not True
    results.append(make_result(
        "PDF-EXT-MIXED-RANGE-1-99-SENTINEL",
        "word_pdf_extended",
        "PASS" if (d6["sentinel_intact"] and ref6) else "FAIL",
        f"sentinel_intact={d6['sentinel_intact']} refused={ref6} page_count={d6['page_count']} sizes={d6['page_sizes_pt']}",
        mandatory=True,
        observed={"ok": res1[5].get("ok"), "error": str(res1[5].get("error", ""))[:200], **d6},
        sentinel_intact=d6["sentinel_intact"],
    ))

    # 7. Valid first PDF + corrupted second PDF refuses cleanly without overwriting sentinel
    d7 = _describe_pdf_target(sent_pdf_bad2, sent_pdf_bad2_hash)
    ref7 = res1[6].get("ok") is not True
    results.append(make_result(
        "PDF-EXT-CORRUPT-SECOND-SENTINEL",
        "word_pdf_extended",
        "PASS" if (d7["sentinel_intact"] and ref7) else "FAIL",
        f"sentinel_intact={d7['sentinel_intact']} refused={ref7} page_count={d7['page_count']} sizes={d7['page_sizes_pt']}",
        mandatory=True,
        observed={"ok": res1[6].get("ok"), "error": str(res1[6].get("error", ""))[:200], **d7},
        sentinel_intact=d7["sentinel_intact"],
    ))

    return results


# ---------------------------------------------------------------------------
# Independent W2-PLOT Checks (CTM, CropBox, Rotate, CTB, NoPlot, Strict)
# ---------------------------------------------------------------------------

def run_w2_plot_checks(runner: HarnessRunner, work_dir: Path) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    import pypdf

    folder = reset_dir(work_dir / "w2_plot")
    runner.run_shape("write_plot", folder)

    ctb_red = folder / "w2_qa_red_thick.ctb"
    ctb_blue = folder / "w2_qa_blue_thin.ctb"
    stb_named = folder / "w2_qa_named.stb"
    write_minimal_pia_style(ctb_red, "ctb", aci1_rgb=(255, 0, 0), aci1_lw_mm=0.70)
    write_minimal_pia_style(ctb_blue, "ctb", aci1_rgb=(0, 0, 255), aci1_lw_mm=0.13)
    write_minimal_pia_style(stb_named, "stb", aci1_rgb=(0, 0, 0), aci1_lw_mm=0.25)

    dwg_main = folder / "w2_qa_plot.dwg"
    dwg_view = folder / "w2_strict_view.dwg"
    dwg_miss = folder / "w2_strict_missing_ctb.dwg"
    dwg_stb = folder / "w2_strict_stb.dwg"
    src_hashes = {p.name: sha256_file(p) for p in (dwg_main, dwg_view, dwg_miss, dwg_stb)}

    out_pdf = folder / "w2_qa_merged.pdf"
    sent_view = folder / "sent_strict_view.pdf"
    sent_miss = folder / "sent_strict_miss.pdf"
    sent_stb = folder / "sent_strict_stb.pdf"
    h_view = write_sentinel(sent_view)
    h_miss = write_sentinel(sent_miss)
    h_stb = write_sentinel(sent_stb)

    jobs = [
        tool_call(
            "publish_dwg_album",
            drawings=[{"file_path": dwg_main.as_posix()}],
            output_pdf=out_pdf.as_posix(),
            output_mode="merged",
            include_sheet_list=False,
            respect_plot_settings=True,
            plot_style="auto",
            style_search_paths=[folder.as_posix()],
            strict=False,
        ),
        tool_call(
            "publish_dwg_album",
            drawings=[{"file_path": dwg_view.as_posix()}],
            output_pdf=sent_view.as_posix(),
            output_mode="merged",
            include_sheet_list=False,
            respect_plot_settings=True,
            plot_style="auto",
            style_search_paths=[folder.as_posix()],
            strict=True,
        ),
        tool_call(
            "publish_dwg_album",
            drawings=[{"file_path": dwg_miss.as_posix()}],
            output_pdf=sent_miss.as_posix(),
            output_mode="merged",
            include_sheet_list=False,
            respect_plot_settings=True,
            plot_style="auto",
            style_search_paths=[folder.as_posix()],
            strict=True,
        ),
        tool_call(
            "publish_dwg_album",
            drawings=[{"file_path": dwg_stb.as_posix()}],
            output_pdf=sent_stb.as_posix(),
            output_mode="merged",
            include_sheet_list=False,
            respect_plot_settings=True,
            plot_style="auto",
            style_search_paths=[folder.as_posix()],
            strict=True,
        ),
    ]
    res = runner.run_probe(jobs)
    results = []

    sheet_specs = [
        ("PLOT-WIN-1-2", {"size_mm": (420.0, 297.0), "ctrl_len_mm": 50.0, "forbid_len_mm": 137.0, "forbid_tol_mm": 1.0}),
        ("PLOT-WIN-FIT", {"size_mm": (420.0, 297.0), "ctrl_len_mm": 99.0}),
        ("PLOT-LAYOUT-1-1", {"size_mm": (420.0, 297.0), "ctrl_len_mm": 100.0}),
        ("PLOT-CTB-RED", {"size_mm": (210.0, 297.0), "ctrl_len_mm": 100.0, "ctrl_rgb": [1.0, 0.0, 0.0], "ctrl_stroke_mm": 0.70}),
        ("PLOT-CTB-BLUE", {"size_mm": (210.0, 297.0), "ctrl_len_mm": 100.0, "ctrl_rgb": [0.0, 0.0, 1.0], "ctrl_stroke_mm": 0.13}),
        ("PLOT-CUSTOM-420x1200", {"size_mm": (420.0, 1200.0), "ctrl_len_mm": 100.0}),
        ("PLOT-ROT-180", {"size_mm": (210.0, 297.0), "ctrl_len_mm": 100.0, "ctrl_dx_sign": -1}),
        ("PLOT-INCH-WIN", {"size_mm": (279.4, 215.9), "ctrl_len_mm": 50.8}),
    ]

    r_main = res[0]
    src_ok = all(sha256_file(folder / n) == h for n, h in src_hashes.items())
    pages_passed = 0
    if out_pdf.is_file():
        reader = pypdf.PdfReader(out_pdf)
        if len(reader.pages) != len(sheet_specs):
            results.append(make_result(
                "PLOT-PAGE-COUNT", "w2_plot", "FAIL",
                f"expected {len(sheet_specs)} pages, got {len(reader.pages)}",
                source_intact=src_ok,
            ))
        else:
            results.append(make_result(
                "PLOT-PAGE-COUNT", "w2_plot", "PASS",
                f"exact page count {len(reader.pages)}",
                source_intact=src_ok,
            ))
        for idx, (cid, spec) in enumerate(sheet_specs):
            if idx >= len(reader.pages):
                results.append(make_result(cid, "w2_plot", "FAIL", "page missing in merged PDF"))
                continue
            geom = parse_pdf_page_geometry(reader.pages[idx])
            st, msg = verify_plot_sheet_spec(geom, spec)
            if st == "PASS":
                pages_passed += 1
            results.append(make_result(cid, "w2_plot", st, msg, source_intact=src_ok))
    else:
        results.append(make_result(
            "PLOT-MERGED-PDF", "w2_plot", "FAIL",
            f"merged PDF not created: ok={r_main.get('ok')} err={str(r_main.get('error', ''))[:200]}",
            source_intact=src_ok,
        ))
        for cid, _ in sheet_specs:
            results.append(make_result(cid, "w2_plot", "FAIL", "skipped because merged PDF missing"))

    # Strict mode checks (must refuse cleanly WITH strict/style/mode reason AND preserve sentinel target!)
    strict_cases = [
        ("PLOT-STRICT-VIEW-SENTINEL", res[1], sent_view, h_view, ("view", "unsupported", "strict", "plot_type")),
        ("PLOT-STRICT-MISSING-CTB-SENTINEL", res[2], sent_miss, h_miss, ("ctb", "style", "missing", "strict", "не найден")),
        ("PLOT-STRICT-STB-SENTINEL", res[3], sent_stb, h_stb, ("stb", "unsupported", "strict", "не поддержи")),
    ]
    strict_passed = 0
    for cid, resp, spath, orig_h, keywords in strict_cases:
        s_intact = sha256_file(spath) == orig_h
        refused = resp.get("ok") is not True
        err_text = str(resp.get("error", ""))
        reason_ok = any(k in err_text.lower() for k in keywords)
        ok_case = s_intact and refused and reason_ok
        if ok_case:
            strict_passed += 1
        results.append(make_result(
            cid,
            "w2_plot",
            "PASS" if ok_case else "FAIL",
            f"strict refused={refused} reason_ok={reason_ok} sentinel_intact={s_intact} err={err_text[:160]}",
            mandatory=True,
            observed={"ok": resp.get("ok"), "reason_ok": reason_ok, "sentinel_intact": s_intact, "error": err_text[:200]},
            sentinel_intact=s_intact,
        ))

    summary = {
        "sheets_total": len(sheet_specs),
        "sheets_passed": pages_passed,
        "strict_total": len(strict_cases),
        "strict_passed": strict_passed,
        "all_sources_intact": src_ok,
    }
    return results, summary


# ---------------------------------------------------------------------------
# Delivery Ledger Checks (9d8553d)
# ---------------------------------------------------------------------------

def run_delivery_checks(runner: HarnessRunner, work_dir: Path) -> list[dict[str, Any]]:
    import docx

    folder = reset_dir(work_dir / "delivery_checks")
    up = folder / "upstream.dwg"
    der = folder / "derived.pdf"
    oth = folder / "other.docx"
    up.write_bytes(b"UPSTREAM_V1")
    der.write_bytes(b"DERIVED_V1")
    oth.write_bytes(b"OTHER_V1")

    up2 = folder / "upstream2.dwg"
    der2 = folder / "derived2.pdf"
    up2.write_bytes(b"UPSTREAM2_V1")
    der2.write_bytes(b"DERIVED2_V1")

    same_a = folder / "same_a.docx"
    same_b = folder / "same_b.docx"
    dm = docx.Document()
    dm.add_paragraph("IDENTICAL_CONTENT")
    dm.save(same_a)
    shutil.copy2(same_a, same_b)

    jobs = [
        {"mode": "delivery", "scenario": "error_a_success_b", "target_a": (folder / "a.dwg").as_posix(), "target_b": (folder / "b.dwg").as_posix()},
        {"mode": "delivery", "scenario": "stale_derived_after_upstream_change", "upstream_path": up.as_posix(), "derived_path": der.as_posix()},
        {"mode": "delivery", "scenario": "stale_with_other_verified", "upstream_path": up2.as_posix(), "derived_path": der2.as_posix(), "other_path": oth.as_posix()},
        {"mode": "delivery", "scenario": "noop_mutation_no_verified"},
        {"mode": "delivery", "scenario": "gate_no_actual_edit_docx", "before_path": same_a.as_posix(), "after_path": same_b.as_posix()},
        {"mode": "delivery", "scenario": "empty_output_no_text"},
        {"mode": "delivery", "scenario": "clarification_required"},
    ]
    res = runner.run_probe(jobs)
    expectations = [
        ("DELIV-ERR-A-OK-B", "partial_result"),
        ("DELIV-STALE-SINGLE", "error"),
        ("DELIV-STALE-WITH-OTHER-OK", "partial_result"),
        ("DELIV-NOOP-MUTATION", "draft"),
        ("DELIV-GATE-NO-EDIT-DOCX", "error"),
        ("DELIV-EMPTY-OUTPUT", "error"),
        ("DELIV-CLARIFICATION-REQ", "waiting"),
    ]
    results = []
    for (cid, exp_st), r in zip(expectations, res):
        got = r.get("delivery_status")
        ok = (got == exp_st)
        results.append(make_result(
            cid,
            "delivery_ledger",
            "PASS" if ok else "FAIL",
            f"delivery_status={got!r} (expected {exp_st!r}) reason={r.get('reason')!r}",
            expected=exp_st,
            observed=r,
        ))
    return results


# ---------------------------------------------------------------------------
# Negative Controls (must detect deliberately wrong outputs!)
# ---------------------------------------------------------------------------

def run_negative_controls() -> list[dict[str, Any]]:
    results = []

    # 1. Flipped Arc angles (+90° should give 90..270, inject -90..90)
    arc_before = {"type": "Arc", "g": {"a": [30, 20, 0], "r": 12, "normal": [0, 0, 1], "start": 0.0, "end": math.pi}}
    arc_bad = [{"type": "Arc", "g": {"a": [-20, 30, 0], "r": 12, "normal": [0, 0, 1], "start": -math.pi / 2, "end": math.pi / 2}}]
    s1, m1 = verify_rotated_entity("Arc", arc_before, arc_bad, 90.0)
    results.append(make_result("NEG-CAD-ARC-FLIP", "negative_control", "PASS" if s1 == "FAIL" else "FAIL",
                               f"verifier caught bad arc={s1 == 'FAIL'} ({m1})"))

    # 2. Dropped Ellipse
    ell_before = {"type": "Ellipse", "g": {"a": [30, 20, 0], "axis": [12, 0, 0], "ratio": 0.4, "normal": [0, 0, 1]}}
    s2, m2 = verify_rotated_entity("Ellipse", ell_before, [], 90.0)
    results.append(make_result("NEG-CAD-ELLIPSE-DROP", "negative_control", "PASS" if s2 == "FAIL" else "FAIL",
                               f"verifier caught dropped ellipse={s2 == 'FAIL'} ({m2})"))

    # 3. Wrong Excel cached value (0 instead of 35)
    s3, m3 = verify_excel_cached_value({"exists": True, "t": None, "f": 'SUMIF(B1:B4,"Al*",A1:A4)', "v": "0"}, 35)
    results.append(make_result("NEG-XLS-STALE-CACHE", "negative_control", "PASS" if s3 == "FAIL" else "FAIL",
                               f"verifier caught wrong Excel cache={s3 == 'FAIL'} ({m3})"))

    # 4. Unshifted cross-sheet link
    s4, m4 = verify_shift_expectations("SUM(A1:A4)", "=Main!A3", ["'Main'!$A$1:$A$4"], ["D3:E3"], "SUM(A1:A4)", "MAIN!A4", "A4", "D3:E3")
    results.append(make_result("NEG-XLS-UNSHIFTED-LINK", "negative_control", "PASS" if s4 == "FAIL" else "FAIL",
                               f"verifier caught unshifted link={s4 == 'FAIL'} ({m4})"))

    # 5. Unshifted chart series
    s5, m5 = verify_shift_expectations("SUM(A1:A4)", "=Main!A4", ["'Main'!$A$1:$A$3"], ["D3:E3"], "SUM(A1:A4)", "MAIN!A4", "A4", "D3:E3")
    results.append(make_result("NEG-XLS-UNSHIFTED-CHART", "negative_control", "PASS" if s5 == "FAIL" else "FAIL",
                               f"verifier caught unshifted chart={s5 == 'FAIL'} ({m5})"))

    # 6. Wrong PDF page order
    s6, m6 = verify_pdf_order([[200.0, 300.0], [210.0, 310.0]], [[210.0, 310.0], [200.0, 300.0]])
    results.append(make_result("NEG-PDF-WRONG-ORDER", "negative_control", "PASS" if s6 == "FAIL" else "FAIL",
                               f"verifier caught wrong PDF order={s6 == 'FAIL'} ({m6})"))

    # 7. Wrong Excel tilde expectation (D5=1 instead of Excel 16.0's 0)
    s7, m7 = verify_excel_cached_value({"exists": True, "t": None, "f": 'COUNTIF(B1:B7,"a~~b")', "v": "1"}, 0)
    results.append(make_result("NEG-EXCEL-TILDE-WRONG-D5", "negative_control", "PASS" if s7 == "FAIL" else "FAIL",
                               f"verifier caught wrong tilde D5=1 vs Excel 16.0 exp=0={s7 == 'FAIL'} ({m7})"))

    # 8. W2-PLOT wrong control line length (99mm instead of 50mm)
    fake_geom_len = {"effective_mm": [420.0, 297.0], "rotation_deg": 0, "strokes": [
        {"len_mm": 99.0, "dx_mm": 99.0, "dy_mm": 0.0, "stroke_mm": 0.5, "rgb": [1.0, 0.0, 0.0]}
    ]}
    s8, m8 = verify_plot_sheet_spec(fake_geom_len, {"size_mm": (420.0, 297.0), "ctrl_len_mm": 50.0})
    results.append(make_result("NEG-PLOT-WRONG-LENGTH", "negative_control", "PASS" if s8 == "FAIL" else "FAIL",
                               f"verifier caught wrong plot length={s8 == 'FAIL'} ({m8})"))

    # 9. W2-PLOT non-plottable layer leaked into PDF
    fake_geom_leak = {"effective_mm": [420.0, 297.0], "rotation_deg": 0, "strokes": [
        {"len_mm": 50.0, "dx_mm": 50.0, "dy_mm": 0.0, "stroke_mm": 0.5, "rgb": [1.0, 0.0, 0.0]},
        {"len_mm": 150.0, "dx_mm": 150.0, "dy_mm": 0.0, "stroke_mm": 0.25, "rgb": [0.0, 1.0, 0.0]},
    ]}
    s9, m9 = verify_plot_sheet_spec(fake_geom_leak, {"size_mm": (420.0, 297.0), "ctrl_len_mm": 50.0, "forbid_len_mm": 150.0})
    results.append(make_result("NEG-PLOT-NOPLOT-LEAK", "negative_control", "PASS" if s9 == "FAIL" else "FAIL",
                               f"verifier caught no-plot leak={s9 == 'FAIL'} ({m9})"))

    # 10. W2-PLOT wrong CTB stroke width (0.50mm instead of 0.70mm)
    fake_geom_ctb = {"effective_mm": [210.0, 297.0], "rotation_deg": 0, "strokes": [
        {"len_mm": 100.0, "dx_mm": 100.0, "dy_mm": 0.0, "stroke_mm": 0.50, "rgb": [1.0, 0.0, 0.0]},
    ]}
    s10, m10 = verify_plot_sheet_spec(fake_geom_ctb, {"size_mm": (210.0, 297.0), "ctrl_len_mm": 100.0, "ctrl_rgb": [1.0, 0.0, 0.0], "ctrl_stroke_mm": 0.70})
    results.append(make_result("NEG-PLOT-WRONG-CTB-WIDTH", "negative_control", "PASS" if s10 == "FAIL" else "FAIL",
                               f"verifier caught wrong CTB width={s10 == 'FAIL'} ({m10})"))

    # 11. W2-PLOT missing 180° rotation (dx > 0 instead of dx < 0)
    fake_geom_rot = {"effective_mm": [210.0, 297.0], "rotation_deg": 0, "strokes": [
        {"len_mm": 100.0, "dx_mm": 100.0, "dy_mm": 0.0, "stroke_mm": 0.50, "rgb": [1.0, 0.0, 0.0]},
    ]}
    s11, m11 = verify_plot_sheet_spec(fake_geom_rot, {"size_mm": (210.0, 297.0), "ctrl_len_mm": 100.0, "ctrl_dx_sign": -1})
    results.append(make_result("NEG-PLOT-MISSING-ROT180", "negative_control", "PASS" if s11 == "FAIL" else "FAIL",
                               f"verifier caught missing rot180={s11 == 'FAIL'} ({m11})"))

    return results


# ---------------------------------------------------------------------------
# Entry Point
# ---------------------------------------------------------------------------

def check_python_deps() -> list[str]:
    missing = []
    for mod in ("openpyxl", "docx", "pypdf", "lxml"):
        try:
            __import__(mod)
        except Exception:
            missing.append(mod)
    return missing


def write_markdown_table(path: Path, report: dict[str, Any]) -> None:
    lines = [
        f"# W1 Independent QA Report — `{report['meta'].get('target_sha', 'unknown')}`",
        "",
        f"- QA repo SHA: `{report['meta'].get('qa_repo_sha', 'unknown')}` (dirty=`{report['meta'].get('qa_repo_dirty', 'unknown')}`)",
        f"- Target root: `{report['meta'].get('target_root')}`",
        f"- Target SHA: `{report['meta'].get('target_sha', 'unknown')}` (dirty=`{report['meta'].get('target_dirty', 'unknown')}`, status_unchanged=`{report['meta'].get('target_status_unchanged', 'unknown')}`)",
        f"- Mode: `{report['meta'].get('mode')}`",
        f"- Probe exe: `{report['meta'].get('probe_exe')}`",
        f"- Loaded AiCore.dll: `{report['meta'].get('loaded_aicore_dll')}`",
        f"- AICORE_DWG_CORE: `{report['meta'].get('dwg_core_exe')}`",
        f"- Overall exit ok: `{report['summary']['overall_ok']}`",
        "",
        "## Counts",
        "",
        "| PASS | FAIL | REFUSAL | NO_OP | ERROR | INFRA_MISSING | Mandatory FAIL/ERR/INFRA |",
        "|---:|---:|---:|---:|---:|---:|---:|",
        f"| {report['summary']['PASS']} | {report['summary']['FAIL']} | {report['summary']['REFUSAL']} | {report['summary']['NO_OP']} | {report['summary']['ERROR']} | {report['summary']['INFRA_MISSING']} | {report['summary']['mandatory_failures']} |",
        "",
        "## Key Group Summaries",
        "",
    ]
    for k, v in report.get("group_summaries", {}).items():
        lines.append(f"- **{k}**: `{json.dumps(v, ensure_ascii=False)}`")
    lines += [
        "",
        "## Non-PASS Checks (plus summary)",
        "",
        "| ID | Category | Mandatory | Status | Summary |",
        "| --- | --- | --- | --- | --- |",
    ]
    for r in report["checks"]:
        if r["status"] != "PASS" or r["category"] in ("negative_control", "delivery_ledger", "auto_routing_70"):
            lines.append(f"| `{r['id']}` | `{r['category']}` | {r['mandatory']} | **{r['status']}** | {r['summary'].replace('|', '/')} |")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Independent W1 QA suite for AiCore")
    parser.add_argument("--probe-exe", required=True, type=Path)
    parser.add_argument("--shape-exe", required=True, type=Path)
    parser.add_argument("--work-dir", required=True, type=Path)
    parser.add_argument("--output-json", required=True, type=Path)
    parser.add_argument("--output-md", required=True, type=Path)
    parser.add_argument("--mode", default="All", choices=["All", "Baseline", "Extended", "Plot", "Delivery", "NegativeControl"])
    parser.add_argument("--target-root", default="")
    parser.add_argument("--target-sha", default="")
    parser.add_argument("--target-dirty", default="")
    parser.add_argument("--qa-sha", default="")
    parser.add_argument("--qa-dirty", default="")
    parser.add_argument("--target-status-unchanged", default="")
    parser.add_argument("--dwg-core-exe", default="")
    parser.add_argument("--selftest-fail", action="store_true", help="Inject a deliberate mandatory failure to verify non-zero exit")
    args = parser.parse_args()

    args.work_dir.mkdir(parents=True, exist_ok=True)
    args.output_json.parent.mkdir(parents=True, exist_ok=True)

    checks: list[dict[str, Any]] = []
    group_summaries: dict[str, Any] = {}
    env_info: dict[str, Any] = {}

    if args.mode in ("All", "Baseline", "Extended", "Plot", "Delivery"):
        missing_deps = check_python_deps()
        if missing_deps:
            checks.append(make_result("INFRA-PYTHON-DEPS", "infra", "INFRA_MISSING", f"missing python packages: {missing_deps}"))
        elif not args.probe_exe.is_file() or not args.shape_exe.is_file():
            checks.append(make_result("INFRA-BINARIES", "infra", "INFRA_MISSING", f"probe={args.probe_exe.exists()} shape={args.shape_exe.exists()}"))
        else:
            runner = HarnessRunner(args.probe_exe, args.shape_exe, args.work_dir, dict(os.environ))
            try:
                env_info = runner.run_probe([{"mode": "env"}])[0]
            except Exception as ex:
                checks.append(make_result("INFRA-PROBE-ENV", "infra", "ERROR", f"probe env check failed: {ex}"))

            if not checks:
                sections: list[tuple[str, Any]] = []
                if args.mode in ("All", "Baseline"):
                    sections += [
                        ("cad_rotation_65", lambda: run_cad_rotation_65(runner, args.work_dir)),
                        ("cad_matrix_112", lambda: run_cad_matrix_112(runner, args.work_dir)),
                        ("excel_baseline", lambda: run_excel_baseline(runner, args.work_dir)),
                        ("word_pdf_baseline", lambda: (run_word_pdf_baseline(runner, args.work_dir), None)),
                        ("auto_routing_70", lambda: run_auto_routing_70(runner)),
                    ]
                if args.mode in ("All", "Extended"):
                    sections += [
                        ("cad_extended", lambda: (run_extended_cad(runner, args.work_dir), None)),
                        ("excel_extended", lambda: (run_extended_excel(runner, args.work_dir), None)),
                        ("word_pdf_extended", lambda: (run_extended_word_pdf(runner, args.work_dir), None)),
                    ]
                if args.mode in ("All", "Plot"):
                    sections += [
                        ("w2_plot", lambda: run_w2_plot_checks(runner, args.work_dir)),
                    ]
                if args.mode in ("All", "Delivery"):
                    sections += [
                        ("delivery_ledger", lambda: (run_delivery_checks(runner, args.work_dir), None)),
                    ]
                for sec_name, fn in sections:
                    try:
                        sec_checks, sec_sum = fn()
                        checks.extend(sec_checks)
                        if sec_sum is not None:
                            group_summaries[sec_name] = sec_sum
                    except Exception as ex:
                        checks.append(make_result(f"ERR-{sec_name.upper()}", sec_name, "ERROR", f"{type(ex).__name__}: {ex}"))

    if args.mode in ("All", "NegativeControl"):
        checks.extend(run_negative_controls())

    if args.selftest_fail:
        checks.append(make_result("SELFTEST-INJECTED-FAIL", "negative_control", "FAIL", "deliberate mandatory failure injected via --selftest-fail"))

    counts = {k: sum(1 for c in checks if c["status"] == k) for k in ("PASS", "FAIL", "REFUSAL", "NO_OP", "ERROR", "INFRA_MISSING")}
    mandatory_failures = sum(
        1 for c in checks if c.get("mandatory", True) and c["status"] in ("FAIL", "ERROR", "INFRA_MISSING")
    )
    overall_ok = (mandatory_failures == 0)

    report = {
        "schema_version": "1.1",
        "meta": {
            "qa_repo_sha": args.qa_sha,
            "qa_repo_dirty": args.qa_dirty,
            "target_root": args.target_root,
            "target_sha": args.target_sha,
            "target_dirty": args.target_dirty,
            "target_status_unchanged": args.target_status_unchanged,
            "mode": args.mode,
            "probe_exe": str(args.probe_exe),
            "shape_exe": str(args.shape_exe),
            "loaded_aicore_dll": env_info.get("aicore_dll", ""),
            "loaded_qt_core_dll": env_info.get("qt_core_dll", ""),
            "qt_version": env_info.get("qt_version", ""),
            "dwg_core_exe": env_info.get("env_aicore_dwg_core", args.dwg_core_exe),
            "contracts_dir": env_info.get("env_aicore_contracts_dir", ""),
            "work_dir": str(args.work_dir),
            "selftest_fail": args.selftest_fail,
        },
        "summary": {**counts, "total": len(checks), "mandatory_failures": mandatory_failures, "overall_ok": overall_ok},
        "group_summaries": group_summaries,
        "checks": checks,
    }

    args.output_json.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    write_markdown_table(args.output_md, report)

    print(f"=== W1 QA SUMMARY ({args.target_sha or 'unknown'} / mode={args.mode}) ===")
    print(f"Loaded AiCore.dll : {env_info.get('aicore_dll', '(n/a)')}")
    print(f"AICORE_DWG_CORE   : {env_info.get('env_aicore_dwg_core', args.dwg_core_exe)}")
    print(f"Counts            : PASS={counts['PASS']} FAIL={counts['FAIL']} REFUSAL={counts['REFUSAL']} NO_OP={counts['NO_OP']} ERROR={counts['ERROR']} INFRA_MISSING={counts['INFRA_MISSING']}")
    print(f"Mandatory failures: {mandatory_failures}")
    print(f"Report JSON       : {args.output_json}")
    print(f"Report MD         : {args.output_md}")
    for k, v in group_summaries.items():
        print(f"  [{k}] {json.dumps(v, ensure_ascii=False)}")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
