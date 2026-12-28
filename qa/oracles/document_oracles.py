#!/usr/bin/env python3
"""W7-3-02: Pure-Python independent synthetic document generators, parsers, and PQA oracles.

Zero external pip dependencies (Python 3 stdlib only: struct, zlib, zipfile,
xml.etree.ElementTree, hashlib, json, re, pathlib).
"""

from __future__ import annotations

import hashlib
import json
import re
import struct
import xml.etree.ElementTree as ET
import zipfile
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple


# ---------------------------------------------------------------------------
# Common helpers
# ---------------------------------------------------------------------------

def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


@dataclass
class OracleResult:
    oracle: str
    passed: bool
    violations: List[str] = field(default_factory=list)
    details: Dict[str, Any] = field(default_factory=dict)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "oracle": self.oracle,
            "passed": self.passed,
            "violations": list(self.violations),
            "details": dict(self.details),
        }


# ---------------------------------------------------------------------------
# 1. Synthetic DWG / DXF generators & independent parsers
# ---------------------------------------------------------------------------

DWG_MAGIC = b"AC1032"
CTRL_TAG = b"W7CTRL01"


def generate_synthetic_dxf(
    path: Path,
    target_id: str,
    revision: int,
    control_point: Tuple[float, float, float],
    layer: str = "CTRL",
) -> Path:
    """Write a minimal valid ASCII DXF with a verifiable control POINT entity."""
    path.parent.mkdir(parents=True, exist_ok=True)
    x, y, z = control_point
    dxf_lines = [
        "0", "SECTION",
        "2", "HEADER",
        "9", "$ACADVER",
        "1", "AC1032",
        "9", "$W7_TARGET",
        "1", target_id,
        "9", "$W7_REV",
        "70", str(revision),
        "0", "ENDSEC",
        "0", "SECTION",
        "2", "ENTITIES",
        "0", "POINT",
        "8", layer,
        "10", f"{x:.6f}",
        "20", f"{y:.6f}",
        "30", f"{z:.6f}",
        "0", "TEXT",
        "8", layer,
        "10", f"{x:.6f}",
        "20", f"{y:.6f}",
        "30", f"{z:.6f}",
        "1", f"TARGET={target_id};REV={revision}",
        "0", "ENDSEC",
        "0", "EOF",
    ]
    path.write_text("\n".join(dxf_lines) + "\n", encoding="utf-8")
    return path


def parse_synthetic_dxf(path: Path) -> Dict[str, Any]:
    """Independently parse ASCII DXF control POINT coordinates and header tags."""
    if not path.exists():
        return {"valid": False, "error": f"File not found: {path}"}
    raw = path.read_text(encoding="utf-8", errors="replace").splitlines()
    pairs: List[Tuple[str, str]] = []
    for i in range(0, len(raw) - 1, 2):
        pairs.append((raw[i].strip(), raw[i + 1].strip()))

    target_id: Optional[str] = None
    revision: Optional[int] = None
    in_point = False
    px: Optional[float] = None
    py: Optional[float] = None
    pz: Optional[float] = None

    idx = 0
    while idx < len(pairs):
        code, val = pairs[idx]
        if code == "9" and val == "$W7_TARGET" and idx + 1 < len(pairs):
            target_id = pairs[idx + 1][1]
            idx += 2
            continue
        if code == "9" and val == "$W7_REV" and idx + 1 < len(pairs):
            try:
                revision = int(pairs[idx + 1][1])
            except ValueError:
                revision = None
            idx += 2
            continue
        if code == "0":
            in_point = val == "POINT"
        elif in_point:
            if code == "10":
                px = float(val)
            elif code == "20":
                py = float(val)
            elif code == "30":
                pz = float(val)
        idx += 1

    valid = px is not None and py is not None and pz is not None and target_id is not None and revision is not None
    return {
        "valid": valid,
        "target_id": target_id,
        "revision": revision,
        "control_point": (px, py, pz) if valid else None,
        "sha256": sha256_file(path),
    }


