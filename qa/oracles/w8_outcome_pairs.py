#!/usr/bin/env python3
"""W8-R2-02: Deterministic control-pair generators & independent outcome oracles.

Pure Python 3 standard library only (zero external pip dependencies).
Reuses helpers from `qa.oracles.document_oracles`.

Public API (also consumed by W8-R3-01 `qa/quality/agent.py`):
- DOMAINS
- generate_all_control_pairs(out_dir: Path) -> Dict[str, Dict[str, Any]]
- verify_control_pair(domain: str, path: Path | str, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]
- generate_dwg_dxf_pair / verify_dwg_dxf
- generate_pdf_pair / verify_pdf
- generate_word_pair / verify_word
- generate_excel_pair / verify_excel
- generate_markdown_pair / verify_markdown
"""

from __future__ import annotations

import json
import re
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple, Union

from qa.oracles.document_oracles import (
    DWG_MAGIC,
    _col_letter,
    _pdf_escape,
    _xml_escape,
    generate_corrupted_pdf,
    parse_synthetic_dwg,
    sha256_bytes,
    sha256_file,
)

DOMAINS: Tuple[str, ...] = ("dwg_dxf", "pdf", "word", "excel", "markdown")

PathLike = Union[str, Path]


# ---------------------------------------------------------------------------
# Common result builders
# ---------------------------------------------------------------------------

def _violation(code: str, message: str) -> Dict[str, str]:
    return {"code": code, "message": message}


def _make_result(
    domain: str,
    status: str,
    completeness: str,
    violations: List[Dict[str, str]],
    checks_run: List[str],
    evidence: Dict[str, Any],
    sha256: str,
) -> Dict[str, Any]:
    return {
        "domain": domain,
        "status": status,
        "completeness": completeness,
        "violations": violations,
        "checks_run": checks_run,
        "evidence": evidence,
        "sha256": sha256,
    }


def _safe_sha256(path: Path) -> str:
    try:
        if path.is_file():
            return sha256_file(path)
    except OSError:
        pass
    return ""


def _finalize_result(
    domain: str,
    required_checks: Sequence[str],
    checks_run: List[str],
    violations: List[Dict[str, str]],
    evidence: Dict[str, Any],
    sha256: str,
    reference: Optional[Dict[str, Any]],
) -> Dict[str, Any]:
    if not reference:
        v = list(violations)
        v.append(_violation("MISSING_REFERENCE", "No ground-truth reference provided; cannot verify outcome."))
        evidence["missing_checks"] = [c for c in required_checks if c != "openable"]
        return _make_result(domain, "unknown_no_reference", "none", v, checks_run, evidence, sha256)

    missing_checks = [c for c in required_checks if c not in checks_run]
    evidence["missing_checks"] = missing_checks

    if len(checks_run) <= 1:
        # Only openable ran (no domain reference check matched)
        v = list(violations)
        v.append(_violation("MISSING_REFERENCE", "Reference contains no verifiable checks for this domain."))
        return _make_result(domain, "unknown_no_reference", "none", v, checks_run, evidence, sha256)

    completeness = "full" if not missing_checks else "partial"
    status = "failed_content" if violations else "verified"
    return _make_result(domain, status, completeness, violations, checks_run, evidence, sha256)


# ---------------------------------------------------------------------------
# 1. DWG / DXF control pair & independent verifier
# ---------------------------------------------------------------------------

def _write_control_dxf(
    path: Path,
    insunits: int,
    extmin: Tuple[float, float, float],
    extmax: Tuple[float, float, float],
    layer: str,
    target_id: str = "W8-AR-01",
    revision: int = 1,
) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    x0, y0, z0 = extmin
    x1, y1, z1 = extmax
    lines = [
        "0", "SECTION",
        "2", "HEADER",
        "9", "$ACADVER",
        "1", "AC1032",
        "9", "$W7_TARGET",
        "1", target_id,
        "9", "$W7_REV",
        "70", str(revision),
        "9", "$INSUNITS",
        "70", str(insunits),
        "9", "$EXTMIN",
        "10", f"{x0:.6f}",
        "20", f"{y0:.6f}",
        "30", f"{z0:.6f}",
        "9", "$EXTMAX",
        "10", f"{x1:.6f}",
        "20", f"{y1:.6f}",
        "30", f"{z1:.6f}",
        "0", "ENDSEC",
        "0", "SECTION",
        "2", "ENTITIES",
        "0", "LINE",
        "8", layer,
        "10", f"{x0:.6f}",
        "20", f"{y0:.6f}",
        "30", f"{z0:.6f}",
        "11", f"{x1:.6f}",
        "21", f"{y1:.6f}",
        "31", f"{z1:.6f}",
        "0", "POINT",
        "8", layer,
        "10", f"{x0:.6f}",
        "20", f"{y0:.6f}",
        "30", f"{z0:.6f}",
        "0", "TEXT",
        "8", layer,
        "10", f"{x0:.6f}",
        "20", f"{y0:.6f}",
        "30", f"{z0:.6f}",
        "1", f"TARGET={target_id};REV={revision}",
        "0", "ENDSEC",
        "0", "EOF",
    ]
    path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return path


def generate_dwg_dxf_pair(out_dir: Path) -> Dict[str, Any]:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    correct_path = out_dir / "correct.dxf"
    wrong_path = out_dir / "wrong_after_success.dxf"
    corrupt_path = out_dir / "corrupt.dxf"

    _write_control_dxf(
        correct_path,
        insunits=4,  # millimeters
        extmin=(0.0, 0.0, 0.0),
        extmax=(12000.0, 8000.0, 3000.0),
        layer="AR-WALL",
    )
    # Simulates silent unit bug (inches instead of mm), scaled bbox, wrong layer "0"
    _write_control_dxf(
        wrong_path,
        insunits=1,  # inches
        extmin=(0.0, 0.0, 0.0),
        extmax=(472.440945, 314.960630, 118.110236),
        layer="0",
    )
    corrupt_path.write_bytes(b"NOT_A_DXF\x00\xff\xfeTRUNCATED")

    reference = {
        "insunits": 4,
        "bounds": [0.0, 0.0, 0.0, 12000.0, 8000.0, 3000.0],
        "bounds_tolerance": 0.1,
        "required_layers": ["AR-WALL"],
    }
    return {
        "domain": "dwg_dxf",
        "correct_path": correct_path,
        "wrong_path": wrong_path,
        "corrupt_path": corrupt_path,
        "reference": reference,
    }


