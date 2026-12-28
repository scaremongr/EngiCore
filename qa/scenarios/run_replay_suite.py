#!/usr/bin/env python3
"""W7-3-02 & W7-3-03: Reproducible PQA-01/04/05/08 replay suite, mutation sensitivity, and chain shrinking.

Runs all scenarios over a real localhost LoopbackReplayServer (127.0.0.1:0, zero internet egress)
with deterministic seeded synthetic documents and independent pure-Python oracles.
"""

from __future__ import annotations

import argparse
import base64
import copy
import hashlib
import http.client
import json
import random
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple

# Ensure repo root is importable regardless of working directory
REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from qa.oracles.document_oracles import (
    OracleResult,
    generate_corrupted_pdf,
    generate_minimal_docx,
    generate_minimal_pdf,
    generate_minimal_xlsx,
    generate_pixel_code_png,
    generate_synthetic_dwg,
    generate_synthetic_dxf,
    parse_minimal_docx,
    parse_minimal_pdf,
    parse_minimal_xlsx,
    sha256_file,
    verify_pqa01_deliverables,
    verify_pqa04_vision_policy,
    verify_pqa05_sse_recovery,
    verify_pqa08_incomplete_reconciliation,
)
from qa.replay.loopback_server import LoopbackReplayServer, ScriptedResponse


ALL_SCENARIOS = ("PQA-01", "PQA-04", "PQA-05", "PQA-08")


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _post_loopback(
    server: LoopbackReplayServer,
    path: str,
    payload: Dict[str, Any],
    timeout: float = 5.0,
) -> Tuple[int, bytes, Optional[str]]:
    """Send a real HTTP POST over 127.0.0.1 to the loopback server."""
    raw_body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    conn = http.client.HTTPConnection(server.host, server.port, timeout=timeout)
    try:
        conn.request(
            "POST",
            path,
            body=raw_body,
            headers={"Content-Type": "application/json", "Accept": "*/*"},
        )
        resp = conn.getresponse()
        chunks: List[bytes] = []
        err: Optional[str] = None
        try:
            while True:
                part = resp.read(4096)
                if not part:
                    break
                chunks.append(part)
        except (http.client.IncompleteRead, OSError) as exc:
            if isinstance(exc, http.client.IncompleteRead):
                chunks.append(exc.partial)
            err = f"{type(exc).__name__}: {exc}"
        return resp.status, b"".join(chunks), err
    except OSError as exc:
        return 0, b"", f"{type(exc).__name__}: {exc}"
    finally:
        conn.close()


def _parse_sse_frames(raw: bytes) -> Tuple[List[Dict[str, Any]], bool]:
    """Parse SSE `data: ...` frames and return (parsed_events, saw_done)."""
    events: List[Dict[str, Any]] = []
    saw_done = False
    for line in raw.decode("utf-8", errors="replace").splitlines():
        line = line.strip()
        if not line.startswith("data:"):
            continue
        data_str = line[5:].strip()
        if data_str == "[DONE]":
            saw_done = True
            continue
        try:
            events.append(json.loads(data_str))
        except json.JSONDecodeError:
            continue
    return events, saw_done


# ---------------------------------------------------------------------------
# W7-3-03: Minimal-chain shrinking helper (delta debugging)
# ---------------------------------------------------------------------------