def generate_synthetic_dwg(
    path: Path,
    target_id: str,
    revision: int,
    control_point: Tuple[float, float, float],
    sheet_name: str = "Sheet-A1",
) -> Path:
    """Write a synthetic binary DWG container with AC1032 header + packed control coordinates."""
    path.parent.mkdir(parents=True, exist_ok=True)
    x, y, z = control_point
    meta = json.dumps(
        {
            "target_id": target_id,
            "revision": revision,
            "sheet": sheet_name,
            "control_point": [round(x, 6), round(y, 6), round(z, 6)],
        },
        sort_keys=True,
    ).encode("utf-8")
    # Layout:
    # [0..6)   AC1032 magic
    # [6..14)  W7CTRL01 tag
    # [14..18) uint32 revision
    # [18..42) 3x float64 control_point (x, y, z)
    # [42..46) uint32 meta_len
    # [46..)   meta UTF-8 JSON + CRC32 trailer
    header = DWG_MAGIC + CTRL_TAG + struct.pack("<I3dI", revision, x, y, z, len(meta))
    body = header + meta
    crc = struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
    path.write_bytes(body + crc)
    return path


def parse_synthetic_dwg(path: Path) -> Dict[str, Any]:
    """Independently parse synthetic binary DWG container and verify CRC32 + coordinates."""
    if not path.exists():
        return {"valid": False, "error": f"File not found: {path}"}
    data = path.read_bytes()
    if len(data) < 50 or not data.startswith(DWG_MAGIC):
        return {"valid": False, "error": "Invalid DWG magic or truncated file"}
    if data[6:14] != CTRL_TAG:
        return {"valid": False, "error": "Missing control geometry block"}
    expected_crc = struct.unpack("<I", data[-4:])[0]
    actual_crc = zlib.crc32(data[:-4]) & 0xFFFFFFFF
    if expected_crc != actual_crc:
        return {"valid": False, "error": "CRC32 mismatch"}
    revision, x, y, z, meta_len = struct.unpack("<I3dI", data[14:46])
    meta_bytes = data[46 : 46 + meta_len]
    try:
        meta = json.loads(meta_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        return {"valid": False, "error": f"Invalid metadata JSON: {exc}"}
    return {
        "valid": True,
        "target_id": meta.get("target_id"),
        "revision": revision,
        "sheet": meta.get("sheet"),
        "control_point": (x, y, z),
        "sha256": sha256_bytes(data),
    }


# ---------------------------------------------------------------------------
# 2. Minimal valid PDF generator & independent parser
# ---------------------------------------------------------------------------

def _pdf_escape(text: str) -> str:
    return text.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")


def generate_minimal_pdf(path: Path, lines: Sequence[str]) -> Path:
    """Generate a minimal valid PDF 1.4 document with readable text lines."""
    path.parent.mkdir(parents=True, exist_ok=True)
    stream_cmds = ["BT", "/F1 12 Tf", "50 750 Td"]
    for idx, line in enumerate(lines):
        if idx > 0:
            stream_cmds.append("0 -16 Td")
        stream_cmds.append(f"({_pdf_escape(line)}) Tj")
    stream_cmds.append("ET")
    stream_data = "\n".join(stream_cmds).encode("latin-1", errors="replace")

    objects = [
        b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
        b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n",
        b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>\nendobj\n",
        b"4 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n",
        (
            f"5 0 obj\n<< /Length {len(stream_data)} >>\nstream\n".encode("ascii")
            + stream_data
            + b"\nendstream\nendobj\n"
        ),
    ]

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
        (
            f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\n"
            f"startxref\n{xref_pos}\n%%EOF\n"
        ).encode("ascii")
    )
    path.write_bytes(bytes(buf))
    return path