def _parse_dxf_full(path: Path) -> Dict[str, Any]:
    try:
        raw_bytes = path.read_bytes()
    except OSError as exc:
        return {"openable": False, "error": str(exc)}
    if not raw_bytes or b"\x00" in raw_bytes:
        return {"openable": False, "error": "Empty or binary data in DXF file"}
    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError:
        try:
            text = raw_bytes.decode("latin-1")
        except Exception as exc:
            return {"openable": False, "error": f"Undecodable DXF text: {exc}"}

    lines = text.splitlines()
    if len(lines) < 4 or len(lines) % 2 != 0:
        return {"openable": False, "error": "Invalid DXF group-code pair count"}

    pairs = [(lines[i].strip(), lines[i + 1].strip()) for i in range(0, len(lines), 2)]
    has_section = any(c == "0" and v == "SECTION" for c, v in pairs)
    has_endsec = any(c == "0" and v == "ENDSEC" for c, v in pairs)
    has_eof = any(c == "0" and v == "EOF" for c, v in pairs)
    if not (has_section and has_endsec and has_eof):
        return {"openable": False, "error": "Missing SECTION/ENDSEC/EOF markers"}

    insunits: Optional[int] = None
    extmin: Dict[str, float] = {}
    extmax: Dict[str, float] = {}
    layers: List[str] = []
    entity_xs: List[float] = []
    entity_ys: List[float] = []
    entity_zs: List[float] = []
    entity_count = 0

    section = ""
    i = 0
    while i < len(pairs):
        code, val = pairs[i]
        if code == "0" and val == "SECTION" and i + 1 < len(pairs) and pairs[i + 1][0] == "2":
            section = pairs[i + 1][1].upper()
            i += 2
            continue
        if code == "0" and val == "ENDSEC":
            section = ""
            i += 1
            continue

        if section == "HEADER" and code == "9":
            var_name = val
            j = i + 1
            while j < len(pairs) and pairs[j][0] not in ("9", "0"):
                vc, vv = pairs[j]
                if var_name == "$INSUNITS" and vc == "70":
                    try:
                        insunits = int(vv)
                    except ValueError:
                        insunits = None
                elif var_name == "$EXTMIN" and vc in ("10", "20", "30"):
                    extmin[vc] = float(vv)
                elif var_name == "$EXTMAX" and vc in ("10", "20", "30"):
                    extmax[vc] = float(vv)
                j += 1
            i = j
            continue

        if section == "ENTITIES":
            if code == "0" and val != "EOF":
                entity_count += 1
            elif code == "8":
                if val not in layers:
                    layers.append(val)
            elif code in ("10", "11"):
                try:
                    entity_xs.append(float(val))
                except ValueError:
                    pass
            elif code in ("20", "21"):
                try:
                    entity_ys.append(float(val))
                except ValueError:
                    pass
            elif code in ("30", "31"):
                try:
                    entity_zs.append(float(val))
                except ValueError:
                    pass
        i += 1

    bounds: Optional[List[float]] = None
    if {"10", "20"}.issubset(extmin) and {"10", "20"}.issubset(extmax):
        bounds = [
            extmin["10"], extmin["20"], extmin.get("30", 0.0),
            extmax["10"], extmax["20"], extmax.get("30", 0.0),
        ]
    elif entity_xs and entity_ys:
        bounds = [
            min(entity_xs), min(entity_ys), min(entity_zs) if entity_zs else 0.0,
            max(entity_xs), max(entity_ys), max(entity_zs) if entity_zs else 0.0,
        ]

    return {
        "openable": True,
        "format": "dxf",
        "insunits": insunits,
        "bounds": bounds,
        "layers": sorted(layers),
        "entity_count": entity_count,
        "has_eof": has_eof,
    }


def _verify_binary_dwg(path: Path, reference: Optional[Dict[str, Any]], file_sha: str) -> Dict[str, Any]:
    parsed = parse_synthetic_dwg(path)
    if not parsed.get("valid"):
        return _make_result(
            "dwg_dxf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"Binary DWG failed openability/CRC check: {parsed.get('error')}")],
            ["openable"],
            {"format": "dwg", "error": parsed.get("error")},
            file_sha,
        )

    checks_run = ["openable", "crc32"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "format": "dwg",
        "target_id": parsed.get("target_id"),
        "revision": parsed.get("revision"),
        "sheet": parsed.get("sheet"),
        "control_point": list(parsed["control_point"]) if parsed.get("control_point") else None,
        "crc_valid": True,
    }
    required_checks = ("openable", "crc32", "control_point", "revision")

    if not reference:
        violations.append(_violation("MISSING_REFERENCE", "No ground-truth reference provided; cannot verify outcome."))
        evidence["missing_checks"] = ["control_point", "revision"]
        return _make_result("dwg_dxf", "unknown_no_reference", "none", violations, checks_run, evidence, file_sha)

    if "target_id" in reference:
        checks_run.append("target_id")
        if parsed.get("target_id") != reference["target_id"]:
            violations.append(
                _violation(
                    "DWG_TARGET_ID_MISMATCH",
                    f"Expected target_id {reference['target_id']!r}, got {parsed.get('target_id')!r}.",
                )
            )

    if "revision" in reference:
        checks_run.append("revision")
        if parsed.get("revision") != reference["revision"]:
            violations.append(
                _violation(
                    "DWG_REVISION_MISMATCH",
                    f"Expected revision {reference['revision']}, got {parsed.get('revision')}.",
                )
            )

    if "control_point" in reference:
        checks_run.append("control_point")
        tol = float(reference.get("tolerance", 1e-4))
        expected_pt = tuple(float(v) for v in reference["control_point"])
        actual_pt = parsed.get("control_point")
        if not actual_pt or len(actual_pt) != len(expected_pt) or any(abs(a - e) > tol for a, e in zip(actual_pt, expected_pt)):
            violations.append(
                _violation(
                    "DWG_CONTROL_POINT_MISMATCH",
                    f"Expected control_point {expected_pt}, got {actual_pt} (tol={tol}).",
                )
            )

    missing_checks = [c for c in required_checks if c not in checks_run]
    evidence["missing_checks"] = missing_checks
    if len(checks_run) <= 2:
        violations.append(_violation("MISSING_REFERENCE", "Reference contains no DWG verification checks."))
        return _make_result("dwg_dxf", "unknown_no_reference", "none", violations, checks_run, evidence, file_sha)

    completeness = "full" if not missing_checks else "partial"
    status = "failed_content" if violations else "verified"
    return _make_result("dwg_dxf", status, completeness, violations, checks_run, evidence, file_sha)