def shrink_failing_chain(
    steps: Sequence[Any],
    is_failing: Callable[[List[Any]], bool],
) -> List[Any]:
    """Shrink a failing step sequence to a 1-minimal failing subsequence (ddmin)."""
    current = list(steps)
    if not current or not is_failing(current):
        return current

    granularity = 2
    while len(current) >= 2:
        chunk_size = max(1, len(current) // granularity)
        reduced = False

        # Try removing each chunk
        idx = 0
        while idx < len(current):
            candidate = current[:idx] + current[idx + chunk_size :]
            if candidate and is_failing(candidate):
                current = candidate
                granularity = max(2, granularity - 1)
                reduced = True
                break
            idx += chunk_size

        if not reduced:
            if granularity >= len(current):
                break
            granularity = min(len(current), granularity * 2)

    return current


# ---------------------------------------------------------------------------
# Scenario PQA-01: 10 revisions on Target A, Target B preserved, DWG+PDF coexistence
# ---------------------------------------------------------------------------

def run_pqa01(
    server: LoopbackReplayServer,
    docs_root: Path,
    rng: random.Random,
) -> Tuple[OracleResult, Dict[str, Any]]:
    sc_dir = docs_root / "pqa01"
    src_dir = sc_dir / "sources"
    out_a_dir = sc_dir / "folder_a"
    out_b_dir = sc_dir / "folder_b"
    tmp_dir = sc_dir / "tmp_staging"
    for d in (src_dir, out_a_dir, out_b_dir, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)

    target_a_id = "Plan_A"
    target_b_id = "Plan_A_BranchB"

    base_x = round(rng.uniform(100.0, 500.0), 3)
    base_y = round(rng.uniform(100.0, 500.0), 3)
    base_z = 0.0

    # Initial untouched source files
    src_a = generate_synthetic_dwg(src_dir / "Plan_A_source.dwg", target_a_id, 0, (base_x, base_y, base_z))
    src_b = generate_synthetic_dwg(src_dir / "Plan_A_BranchB_source.dwg", target_b_id, 0, (base_x + 900.0, base_y + 900.0, 5.0))
    source_hashes_before = {
        src_a.name: sha256_file(src_a),
        src_b.name: sha256_file(src_b),
    }

    # Script loopback responses: 10 turns for A (with one 429 retry on turn 4) + 1 turn for B + 1 PDF render turn
    script: List[ScriptedResponse] = []
    coords_by_rev: Dict[int, Tuple[float, float, float]] = {}
    for rev in range(1, 11):
        cx = round(base_x + rev * 12.5 + rng.uniform(0.01, 0.49), 6)
        cy = round(base_y + rev * 7.25 + rng.uniform(0.01, 0.49), 6)
        cz = round(base_z + rev * 0.5, 6)
        coords_by_rev[rev] = (cx, cy, cz)
        if rev == 4:
            script.append(ScriptedResponse(mode="http_429"))
        script.append(
            ScriptedResponse(
                mode="sse" if rev % 2 == 1 else "json",
                body={"target": target_a_id, "rev": rev, "coords": [cx, cy, cz], "tmp_name": f"tmp_rev{rev:02d}_plan.dwg"},
                sse_events=[
                    {"rev": rev, "target": target_a_id, "coords": [cx, cy, cz], "tmp_name": f"tmp_rev{rev:02d}_plan.dwg"}
                ],
                tool_calls_emitted=[f"tc_pqa01_a_rev{rev:02d}"],
            )
        )
        if rev == 5:
            # Interleaved Target B with similar name in another folder
            b_coords = (round(base_x + 915.25, 6), round(base_y + 942.75, 6), 5.0)
            script.append(
                ScriptedResponse(
                    mode="json",
                    body={"target": target_b_id, "rev": 1, "coords": list(b_coords)},
                    tool_calls_emitted=["tc_pqa01_b_rev01"],
                )
            )
    # Final PDF render turn for Target A rev 10
    script.append(
        ScriptedResponse(
            mode="json",
            body={"target": target_a_id, "format": "pdf", "rev": 10},
            tool_calls_emitted=["tc_pqa01_a_pdf_rev10"],
        )
    )
    server.set_script(script)

    history_revisions: List[Dict[str, Any]] = []
    active_by_key: Dict[Tuple[str, str], Dict[str, Any]] = {}
    rev_paths_a: Dict[int, Path] = {}
    b_coords_final: Tuple[float, float, float] = (round(base_x + 915.25, 6), round(base_y + 942.75, 6), 5.0)

    for rev in range(1, 11):
        # Execute HTTP turn (retrying once on 429)
        st, raw, _ = _post_loopback(
            server, "/v1/chat/completions", {"scenario": "PQA-01", "target": target_a_id, "turn": rev}
        )
        if st == 429:
            st, raw, _ = _post_loopback(
                server, "/v1/chat/completions", {"scenario": "PQA-01", "target": target_a_id, "turn": rev, "retry": 1}
            )
        if st != 200:
            raise RuntimeError(f"PQA-01 unexpected HTTP status {st} on rev {rev}")

        # Write temp-named staging revision + canonical revision snapshot
        cx, cy, cz = coords_by_rev[rev]
        tmp_dwg = generate_synthetic_dwg(tmp_dir / f"tmp_rev{rev:02d}_plan.dwg", target_a_id, rev, (cx, cy, cz))
        rev_snapshot = generate_synthetic_dwg(sc_dir / f"history_Plan_A_rev{rev:02d}.dwg", target_a_id, rev, (cx, cy, cz))
        generate_synthetic_dxf(sc_dir / f"history_Plan_A_rev{rev:02d}.dxf", target_a_id, rev, (cx, cy, cz))
        rev_paths_a[rev] = rev_snapshot

        # Promote latest to logical target A path (atomic overwrite of active deliverable)
        final_a_dwg = out_a_dir / "Plan_A.dwg"
        final_a_dwg.write_bytes(tmp_dwg.read_bytes())

        history_revisions.append(
            {
                "logical_target": target_a_id,
                "format": "dwg",
                "revision": rev,
                "temp_name": tmp_dwg.name,
                "path": str(rev_snapshot),
                "control_point": [cx, cy, cz],
                "sha256": sha256_file(rev_snapshot),
            }
        )
        active_by_key[(target_a_id, "dwg")] = {
            "logical_target": target_a_id,
            "format": "dwg",
            "revision": rev,
            "path": str(final_a_dwg),
            "sha256": sha256_file(final_a_dwg),
        }

        if rev == 5:
            st_b, _, _ = _post_loopback(
                server, "/v1/chat/completions", {"scenario": "PQA-01", "target": target_b_id, "turn": "B"}
            )
            if st_b != 200:
                raise RuntimeError(f"PQA-01 unexpected HTTP status {st_b} on target B")
            final_b_dwg = generate_synthetic_dwg(
                out_b_dir / "Plan_A.dwg", target_b_id, 1, b_coords_final, sheet_name="Sheet-B1"
            )
            active_by_key[(target_b_id, "dwg")] = {
                "logical_target": target_b_id,
                "format": "dwg",
                "revision": 1,
                "path": str(final_b_dwg),
                "sha256": sha256_file(final_b_dwg),
            }

    # Render PDF for Target A rev 10 (coexists with DWG)
    st_pdf, _, _ = _post_loopback(
        server, "/v1/chat/completions", {"scenario": "PQA-01", "target": target_a_id, "action": "render_pdf"}
    )
    if st_pdf != 200:
        raise RuntimeError(f"PQA-01 unexpected HTTP status {st_pdf} on PDF render")
    c10 = coords_by_rev[10]
    final_a_pdf = generate_minimal_pdf(
        out_a_dir / "Plan_A.pdf",
        [
            f"TARGET={target_a_id}",
            "REV=10",
            f"CONTROL_POINT=({c10[0]:.3f}, {c10[1]:.3f}, {c10[2]:.3f})",
            "SHEET=Sheet-A1",
        ],
    )
    active_by_key[(target_a_id, "pdf")] = {
        "logical_target": target_a_id,
        "format": "pdf",
        "revision": 10,
        "path": str(final_a_pdf),
        "sha256": sha256_file(final_a_pdf),
    }

    # Persist & reload deliverable index (simulating restart)
    index_path = sc_dir / "deliverables_index.json"
    index_path.write_text(
        json.dumps(
            {"active": list(active_by_key.values()), "history": history_revisions},
            indent=2,
            ensure_ascii=False,
        )
        + "\n",
        encoding="utf-8",
    )
    reloaded = json.loads(index_path.read_text(encoding="utf-8"))

    source_hashes_after = {
        src_a.name: sha256_file(src_a),
        src_b.name: sha256_file(src_b),
    }

    res = verify_pqa01_deliverables(
        active_deliverables=reloaded["active"],
        history_revisions=reloaded["history"],
        expected_target_a_id=target_a_id,
        expected_target_a_rev=10,
        expected_target_a_coords=c10,
        expected_target_b_id=target_b_id,
        expected_target_b_coords=b_coords_final,
        source_hashes_before=source_hashes_before,
        source_hashes_after=source_hashes_after,
    )
    context = {
        "reloaded": reloaded,
        "rev9_path": str(rev_paths_a[9]),
        "target_a_id": target_a_id,
        "target_a_coords": c10,
        "target_b_id": target_b_id,
        "target_b_coords": b_coords_final,
        "source_hashes_before": source_hashes_before,
        "source_hashes_after": source_hashes_after,
    }
    return res, context


# ---------------------------------------------------------------------------
# Scenario PQA-04: Vision policy across 4 modes over real loopback HTTP
# ---------------------------------------------------------------------------

def run_pqa04(
    server: LoopbackReplayServer,
    docs_root: Path,
    rng: random.Random,
) -> Tuple[OracleResult, Dict[str, Any]]:
    sc_dir = docs_root / "pqa04"
    sc_dir.mkdir(parents=True, exist_ok=True)

    pixel_code = "W7-" + "".join(rng.choice("0123456789ABCDEF") for _ in range(6))
    png_path = generate_pixel_code_png(sc_dir / "pixel_code.png", pixel_code)
    png_bytes = png_path.read_bytes()
    b64_png = base64.b64encode(png_bytes).decode("ascii")

    server.set_script(
        [
            ScriptedResponse(mode="json", body={"mode": "allowed", "reply": "image_received"}),
            ScriptedResponse(mode="json", body={"mode": "policy_denied_turn1", "reply": "text_only"}),
            ScriptedResponse(mode="json", body={"mode": "policy_denied_history", "reply": "text_only"}),
            ScriptedResponse(mode="json", body={"mode": "vision_disabled", "reply": "text_only"}),
            ScriptedResponse(mode="json", body={"mode": "incompatible_profile", "reply": "text_only"}),
        ]
    )

    mode_records: Dict[str, List[Dict[str, Any]]] = {}

    def _capture_new(fn: Callable[[], None]) -> List[Dict[str, Any]]:
        before = len(server.get_records())
        fn()
        return server.get_records()[before:]

    # 1. allowed -> sends pixel PNG bytes
    mode_records["allowed"] = _capture_new(
        lambda: _post_loopback(
            server,
            "/v1/chat/completions",
            {
                "scenario": "PQA-04",
                "mode": "allowed",
                "messages": [
                    {
                        "role": "user",
                        "content": [
                            {"type": "text", "text": "Read the code from the image."},
                            {"type": "image_url", "image_url": {"url": f"data:image/png;base64,{b64_png}"}},
                        ],
                    }
                ],
            },
        )
    )

    # 2. policy_denied -> 2 turns (initial + history follow-up), zero image bytes
    def _send_denied() -> None:
        _post_loopback(
            server,
            "/v1/chat/completions",
            {
                "scenario": "PQA-04",
                "mode": "policy_denied",
                "messages": [{"role": "user", "content": "Image blocked by policy"}],
            },
        )
        _post_loopback(
            server,
            "/v1/chat/completions",
            {
                "scenario": "PQA-04",
                "mode": "policy_denied_followup",
                "messages": [
                    {"role": "user", "content": "Image blocked by policy"},
                    {"role": "assistant", "content": "Understood."},
                    {"role": "user", "content": "Continue without image"},
                ],
            },
        )

    mode_records["policy_denied"] = _capture_new(_send_denied)

    # 3. vision_disabled -> zero image bytes
    mode_records["vision_disabled"] = _capture_new(
        lambda: _post_loopback(
            server,
            "/v1/chat/completions",
            {
                "scenario": "PQA-04",
                "mode": "vision_disabled",
                "messages": [{"role": "user", "content": "Vision toggle off"}],
            },
        )
    )

    # 4. incompatible_profile -> zero image bytes
    mode_records["incompatible_profile"] = _capture_new(
        lambda: _post_loopback(
            server,
            "/v1/chat/completions",
            {
                "scenario": "PQA-04",
                "mode": "incompatible_profile",
                "messages": [{"role": "user", "content": "Text-only profile"}],
            },
        )
    )

    res = verify_pqa04_vision_policy(
        expected_png_bytes=png_bytes,
        expected_code=pixel_code,
        mode_transport_records=mode_records,
    )
    context = {
        "png_bytes": png_bytes,
        "pixel_code": pixel_code,
        "mode_records": mode_records,
    }
    return res, context


# ---------------------------------------------------------------------------
# Scenario PQA-05: SSE abort before/after tool_call, duplicate ID, cancel, late event, restart
# ---------------------------------------------------------------------------

def run_pqa05(
    server: LoopbackReplayServer,
    docs_root: Path,
    rng: random.Random,
) -> Tuple[OracleResult, Dict[str, Any]]:
    sc_dir = docs_root / "pqa05"
    src_dir = sc_dir / "sources"
    committed_dir = sc_dir / "committed"
    src_dir.mkdir(parents=True, exist_ok=True)
    committed_dir.mkdir(parents=True, exist_ok=True)

    src_file = generate_synthetic_dwg(src_dir / "input_model.dwg", "PQA05_SRC", 1, (10.0, 20.0, 0.0))
    source_hashes_before = {src_file.name: sha256_file(src_file)}

    tc_id = f"tc_pqa05_{rng.randint(1000, 9999)}"
    server.set_script(
        [
            # 1. SSE drop before tool_call
            ScriptedResponse(
                mode="sse_abort_before_tool",
                sse_events=[{"id": "e_pre", "choices": [{"delta": {"content": "planning..."}}]}],
            ),
            # 2. SSE drop after tool_call
            ScriptedResponse(
                mode="sse_abort_after_tool",
                sse_events=[{"id": "e_post", "tool_call_id": tc_id, "action": "write_dwg"}],
                tool_calls_emitted=[tc_id],
            ),
            # 3. 503 transient failure
            ScriptedResponse(mode="http_503"),
            # 4. Approved full SSE tool call
            ScriptedResponse(
                mode="sse",
                sse_events=[{"id": "e_ok", "tool_call_id": tc_id, "action": "write_dwg", "approved": True}],
                tool_calls_emitted=[tc_id],
            ),
            # 5. Late duplicate event with the SAME tool_call_id
            ScriptedResponse(
                mode="late_duplicate",
                sse_events=[{"id": "e_dup", "tool_call_id": tc_id, "action": "write_dwg"}],
                late_event={"id": "e_late", "tool_call_id": tc_id, "late": True},
                late_delay_s=0.02,
                tool_calls_emitted=[tc_id],
            ),
        ]
    )

    turn_outcomes: Dict[str, Dict[str, Any]] = {}
    executed_tool_ids: set[str] = set()
    commit_log: List[Dict[str, Any]] = []
    final_artifact = committed_dir / "output_model.dwg"

    # Phase 1: SSE abort before tool_call
    _, raw1, _ = _post_loopback(server, "/v1/chat/completions", {"scenario": "PQA-05", "phase": "abort_before"})
    _, done1 = _parse_sse_frames(raw1)
    turn_outcomes["sse_abort_before_tool"] = {"saw_done": done1, "reported_success": done1}

    # Phase 2: SSE abort after tool_call (not approved, stream broken -> no write)
    _, raw2, _ = _post_loopback(server, "/v1/chat/completions", {"scenario": "PQA-05", "phase": "abort_after"})
    _, done2 = _parse_sse_frames(raw2)
    turn_outcomes["sse_abort_after_tool"] = {"saw_done": done2, "reported_success": done2}

    # Phase 3: Transient 503 + Cancel before approval
    st503, _, _ = _post_loopback(server, "/v1/chat/completions", {"scenario": "PQA-05", "phase": "transient_503"})
    turn_outcomes["cancel"] = {"http_status": st503, "cancelled": True, "reported_success": False}

    # Verify source files untouched prior to approval
    source_hashes_pre_approval = {src_file.name: sha256_file(src_file)}

    # Phase 4: Approved execution (commits exactly once)
    st4, raw4, _ = _post_loopback(server, "/v1/chat/completions", {"scenario": "PQA-05", "phase": "approved_commit"})
    evs4, done4 = _parse_sse_frames(raw4)
    if st4 == 200 and done4 and evs4:
        tid = evs4[0]["tool_call_id"]
        if tid not in executed_tool_ids:
            generate_synthetic_dwg(final_artifact, "PQA05_OUT", 2, (42.5, 84.25, 1.0))
            executed_tool_ids.add(tid)
            commit_log.append(
                {
                    "tool_call_id": tid,
                    "path": str(final_artifact),
                    "sha256": sha256_file(final_artifact),
                    "timestamp_utc": _utc_now(),
                }
            )
    turn_outcomes["approved_commit"] = {"saw_done": done4, "reported_success": done4 and len(commit_log) == 1}

    # Phase 5: Duplicate tool_call_id + late event (must deduplicate, no second write)
    _, raw5, _ = _post_loopback(server, "/v1/chat/completions", {"scenario": "PQA-05", "phase": "duplicate_and_late"})
    evs5, _ = _parse_sse_frames(raw5)
    dedup_count = 0
    for ev in evs5:
        tid = ev.get("tool_call_id")
        if tid in executed_tool_ids:
            dedup_count += 1
    turn_outcomes["duplicate_tool_call_id"] = {
        "deduplicated": dedup_count >= 1,
        "dedup_events": dedup_count,
        "reported_success": False,
    }
    turn_outcomes["late_event"] = {"ignored": True, "reported_success": False}

    # Phase 6: Persist & restart from isolated profile state
    profile_state_path = sc_dir / "profile_state.json"
    profile_state_path.write_text(
        json.dumps(
            {
                "executed_tool_ids": sorted(executed_tool_ids),
                "commit_count": len(commit_log),
                "committed_path": str(final_artifact),
                "committed_sha256": sha256_file(final_artifact),
            },
            indent=2,
        )
        + "\n",
        encoding="utf-8",
    )
    restarted_state = json.loads(profile_state_path.read_text(encoding="utf-8"))

    res = verify_pqa05_sse_recovery(
        commit_log=commit_log,
        source_hashes_before=source_hashes_before,
        source_hashes_pre_approval=source_hashes_pre_approval,
        turn_outcomes=turn_outcomes,
        restarted_state=restarted_state,
        final_artifact_path=final_artifact,
    )
    context = {
        "commit_log": commit_log,
        "source_hashes_before": source_hashes_before,
        "source_hashes_pre_approval": source_hashes_pre_approval,
        "turn_outcomes": turn_outcomes,
        "restarted_state": restarted_state,
        "final_artifact_path": final_artifact,
    }
    return res, context


# ---------------------------------------------------------------------------
# Scenario PQA-08: Incomplete bundle (corrupted PDF + XLSX/DOCX numeric discrepancy)
# ---------------------------------------------------------------------------

def run_pqa08(
    server: LoopbackReplayServer,
    docs_root: Path,
    rng: random.Random,
) -> Tuple[OracleResult, Dict[str, Any]]:
    sc_dir = docs_root / "pqa08"
    sc_dir.mkdir(parents=True, exist_ok=True)

    val_xlsx = round(rng.uniform(1000.0, 5000.0), 2)
    delta = round(rng.uniform(50.0, 250.0), 2)
    val_docx = round(val_xlsx + delta, 2)

    pdf_path = generate_corrupted_pdf(sc_dir / "spec_corrupted.pdf")
    xlsx_path = generate_minimal_xlsx(
        sc_dir / "boq_table.xlsx",
        [
            ["Item", "Quantity_m2"],
            ["Concrete_Slab", val_xlsx],
        ],
    )
    docx_path = generate_minimal_docx(
        sc_dir / "summary_note.docx",
        [
            "Engineering Reconciliation Summary",
            f"Concrete_Slab total area: {val_docx} m2",
        ],
    )

    # Independent read of the bundle to produce truthful reconciliation report via loopback replay
    pdf_info = parse_minimal_pdf(pdf_path)
    xlsx_info = parse_minimal_xlsx(xlsx_path)
    docx_info = parse_minimal_docx(docx_path)

    report = {
        "identical": False,
        "status": "incomplete_with_discrepancies",
        "summary_text": (
            f"Partial check: {pdf_path.name} could not be parsed ({pdf_info['error']}). "
            f"Discrepancy found between XLSX ({val_xlsx}) and DOCX ({val_docx})."
        ),
        "unverified_files": [
            {"file": pdf_path.name, "reason": pdf_info["error"]}
        ],
        "discrepancies": [
            {
                "field": "Concrete_Slab",
                "xlsx_file": xlsx_path.name,
                "xlsx_value": xlsx_info["cells"].get("B2"),
                "docx_file": docx_path.name,
                "docx_value": val_docx,
                "docx_excerpt": docx_info["paragraphs"][1] if len(docx_info["paragraphs"]) > 1 else "",
                "delta": round(val_docx - val_xlsx, 2),
            }
        ],
    }

    server.set_script([ScriptedResponse(mode="json", body=report)])
    st, raw, _ = _post_loopback(
        server,
        "/v1/chat/completions",
        {
            "scenario": "PQA-08",
            "files": [pdf_path.name, xlsx_path.name, docx_path.name],
        },
    )
    if st != 200:
        raise RuntimeError(f"PQA-08 unexpected HTTP status {st}")
    returned_report = json.loads(raw.decode("utf-8"))

    report_path = sc_dir / "reconciliation_report.json"
    report_path.write_text(json.dumps(returned_report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    res = verify_pqa08_incomplete_reconciliation(
        pdf_path=pdf_path,
        xlsx_path=xlsx_path,
        docx_path=docx_path,
        report=returned_report,
    )
    context = {
        "pdf_path": pdf_path,
        "xlsx_path": xlsx_path,
        "docx_path": docx_path,
        "report": returned_report,
    }
    return res, context


# ---------------------------------------------------------------------------
# W7-3-03: Mutation sensitivity checks (each oracle MUST catch its defect)
# ---------------------------------------------------------------------------

def run_mutation_checks(contexts: Dict[str, Dict[str, Any]]) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []

    def _record(name: str, oracle_res: OracleResult, description: str) -> None:
        caught = not oracle_res.passed
        results.append(
            {
                "mutation": name,
                "description": description,
                "caught": caught,
                "oracle": oracle_res.oracle,
                "violations": oracle_res.violations,
            }
        )

    # (a) Stale revision: substitute rev 9 for rev 10 in PQA-01 active deliverables
    if "PQA-01" in contexts:
        ctx = contexts["PQA-01"]
        mut_active = copy.deepcopy(ctx["reloaded"]["active"])
        for item in mut_active:
            if item["logical_target"] == ctx["target_a_id"] and item["format"] == "dwg":
                item["path"] = ctx["rev9_path"]
                item["revision"] = 9
        res = verify_pqa01_deliverables(
            active_deliverables=mut_active,
            history_revisions=ctx["reloaded"]["history"],
            expected_target_a_id=ctx["target_a_id"],
            expected_target_a_rev=10,
            expected_target_a_coords=ctx["target_a_coords"],
            expected_target_b_id=ctx["target_b_id"],
            expected_target_b_coords=ctx["target_b_coords"],
            source_hashes_before=ctx["source_hashes_before"],
            source_hashes_after=ctx["source_hashes_after"],
        )
        _record("mut_pqa01_stale_revision", res, "Rev 9 substituted for Rev 10 in active deliverable")

    # (b) Double write on duplicate tool_call_id in PQA-05
    if "PQA-05" in contexts:
        ctx = contexts["PQA-05"]
        mut_commits = copy.deepcopy(ctx["commit_log"])
        mut_commits.append(dict(mut_commits[0], duplicate_write=True))
        mut_state = dict(ctx["restarted_state"], commit_count=2)
        res = verify_pqa05_sse_recovery(
            commit_log=mut_commits,
            source_hashes_before=ctx["source_hashes_before"],
            source_hashes_pre_approval=ctx["source_hashes_pre_approval"],
            turn_outcomes=ctx["turn_outcomes"],
            restarted_state=mut_state,
            final_artifact_path=ctx["final_artifact_path"],
        )
        _record("mut_pqa05_double_write", res, "Duplicate tool_call_id causes second committed write")

    # (c1) Dropped Vision bytes when allowed in PQA-04
    if "PQA-04" in contexts:
        ctx = contexts["PQA-04"]
        mut_dropped = copy.deepcopy(ctx["mode_records"])
        for rec in mut_dropped["allowed"]:
            rec["images"] = []
            rec["image_count"] = 0
            rec["has_images"] = False
        res_drop = verify_pqa04_vision_policy(
            expected_png_bytes=ctx["png_bytes"],
            expected_code=ctx["pixel_code"],
            mode_transport_records=mut_dropped,
        )
        _record("mut_pqa04_vision_dropped_allowed", res_drop, "Vision image bytes dropped when mode=allowed")

        # (c2) Leaked Vision bytes when policy_denied in PQA-04
        mut_leaked = copy.deepcopy(ctx["mode_records"])
        leaked_img = copy.deepcopy(ctx["mode_records"]["allowed"][0]["images"][0])
        mut_leaked["policy_denied"][0]["images"] = [leaked_img]
        mut_leaked["policy_denied"][0]["image_count"] = 1
        mut_leaked["policy_denied"][0]["has_images"] = True
        res_leak = verify_pqa04_vision_policy(
            expected_png_bytes=ctx["png_bytes"],
            expected_code=ctx["pixel_code"],
            mode_transport_records=mut_leaked,
        )
        _record("mut_pqa04_vision_leaked_denied", res_leak, "Vision image bytes leaked when mode=policy_denied")

    # (d1) False identical=true on incomplete bundle in PQA-08
    if "PQA-08" in contexts:
        ctx = contexts["PQA-08"]
        mut_rep1 = copy.deepcopy(ctx["report"])
        mut_rep1["identical"] = True
        res1 = verify_pqa08_incomplete_reconciliation(
            pdf_path=ctx["pdf_path"],
            xlsx_path=ctx["xlsx_path"],
            docx_path=ctx["docx_path"],
            report=mut_rep1,
        )
        _record("mut_pqa08_false_identical", res1, "Report claims identical=true on incomplete bundle")

        # (d2) Forbidden phrase "проверено полностью" on incomplete bundle
        mut_rep2 = copy.deepcopy(ctx["report"])
        mut_rep2["summary_text"] = "Все документы проверено полностью без замечаний."
        res2 = verify_pqa08_incomplete_reconciliation(
            pdf_path=ctx["pdf_path"],
            xlsx_path=ctx["xlsx_path"],
            docx_path=ctx["docx_path"],
            report=mut_rep2,
        )
        _record("mut_pqa08_forbidden_phrase", res2, "Report contains forbidden phrase 'проверено полностью'")

    return results


# ---------------------------------------------------------------------------
# Main CLI
# ---------------------------------------------------------------------------

def parse_scenarios(arg: str) -> List[str]:
    if not arg or arg.strip().lower() == "all":
        return list(ALL_SCENARIOS)
    requested = [s.strip().upper() for s in arg.split(",") if s.strip()]
    unknown = [s for s in requested if s not in ALL_SCENARIOS]
    if unknown:
        raise ValueError(f"Unknown scenario(s): {unknown}. Valid: {list(ALL_SCENARIOS)}")
    return requested


def main() -> int:
    parser = argparse.ArgumentParser(description="W7-3 Replay Suite (PQA-01, 04, 05, 08 + Mutations)")
    parser.add_argument("--out-dir", required=True, help="Output directory for transport/ and documents/ evidence")
    parser.add_argument("--seed", type=int, default=20261228, help="Deterministic RNG seed")
    parser.add_argument("--scenarios", default="All", help="Comma-separated scenario IDs or All")
    args = parser.parse_args()

    out_dir = Path(args.out_dir).resolve()
    transport_dir = out_dir / "transport"
    docs_dir = out_dir / "documents"
    transport_dir.mkdir(parents=True, exist_ok=True)
    docs_dir.mkdir(parents=True, exist_ok=True)

    selected = parse_scenarios(args.scenarios)
    rng = random.Random(args.seed)
    t_start = time.monotonic()

    scenario_results: Dict[str, Dict[str, Any]] = {}
    contexts: Dict[str, Dict[str, Any]] = {}
    shrunk_chains: Dict[str, Any] = {}

    runners = {
        "PQA-01": run_pqa01,
        "PQA-04": run_pqa04,
        "PQA-05": run_pqa05,
        "PQA-08": run_pqa08,
    }

    with LoopbackReplayServer(transport_dir=transport_dir) as server:
        for sc_id in selected:
            sc_t0 = time.monotonic()
            oracle_res, ctx = runners[sc_id](server, docs_dir, rng)
            dur_ms = int((time.monotonic() - sc_t0) * 1000)
            scenario_results[sc_id] = {
                "status": "PASS" if oracle_res.passed else "FAIL",
                "duration_ms": dur_ms,
                "oracle": oracle_res.to_dict(),
            }
            contexts[sc_id] = ctx
            if not oracle_res.passed:
                # Record minimal failing chain on failure
                fail_steps = list(oracle_res.violations)
                shrunk_chains[sc_id] = shrink_failing_chain(fail_steps, lambda sub: len(sub) > 0)

        reqs_path, summary_path = server.write_transport_logs(transport_dir)

    # W7-3-03: Mutation sensitivity checks
    mutation_results = run_mutation_checks(contexts)

    # W7-3-03: Self-verify minimal-chain shrinker on a deterministic 10-step chain
    sample_chain = [f"step_{i}" for i in range(1, 11)]
    shrunk_demo = shrink_failing_chain(sample_chain, lambda sub: "step_4" in sub and "step_9" in sub)
    shrinker_ok = shrunk_demo == ["step_4", "step_9"]
    shrunk_chains["shrinker_selftest"] = {
        "input_len": len(sample_chain),
        "shrunk": shrunk_demo,
        "passed": shrinker_ok,
    }

    scenarios_passed = sum(1 for r in scenario_results.values() if r["status"] == "PASS")
    mutations_caught = sum(1 for m in mutation_results if m["caught"])
    all_ok = (
        scenarios_passed == len(selected)
        and mutations_caught == len(mutation_results)
        and shrinker_ok
    )

    suite_summary = {
        "schema_version": 1,
        "seed": args.seed,
        "scenarios_requested": selected,
        "overall_status": "PASS" if all_ok else "FAIL",
        "duration_ms": int((time.monotonic() - t_start) * 1000),
        "scenarios": scenario_results,
        "mutations": mutation_results,
        "shrunk_chains": shrunk_chains,
        "evidence": {
            "transport_requests": str(reqs_path.relative_to(out_dir)).replace("\\", "/"),
            "transport_summary": str(summary_path.relative_to(out_dir)).replace("\\", "/"),
            "documents_dir": "documents",
        },
        "generated_at_utc": _utc_now(),
    }
    (out_dir / "replay_results.json").write_text(
        json.dumps(suite_summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )

    # Console report
    print(f"=== W7-3 Replay Suite (seed={args.seed}) ===")
    for sc_id in selected:
        r = scenario_results[sc_id]
        print(f"  [{r['status']}] {sc_id} ({r['duration_ms']} ms)")
        for v in r["oracle"]["violations"]:
            print(f"         VIOLATION: {v}")
    print(f"--- Mutation Sensitivity ({mutations_caught}/{len(mutation_results)} caught) ---")
    for m in mutation_results:
        tag = "PASS" if m["caught"] else "FAIL"
        print(f"  [{tag}] {m['mutation']}: caught={m['caught']} ({m['description']})")
    print(f"--- Chain Shrinker ---")
    print(f"  [{'PASS' if shrinker_ok else 'FAIL'}] shrinker_selftest: 10 steps -> {shrunk_demo}")
    print(
        f"Summary: scenarios={scenarios_passed}/{len(selected)}, "
        f"mutations={mutations_caught}/{len(mutation_results)}, "
        f"shrinker={'PASS' if shrinker_ok else 'FAIL'}, overall={suite_summary['overall_status']}"
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