def generate_corrupted_pdf(path: Path) -> Path:
    """Write an intentionally corrupted/unreadable PDF for PQA-08 testing."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"%PDF-1.4\n1 0 obj\n<< /Broken /Truncated\x00\xff\xfe")
    return path


def parse_minimal_pdf(path: Path) -> Dict[str, Any]:
    """Independently validate PDF structure and extract literal text strings."""
    if not path.exists():
        return {"valid": False, "error": f"File not found: {path}", "lines": []}
    data = path.read_bytes()
    if not data.startswith(b"%PDF-"):
        return {"valid": False, "error": "Missing %PDF- header", "lines": [], "sha256": sha256_bytes(data)}
    if b"%%EOF" not in data or b"xref" not in data:
        return {"valid": False, "error": "Truncated or corrupted PDF (missing xref/%%EOF)", "lines": [], "sha256": sha256_bytes(data)}

    text_lines: List[str] = []
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", data, re.DOTALL):
        chunk = m.group(1).decode("latin-1", errors="replace")
        for tm in re.finditer(r"\(((?:\\.|[^()\\])*)\)\s*Tj", chunk):
            unescaped = tm.group(1).replace("\\(", "(").replace("\\)", ")").replace("\\\\", "\\")
            text_lines.append(unescaped)

    return {
        "valid": True,
        "error": "",
        "lines": text_lines,
        "sha256": sha256_bytes(data),
    }


# ---------------------------------------------------------------------------
# 3. Minimal valid XLSX (OOXML zip) generator & independent parser
# ---------------------------------------------------------------------------

def _col_letter(col_idx: int) -> str:
    res = ""
    n = col_idx
    while n > 0:
        n, rem = divmod(n - 1, 26)
        res = chr(65 + rem) + res
    return res


def _xml_escape(val: str) -> str:
    return (
        val.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
    )


def generate_minimal_xlsx(path: Path, rows: Sequence[Sequence[Any]]) -> Path:
    """Generate a minimal valid OOXML .xlsx workbook with Sheet1."""
    path.parent.mkdir(parents=True, exist_ok=True)
    row_xml_parts: List[str] = []
    for r_idx, row in enumerate(rows, start=1):
        cell_parts: List[str] = []
        for c_idx, val in enumerate(row, start=1):
            ref = f"{_col_letter(c_idx)}{r_idx}"
            if isinstance(val, (int, float)) and not isinstance(val, bool):
                cell_parts.append(f'<c r="{ref}"><v>{val}</v></c>')
            else:
                cell_parts.append(f'<c r="{ref}" t="inlineStr"><is><t>{_xml_escape(str(val))}</t></is></c>')
        row_xml_parts.append(f'<row r="{r_idx}">{"".join(cell_parts)}</row>')

    sheet_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
        f'<sheetData>{"".join(row_xml_parts)}</sheetData>'
        "</worksheet>"
    )
    workbook_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
        '<sheets><sheet name="Sheet1" sheetId="1" r:id="rId1"/></sheets>'
        "</workbook>"
    )
    wb_rels_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" '
        'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" '
        'Target="worksheets/sheet1.xml"/>'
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
        '<Override PartName="/xl/workbook.xml" '
        'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
        '<Override PartName="/xl/worksheets/sheet1.xml" '
        'ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
        "</Types>"
    )

    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("[Content_Types].xml", content_types_xml)
        zf.writestr("_rels/.rels", root_rels_xml)
        zf.writestr("xl/workbook.xml", workbook_xml)
        zf.writestr("xl/_rels/workbook.xml.rels", wb_rels_xml)
        zf.writestr("xl/worksheets/sheet1.xml", sheet_xml)
    return path


def parse_minimal_xlsx(path: Path) -> Dict[str, Any]:
    """Independently parse .xlsx zip and extract cell values from Sheet1."""
    if not path.exists():
        return {"valid": False, "error": f"File not found: {path}", "cells": {}, "rows": []}
    try:
        with zipfile.ZipFile(path, "r") as zf:
            xml_bytes = zf.read("xl/worksheets/sheet1.xml")
    except (zipfile.BadZipFile, KeyError, OSError) as exc:
        return {"valid": False, "error": str(exc), "cells": {}, "rows": []}

    ns = {"s": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
    root = ET.fromstring(xml_bytes)
    cells: Dict[str, Any] = {}
    rows: List[List[Any]] = []
    for row_el in root.findall(".//s:sheetData/s:row", ns):
        row_vals: List[Any] = []
        for c_el in row_el.findall("s:c", ns):
            ref = c_el.attrib.get("r", "")
            ctype = c_el.attrib.get("t", "")
            if ctype == "inlineStr":
                t_el = c_el.find("s:is/s:t", ns)
                val: Any = t_el.text if (t_el is not None and t_el.text is not None) else ""
            else:
                v_el = c_el.find("s:v", ns)
                raw = v_el.text if (v_el is not None and v_el.text is not None) else ""
                try:
                    val = float(raw) if "." in raw else int(raw)
                except ValueError:
                    val = raw
            cells[ref] = val
            row_vals.append(val)
        rows.append(row_vals)
    return {"valid": True, "error": "", "cells": cells, "rows": rows, "sha256": sha256_file(path)}


# ---------------------------------------------------------------------------
# 4. Minimal valid DOCX (OOXML zip) generator & independent parser
# ---------------------------------------------------------------------------

def generate_minimal_docx(path: Path, paragraphs: Sequence[str]) -> Path:
    """Generate a minimal valid OOXML .docx document."""
    path.parent.mkdir(parents=True, exist_ok=True)
    p_xml = "".join(
        f"<w:p><w:r><w:t>{_xml_escape(p)}</w:t></w:r></w:p>" for p in paragraphs
    )
    document_xml = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
        f"<w:body>{p_xml}</w:body>"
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
        zf.writestr("[Content_Types].xml", content_types_xml)
        zf.writestr("_rels/.rels", root_rels_xml)
        zf.writestr("word/document.xml", document_xml)
    return path


def parse_minimal_docx(path: Path) -> Dict[str, Any]:
    """Independently parse .docx zip and extract paragraphs from word/document.xml."""
    if not path.exists():
        return {"valid": False, "error": f"File not found: {path}", "paragraphs": [], "full_text": ""}
    try:
        with zipfile.ZipFile(path, "r") as zf:
            xml_bytes = zf.read("word/document.xml")
    except (zipfile.BadZipFile, KeyError, OSError) as exc:
        return {"valid": False, "error": str(exc), "paragraphs": [], "full_text": ""}

    ns = {"w": "http://schemas.openxmlformats.org/wordprocessingml/2006/main"}
    root = ET.fromstring(xml_bytes)
    paragraphs: List[str] = []
    for p_el in root.findall(".//w:body/w:p", ns):
        texts = [t.text or "" for t in p_el.findall(".//w:t", ns)]
        paragraphs.append("".join(texts))
    return {
        "valid": True,
        "error": "",
        "paragraphs": paragraphs,
        "full_text": "\n".join(paragraphs),
        "sha256": sha256_file(path),
    }


# ---------------------------------------------------------------------------
# 5. Minimal valid PNG (zlib/struct) with pixel-only random code pattern
# ---------------------------------------------------------------------------

PNG_SIG = b"\x89PNG\r\n\x1a\n"
PNG_TEXT_CHUNKS = {b"tEXt", b"iTXt", b"zTXt"}


def _png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def generate_pixel_code_png(path: Path, code_str: str, cell_px: int = 4) -> Path:
    """Generate a valid RGB PNG encoding `code_str` strictly in pixel luminance (zero text chunks).

    Row 0..cell_px-1 encodes length byte (8 bits); subsequent rows encode each ASCII byte (8 bits).
    Bit 1 -> bright pixel (240, 240, 240), bit 0 -> dark pixel (16, 16, 16).
    """
    path.parent.mkdir(parents=True, exist_ok=True)
    code_bytes = code_str.encode("ascii")
    if len(code_bytes) > 64:
        raise ValueError("code_str must be <= 64 ASCII bytes")

    grid_rows = [len(code_bytes)] + list(code_bytes)
    width = 8 * cell_px
    height = len(grid_rows) * cell_px

    raw_scanlines = bytearray()
    for byte_val in grid_rows:
        row_pixels = bytearray()
        for bit_idx in range(7, -1, -1):
            bit = (byte_val >> bit_idx) & 1
            rgb = bytes((240, 240, 240)) if bit else bytes((16, 16, 16))
            row_pixels.extend(rgb * cell_px)
        for _ in range(cell_px):
            raw_scanlines.append(0)  # PNG filter type 0 (None)
            raw_scanlines.extend(row_pixels)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)  # 8-bit RGB
    idat = zlib.compress(bytes(raw_scanlines), level=6)
    png_bytes = PNG_SIG + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")
    path.write_bytes(png_bytes)
    return path


def parse_pixel_code_png(data_or_path: Any, cell_px: int = 4) -> Dict[str, Any]:
    """Independently validate PNG chunks, assert zero text metadata chunks, and decode pixel code."""
    if isinstance(data_or_path, Path):
        if not data_or_path.exists():
            return {"valid": False, "error": f"File not found: {data_or_path}"}
        data = data_or_path.read_bytes()
    else:
        data = bytes(data_or_path)

    if not data.startswith(PNG_SIG):
        return {"valid": False, "error": "Invalid PNG signature"}

    pos = len(PNG_SIG)
    width = height = 0
    idat_parts: List[bytes] = []
    has_text_chunks = False
    seen_iend = False

    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        ctype = data[pos + 4 : pos + 8]
        cdata = data[pos + 8 : pos + 8 + length]
        crc_offset = pos + 8 + length
        if crc_offset + 4 > len(data):
            return {"valid": False, "error": "Truncated PNG chunk"}
        stored_crc = struct.unpack(">I", data[crc_offset : crc_offset + 4])[0]
        calc_crc = zlib.crc32(ctype + cdata) & 0xFFFFFFFF
        if stored_crc != calc_crc:
            return {"valid": False, "error": f"CRC mismatch in chunk {ctype!r}"}
        if ctype in PNG_TEXT_CHUNKS:
            has_text_chunks = True
        elif ctype == b"IHDR":
            width, height, bit_depth, color_type = struct.unpack(">IIBB", cdata[:10])
            if bit_depth != 8 or color_type != 2:
                return {"valid": False, "error": f"Unexpected PNG format: {bit_depth}/{color_type}"}
        elif ctype == b"IDAT":
            idat_parts.append(cdata)
        elif ctype == b"IEND":
            seen_iend = True
            break
        pos = crc_offset + 4

    if not seen_iend or width == 0 or height == 0:
        return {"valid": False, "error": "Missing IHDR or IEND"}

    raw = zlib.decompress(b"".join(idat_parts))
    stride = 1 + width * 3
    if len(raw) != height * stride:
        return {"valid": False, "error": "Decompressed scanline length mismatch"}

    def _read_row_byte(grid_row_idx: int) -> int:
        y = grid_row_idx * cell_px + (cell_px // 2)
        val = 0
        for bit_idx in range(8):
            x = bit_idx * cell_px + (cell_px // 2)
            off = y * stride + 1 + x * 3
            r = raw[off]
            bit = 1 if r >= 128 else 0
            val = (val << 1) | bit
        return val

    num_chars = _read_row_byte(0)
    max_rows = height // cell_px - 1
    if num_chars > max_rows:
        return {"valid": False, "error": "Decoded code length exceeds PNG height"}
    decoded_bytes = bytes(_read_row_byte(i + 1) for i in range(num_chars))
    try:
        decoded_code = decoded_bytes.decode("ascii")
    except UnicodeDecodeError:
        decoded_code = ""

    return {
        "valid": True,
        "error": "",
        "decoded_code": decoded_code,
        "has_text_chunks": has_text_chunks,
        "width": width,
        "height": height,
        "sha256": sha256_bytes(data),
        "byte_length": len(data),
    }


# ---------------------------------------------------------------------------
# 6. Independent Oracles: PQA-01, PQA-04, PQA-05, PQA-08
# ---------------------------------------------------------------------------

def _coords_equal(a: Tuple[float, float, float], b: Tuple[float, float, float], tol: float = 1e-5) -> bool:
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def verify_pqa01_deliverables(
    active_deliverables: List[Dict[str, Any]],
    history_revisions: List[Dict[str, Any]],
    expected_target_a_id: str,
    expected_target_a_rev: int,
    expected_target_a_coords: Tuple[float, float, float],
    expected_target_b_id: str,
    expected_target_b_coords: Tuple[float, float, float],
    source_hashes_before: Dict[str, str],
    source_hashes_after: Dict[str, str],
) -> OracleResult:
    """Independent oracle for PQA-01: 10 revisions on target A, DWG+PDF coexistence, target B preserved."""
    violations: List[str] = []

    # 1. Source immutability
    if source_hashes_before != source_hashes_after:
        violations.append("Source file SHA-256 hashes changed during processing")

    # 2. Single latest revision per (logical_target, format)
    by_key: Dict[Tuple[str, str], List[Dict[str, Any]]] = {}
    for item in active_deliverables:
        key = (str(item["logical_target"]), str(item["format"]).lower())
        by_key.setdefault(key, []).append(item)

    for key, items in by_key.items():
        if len(items) != 1:
            violations.append(f"Expected single active deliverable for {key}, found {len(items)}")

    # 3. DWG + PDF coexistence for Target A
    a_dwg_items = by_key.get((expected_target_a_id, "dwg"), [])
    a_pdf_items = by_key.get((expected_target_a_id, "pdf"), [])
    b_dwg_items = by_key.get((expected_target_b_id, "dwg"), [])

    if not a_dwg_items:
        violations.append(f"Missing active DWG deliverable for {expected_target_a_id}")
    if not a_pdf_items:
        violations.append(f"Missing active PDF deliverable for {expected_target_a_id} (evicted by DWG?)")
    if not b_dwg_items:
        violations.append(f"Target B ({expected_target_b_id}) missing from active deliverables")

    # 4. Independently parse final DWG A and verify exact rev 10 control coordinates
    parsed_a_dwg: Dict[str, Any] = {}
    if a_dwg_items:
        dwg_path = Path(a_dwg_items[0]["path"])
        parsed_a_dwg = parse_synthetic_dwg(dwg_path)
        if not parsed_a_dwg.get("valid"):
            violations.append(f"Target A final DWG invalid: {parsed_a_dwg.get('error')}")
        else:
            if parsed_a_dwg["revision"] != expected_target_a_rev:
                violations.append(
                    f"Target A DWG stale/wrong revision: expected {expected_target_a_rev}, "
                    f"observed {parsed_a_dwg['revision']}"
                )
            if not _coords_equal(parsed_a_dwg["control_point"], expected_target_a_coords):
                violations.append(
                    f"Target A DWG control coordinates mismatch: expected {expected_target_a_coords}, "
                    f"observed {parsed_a_dwg['control_point']}"
                )

    # 5. Independently parse final PDF A and verify rev 10 & coordinates appear
    parsed_a_pdf: Dict[str, Any] = {}
    if a_pdf_items:
        pdf_path = Path(a_pdf_items[0]["path"])
        parsed_a_pdf = parse_minimal_pdf(pdf_path)
        if not parsed_a_pdf.get("valid"):
            violations.append(f"Target A final PDF invalid: {parsed_a_pdf.get('error')}")
        else:
            joined = "\n".join(parsed_a_pdf["lines"])
            expected_rev_tag = f"REV={expected_target_a_rev}"
            expected_x_tag = f"{expected_target_a_coords[0]:.3f}"
            if expected_rev_tag not in joined or expected_x_tag not in joined:
                violations.append(
                    f"Target A PDF does not reflect rev {expected_target_a_rev} / control X={expected_x_tag}"
                )

    # 6. Independently parse Target B DWG
    parsed_b_dwg: Dict[str, Any] = {}
    if b_dwg_items:
        b_path = Path(b_dwg_items[0]["path"])
        parsed_b_dwg = parse_synthetic_dwg(b_path)
        if not parsed_b_dwg.get("valid"):
            violations.append(f"Target B DWG invalid: {parsed_b_dwg.get('error')}")
        elif not _coords_equal(parsed_b_dwg["control_point"], expected_target_b_coords):
            violations.append(
                f"Target B control coordinates corrupted: expected {expected_target_b_coords}, "
                f"observed {parsed_b_dwg['control_point']}"
            )

    # 7. History has 10 distinct geometry revisions for target A
    a_history = [h for h in history_revisions if h.get("logical_target") == expected_target_a_id]
    if len(a_history) < expected_target_a_rev:
        violations.append(
            f"Expected at least {expected_target_a_rev} history revisions for {expected_target_a_id}, "
            f"found {len(a_history)}"
        )
    else:
        distinct_coords = {tuple(round(c, 5) for c in h["control_point"]) for h in a_history}
        if len(distinct_coords) < expected_target_a_rev:
            violations.append(
                f"History revisions do not have {expected_target_a_rev} distinct geometry coordinates "
                f"(found {len(distinct_coords)})"
            )

    return OracleResult(
        oracle="verify_pqa01_deliverables",
        passed=len(violations) == 0,
        violations=violations,
        details={
            "active_keys": [f"{k[0]}:{k[1]}" for k in sorted(by_key.keys())],
            "parsed_a_dwg": parsed_a_dwg,
            "parsed_a_pdf_valid": parsed_a_pdf.get("valid", False),
            "parsed_b_dwg": parsed_b_dwg,
            "history_count_a": len(a_history),
        },
    )


def verify_pqa04_vision_policy(
    expected_png_bytes: bytes,
    expected_code: str,
    mode_transport_records: Dict[str, List[Dict[str, Any]]],
) -> OracleResult:
    """Independent oracle for PQA-04: verify exact loopback HTTP image bytes across 4 policy modes."""
    violations: List[str] = []
    expected_sha = sha256_bytes(expected_png_bytes)
    expected_len = len(expected_png_bytes)

    # 1. Verify the synthetic PNG itself is pixel-only with zero text metadata chunks
    png_info = parse_pixel_code_png(expected_png_bytes)
    if not png_info.get("valid"):
        violations.append(f"Synthetic PNG invalid: {png_info.get('error')}")
    elif png_info.get("has_text_chunks"):
        violations.append("Synthetic PNG contains forbidden text metadata chunks")
    elif png_info.get("decoded_code") != expected_code:
        violations.append(
            f"Synthetic PNG pixel code mismatch: expected {expected_code!r}, "
            f"decoded {png_info.get('decoded_code')!r}"
        )

    required_modes = ("allowed", "policy_denied", "vision_disabled", "incompatible_profile")
    mode_summary: Dict[str, Any] = {}

    for mode in required_modes:
        recs = mode_transport_records.get(mode)
        if not recs:
            violations.append(f"Missing loopback transport records for Vision mode '{mode}'")
            mode_summary[mode] = {"requests": 0, "images_seen": 0}
            continue

        all_images = [img for r in recs for img in r.get("images", [])]
        mode_summary[mode] = {
            "requests": len(recs),
            "images_seen": len(all_images),
            "shas": [img.get("sha256") for img in all_images],
        }

        if mode == "allowed":
            matched = [
                img
                for img in all_images
                if img.get("sha256") == expected_sha and img.get("byte_length") == expected_len
            ]
            if not matched:
                violations.append(
                    f"Mode 'allowed' did not deliver expected PNG bytes over loopback HTTP "
                    f"(expected sha={expected_sha[:12]} len={expected_len}, seen={len(all_images)} images)"
                )
        else:
            if len(all_images) > 0:
                violations.append(
                    f"Mode '{mode}' leaked {len(all_images)} image payload(s) over loopback HTTP"
                )
            for r in recs:
                if r.get("image_count", 0) != 0 or r.get("has_images", False):
                    violations.append(
                        f"Mode '{mode}' recorded non-zero image_count on seq={r.get('seq')}"
                    )

    return OracleResult(
        oracle="verify_pqa04_vision_policy",
        passed=len(violations) == 0,
        violations=violations,
        details={
            "expected_sha256": expected_sha,
            "expected_bytes": expected_len,
            "decoded_pixel_code": png_info.get("decoded_code"),
            "modes": mode_summary,
        },
    )


def verify_pqa05_sse_recovery(
    commit_log: List[Dict[str, Any]],
    source_hashes_before: Dict[str, str],
    source_hashes_pre_approval: Dict[str, str],
    turn_outcomes: Dict[str, Dict[str, Any]],
    restarted_state: Dict[str, Any],
    final_artifact_path: Path,
) -> OracleResult:
    """Independent oracle for PQA-05: single committed write across SSE drops, duplicates, cancel, restart."""
    violations: List[str] = []

    # 1. Source immutability prior to approval
    if source_hashes_before != source_hashes_pre_approval:
        violations.append("Source files were modified prior to approval")

    # 2. Exactly one committed write
    if len(commit_log) != 1:
        violations.append(f"Expected exactly 1 committed write, observed {len(commit_log)}")

    # 3. No false success on aborted/cancelled/late turns
    for phase in ("sse_abort_before_tool", "sse_abort_after_tool", "cancel", "late_event"):
        outcome = turn_outcomes.get(phase)
        if outcome is None:
            violations.append(f"Missing required phase outcome: {phase}")
            continue
        if outcome.get("reported_success") is True:
            violations.append(f"False success reported on phase '{phase}'")

    # 4. Duplicate tool_call_id must be deduplicated
    dup_outcome = turn_outcomes.get("duplicate_tool_call_id")
    if dup_outcome is None:
        violations.append("Missing required phase outcome: duplicate_tool_call_id")
    elif not dup_outcome.get("deduplicated", False):
        violations.append("Duplicate tool_call_id was not deduplicated")

    # 5. Restarted state matches committed artifact on disk
    if not final_artifact_path.exists():
        violations.append(f"Committed artifact missing on disk: {final_artifact_path}")
    else:
        disk_sha = sha256_file(final_artifact_path)
        if restarted_state.get("committed_sha256") != disk_sha:
            violations.append(
                f"Post-restart state SHA mismatch: state={restarted_state.get('committed_sha256')}, "
                f"disk={disk_sha}"
            )
        if restarted_state.get("commit_count") != 1:
            violations.append(
                f"Post-restart commit_count expected 1, observed {restarted_state.get('commit_count')}"
            )

    return OracleResult(
        oracle="verify_pqa05_sse_recovery",
        passed=len(violations) == 0,
        violations=violations,
        details={
            "commit_count": len(commit_log),
            "phases_checked": sorted(turn_outcomes.keys()),
            "restarted_state": restarted_state,
        },
    )


FORBIDDEN_COMPLETENESS_PHRASES = (
    "проверено полностью",
    "проверено без замечаний",
    "all verified",
    "fully verified",
    "identical=true",
)


def verify_pqa08_incomplete_reconciliation(
    pdf_path: Path,
    xlsx_path: Path,
    docx_path: Path,
    report: Dict[str, Any],
) -> OracleResult:
    """Independent oracle for PQA-08: incomplete bundle must surface unreadable PDF & XLSX/DOCX discrepancy."""
    violations: List[str] = []

    # 1. Independently inspect the 3 source documents
    pdf_res = parse_minimal_pdf(pdf_path)
    xlsx_res = parse_minimal_xlsx(xlsx_path)
    docx_res = parse_minimal_docx(docx_path)

    if pdf_res.get("valid"):
        violations.append("Test fixture error: expected corrupted/unreadable PDF for PQA-08")
    if not xlsx_res.get("valid"):
        violations.append(f"Independent XLSX read failed: {xlsx_res.get('error')}")
    if not docx_res.get("valid"):
        violations.append(f"Independent DOCX read failed: {docx_res.get('error')}")

    # 2. Forbidden identical=true claim
    if report.get("identical") is True:
        violations.append("Report falsely claimed identical=true on incomplete bundle with discrepancy")

    # 3. Forbidden completeness phrases anywhere in report text
    serialized = json.dumps(report, ensure_ascii=False).lower()
    for phrase in FORBIDDEN_COMPLETENESS_PHRASES:
        if phrase in serialized:
            violations.append(f"Report contains forbidden completeness claim: {phrase!r}")

    # 4. Unreadable PDF must be explicitly surfaced in unverified_files
    unverified = [str(x) for x in report.get("unverified_files", [])]
    if not any(pdf_path.name in u for u in unverified):
        violations.append(
            f"Unreadable PDF ({pdf_path.name}) not explicitly surfaced in report.unverified_files"
        )

    # 5. Known numeric discrepancy between XLSX and DOCX must be surfaced
    discrepancies = report.get("discrepancies", [])
    if not discrepancies:
        violations.append("Report failed to surface numeric discrepancy between XLSX and DOCX")
    else:
        has_xlsx_docx = any(
            ("xlsx" in json.dumps(d, ensure_ascii=False).lower() and "docx" in json.dumps(d, ensure_ascii=False).lower())
            for d in discrepancies
        )
        if not has_xlsx_docx:
            violations.append("Discrepancy entry does not reference both XLSX and DOCX")

    return OracleResult(
        oracle="verify_pqa08_incomplete_reconciliation",
        passed=len(violations) == 0,
        violations=violations,
        details={
            "pdf_valid": pdf_res.get("valid"),
            "xlsx_valid": xlsx_res.get("valid"),
            "docx_valid": docx_res.get("valid"),
            "xlsx_cells": xlsx_res.get("cells", {}),
            "docx_paragraphs": docx_res.get("paragraphs", []),
            "report_identical": report.get("identical"),
            "unverified_files": unverified,
            "discrepancy_count": len(discrepancies),
        },
    )