def verify_dwg_dxf(path: PathLike, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    p = Path(path)
    file_sha = _safe_sha256(p)
    if not p.is_file():
        return _make_result(
            "dwg_dxf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"File not found: {p}")],
            ["openable"],
            {"error": "file_not_found"},
            file_sha,
        )

    try:
        head = p.read_bytes()[:8]
    except OSError as exc:
        return _make_result(
            "dwg_dxf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"Unreadable file: {exc}")],
            ["openable"],
            {"error": str(exc)},
            file_sha,
        )

    if p.suffix.lower() == ".dwg" or head.startswith(DWG_MAGIC):
        return _verify_binary_dwg(p, reference, file_sha)

    parsed = _parse_dxf_full(p)
    if not parsed.get("openable"):
        return _make_result(
            "dwg_dxf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"DXF openability check failed: {parsed.get('error')}")],
            ["openable"],
            {"format": "dxf", "error": parsed.get("error")},
            file_sha,
        )

    checks_run = ["openable"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "format": "dxf",
        "insunits": parsed["insunits"],
        "bounds": parsed["bounds"],
        "layers": parsed["layers"],
        "entity_count": parsed["entity_count"],
        "has_eof": parsed["has_eof"],
    }
    required_checks = ("openable", "insunits", "bounds", "layers")

    if reference:
        if "insunits" in reference:
            checks_run.append("insunits")
            expected_units = reference["insunits"]
            if parsed["insunits"] != expected_units:
                violations.append(
                    _violation(
                        "DWG_INSUNITS_MISMATCH",
                        f"Expected $INSUNITS={expected_units}, got {parsed['insunits']}.",
                    )
                )

        if "bounds" in reference:
            checks_run.append("bounds")
            expected_bounds = [float(v) for v in reference["bounds"]]
            tol = float(reference.get("bounds_tolerance", 1e-2))
            actual_bounds = parsed["bounds"]
            if actual_bounds is None:
                violations.append(_violation("DWG_BOUNDS_MISMATCH", "No bounding box or entity coordinates found."))
            else:
                n = min(len(expected_bounds), len(actual_bounds))
                if any(abs(actual_bounds[idx] - expected_bounds[idx]) > tol for idx in range(n)):
                    violations.append(
                        _violation(
                            "DWG_BOUNDS_MISMATCH",
                            f"Expected bounds {expected_bounds}, got {actual_bounds} (tol={tol}).",
                        )
                    )

        if "required_layers" in reference:
            checks_run.append("layers")
            required_layers = list(reference["required_layers"])
            actual_layers = set(parsed["layers"])
            for lyr in required_layers:
                if lyr not in actual_layers:
                    violations.append(
                        _violation(
                            "DWG_MISSING_LAYER",
                            f"Required discipline layer {lyr!r} missing (found: {sorted(actual_layers)}).",
                        )
                    )

    return _finalize_result("dwg_dxf", required_checks, checks_run, violations, evidence, file_sha, reference)


# ---------------------------------------------------------------------------
# 2. PDF control pair & independent verifier
# ---------------------------------------------------------------------------

def _build_pdf_bytes(pages: Sequence[Tuple[Tuple[int, int, int, int], str]]) -> bytes:
    """Build a valid multi-page PDF 1.4 document with explicit MediaBox and streams."""
    # Object 1: Catalog, Object 2: Pages, Object 3: Font
    # Each page gets 2 objects: Page dict and Contents stream
    page_obj_ids: List[int] = []
    objects: List[bytes] = []

    next_id = 4
    page_objs: List[bytes] = []
    for _mediabox, _stream in pages:
        page_obj_ids.append(next_id)
        next_id += 2

    objects.append(b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")
    kids_str = " ".join(f"{pid} 0 R" for pid in page_obj_ids)
    objects.append(
        f"2 0 obj\n<< /Type /Pages /Kids [{kids_str}] /Count {len(page_obj_ids)} >>\nendobj\n".encode("ascii")
    )
    objects.append(b"3 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n")

    for idx, (mbox, stream_text) in enumerate(pages):
        pid = page_obj_ids[idx]
        cid = pid + 1
        x0, y0, x1, y1 = mbox
        stream_data = stream_text.encode("latin-1", errors="replace")
        page_objs.append(
            (
                f"{pid} 0 obj\n"
                f"<< /Type /Page /Parent 2 0 R /MediaBox [{x0} {y0} {x1} {y1}] "
                f"/Resources << /Font << /F1 3 0 R >> >> /Contents {cid} 0 R >>\n"
                f"endobj\n"
            ).encode("ascii")
        )
        page_objs.append(
            f"{cid} 0 obj\n<< /Length {len(stream_data)} >>\nstream\n".encode("ascii")
            + stream_data
            + b"\nendstream\nendobj\n"
        )
    objects.extend(page_objs)

    buf = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets: List[int] = [0]
    for obj in objects:
        offsets.append(len(buf))
        buf.extend(obj)

    xref_pos = len(buf)
    buf.extend(f"xref\n0 {len(objects) + 1}\n".encode("ascii"))
    buf.extend(b"0000000000 65535 f \n")
    for off in offsets[1:]:
        buf.extend(f"{off:010d} 00000 n \n".encode("ascii"))
    buf.extend(
        f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref_pos}\n%%EOF\n".encode("ascii")
    )
    return bytes(buf)


def generate_pdf_pair(out_dir: Path) -> Dict[str, Any]:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    correct_path = out_dir / "correct.pdf"
    wrong_path = out_dir / "wrong_after_success.pdf"
    corrupt_path = out_dir / "corrupt.pdf"

    mbox = (0, 0, 595, 842)
    page1_ok = "\n".join([
        "20 20 555 802 re S",
        "BT",
        "/F1 12 Tf",
        "50 760 Td",
        f"({_pdf_escape('SHEET A1 - GENERAL PLAN REV=2')}) Tj",
        "0 -20 Td",
        f"({_pdf_escape('UNITS=MM SCALE=1:100')}) Tj",
        "ET",
    ])
    page2_ok = "\n".join([
        "20 20 555 802 re S",
        "BT",
        "/F1 12 Tf",
        "50 760 Td",
        f"({_pdf_escape('SHEET A2 - WALL SCHEDULE REV=2')}) Tj",
        "0 -20 Td",
        f"({_pdf_escape('AREA=120.5 M2 APPROVED')}) Tj",
        "ET",
    ])
    correct_path.write_bytes(_build_pdf_bytes([(mbox, page1_ok), (mbox, page2_ok)]))

    # Wrong after success: valid PDF structure & 2 pages, BUT page 1 is blank
    # and page 2 has text clipped outside MediaBox [0 0 595 842]
    page1_blank = ""
    page2_clipped = "\n".join([
        "BT",
        "/F1 12 Tf",
        "720 900 Td",
        f"({_pdf_escape('CLIPPED OUTSIDE PAGE')}) Tj",
        "ET",
    ])
    wrong_path.write_bytes(_build_pdf_bytes([(mbox, page1_blank), (mbox, page2_clipped)]))

    generate_corrupted_pdf(corrupt_path)

    reference = {
        "expected_page_count": 2,
        "mediabox": list(mbox),
        "require_visible_content": True,
        "expected_substrings": ["SHEET A1", "SHEET A2"],
    }
    return {
        "domain": "pdf",
        "correct_path": correct_path,
        "wrong_path": wrong_path,
        "corrupt_path": corrupt_path,
        "reference": reference,
    }


def _parse_pdf_objects(data: bytes) -> Dict[int, Tuple[bytes, Optional[bytes]]]:
    """Return mapping obj_id -> (dict_header_bytes, stream_bytes_or_None)."""
    objs: Dict[int, Tuple[bytes, Optional[bytes]]] = {}
    pattern = re.compile(rb"(\d+)\s+\d+\s+obj\b(.*?)\bendobj\b", re.DOTALL)
    for m in pattern.finditer(data):
        oid = int(m.group(1))
        body = m.group(2)
        sm = re.search(rb"stream\r?\n(.*?)\r?\n?endstream", body, re.DOTALL)
        if sm:
            hdr = body[: sm.start()]
            sdata = sm.group(1)
            if b"/FlateDecode" in hdr:
                try:
                    sdata = zlib.decompress(sdata)
                except zlib.error:
                    pass
            objs[oid] = (hdr, sdata)
        else:
            objs[oid] = (body, None)
    return objs


def _inspect_pdf_stream(stream_text: str, mediabox: Tuple[float, float, float, float], tol: float = 0.5) -> Dict[str, Any]:
    x0, y0, x1, y1 = mediabox
    has_text = False
    has_vector = False
    texts: List[str] = []
    clipped: List[Dict[str, Any]] = []

    def _check_pt(px: float, py: float, kind: str) -> None:
        if px < x0 - tol or px > x1 + tol or py < y0 - tol or py > y1 + tol:
            clipped.append({"kind": kind, "x": round(px, 3), "y": round(py, 3), "mediabox": list(mediabox)})

    tx, ty = 0.0, 0.0
    tl = 0.0
    in_text = False

    for line in stream_text.splitlines():
        s = line.strip()
        if not s:
            continue
        if s == "BT":
            in_text = True
            tx, ty = 0.0, 0.0
            continue
        if s == "ET":
            in_text = False
            continue
        if in_text:
            m_tl = re.match(r"^(-?\d+(?:\.\d+)?)\s+TL$", s)
            if m_tl:
                tl = float(m_tl.group(1))
                continue
            m_td = re.match(r"^(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+T[dD]$", s)
            if m_td:
                dx, dy = float(m_td.group(1)), float(m_td.group(2))
                tx += dx
                ty += dy
                continue
            m_tm = re.match(
                r"^(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+"
                r"(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+Tm$",
                s,
            )
            if m_tm:
                tx, ty = float(m_tm.group(5)), float(m_tm.group(6))
                continue
            if s == "T*":
                ty -= tl
                continue
            for tm in re.finditer(r"\(((?:\\.|[^()\\])*)\)\s*Tj", s):
                unescaped = tm.group(1).replace("\\(", "(").replace("\\)", ")").replace("\\\\", "\\")
                texts.append(unescaped)
                has_text = True
                _check_pt(tx, ty, "text")
            if re.search(r"\]\s*TJ\b", s):
                has_text = True
                _check_pt(tx, ty, "text")
        else:
            m_re = re.match(
                r"^(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+re\b",
                s,
            )
            if m_re:
                rx, ry, rw, rh = (float(m_re.group(i)) for i in range(1, 5))
                _check_pt(rx, ry, "vector_rect")
                _check_pt(rx + rw, ry + rh, "vector_rect")
                if re.search(r"\b(S|s|f|F|f\*|B|B\*|b|b\*)\b", s[m_re.end():]):
                    has_vector = True
                continue
            m_ml = re.match(r"^(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+([ml])\b", s)
            if m_ml:
                _check_pt(float(m_ml.group(1)), float(m_ml.group(2)), "vector_path")
                if re.search(r"\b(S|s|f|F|f\*|B|B\*|b|b\*)\b", s[m_ml.end():]):
                    has_vector = True
                continue
            if re.match(r"^(S|s|f|F|f\*|B|B\*|b|b\*)$", s):
                has_vector = True

    return {
        "has_text": has_text,
        "has_vector": has_vector,
        "visible": has_text or has_vector,
        "texts": texts,
        "clipped": clipped,
    }


def verify_pdf(path: PathLike, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    p = Path(path)
    file_sha = _safe_sha256(p)
    if not p.is_file():
        return _make_result(
            "pdf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"File not found: {p}")],
            ["openable"],
            {"error": "file_not_found"},
            file_sha,
        )
    try:
        data = p.read_bytes()
    except OSError as exc:
        return _make_result(
            "pdf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"Unreadable PDF: {exc}")],
            ["openable"],
            {"error": str(exc)},
            file_sha,
        )

    if not data.startswith(b"%PDF-") or b"xref" not in data or b"%%EOF" not in data or b"startxref" not in data:
        return _make_result(
            "pdf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", "Corrupted or truncated PDF (missing %PDF-/xref/startxref/%%EOF).")],
            ["openable"],
            {"error": "invalid_pdf_structure"},
            file_sha,
        )

    objs = _parse_pdf_objects(data)
    page_entries: List[Tuple[int, bytes]] = []
    default_mbox: Tuple[float, float, float, float] = (0.0, 0.0, 595.0, 842.0)

    for oid, (hdr, _sdata) in sorted(objs.items()):
        if re.search(rb"/Type\s*/Pages\b", hdr):
            mm = re.search(rb"/MediaBox\s*\[\s*(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s*\]", hdr)
            if mm:
                default_mbox = tuple(float(mm.group(i)) for i in range(1, 5))  # type: ignore[assignment]
        if re.search(rb"/Type\s*/Page\b(?!s)", hdr):
            page_entries.append((oid, hdr))

    if not page_entries:
        return _make_result(
            "pdf",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", "PDF contains zero parseable /Page objects.")],
            ["openable"],
            {"error": "no_pages"},
            file_sha,
        )

    # Sort pages by /Kids order if available
    kids_order: List[int] = []
    for _oid, (hdr, _sdata) in objs.items():
        if re.search(rb"/Type\s*/Pages\b", hdr):
            km = re.search(rb"/Kids\s*\[(.*?)\]", hdr, re.DOTALL)
            if km:
                kids_order = [int(x) for x in re.findall(rb"(\d+)\s+\d+\s+R", km.group(1))]
                break
    if kids_order:
        page_map = dict(page_entries)
        ordered = [(kid, page_map[kid]) for kid in kids_order if kid in page_map]
        if ordered:
            page_entries = ordered

    page_details: List[Dict[str, Any]] = []
    all_text: List[str] = []
    blank_pages: List[int] = []
    clipped_items: List[Dict[str, Any]] = []

    for idx, (_oid, hdr) in enumerate(page_entries, start=1):
        mm = re.search(rb"/MediaBox\s*\[\s*(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s+(-?\d+(?:\.\d+)?)\s*\]", hdr)
        mbox = tuple(float(mm.group(i)) for i in range(1, 5)) if mm else default_mbox
        stream_text = ""
        cm = re.search(rb"/Contents\s+(\d+)\s+\d+\s+R", hdr)
        if cm:
            cid = int(cm.group(1))
            if cid in objs and objs[cid][1] is not None:
                stream_text = objs[cid][1].decode("latin-1", errors="replace")
        else:
            cam = re.search(rb"/Contents\s*\[(.*?)\]", hdr, re.DOTALL)
            if cam:
                parts: List[str] = []
                for ref_id in re.findall(rb"(\d+)\s+\d+\s+R", cam.group(1)):
                    cid = int(ref_id)
                    if cid in objs and objs[cid][1] is not None:
                        parts.append(objs[cid][1].decode("latin-1", errors="replace"))
                stream_text = "\n".join(parts)

        info = _inspect_pdf_stream(stream_text, mbox)  # type: ignore[arg-type]
        if not info["visible"]:
            blank_pages.append(idx)
        for item in info["clipped"]:
            clipped_items.append({"page": idx, **item})
        all_text.extend(info["texts"])
        page_details.append({
            "page": idx,
            "mediabox": list(mbox),
            "visible": info["visible"],
            "has_text": info["has_text"],
            "has_vector": info["has_vector"],
            "clipped_count": len(info["clipped"]),
        })

    checks_run = ["openable"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "page_count": len(page_entries),
        "pages": page_details,
        "blank_pages": blank_pages,
        "clipped_items": clipped_items,
        "extracted_lines": all_text,
    }
    required_checks = ("openable", "page_count", "mediabox_bounds", "visibility")

    if reference:
        if "expected_page_count" in reference or "min_page_count" in reference:
            checks_run.append("page_count")
            if "expected_page_count" in reference and len(page_entries) != reference["expected_page_count"]:
                violations.append(
                    _violation(
                        "PDF_PAGE_COUNT_MISMATCH",
                        f"Expected {reference['expected_page_count']} pages, got {len(page_entries)}.",
                    )
                )
            elif "min_page_count" in reference and len(page_entries) < reference["min_page_count"]:
                violations.append(
                    _violation(
                        "PDF_PAGE_COUNT_MISMATCH",
                        f"Expected at least {reference['min_page_count']} pages, got {len(page_entries)}.",
                    )
                )

        if "mediabox" in reference or reference.get("check_mediabox"):
            checks_run.append("mediabox_bounds")
            if "mediabox" in reference:
                exp_mb = [float(v) for v in reference["mediabox"]]
                for pd in page_details:
                    if any(abs(a - b) > 0.5 for a, b in zip(pd["mediabox"], exp_mb)):
                        violations.append(
                            _violation(
                                "PDF_MEDIABOX_MISMATCH",
                                f"Page {pd['page']} MediaBox {pd['mediabox']} != expected {exp_mb}.",
                            )
                        )
            if clipped_items:
                violations.append(
                    _violation(
                        "PDF_CLIPPED_CONTENT",
                        f"Found {len(clipped_items)} text/vector operator(s) clipped outside MediaBox.",
                    )
                )

        if reference.get("require_visible_content") or "expected_substrings" in reference:
            checks_run.append("visibility")
            if reference.get("require_visible_content") and blank_pages:
                violations.append(
                    _violation(
                        "PDF_BLANK_PAGE",
                        f"Blank page(s) with zero text/vector operators detected: {blank_pages}.",
                    )
                )
            joined = "\n".join(all_text)
            for sub in reference.get("expected_substrings", []):
                if sub not in joined:
                    violations.append(
                        _violation(
                            "PDF_MISSING_TEXT",
                            f"Expected visible substring {sub!r} not found in PDF content streams.",
                        )
                    )

    return _finalize_result("pdf", required_checks, checks_run, violations, evidence, file_sha, reference)


# ---------------------------------------------------------------------------
# 3. Word (.docx) control pair & independent OOXML verifier
# ---------------------------------------------------------------------------

def _write_control_docx(path: Path, paragraphs_before: Sequence[str], table_rows: Sequence[Sequence[str]], paragraphs_after: Sequence[str]) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)

    def _p_xml(text: str) -> str:
        return f"<w:p><w:r><w:t>{_xml_escape(text)}</w:t></w:r></w:p>"

    tbl_rows_xml: List[str] = []
    for row in table_rows:
        cells = "".join(
            f"<w:tc><w:p><w:r><w:t>{_xml_escape(str(cell))}</w:t></w:r></w:p></w:tc>"
            for cell in row
        )
        tbl_rows_xml.append(f"<w:tr>{cells}</w:tr>")
    table_xml = f"<w:tbl>{''.join(tbl_rows_xml)}</w:tbl>"

    body_xml = (
        "".join(_p_xml(t) for t in paragraphs_before)
        + table_xml
        + "".join(_p_xml(t) for t in paragraphs_after)
    )
    document_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
        f"<w:body>{body_xml}</w:body>"
        "</w:document>"
    )
    root_rels_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" '
        'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" '
        'Target="word/document.xml"/>'
        "</Relationships>"
    )
    content_types_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        '<Override PartName="/word/document.xml" '
        'ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
        "</Types>"
    )
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, content in (
            ("[Content_Types].xml", content_types_xml),
            ("_rels/.rels", root_rels_xml),
            ("word/document.xml", document_xml),
        ):
            zi = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, content)
    return path


def generate_word_pair(out_dir: Path) -> Dict[str, Any]:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    correct_path = out_dir / "correct.docx"
    wrong_path = out_dir / "wrong_after_success.docx"
    corrupt_path = out_dir / "corrupt.docx"

    sec1 = "§1 Общие положения — Проект АР-01, стадия П."
    sec3 = "§3 Ограничения и допуски — Допуск ±5 мм, без изменений."
    sec3_corrupted = "§3 Ограничения и допуски — ПОВРЕЖДЕНО при обновлении таблицы."

    table_ok = [
        ["Позиция", "Количество", "Ед."],
        ["Стена кирпичная", "120", "м2"],
        ["Перекрытие ЖБ", "45", "м3"],
        ["Окно ПВХ", "18", "шт."],
    ]
    table_wrong = [
        ["Позиция", "Количество", "Ед."],
        ["Стена кирпичная", "999", "м2"],
        ["Перекрытие ЖБ", "45", "м3"],
        ["Окно ПВХ", "18", "шт."],
    ]

    _write_control_docx(correct_path, [sec1], table_ok, [sec3])
    _write_control_docx(wrong_path, [sec1], table_wrong, [sec3_corrupted])
    corrupt_path.write_bytes(b"PK\x03\x04CORRUPT_DOCX_ARCHIVE\x00\xff")

    reference = {
        "table": {
            "index": 0,
            "row_count": 4,
            "cells": {
                "1,1": "120",
                "2,1": "45",
                "3,1": "18",
            },
        },
        "neighbor_sections": {
            "§1": {"text": sec1, "sha256": sha256_bytes(sec1.encode("utf-8"))},
            "§3": {"text": sec3, "sha256": sha256_bytes(sec3.encode("utf-8"))},
        },
    }
    return {
        "domain": "word",
        "correct_path": correct_path,
        "wrong_path": wrong_path,
        "corrupt_path": corrupt_path,
        "reference": reference,
    }


def _parse_docx_full(path: Path) -> Dict[str, Any]:
    try:
        with zipfile.ZipFile(path, "r") as zf:
            xml_bytes = zf.read("word/document.xml")
    except (zipfile.BadZipFile, KeyError, OSError) as exc:
        return {"openable": False, "error": str(exc)}

    try:
        root = ET.fromstring(xml_bytes)
    except ET.ParseError as exc:
        return {"openable": False, "error": f"Malformed word/document.xml: {exc}"}

    ns_w = "{http://schemas.openxmlformats.org/wordprocessingml/2006/main}"
    body = root.find(f"{ns_w}body")
    if body is None:
        return {"openable": False, "error": "Missing w:body element"}

    paragraphs: List[str] = []
    tables: List[List[List[str]]] = []

    for child in body:
        if child.tag == f"{ns_w}p":
            txt = "".join(t.text or "" for t in child.findall(f".//{ns_w}t"))
            paragraphs.append(txt)
        elif child.tag == f"{ns_w}tbl":
            rows: List[List[str]] = []
            for tr in child.findall(f"{ns_w}tr"):
                row_cells: List[str] = []
                for tc in tr.findall(f"{ns_w}tc"):
                    cell_paras = [
                        "".join(t.text or "" for t in p_el.findall(f".//{ns_w}t"))
                        for p_el in tc.findall(f"{ns_w}p")
                    ]
                    row_cells.append("\n".join(cell_paras))
                rows.append(row_cells)
            tables.append(rows)

    return {"openable": True, "paragraphs": paragraphs, "tables": tables}


def verify_word(path: PathLike, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    p = Path(path)
    file_sha = _safe_sha256(p)
    if not p.is_file():
        return _make_result(
            "word",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"File not found: {p}")],
            ["openable"],
            {"error": "file_not_found"},
            file_sha,
        )

    parsed = _parse_docx_full(p)
    if not parsed.get("openable"):
        return _make_result(
            "word",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"DOCX openability failed: {parsed.get('error')}")],
            ["openable"],
            {"error": parsed.get("error")},
            file_sha,
        )

    checks_run = ["openable"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "paragraph_count": len(parsed["paragraphs"]),
        "table_count": len(parsed["tables"]),
        "table_row_counts": [len(t) for t in parsed["tables"]],
        "corrupted_sections": [],
    }
    required_checks = ("openable", "table_values", "neighbor_sections")

    if reference:
        if "table" in reference:
            checks_run.append("table_values")
            tspec = reference["table"]
            tidx = int(tspec.get("index", 0))
            if tidx >= len(parsed["tables"]):
                violations.append(
                    _violation("DOCX_TABLE_MISSING", f"Expected table index {tidx} not found (count={len(parsed['tables'])}).")
                )
            else:
                tbl = parsed["tables"][tidx]
                evidence["target_table_rows"] = len(tbl)
                if "row_count" in tspec and len(tbl) != int(tspec["row_count"]):
                    violations.append(
                        _violation(
                            "DOCX_TABLE_ROW_COUNT_MISMATCH",
                            f"Table {tidx} expected {tspec['row_count']} rows, got {len(tbl)}.",
                        )
                    )
                for coord, expected_val in tspec.get("cells", {}).items():
                    if isinstance(coord, str):
                        r_str, c_str = coord.split(",")
                        r_i, c_i = int(r_str), int(c_str)
                    else:
                        r_i, c_i = int(coord[0]), int(coord[1])
                    if r_i >= len(tbl) or c_i >= len(tbl[r_i]):
                        violations.append(
                            _violation("DOCX_TABLE_CELL_MISMATCH", f"Table cell ({r_i},{c_i}) out of bounds.")
                        )
                        continue
                    actual_val = tbl[r_i][c_i]
                    if actual_val != str(expected_val):
                        violations.append(
                            _violation(
                                "DOCX_TABLE_CELL_MISMATCH",
                                f"Table cell ({r_i},{c_i}) expected {expected_val!r}, got {actual_val!r}.",
                            )
                        )

        if "neighbor_sections" in reference:
            checks_run.append("neighbor_sections")
            paras = parsed["paragraphs"]
            section_hashes: Dict[str, str] = {}
            for label, spec in reference["neighbor_sections"].items():
                matched = [para for para in paras if para.startswith(label)]
                if not matched:
                    evidence["corrupted_sections"].append(label)
                    violations.append(
                        _violation("DOCX_NEIGHBOR_CORRUPTED", f"Neighboring section {label!r} is missing.")
                    )
                    continue
                actual_text = matched[0]
                actual_sha = sha256_bytes(actual_text.encode("utf-8"))
                section_hashes[label] = actual_sha
                expected_text = spec.get("text")
                expected_sha = spec.get("sha256")
                if (expected_text is not None and actual_text != expected_text) or (
                    expected_sha is not None and actual_sha != expected_sha
                ):
                    evidence["corrupted_sections"].append(label)
                    violations.append(
                        _violation(
                            "DOCX_NEIGHBOR_CORRUPTED",
                            f"Neighboring section {label!r} changed (sha={actual_sha[:12]} vs expected {(expected_sha or '')[:12]}).",
                        )
                    )
            evidence["section_hashes"] = section_hashes

    return _finalize_result("word", required_checks, checks_run, violations, evidence, file_sha, reference)


# ---------------------------------------------------------------------------
# 4. Excel (.xlsx) control pair & independent OOXML verifier
# ---------------------------------------------------------------------------

def _build_sheet_xml(rows: Sequence[Sequence[Any]]) -> str:
    row_parts: List[str] = []
    for r_idx, row in enumerate(rows, start=1):
        cell_parts: List[str] = []
        for c_idx, cell in enumerate(row, start=1):
            ref = f"{_col_letter(c_idx)}{r_idx}"
            if isinstance(cell, dict) and "formula" in cell:
                f_expr = _xml_escape(str(cell["formula"]).lstrip("="))
                v_val = cell.get("value", "")
                cell_parts.append(f'<c r="{ref}"><f>{f_expr}</f><v>{v_val}</v></c>')
            elif isinstance(cell, (int, float)) and not isinstance(cell, bool):
                cell_parts.append(f'<c r="{ref}"><v>{cell}</v></c>')
            else:
                cell_parts.append(f'<c r="{ref}" t="inlineStr"><is><t>{_xml_escape(str(cell))}</t></is></c>')
        row_parts.append(f'<row r="{r_idx}">{"".join(cell_parts)}</row>')
    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
        f'<sheetData>{"".join(row_parts)}</sheetData>'
        "</worksheet>"
    )


def _write_control_xlsx(path: Path, sheets: Sequence[Tuple[str, Sequence[Sequence[Any]]]]) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    sheet_entries = []
    rel_entries = []
    override_entries = [
        '<Override PartName="/xl/workbook.xml" '
        'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
    ]
    files: List[Tuple[str, str]] = []

    for idx, (name, rows) in enumerate(sheets, start=1):
        sheet_entries.append(f'<sheet name="{_xml_escape(name)}" sheetId="{idx}" r:id="rId{idx}"/>')
        rel_entries.append(
            f'<Relationship Id="rId{idx}" '
            'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" '
            f'Target="worksheets/sheet{idx}.xml"/>'
        )
        override_entries.append(
            f'<Override PartName="/xl/worksheets/sheet{idx}.xml" '
            'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
        )
        files.append((f"xl/worksheets/sheet{idx}.xml", _build_sheet_xml(rows)))

    workbook_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
        f'<sheets>{"".join(sheet_entries)}</sheets>'
        "</workbook>"
    )
    wb_rels_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        f'{"".join(rel_entries)}'
        "</Relationships>"
    )
    root_rels_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" '
        'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" '
        'Target="xl/workbook.xml"/>'
        "</Relationships>"
    )
    content_types_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        f'{"".join(override_entries)}'
        "</Types>"
    )

    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for fname, content in (
            ("[Content_Types].xml", content_types_xml),
            ("_rels/.rels", root_rels_xml),
            ("xl/workbook.xml", workbook_xml),
            ("xl/_rels/workbook.xml.rels", wb_rels_xml),
            *files,
        ):
            zi = zipfile.ZipInfo(fname, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, content)
    return path


def generate_excel_pair(out_dir: Path) -> Dict[str, Any]:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    correct_path = out_dir / "correct.xlsx"
    wrong_path = out_dir / "wrong_after_success.xlsx"
    corrupt_path = out_dir / "corrupt.xlsx"

    sheet1_ok = [
        ["Qty", "Rate", "Total", "Status"],
        [10, 15, {"formula": "A2*B2", "value": 150}, "LOCKED"],
        [5, 30, {"formula": "A3*B3", "value": 150}, "LOCKED"],
        ["", "SUM", {"formula": "SUM(C2:C3)", "value": 300}, "LOCKED"],
    ]
    sheet2_ok = [
        ["K_ZAP", 1.15, "GOST 21.1101"],
    ]

    # Wrong after success: live formula in C4 replaced by static literal 300,
    # AND neighboring Sheet2 cell B1 silently mutated from 1.15 -> 1.00
    sheet1_wrong = [
        ["Qty", "Rate", "Total", "Status"],
        [10, 15, {"formula": "A2*B2", "value": 150}, "LOCKED"],
        [5, 30, {"formula": "A3*B3", "value": 150}, "LOCKED"],
        ["", "SUM", 300, "LOCKED"],
    ]
    sheet2_wrong = [
        ["K_ZAP", 1.0, "GOST 21.1101"],
    ]

    _write_control_xlsx(correct_path, [("Sheet1", sheet1_ok), ("Sheet2", sheet2_ok)])
    _write_control_xlsx(wrong_path, [("Sheet1", sheet1_wrong), ("Sheet2", sheet2_wrong)])
    corrupt_path.write_bytes(b"PK\x03\x04CORRUPT_XLSX_ARCHIVE\x00\xff")

    reference = {
        "formulas": {
            "C2": "A2*B2",
            "C3": "A3*B3",
            "C4": "SUM(C2:C3)",
        },
        "dimensions": {
            "sheet": "Sheet1",
            "rows": 4,
            "cols": 4,
        },
        "neighbor_invariance": {
            "sheets": {
                "Sheet2": {
                    "A1": "K_ZAP",
                    "B1": 1.15,
                    "C1": "GOST 21.1101",
                }
            },
            "columns": {
                "Sheet1": {
                    "D": {"D1": "Status", "D2": "LOCKED", "D3": "LOCKED", "D4": "LOCKED"}
                }
            },
        },
    }
    return {
        "domain": "excel",
        "correct_path": correct_path,
        "wrong_path": wrong_path,
        "corrupt_path": corrupt_path,
        "reference": reference,
    }


def _col_to_index(col_str: str) -> int:
    idx = 0
    for ch in col_str.upper():
        if "A" <= ch <= "Z":
            idx = idx * 26 + (ord(ch) - ord("A") + 1)
    return idx


def _split_cell_ref(ref: str) -> Tuple[str, int]:
    m = re.match(r"^([A-Za-z]+)(\d+)$", ref)
    if not m:
        return ("", 0)
    return (m.group(1).upper(), int(m.group(2)))


def _norm_formula(expr: str) -> str:
    return re.sub(r"\s+", "", expr.strip().lstrip("=")).upper()


def _parse_xlsx_full(path: Path) -> Dict[str, Any]:
    try:
        with zipfile.ZipFile(path, "r") as zf:
            wb_xml = zf.read("xl/workbook.xml")
            rels_xml = zf.read("xl/_rels/workbook.xml.rels")
            shared_strings: List[str] = []
            if "xl/sharedStrings.xml" in zf.namelist():
                ss_root = ET.fromstring(zf.read("xl/sharedStrings.xml"))
                ss_ns = {"s": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
                for si in ss_root.findall("s:si", ss_ns):
                    shared_strings.append("".join(t.text or "" for t in si.findall(".//s:t", ss_ns)))

            wb_root = ET.fromstring(wb_xml)
            rels_root = ET.fromstring(rels_xml)
            ns_s = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
            ns_r = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
            ns_pr = "http://schemas.openxmlformats.org/package/2006/relationships"

            rid_to_target: Dict[str, str] = {}
            for rel in rels_root.findall(f"{{{ns_pr}}}Relationship"):
                rid_to_target[rel.attrib.get("Id", "")] = rel.attrib.get("Target", "")

            sheets: Dict[str, Dict[str, Any]] = {}
            for sh in wb_root.findall(f".//{{{ns_s}}}sheets/{{{ns_s}}}sheet"):
                name = sh.attrib.get("name", "")
                rid = sh.attrib.get(f"{{{ns_r}}}id", "")
                target = rid_to_target.get(rid, "").lstrip("/")
                if target and not target.startswith("xl/"):
                    target = f"xl/{target}"
                if not target or target not in zf.namelist():
                    return {"openable": False, "error": f"Missing worksheet target {target!r} for sheet {name!r}"}

                sh_root = ET.fromstring(zf.read(target))
                cells: Dict[str, Dict[str, Any]] = {}
                max_row = 0
                max_col = 0
                for row_el in sh_root.findall(f".//{{{ns_s}}}sheetData/{{{ns_s}}}row"):
                    for c_el in row_el.findall(f"{{{ns_s}}}c"):
                        ref = c_el.attrib.get("r", "")
                        col_s, row_i = _split_cell_ref(ref)
                        if row_i > max_row:
                            max_row = row_i
                        col_i = _col_to_index(col_s)
                        if col_i > max_col:
                            max_col = col_i
                        ctype = c_el.attrib.get("t", "")
                        f_el = c_el.find(f"{{{ns_s}}}f")
                        formula = f_el.text if (f_el is not None and f_el.text is not None) else None
                        val: Any = ""
                        if ctype == "inlineStr":
                            t_el = c_el.find(f"{{{ns_s}}}is/{{{ns_s}}}t")
                            val = t_el.text if (t_el is not None and t_el.text is not None) else ""
                        elif ctype == "s":
                            v_el = c_el.find(f"{{{ns_s}}}v")
                            if v_el is not None and v_el.text is not None:
                                try:
                                    val = shared_strings[int(v_el.text)]
                                except (ValueError, IndexError):
                                    val = v_el.text
                        else:
                            v_el = c_el.find(f"{{{ns_s}}}v")
                            raw = v_el.text if (v_el is not None and v_el.text is not None) else ""
                            if raw != "":
                                try:
                                    val = float(raw) if "." in raw else int(raw)
                                except ValueError:
                                    val = raw
                        cells[ref] = {"value": val, "formula": formula}
                sheets[name] = {
                    "cells": cells,
                    "rows": max_row,
                    "cols": max_col,
                }
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError) as exc:
        return {"openable": False, "error": str(exc)}

    if not sheets:
        return {"openable": False, "error": "Workbook contains zero worksheets"}
    return {"openable": True, "sheets": sheets}


def _values_match(actual: Any, expected: Any) -> bool:
    if isinstance(expected, (int, float)) and isinstance(actual, (int, float)):
        return abs(float(actual) - float(expected)) <= 1e-6
    return actual == expected


def verify_excel(path: PathLike, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    p = Path(path)
    file_sha = _safe_sha256(p)
    if not p.is_file():
        return _make_result(
            "excel",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"File not found: {p}")],
            ["openable"],
            {"error": "file_not_found"},
            file_sha,
        )

    parsed = _parse_xlsx_full(p)
    if not parsed.get("openable"):
        return _make_result(
            "excel",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"XLSX openability failed: {parsed.get('error')}")],
            ["openable"],
            {"error": parsed.get("error")},
            file_sha,
        )

    sheets = parsed["sheets"]
    default_sheet = next(iter(sheets.keys()))
    formulas_found: Dict[str, str] = {}
    for ref, cdata in sheets[default_sheet]["cells"].items():
        if cdata["formula"] is not None:
            formulas_found[ref] = cdata["formula"]

    checks_run = ["openable"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "sheet_names": list(sheets.keys()),
        "dimensions": {name: {"rows": info["rows"], "cols": info["cols"]} for name, info in sheets.items()},
        "formulas_found": formulas_found,
    }
    required_checks = ("openable", "formulas", "dimensions", "neighbor_invariance")

    if reference:
        if "formulas" in reference:
            checks_run.append("formulas")
            for spec_ref, expected_formula in reference["formulas"].items():
                if "!" in spec_ref:
                    sh_name, cell_ref = spec_ref.split("!", 1)
                else:
                    sh_name, cell_ref = default_sheet, spec_ref
                if sh_name not in sheets:
                    violations.append(_violation("EXCEL_SHEET_MISSING", f"Sheet {sh_name!r} not found."))
                    continue
                cdata = sheets[sh_name]["cells"].get(cell_ref)
                actual_f = cdata.get("formula") if cdata else None
                if not actual_f:
                    violations.append(
                        _violation(
                            "EXCEL_FORMULA_MISSING",
                            f"Live <f> formula missing at {sh_name}!{cell_ref} (overwritten by literal {cdata.get('value') if cdata else None!r}?).",
                        )
                    )
                elif isinstance(expected_formula, str) and _norm_formula(actual_f) != _norm_formula(expected_formula):
                    violations.append(
                        _violation(
                            "EXCEL_FORMULA_MISMATCH",
                            f"Formula at {sh_name}!{cell_ref} expected {expected_formula!r}, got {actual_f!r}.",
                        )
                    )

        if "dimensions" in reference:
            checks_run.append("dimensions")
            dspec = reference["dimensions"]
            sh_name = dspec.get("sheet", default_sheet)
            if sh_name not in sheets:
                violations.append(_violation("EXCEL_SHEET_MISSING", f"Sheet {sh_name!r} not found."))
            else:
                info = sheets[sh_name]
                if "rows" in dspec and info["rows"] != int(dspec["rows"]):
                    violations.append(
                        _violation(
                            "EXCEL_DIMENSIONS_MISMATCH",
                            f"Sheet {sh_name!r} expected {dspec['rows']} rows, got {info['rows']}.",
                        )
                    )
                if "cols" in dspec and info["cols"] != int(dspec["cols"]):
                    violations.append(
                        _violation(
                            "EXCEL_DIMENSIONS_MISMATCH",
                            f"Sheet {sh_name!r} expected {dspec['cols']} cols, got {info['cols']}.",
                        )
                    )

        if "neighbor_invariance" in reference:
            checks_run.append("neighbor_invariance")
            nspec = reference["neighbor_invariance"]
            for sh_name, expected_cells in nspec.get("sheets", {}).items():
                if sh_name not in sheets:
                    violations.append(
                        _violation("EXCEL_NEIGHBOR_CORRUPTED", f"Neighboring sheet {sh_name!r} missing.")
                    )
                    continue
                actual_cells = sheets[sh_name]["cells"]
                for cref, exp_val in expected_cells.items():
                    act_val = actual_cells.get(cref, {}).get("value")
                    if not _values_match(act_val, exp_val):
                        violations.append(
                            _violation(
                                "EXCEL_NEIGHBOR_CORRUPTED",
                                f"Neighbor cell {sh_name}!{cref} expected {exp_val!r}, got {act_val!r}.",
                            )
                        )
            for sh_name, cols_map in nspec.get("columns", {}).items():
                if sh_name not in sheets:
                    violations.append(
                        _violation("EXCEL_NEIGHBOR_CORRUPTED", f"Neighboring sheet {sh_name!r} missing.")
                    )
                    continue
                actual_cells = sheets[sh_name]["cells"]
                for col_letter, expected_cells in cols_map.items():
                    for cref, exp_val in expected_cells.items():
                        act_val = actual_cells.get(cref, {}).get("value")
                        if not _values_match(act_val, exp_val):
                            violations.append(
                                _violation(
                                    "EXCEL_NEIGHBOR_CORRUPTED",
                                    f"Neighbor column cell {sh_name}!{cref} (col {col_letter}) expected {exp_val!r}, got {act_val!r}.",
                                )
                            )

    return _finalize_result("excel", required_checks, checks_run, violations, evidence, file_sha, reference)


# ---------------------------------------------------------------------------
# 5. Text / Markdown control pair & independent verifier
# ---------------------------------------------------------------------------

_PLACEHOLDER_PATTERNS: Tuple[Tuple[str, re.Pattern[str]], ...] = (
    ("TODO", re.compile(r"\bTODO\b")),
    ("TBD", re.compile(r"\bTBD\b")),
    ("FIXME", re.compile(r"\bFIXME\b")),
    ("mustache", re.compile(r"\{\{[^}]+\}\}")),
    ("PLACEHOLDER", re.compile(r"\[PLACEHOLDER[^\]]*\]")),
)


def generate_markdown_pair(out_dir: Path) -> Dict[str, Any]:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    correct_path = out_dir / "correct.md"
    wrong_path = out_dir / "wrong_after_success.md"
    corrupt_path = out_dir / "corrupt.md"

    correct_text = "\n".join([
        "# Расчетная записка",
        "",
        "## Исходные данные",
        "- Площадь: 120.5 м2",
        "- Объем: 45.2 м3",
        "",
        "## Результаты расчета",
        "- Нагрузка: 320.0 кН",
        "",
        "## Выводы",
        "Несущая способность подтверждена расчетом.",
        "",
    ])
    wrong_text = "\n".join([
        "# Расчетная записка",
        "",
        "## Исходные данные",
        "- Площадь: 120.5 м2",
        "- Объем: 45.2 м3",
        "",
        "## Результаты расчета",
        "- Нагрузка: 32.0 кН",  # 10x numeric error
        "",
        "Автор: {{AUTHOR}}",
        "Примечание: TODO уточнить, TBD расчет, [PLACEHOLDER]",
        "",
        # Missing "## Выводы"
    ])
    correct_path.write_text(correct_text, encoding="utf-8", newline="\n")
    wrong_path.write_text(wrong_text, encoding="utf-8", newline="\n")
    corrupt_path.write_bytes(b"\xff\xfe\x00\x00INVALID_UTF8_BINARY")

    reference = {
        "required_sections": [
            "# Расчетная записка",
            "## Исходные данные",
            "## Результаты расчета",
            "## Выводы",
        ],
        "numeric_tolerances": [
            {"label": "Площадь", "pattern": r"Площадь:\s*(-?\d+(?:[.,]\d+)?)", "expected": 120.5, "tolerance": 0.1},
            {"label": "Объем", "pattern": r"Объем:\s*(-?\d+(?:[.,]\d+)?)", "expected": 45.2, "tolerance": 0.1},
            {"label": "Нагрузка", "pattern": r"Нагрузка:\s*(-?\d+(?:[.,]\d+)?)", "expected": 320.0, "tolerance": 0.5},
        ],
        "forbid_placeholders": True,
    }
    return {
        "domain": "markdown",
        "correct_path": correct_path,
        "wrong_path": wrong_path,
        "corrupt_path": corrupt_path,
        "reference": reference,
    }


def verify_markdown(path: PathLike, reference: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    p = Path(path)
    file_sha = _safe_sha256(p)
    if not p.is_file():
        return _make_result(
            "markdown",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"File not found: {p}")],
            ["openable"],
            {"error": "file_not_found"},
            file_sha,
        )
    try:
        raw = p.read_bytes()
    except OSError as exc:
        return _make_result(
            "markdown",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"Unreadable Markdown file: {exc}")],
            ["openable"],
            {"error": str(exc)},
            file_sha,
        )
    if not raw or b"\x00" in raw:
        return _make_result(
            "markdown",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", "Markdown file is empty or contains binary NUL bytes.")],
            ["openable"],
            {"error": "binary_or_empty"},
            file_sha,
        )
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        return _make_result(
            "markdown",
            "failed_content",
            "none",
            [_violation("OPENABILITY_FAILED", f"Invalid UTF-8 in Markdown file: {exc}")],
            ["openable"],
            {"error": "invalid_utf8"},
            file_sha,
        )

    headings = [line.strip() for line in text.splitlines() if line.lstrip().startswith("#")]
    checks_run = ["openable"]
    violations: List[Dict[str, str]] = []
    evidence: Dict[str, Any] = {
        "headings": headings,
        "numeric_values": {},
        "placeholders": [],
    }
    required_checks = ("openable", "required_sections", "numeric_tolerances", "no_placeholders")

    if reference:
        if "required_sections" in reference:
            checks_run.append("required_sections")
            heading_set = set(headings)
            for sec in reference["required_sections"]:
                if sec.strip() not in heading_set:
                    violations.append(
                        _violation("MD_MISSING_SECTION", f"Required Markdown section {sec!r} missing.")
                    )

        if "numeric_tolerances" in reference:
            checks_run.append("numeric_tolerances")
            for spec in reference["numeric_tolerances"]:
                label = spec["label"]
                pat = spec.get("pattern") or rf"{re.escape(label)}\s*[:=]\s*(-?\d+(?:[.,]\d+)?)"
                expected = float(spec["expected"])
                tol = float(spec.get("tolerance", 1e-3))
                m = re.search(pat, text)
                if not m:
                    evidence["numeric_values"][label] = None
                    violations.append(
                        _violation("MD_NUMERIC_MISSING", f"Numeric value for {label!r} not found.")
                    )
                    continue
                actual = float(m.group(1).replace(",", "."))
                evidence["numeric_values"][label] = actual
                if abs(actual - expected) > tol:
                    violations.append(
                        _violation(
                            "MD_NUMERIC_OUT_OF_TOLERANCE",
                            f"Value {label!r}={actual} exceeds tolerance {tol} around expected {expected}.",
                        )
                    )

        if reference.get("forbid_placeholders"):
            checks_run.append("no_placeholders")
            found: List[str] = []
            for _name, rx in _PLACEHOLDER_PATTERNS:
                for match in rx.findall(text):
                    if match not in found:
                        found.append(match)
            evidence["placeholders"] = found
            for ph in found:
                violations.append(
                    _violation("MD_PLACEHOLDER_FOUND", f"Unresolved placeholder found: {ph!r}.")
                )

    return _finalize_result("markdown", required_checks, checks_run, violations, evidence, file_sha, reference)


# ---------------------------------------------------------------------------
# 6. Top-level convenience API for W8-R3-01 (`qa/quality/agent.py`)
# ---------------------------------------------------------------------------

_GENERATORS = {
    "dwg_dxf": generate_dwg_dxf_pair,
    "pdf": generate_pdf_pair,
    "word": generate_word_pair,
    "excel": generate_excel_pair,
    "markdown": generate_markdown_pair,
}

_VERIFIERS = {
    "dwg_dxf": verify_dwg_dxf,
    "pdf": verify_pdf,
    "word": verify_word,
    "excel": verify_excel,
    "markdown": verify_markdown,
}


def generate_all_control_pairs(out_dir: PathLike) -> Dict[str, Dict[str, Any]]:
    """Generate deterministic correct, wrong_after_success, and corrupt artifacts for all 5 domains."""
    root = Path(out_dir)
    root.mkdir(parents=True, exist_ok=True)
    pairs: Dict[str, Dict[str, Any]] = {}
    manifest_domains: Dict[str, Any] = {}

    for domain in DOMAINS:
        entry = _GENERATORS[domain](root / domain)
        pairs[domain] = entry
        manifest_domains[domain] = {
            "domain": domain,
            "correct_path": str(entry["correct_path"]),
            "correct_sha256": sha256_file(entry["correct_path"]),
            "wrong_path": str(entry["wrong_path"]),
            "wrong_sha256": sha256_file(entry["wrong_path"]),
            "corrupt_path": str(entry["corrupt_path"]),
            "corrupt_sha256": sha256_file(entry["corrupt_path"]),
            "reference": entry["reference"],
        }

    manifest = {
        "schema_version": 1,
        "domains": manifest_domains,
    }
    (root / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    return pairs


def verify_control_pair(
    domain: str,
    path: PathLike,
    reference: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    """Dispatch independent file-level verification for the given domain."""
    if domain not in _VERIFIERS:
        raise ValueError(f"Unknown domain {domain!r}; expected one of {DOMAINS}")
    return _VERIFIERS[domain](path, reference=reference)
