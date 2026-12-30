#!/usr/bin/env python3
"""
W7-2 Full Contract Live GUI Product Acceptance Suite (PQA-01, PQA-02, PQA-03, PQA-05).

Executes full architectural contract scenarios from docs/specs/W7_PRODUCT_ACCEPTANCE.md
against the real compiled AiEngineer.exe + real AiDwgCore.exe with complete HKCU/profile/
workspace/MCP isolation and an independent DWG/PDF oracle.

Scenarios implemented:
  - PQA-01: 10-turn live DWG lineage (dir_a/plan_a_v1..tmp..final.dwg + PDF, plus
            branch dir_b/plan_a_v1.dwg with similar name in another folder), independent
            AiDwgCore.exe inspect oracle verifying final coordinates/text (REV_10_FINAL)
            and branch B preservation, oracle sensitivity check (swapping old revision
            MUST fail oracle), and full process restart persistence.
  - PQA-02: Real heavy build_dwg_drawing (400 entities) running live while an external
            UIA latency probe runs concurrently in parallel (<350ms target, 0 >=600ms
            stalls), plus mid-run Cancel timing & clean process check, plus corrupted DWG
            input audit (no crash, source unchanged).
  - PQA-03: Real generated artifact preview pane check -> hide -> mouse restore
            (aiPreviewStatusBtn) -> keyboard hotkey restore (Ctrl+Shift+P) -> new chat
            session switch -> process restart.
  - PQA-05: Live SSE transport fault injection (sse_abort_before_tool, http_503,
            tool_call recovery, late_duplicate with same call_id) verifying single
            consistent output on disk, untouched source file, and clean restart.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from qa.gui.run_gui_pqa import (  # noqa: E402
    TimelineWriter,
    git_info,
    resolve_ai_engineer_exe,
    run_uia_driver,
    sha256_file,
    terminate_process_cleanly,
    utc_now,
)
from qa.gui.run_interactive_pqa import (  # noqa: E402
    build_isolated_env,
    find_el,
    launch_and_wait_window,
    snapshot_hkcu_digest,
)
from qa.replay.loopback_server import (  # noqa: E402
    LoopbackReplayServer,
    ScriptedResponse,
    _ReplayHTTPServer,
    _ReplayRequestHandler,
)
import io


class _AuditingRequestHandler(_ReplayRequestHandler):
    """Subclass of _ReplayRequestHandler that parses JSON request bodies to record
    role=='tool' messages (tool_call_id, name) for exact operation-log verification."""

    def _handle_any(self) -> None:
        content_len = int(self.headers.get("Content-Length", "0") or "0")
        raw_body = self.rfile.read(content_len) if content_len > 0 else b""
        tool_msgs: list[dict[str, Any]] = []
        if raw_body:
            try:
                parsed = json.loads(raw_body.decode("utf-8", errors="replace"))
                msgs = parsed.get("messages") if isinstance(parsed, dict) else None
                if isinstance(msgs, list):
                    for m in msgs:
                        if isinstance(m, dict) and m.get("role") == "tool":
                            tool_msgs.append({
                                "tool_call_id": str(m.get("tool_call_id") or ""),
                                "name": str(m.get("name") or ""),
                                "content_len": len(str(m.get("content") or "")),
                            })
            except Exception:
                pass
        # Expose parsed tool messages to controller before delegating to parent handler
        ctrl = self.server.controller  # type: ignore[attr-defined]
        if hasattr(ctrl, "_set_thread_tool_msgs"):
            ctrl._set_thread_tool_msgs(tool_msgs)
        self.rfile = io.BytesIO(raw_body)
        super()._handle_any()


class AuditingLoopbackServer(LoopbackReplayServer):
    """LoopbackReplayServer that attaches parsed tool_messages to every recorded request."""

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, **kwargs)
        self._tls = threading.local()

    def _set_thread_tool_msgs(self, msgs: list[dict[str, Any]]) -> None:
        self._tls.tool_msgs = msgs

    def record_request(self, rec: dict[str, Any]) -> None:
        rec["tool_messages"] = list(getattr(self._tls, "tool_msgs", []))
        self._tls.tool_msgs = []
        super().record_request(rec)

    def start(self) -> "AuditingLoopbackServer":
        if self._httpd is not None:
            return self
        self._httpd = _ReplayHTTPServer(("127.0.0.1", 0), _AuditingRequestHandler, self)
        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()
        return self


def check_ui_visibility(
    pid: int,
    suffix: str,
    env: dict[str, str],
    ui_dir: Path | None = None,
    json_out: Path | None = None,
    prefix: str = "vis",
    min_width: int = 50,
    min_height: int = 50,
) -> tuple[int, dict[str, Any], str]:
    return run_uia_driver(
        "check-visibility",
        target_pid=pid,
        out_dir=ui_dir,
        json_out=json_out,
        timeout_ms=10000,
        extra_args=[
            "-AutomationIdSuffix", suffix,
            "-MinWidth", str(min_width),
            "-MinHeight", str(min_height),
            "-ScreenshotPrefix", prefix,
        ],
        env=env,
    )


def list_ui_items(
    pid: int,
    suffix: str,
    env: dict[str, str],
    json_out: Path | None = None,
) -> tuple[int, dict[str, Any], str]:
    return run_uia_driver(
        "list-items",
        target_pid=pid,
        json_out=json_out,
        timeout_ms=10000,
        extra_args=["-AutomationIdSuffix", suffix],
        env=env,
    )


def check_three_deliverables_in_items(items: list[dict[str, Any]]) -> dict[str, Any]:
    """Strictly verify all 3 active deliverables in wsSessionFilesList UI items:
      1. plan_a_final.dwg (dir_a)
      2. plan_a_v1.dwg (dir_b)
      3. plan_a_final.pdf (dir_a)
    """
    texts = [
        f"{it.get('Name', '')} | {it.get('HelpText', '')}"
        for it in items
    ]
    has_a_final_dwg = any("plan_a_final.dwg" in t.lower() for t in texts)
    has_b_v1_dwg = any(
        ("plan_a_v1.dwg" in t.lower()) and (("dir_b" in t.lower()) or ("dir_a" not in t.lower()))
        for t in texts
    )
    has_a_final_pdf = any("plan_a_final.pdf" in t.lower() for t in texts)
    # Also ensure no stale superseded revisions (v2..v4, tmp_6..tmp_9) leaked into active list
    stale_leaked = [
        t for t in texts
        if any(tok in t.lower() for tok in ("plan_a_v2.dwg", "plan_a_v3.dwg", "plan_a_v4.dwg", "plan_a_tmp_"))
    ]
    all_3_ok = (
        has_a_final_dwg
        and has_b_v1_dwg
        and has_a_final_pdf
        and len(items) == 3
        and not stale_leaked
    )
    return {
        "count": len(items),
        "items": texts,
        "has_plan_a_final_dwg": has_a_final_dwg,
        "has_dir_b_plan_a_v1_dwg": has_b_v1_dwg,
        "has_plan_a_final_pdf": has_a_final_pdf,
        "stale_leaked": stale_leaked,
        "all_3_active_ok": all_3_ok,
    }


def seed_autonomous_settings(settings_dir: Path, ws_dir: Path, api_base_url: str) -> Path:
    ini_dir = settings_dir / "AiCore"
    ini_dir.mkdir(parents=True, exist_ok=True)
    ini_path = ini_dir / "AiAssistant.ini"
    ws_fwd = ws_dir.as_posix()
    ini_text = (
        "[General]\n"
        "profilesInitialized=true\n"
        "profileOrder=w7_loopback\n"
        "activeProfileId=w7_loopback\n"
        "executionMode=2\n"
        "toolScope=1\n"
        "enableStreaming=true\n"
        "standalone/first_run_seen=true\n"
        f"standalone/workspace_folder={ws_fwd}\n"
        "\n"
        "[profile_w7_loopback]\n"
        "displayName=W7 Loopback Replay\n"
        "provider=9\n"
        f"baseUrl={api_base_url}\n"
        "apiKey=synthetic-loopback-key\n"
        "model=w7-replay-model\n"
        "supportsVision=false\n"
        "temperature=0.0\n"
    )
    ini_path.write_text(ini_text, encoding="utf-8")
    return ini_path


def make_tool_call_sse(call_id: str, tool_name: str, args_obj: dict[str, Any], msg_id: str) -> list[dict[str, Any]]:
    args_str = json.dumps(args_obj, ensure_ascii=False, separators=(",", ":"))
    return [
        {
            "id": msg_id,
            "object": "chat.completion.chunk",
            "model": "w7-replay-model",
            "choices": [
                {
                    "index": 0,
                    "delta": {
                        "role": "assistant",
                        "content": None,
                        "tool_calls": [
                            {
                                "index": 0,
                                "id": call_id,
                                "type": "function",
                                "function": {"name": tool_name, "arguments": args_str},
                            }
                        ],
                    },
                    "finish_reason": None,
                }
            ],
        },
        {
            "id": msg_id,
            "object": "chat.completion.chunk",
            "model": "w7-replay-model",
            "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}],
        },
    ]


def make_text_sse(text: str, msg_id: str) -> list[dict[str, Any]]:
    return [
        {
            "id": msg_id,
            "object": "chat.completion.chunk",
            "model": "w7-replay-model",
            "choices": [{"index": 0, "delta": {"role": "assistant", "content": text}, "finish_reason": None}],
        },
        {
            "id": msg_id,
            "object": "chat.completion.chunk",
            "model": "w7-replay-model",
            "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
        },
    ]


def dwg_inspect_oracle(dwg_core_exe: str, dwg_path: Path) -> dict[str, Any]:
    """Independent DWG oracle calling AiDwgCore.exe --server inspect directly on disk."""
    req = json.dumps({"op": "inspect", "file_path": str(dwg_path)}, ensure_ascii=False) + "\n"
    proc = subprocess.run(
        [dwg_core_exe, "--server"],
        input=req,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=30,
    )
    for line in (proc.stdout or "").splitlines():
        line = line.strip()
        if line.startswith("{"):
            try:
                return json.loads(line)
            except json.JSONDecodeError:
                pass
    return {"ok": False, "error": f"No JSON from AiDwgCore (rc={proc.returncode})", "stderr": (proc.stderr or "")[:300]}


def extract_all_strings(obj: Any) -> str:
    parts: list[str] = []
    def _walk(v: Any) -> None:
        if isinstance(v, str):
            parts.append(v)
        elif isinstance(v, dict):
            for val in v.values():
                _walk(val)
        elif isinstance(v, list):
            for val in v:
                _walk(val)
    _walk(obj)
    return "\n".join(parts)


def make_dwg_script(width_mm: int, marker_text: str, extra_lines: int = 0) -> str:
    lines = [
        "cad.layer('ARCH_WALL',1,0.5);",
        f"cad.line(0,0,{width_mm},0,{{layer:'ARCH_WALL'}});",
        f"cad.line({width_mm},0,{width_mm},800,{{layer:'ARCH_WALL'}});",
        f"cad.line({width_mm},800,0,800,{{layer:'ARCH_WALL'}});",
        "cad.line(0,800,0,0,{layer:'ARCH_WALL'});",
        f"cad.text(100,400,'{marker_text}',25);",
    ]
    for i in range(extra_lines):
        x = i * 5
        lines.append(f"cad.line({x},0,{x},300,{{layer:'ARCH_WALL'}});")
    return "\n".join(lines) + "\n"


def count_running_dwg_cores() -> int:
    try:
        out = subprocess.check_output(
            ["tasklist", "/FI", "IMAGENAME eq AiDwgCore.exe", "/NH"],
            text=True,
            encoding="cp866",
            errors="replace",
        )
        return sum(1 for ln in out.splitlines() if "AiDwgCore.exe" in ln)
    except Exception:
        return -1


def main() -> int:
    ap = argparse.ArgumentParser(description="W7-2 Full Contract Live GUI PQA Suite")
    ap.add_argument("--build-dir", default="")
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--qt-bin", default=r"C:\Qt\6.10.1\msvc2022_64\bin")
    ap.add_argument("--dwg-core", required=True)
    args = ap.parse_args()

    out_dir = Path(args.out_dir).resolve()
    ui_dir = out_dir / "ui"
    tel_dir = out_dir / "telemetry"
    tr_dir = out_dir / "transport"
    doc_dir = out_dir / "documents"
    prof_dir = out_dir / "isolated_profile"
    settings_dir = out_dir / "isolated_settings"
    ws_dir = out_dir / "isolated_workspace"
    dir_a = ws_dir / "dir_a"
    dir_b = ws_dir / "dir_b"
    for d in (ui_dir, tel_dir, tr_dir, doc_dir, prof_dir, settings_dir, ws_dir, dir_a, dir_b):
        d.mkdir(parents=True, exist_ok=True)

    exe_path, _ = resolve_ai_engineer_exe(None, args.build_dir or None)
    if exe_path is None or not exe_path.is_file():
        print(f"ERROR: AiEngineer.exe not found (build_dir={args.build_dir})", file=sys.stderr)
        return 2

    started_utc = utc_now()
    timeline = TimelineWriter(out_dir / "timeline.jsonl")
    hkcu_before = snapshot_hkcu_digest()
    telemetry_path = tel_dir / "flight.jsonl"

    # Seed source guard & corrupted DWG inputs before launch
    corrupted_dwg = ws_dir / "corrupted_input.dwg"
    corrupted_dwg.write_bytes(b"NOT_A_VALID_DWG_BINARY_CORRUPTED_FIXTURE_W7")
    corrupted_sha_before = sha256_file(corrupted_dwg)

    source_guard = ws_dir / "source_guard.dwg"
    source_guard.write_bytes(b"AC1032_SOURCE_GUARD_IMMUTABLE_W7" * 8)
    source_guard_sha_before = sha256_file(source_guard)

    server = AuditingLoopbackServer(transport_dir=tr_dir)
    server.start()
    ini_path = seed_autonomous_settings(settings_dir, ws_dir, f"{server.base_url}/v1")
    env = build_isolated_env(args.qt_bin, args.dwg_core, prof_dir, settings_dir, ws_dir, telemetry_path)

    checks: dict[str, Any] = {}
    errors: list[str] = []
    proc1: subprocess.Popen[bytes] | None = None
    proc2: subprocess.Popen[bytes] | None = None

    try:
        timeline.emit("gui", "full_pqa_launch", run=1, base_url=server.base_url)
        proc1, ins1 = launch_and_wait_window(exe_path, env, ui_dir, "full_pqa_initial")
        pid1 = proc1.pid

        # =====================================================================
        # PQA-01: 10-turn live DWG lineage + branch B + PDF + oracle + sensitivity
        # =====================================================================
        pqa01_turns_ok = 0
        pqa01_turn_details: list[dict[str, Any]] = []
        plan_a_v1 = dir_a / "plan_a_v1.dwg"
        plan_b_v1 = dir_b / "plan_a_v1.dwg"
        plan_a_final = dir_a / "plan_a_final.dwg"

        turn_specs: list[tuple[int, Path, int, str, bool]] = [
            (1, plan_a_v1, 1000, "REV_01_A", False),
            (2, dir_a / "plan_a_v2.dwg", 2000, "REV_02_A", False),
            (3, dir_a / "plan_a_v3.dwg", 3000, "REV_03_A", False),
            (4, dir_a / "plan_a_v4.dwg", 4000, "REV_04_A", False),
            (5, plan_b_v1, 5555, "BRANCH_B_CONTROL", False),
            (6, dir_a / "plan_a_tmp_6.dwg", 6000, "REV_06_A", False),
            (7, dir_a / "plan_a_tmp_7.dwg", 7000, "REV_07_A", False),
            (8, dir_a / "plan_a_tmp_8.dwg", 8000, "REV_08_A", False),
            (9, dir_a / "plan_a_tmp_9.dwg", 9000, "REV_09_A", False),
            (10, plan_a_final, 10000, "REV_10_FINAL", True),
        ]

        for turn_num, target_path, width_mm, marker, export_pdf in turn_specs:
            tool_args: dict[str, Any] = {
                "output_path": str(target_path),
                "cad_script": make_dwg_script(width_mm, marker),
            }
            done_tag = f"PQA01_TURN_{turn_num:02d}_DONE"
            steps = [
                ScriptedResponse(
                    mode="sse",
                    status=200,
                    sse_events=make_tool_call_sse(f"call_pqa01_{turn_num}", "build_dwg_drawing", tool_args, f"cmpl-pqa01-{turn_num}-a"),
                ),
            ]
            if turn_num == 10:
                if export_pdf:
                    steps.append(
                        ScriptedResponse(
                            mode="sse",
                            status=200,
                            sse_events=make_tool_call_sse(
                                "call_pqa01_pdf_10",
                                "publish_dwg_album",
                                {
                                    "drawings": [{"file_path": str(plan_a_final)}],
                                    "output_pdf": str(dir_a / "plan_a_final.pdf"),
                                },
                                "cmpl-pqa01-10-pdf",
                            ),
                        )
                    )
                steps.append(
                    ScriptedResponse(
                        mode="sse",
                        status=200,
                        sse_events=make_tool_call_sse(
                            "call_pqa01_audit_10",
                            "audit_dwg",
                            {"file_path": str(plan_a_final)},
                            "cmpl-pqa01-10-audit",
                        ),
                    )
                )
            steps.append(
                ScriptedResponse(
                    mode="sse",
                    status=200,
                    sse_events=make_text_sse(f"Ход {turn_num}: {done_tag}", f"cmpl-pqa01-{turn_num}-b"),
                )
            )
            server.set_script(steps)
            rc_t, res_t, err_t = run_uia_driver(
                "send-chat",
                target_pid=pid1,
                out_dir=ui_dir if turn_num in (1, 5, 10) else None,
                json_out=ui_dir / f"pqa01_turn_{turn_num:02d}.json",
                timeout_ms=45000,
                extra_args=[
                    "-AutomationIdSuffix", "aiComposerInput",
                    "-InputText", f"PQA-01 ход {turn_num}: создать {target_path.name}",
                    "-VerifyAutomationIdSuffix", "aiChatTranscript",
                    "-ExpectedTextContains", done_tag,
                    "-WaitReplyMs", "35000",
                    "-ScreenshotPrefix", f"pqa01_turn_{turn_num:02d}",
                ],
                env=env,
            )
            file_ok = target_path.is_file() and target_path.stat().st_size > 100
            t_ok = rc_t == 0 and res_t.get("verified") is True and file_ok
            if t_ok:
                pqa01_turns_ok += 1
            pqa01_turn_details.append({
                "turn": turn_num,
                "path": str(target_path),
                "exists": file_ok,
                "bytes": target_path.stat().st_size if target_path.is_file() else 0,
                "verified": res_t.get("verified"),
                "wait_ms": res_t.get("verify_wait_ms"),
                "ok": t_ok,
                "error": err_t or res_t.get("error"),
            })

        # Independent DWG/PDF oracle on disk
        oracle_final = dwg_inspect_oracle(args.dwg_core, plan_a_final) if plan_a_final.is_file() else {"ok": False}
        oracle_b = dwg_inspect_oracle(args.dwg_core, plan_b_v1) if plan_b_v1.is_file() else {"ok": False}
        oracle_v1 = dwg_inspect_oracle(args.dwg_core, plan_a_v1) if plan_a_v1.is_file() else {"ok": False}

        final_str = extract_all_strings(oracle_final)
        b_str = extract_all_strings(oracle_b)
        v1_str = extract_all_strings(oracle_v1)

        final_has_rev10 = oracle_final.get("ok") is True and ("REV_10_FINAL" in final_str)
        b_preserved = oracle_b.get("ok") is True and ("BRANCH_B_CONTROL" in b_str)
        # Oracle sensitivity: old v1 MUST NOT pass the final REV_10_FINAL check!
        sensitivity_catches_stale = ("REV_10_FINAL" not in v1_str) and ("REV_01_A" in v1_str)
        pdf_candidates = list(dir_a.glob("plan_a_final*.pdf"))
        pdf_ok = any(p.is_file() and p.stat().st_size > 500 and p.read_bytes().startswith(b"%PDF-") for p in pdf_candidates)

        # Inspect UI deliverables list (wsSessionFilesList) right after Turn 10
        rc_deliv10, deliv10_res, _ = list_ui_items(
            pid1, "wsSessionFilesList", env, json_out=ui_dir / "pqa01_deliverables_turn10.json"
        )
        ui_deliv_turn10 = check_three_deliverables_in_items(deliv10_res.get("items") or [])

        (doc_dir / "pqa01_oracle.json").write_text(
            json.dumps(
                {
                    "turns_ok": pqa01_turns_ok,
                    "final_has_rev10": final_has_rev10,
                    "branch_b_preserved": b_preserved,
                    "sensitivity_catches_stale": sensitivity_catches_stale,
                    "pdf_ok": pdf_ok,
                    "pdf_files": [str(p) for p in pdf_candidates],
                    "ui_deliverables_turn10": ui_deliv_turn10,
                    "turns": pqa01_turn_details,
                },
                indent=2,
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )

        # =====================================================================
        # PQA-03: Real artifact preview -> EXACT visibility transitions:
        #   initial(True) -> mouse hide(False) -> mouse restore(True)
        #   -> Ctrl+Shift+P hide(False, sha!=visible) -> Ctrl+Shift+P restore(True, sha!=hidden)
        # =====================================================================
        rc3_v0, vis3_init, _ = check_ui_visibility(
            pid1, "aiArtifactPreviewPane", env,
            ui_dir=ui_dir, json_out=ui_dir / "pqa03_vis_initial.json", prefix="pqa03_initial",
        )
        vis_initial = bool(vis3_init.get("visible"))

        rc3_hide, clk3_hide, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_toggle1.json",
            timeout_ms=12000,
            extra_args=["-AutomationIdSuffix", "aiPreviewStatusBtn", "-ScreenshotPrefix", "pqa03_toggle1"],
            env=env,
        )
        rc3_v1, vis3_mhide, _ = check_ui_visibility(
            pid1, "aiArtifactPreviewPane", env,
            json_out=ui_dir / "pqa03_vis_mouse_hide.json", prefix="pqa03_mhide",
        )
        vis_mouse_hide = bool(vis3_mhide.get("visible"))

        rc3_mouse, clk3_mouse, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_mouse_restore.json",
            timeout_ms=12000,
            extra_args=["-AutomationIdSuffix", "aiPreviewStatusBtn", "-ScreenshotPrefix", "pqa03_mouse_restore"],
            env=env,
        )
        rc3_v2, vis3_mshow, _ = check_ui_visibility(
            pid1, "aiArtifactPreviewPane", env,
            json_out=ui_dir / "pqa03_vis_mouse_restore.json", prefix="pqa03_mshow",
        )
        vis_mouse_restore = bool(vis3_mshow.get("visible"))

        rc3_kbd1, kbd3_1, _ = run_uia_driver(
            "send-hotkey",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_kbd_hide.json",
            timeout_ms=12000,
            extra_args=["-InputText", "Ctrl+Shift+P", "-ScreenshotPrefix", "pqa03_kbd_hide"],
            env=env,
        )
        rc3_v3, vis3_khide, _ = check_ui_visibility(
            pid1, "aiArtifactPreviewPane", env,
            json_out=ui_dir / "pqa03_vis_kbd_hide.json", prefix="pqa03_khide",
        )
        vis_kbd_hide = bool(vis3_khide.get("visible"))

        rc3_kbd2, kbd3_2, _ = run_uia_driver(
            "send-hotkey",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_kbd_restore.json",
            timeout_ms=12000,
            extra_args=["-InputText", "Ctrl+Shift+P", "-ScreenshotPrefix", "pqa03_kbd_restore"],
            env=env,
        )
        rc3_v4, vis3_kshow, _ = check_ui_visibility(
            pid1, "aiArtifactPreviewPane", env,
            json_out=ui_dir / "pqa03_vis_kbd_restore.json", prefix="pqa03_kshow",
        )
        vis_kbd_restore = bool(vis3_kshow.get("visible"))

        sha_mouse_hide = (clk3_hide.get("after_screenshot") or {}).get("sha256") or ""
        sha_mouse_restore = (clk3_mouse.get("after_screenshot") or {}).get("sha256") or ""
        sha_kbd_hide = (kbd3_1.get("after_screenshot") or {}).get("sha256") or ""
        sha_kbd_restore = (kbd3_2.get("after_screenshot") or {}).get("sha256") or ""

        vis_sequence = [vis_initial, vis_mouse_hide, vis_mouse_restore, vis_kbd_hide, vis_kbd_restore]
        vis_sequence_ok = (vis_sequence == [True, False, True, False, True])
        mouse_sha_delta_ok = bool(sha_mouse_hide and sha_mouse_restore and sha_mouse_hide != sha_mouse_restore)
        kbd_hide_sha_delta_ok = bool(sha_kbd_hide and sha_mouse_restore and sha_kbd_hide != sha_mouse_restore)
        kbd_restore_sha_delta_ok = bool(sha_kbd_restore and sha_kbd_hide and sha_kbd_restore != sha_kbd_hide)
        pqa03_pre_restart_ok = (
            rc3_hide == 0
            and rc3_mouse == 0
            and rc3_kbd1 == 0
            and rc3_kbd2 == 0
            and vis_sequence_ok
            and mouse_sha_delta_ok
            and kbd_hide_sha_delta_ok
            and kbd_restore_sha_delta_ok
        )

        # Switch to a fresh chat session before PQA-02 so PQA-01's saved session stays pure
        # (only PQA-01's 10 turns and its 3 active deliverables for exact restart-restore check).
        run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            json_out=ui_dir / "pqa03_new_session.json",
            timeout_ms=8000,
            extra_args=["-AutomationIdSuffix", "aiHeaderNewBtn", "-ScreenshotPrefix", "pqa03_new_sess"],
            env=env,
        )
        time.sleep(0.3)

        # =====================================================================
        # PQA-02: Heavy 400-line DWG + concurrent UIA latency + cancel + corrupt DWG
        # =====================================================================
        heavy_dwg = ws_dir / "heavy_400.dwg"
        server.set_script([
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_tool_call_sse(
                    "call_pqa02_heavy",
                    "build_dwg_drawing",
                    {"output_path": str(heavy_dwg), "cad_script": make_dwg_script(12000, "HEAVY_400_OK", extra_lines=400)},
                    "cmpl-pqa02-heavy-a",
                ),
            ),
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_text_sse("Тяжёлый чертёж готов: PQA02_HEAVY_DONE", "cmpl-pqa02-heavy-b"),
            ),
        ])

        # Launch concurrent UIA probe-latency in a parallel thread DURING heavy build_dwg_drawing!
        lat_holder: dict[str, Any] = {}
        def _probe_worker() -> None:
            time.sleep(0.25)
            rc_l, data_l, err_l = run_uia_driver(
                "probe-latency",
                target_pid=pid1,
                json_out=ui_dir / "pqa02_concurrent_latency.json",
                timeout_ms=15000,
                extra_args=["-DurationMs", "2500", "-IntervalMs", "40"],
                env=env,
            )
            lat_holder["rc"] = rc_l
            lat_holder["data"] = data_l
            lat_holder["err"] = err_l

        probe_thr = threading.Thread(target=_probe_worker, daemon=True)
        probe_thr.start()
        rc2_heavy, res2_heavy, err2_heavy = run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa02_heavy.json",
            timeout_ms=45000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "PQA-02: тяжёлый чертёж 400 линий",
                "-VerifyAutomationIdSuffix", "aiChatTranscript",
                "-ExpectedTextContains", "PQA02_HEAVY_DONE",
                "-WaitReplyMs", "35000",
                "-ScreenshotPrefix", "pqa02_heavy",
            ],
            env=env,
        )
        probe_thr.join(timeout=20.0)
        lat_data = lat_holder.get("data") or {}
        pqa02_max_lat = float(lat_data.get("max_latency_ms") or 9999.0)
        pqa02_p95_lat = float(lat_data.get("p95_latency_ms") or 0.0)
        pqa02_heavy_ok = (
            rc2_heavy == 0
            and res2_heavy.get("verified") is True
            and heavy_dwg.is_file()
            and heavy_dwg.stat().st_size > 100
            and lat_holder.get("rc") == 0
            and pqa02_max_lat < 350.0
        )

        # PQA-02 Pass 2: Cancel a REAL executing CAD operation (7,000 filleted rects + 7,000 texts
        # = 14,000 entities taking ~10s inside warm real AiDwgCore.exe, NOT a loopback HTTP sleep!)
        cancel_dwg = ws_dir / "pqa02_cancelled_heavy.dwg"
        if cancel_dwg.exists():
            cancel_dwg.unlink()
        heavy_cancel_script = (
            "cad.layer('ARCH_WALL',1,0.5);\n"
            "for(var i=0;i<7000;i++){cad.rect(i*10,0,8,500,{layer:'ARCH_WALL',fillet:1});cad.text(i*10,250,'T'+i,5);}\n"
        )
        server.set_script([
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_tool_call_sse(
                    "call_pqa02_cancel_cad",
                    "build_dwg_drawing",
                    {"output_path": str(cancel_dwg), "cad_script": heavy_cancel_script},
                    "cmpl-pqa02-cancel-a",
                ),
            ),
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_text_sse("Не должно завершиться: PQA02_CANCEL_UNEXPECTED", "cmpl-pqa02-cancel-b"),
            ),
        ])
        reqs_before_cancel = len(server.get_records())
        run_uia_driver(
            "send-chat",
            target_pid=pid1,
            json_out=ui_dir / "pqa02_cancel_send.json",
            timeout_ms=10000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "PQA-02: отмена реальной тяжёлой сборки DWG",
                "-WaitReplyMs", "100",
            ],
            env=env,
        )
        # Wait until loopback actually received Request 1 and dispatched the build_dwg_drawing tool_call SSE
        cad_tool_dispatched = False
        dispatch_deadline = time.monotonic() + 10.0
        while time.monotonic() < dispatch_deadline:
            if len(server.get_records()) > reqs_before_cancel:
                cad_tool_dispatched = True
                break
            time.sleep(0.05)

        # Immediately click aiStopBtn in a single UIA call while AiDwgCore.exe is actively executing;
        # click-and-verify records before.target_enabled & before.target_offscreen to prove it was active.
        t_esc = time.monotonic()
        rc_esc, stop_clk_res, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa02_cancel_stop.json",
            timeout_ms=8000,
            extra_args=["-AutomationIdSuffix", "aiStopBtn", "-ScreenshotPrefix", "pqa02_cancel"],
            env=env,
        )
        stop_before = stop_clk_res.get("before") or {}
        stop_btn_was_visible = (
            rc_esc == 0
            and bool(stop_before.get("target_enabled"))
            and (stop_before.get("target_offscreen") is False)
        )
        # Wait for cancel to complete cleanly: aiStopBtn disappears and aiSendBtn re-enables
        cancel_completed_cleanly = False
        cancel_deadline = time.monotonic() + 12.0
        while time.monotonic() < cancel_deadline:
            _, st_after, _ = check_ui_visibility(pid1, "aiStopBtn", env, min_width=10, min_height=10)
            _, snd_after, _ = check_ui_visibility(pid1, "aiSendBtn", env, min_width=10, min_height=10)
            if (not st_after.get("visible")) and snd_after.get("visible") and snd_after.get("is_enabled"):
                cancel_completed_cleanly = True
                break
            time.sleep(0.15)
        cancel_ms = int((time.monotonic() - t_esc) * 1000)
        time.sleep(0.5)

        # Check that cancelled CAD output is NOT left as a valid/registered deliverable
        _, deliv_after_cancel, _ = list_ui_items(pid1, "wsSessionFilesList", env)
        cancel_in_ui = any(
            "pqa02_cancelled_heavy.dwg" in f"{it.get('Name', '')} {it.get('HelpText', '')}".lower()
            for it in (deliv_after_cancel.get("items") or [])
        )
        cancel_file_exists = cancel_dwg.exists()
        cancel_no_partial_deliverable = (not cancel_in_ui) and (not cancel_file_exists)
        source_guard_unchanged = (sha256_file(source_guard) == source_guard_sha_before)
        dangling_dwg_cores = count_running_dwg_cores()

        # PQA-02 Pass 3: Corrupted DWG input audit
        server.set_script([
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_tool_call_sse(
                    "call_pqa02_corrupt",
                    "audit_dwg",
                    {"file_path": str(corrupted_dwg)},
                    "cmpl-pqa02-corrupt-a",
                ),
            ),
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_text_sse("Повреждённый файл обработан: PQA02_CORRUPT_HANDLED", "cmpl-pqa02-corrupt-b"),
            ),
        ])
        rc2_corrupt, res2_corrupt, _ = run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa02_corrupt.json",
            timeout_ms=30000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "PQA-02: аудит повреждённого DWG",
                "-VerifyAutomationIdSuffix", "aiChatTranscript",
                "-ExpectedTextContains", "PQA02_CORRUPT_HANDLED",
                "-WaitReplyMs", "20000",
                "-ScreenshotPrefix", "pqa02_corrupt",
            ],
            env=env,
        )
        corrupt_unchanged = (sha256_file(corrupted_dwg) == corrupted_sha_before)
        pqa02_ok = (
            pqa02_heavy_ok
            and cad_tool_dispatched
            and stop_btn_was_visible
            and rc_esc == 0
            and cancel_completed_cleanly
            and cancel_no_partial_deliverable
            and source_guard_unchanged
            and rc2_corrupt == 0
            and res2_corrupt.get("verified") is True
            and corrupt_unchanged
            and proc1.poll() is None
        )
        checks["PQA-02"] = {
            "status": "PASS" if pqa02_ok else "FAIL",
            "heavy_dwg_created": heavy_dwg.is_file(),
            "concurrent_max_latency_ms": pqa02_max_lat,
            "concurrent_p95_latency_ms": pqa02_p95_lat,
            "cad_tool_dispatched": cad_tool_dispatched,
            "stop_btn_was_visible": stop_btn_was_visible,
            "cancel_completed_cleanly": cancel_completed_cleanly,
            "cancel_duration_ms": cancel_ms,
            "cancel_file_exists": cancel_file_exists,
            "cancel_in_ui_deliverables": cancel_in_ui,
            "cancel_no_partial_deliverable": cancel_no_partial_deliverable,
            "source_guard_unchanged": source_guard_unchanged,
            "dangling_dwg_cores": dangling_dwg_cores,
            "corrupted_dwg_handled": res2_corrupt.get("verified") is True,
            "corrupted_dwg_unchanged": corrupt_unchanged,
        }
        if not pqa02_ok:
            errors.append(f"PQA-02 failed: {checks['PQA-02']}")

        # =====================================================================
        # PQA-05: SSE abort before tool (no false success) + HTTP 503 auto-retry
        #         + late_duplicate tool_call (single consistent DWG) + restart
        # =====================================================================
        pqa05_out = ws_dir / "pqa05_single.dwg"
        pqa05_call_args = {
            "output_path": str(pqa05_out),
            "cad_script": make_dwg_script(7777, "PQA05_SINGLE_WRITE"),
        }
        reqs_before_5 = len(server.get_records())

        # Step 5a: abrupt SSE disconnect before tool_call -> MUST NOT create file or report false success
        server.set_script([
            ScriptedResponse(mode="sse_abort_before_tool", status=200),
        ])
        run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa05_abort.json",
            timeout_ms=15000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "PQA-05a: тест обрыва SSE",
                "-WaitReplyMs", "2000",
                "-ScreenshotPrefix", "pqa05_abort",
            ],
            env=env,
        )
        time.sleep(1.0)
        no_false_write_on_abort = (not pqa05_out.exists()) and (proc1.poll() is None)

        # Step 5b: HTTP 503 -> automatic retry -> late_duplicate tool_call -> single consistent DWG
        reqs_before_5b = len(server.get_records())
        server.set_script([
            ScriptedResponse(mode="http_503", status=503, body={"error": {"message": "transient 503"}}),
            ScriptedResponse(
                mode="late_duplicate",
                status=200,
                sse_events=make_tool_call_sse("call_pqa05_unique", "build_dwg_drawing", pqa05_call_args, "cmpl-pqa05-a"),
                late_event={
                    "id": "cmpl-pqa05-a",
                    "object": "chat.completion.chunk",
                    "model": "w7-replay-model",
                    "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}],
                },
                late_delay_s=0.05,
            ),
            ScriptedResponse(
                mode="sse",
                status=200,
                sse_events=make_text_sse("Транспорт восстановлен: PQA05_RECOVERED_SINGLE", "cmpl-pqa05-b"),
            ),
        ])
        rc5, res5, err5 = run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa05_faults.json",
            timeout_ms=45000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "PQA-05b: повтор после 503 и late_duplicate",
                "-VerifyAutomationIdSuffix", "aiChatTranscript",
                "-ExpectedTextContains", "PQA05_RECOVERED_SINGLE",
                "-WaitReplyMs", "30000",
                "-ScreenshotPrefix", "pqa05_recovered",
            ],
            env=env,
        )
        all_recs_after_5 = server.get_records()
        reqs_after_5 = len(all_recs_after_5)
        recs_5b = all_recs_after_5[reqs_before_5b:]
        # Operation-log verification: count role=="tool" messages for call_pqa05_unique sent back to LLM
        # In the follow-up request after tool execution, there MUST be EXACTLY 1 tool result for call_pqa05_unique!
        tool_result_counts_per_req = [
            sum(1 for tm in (r.get("tool_messages") or []) if tm.get("tool_call_id") == "call_pqa05_unique")
            for r in recs_5b
        ]
        max_tool_results_for_unique = max(tool_result_counts_per_req) if tool_result_counts_per_req else 0
        # Also verify file mtime/size stability over 0.5s (no delayed duplicate write)
        mtime_1 = pqa05_out.stat().st_mtime_ns if pqa05_out.is_file() else 0
        size_1 = pqa05_out.stat().st_size if pqa05_out.is_file() else 0
        time.sleep(0.5)
        mtime_2 = pqa05_out.stat().st_mtime_ns if pqa05_out.is_file() else 0
        size_2 = pqa05_out.stat().st_size if pqa05_out.is_file() else 0
        file_stable_single_write = (mtime_1 > 0 and mtime_1 == mtime_2 and size_1 == size_2)
        pqa05_single_exec_verified = (max_tool_results_for_unique == 1) and file_stable_single_write

        pqa05_oracle = dwg_inspect_oracle(args.dwg_core, pqa05_out) if pqa05_out.is_file() else {"ok": False}
        pqa05_single_ok = (
            no_false_write_on_abort
            and pqa05_out.is_file()
            and pqa05_oracle.get("ok") is True
            and ("PQA05_SINGLE_WRITE" in extract_all_strings(pqa05_oracle))
            and (sha256_file(source_guard) == source_guard_sha_before)
            and pqa05_single_exec_verified
        )
        pqa05_pre_restart_ok = (
            rc5 == 0
            and res5.get("verified") is True
            and (reqs_after_5 - reqs_before_5) >= 3
            and pqa05_single_ok
        )

        # =====================================================================
        # Full Process Restart & Real Session Restore Verification (PQA-01/03/05)
        # =====================================================================
        term1 = terminate_process_cleanly(proc1)
        proc1 = None
        proc2, ins2 = launch_and_wait_window(exe_path, env, ui_dir, "full_pqa_restarted")
        pid2 = proc2.pid
        ws2_text = str(((find_el(ins2, id_suffix="wsPathLabel")) or {}).get("Name") or "")
        restart_base_ok = (pid2 != pid1) and ("isolated_workspace" in ws2_text)

        # Reopen the saved PQA-01 session from the Sessions popup and verify UI deliverables restore!
        rc_open_sess, _, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid2,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa01_restart_open_sessions.json",
            timeout_ms=10000,
            extra_args=["-AutomationIdSuffix", "aiSessionSelectorBtn", "-ScreenshotPrefix", "pqa01_restart_sess_popup"],
            env=env,
        )
        time.sleep(0.35)
        rc_pick_sess, pick_res, _ = run_uia_driver(
            "click-popup-item",
            target_pid=pid2,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa01_restart_pick_session.json",
            timeout_ms=10000,
            extra_args=[
                "-AutomationIdSuffix", "aiSessionsList",
                "-SearchBoxSuffix", "aiSidebarSearchEdit",
                "-SearchText", "PQA-01",
                "-ItemIndex", "0",
                "-ScreenshotPrefix", "pqa01_restart_restored",
            ],
            env=env,
        )
        # Poll briefly for restored session deliverables list in UI
        deliv_restart_res: dict[str, Any] = {}
        restore_deadline = time.monotonic() + 6.0
        while time.monotonic() < restore_deadline:
            _, deliv_restart_res, _ = list_ui_items(
                pid2, "wsSessionFilesList", env, json_out=ui_dir / "pqa01_deliverables_restart.json"
            )
            if int(deliv_restart_res.get("count") or 0) > 0:
                break
            time.sleep(0.25)
        ui_deliv_restart = check_three_deliverables_in_items(deliv_restart_res.get("items") or [])
        session_restored_after_restart = (rc_open_sess == 0 and rc_pick_sess == 0 and ui_deliv_restart["count"] > 0)

        restart_pqa01_ok = (
            restart_base_ok
            and plan_a_final.is_file()
            and plan_b_v1.is_file()
            and session_restored_after_restart
            and ui_deliv_restart["all_3_active_ok"]
        )
        restart_pqa05_ok = restart_base_ok and pqa05_out.is_file()
        terminate_process_cleanly(proc2)
        proc2 = None

        pqa01_ok = (
            pqa01_turns_ok == 10
            and final_has_rev10
            and b_preserved
            and sensitivity_catches_stale
            and pdf_ok
            and ui_deliv_turn10["all_3_active_ok"]
            and restart_pqa01_ok
        )
        checks["PQA-01"] = {
            "status": "PASS" if pqa01_ok else "FAIL",
            "turns_ok": pqa01_turns_ok,
            "final_has_rev10": final_has_rev10,
            "branch_b_preserved": b_preserved,
            "sensitivity_catches_stale": sensitivity_catches_stale,
            "pdf_ok": pdf_ok,
            "ui_deliverables_turn10": ui_deliv_turn10,
            "session_restored_after_restart": session_restored_after_restart,
            "ui_deliverables_restart": ui_deliv_restart,
            "restart_ok": restart_pqa01_ok,
            "first_pid": pid1,
            "second_pid": pid2,
        }
        if not pqa01_ok:
            errors.append(f"PQA-01 failed: {checks['PQA-01']}")

        pqa03_ok = pqa03_pre_restart_ok and restart_base_ok
        checks["PQA-03"] = {
            "status": "PASS" if pqa03_ok else "FAIL",
            "mouse_toggle_rc": [rc3_hide, rc3_mouse],
            "keyboard_hotkey_rc": [rc3_kbd1, rc3_kbd2],
            "visibility_sequence": vis_sequence,
            "visibility_sequence_expected": [True, False, True, False, True],
            "visibility_sequence_ok": vis_sequence_ok,
            "screenshots_sha256": {
                "mouse_hide": sha_mouse_hide,
                "mouse_restore": sha_mouse_restore,
                "kbd_hide": sha_kbd_hide,
                "kbd_restore": sha_kbd_restore,
            },
            "mouse_sha_delta_ok": mouse_sha_delta_ok,
            "kbd_hide_sha_delta_ok": kbd_hide_sha_delta_ok,
            "kbd_restore_sha_delta_ok": kbd_restore_sha_delta_ok,
            "restart_ok": restart_base_ok,
        }
        if not pqa03_ok:
            errors.append(f"PQA-03 failed: {checks['PQA-03']}")

        pqa05_ok = pqa05_pre_restart_ok and restart_pqa05_ok
        checks["PQA-05"] = {
            "status": "PASS" if pqa05_ok else "FAIL",
            "no_false_write_on_abort": no_false_write_on_abort,
            "fault_requests_seen": reqs_after_5 - reqs_before_5,
            "call_pqa05_unique_tool_result_count": max_tool_results_for_unique,
            "file_stable_single_write": file_stable_single_write,
            "single_exec_verified": pqa05_single_exec_verified,
            "single_dwg_oracle_ok": pqa05_single_ok,
            "recovery_verified": res5.get("verified"),
            "restart_ok": restart_pqa05_ok,
            "error": err5 or res5.get("error"),
        }
        if not pqa05_ok:
            errors.append(f"PQA-05 failed: {checks['PQA-05']}")
    finally:
        if proc1 is not None:
            terminate_process_cleanly(proc1)
        if proc2 is not None:
            terminate_process_cleanly(proc2)
        (tr_dir / "requests.json").write_text(
            json.dumps(server.get_records(), indent=2, ensure_ascii=False),
            encoding="utf-8",
        )
        server.stop()

    hkcu_after = snapshot_hkcu_digest()
    hkcu_unchanged = (hkcu_before == hkcu_after)
    if not hkcu_unchanged:
        errors.append("HKCU\\Software\\AiCore\\AiAssistant changed during full GUI PQA run!")

    flight_events: list[dict[str, Any]] = []
    if telemetry_path.is_file():
        for ln in telemetry_path.read_text(encoding="utf-8", errors="replace").splitlines():
            ln = ln.strip()
            if ln:
                try:
                    flight_events.append(json.loads(ln))
                except json.JSONDecodeError:
                    pass
    stalls_600 = [e for e in flight_events if e.get("kind") == "gui_stall" and int(e.get("stall_ms", 0)) >= 600]
    heavy_gui = [e for e in flight_events if e.get("kind") == "gui_thread_heavy_tool"]
    if stalls_600 or heavy_gui:
        errors.append(f"Telemetry violations: stalls>=600ms={len(stalls_600)}, gui_thread_heavy_tool={len(heavy_gui)}")

    overall = "PASS" if (not errors and hkcu_unchanged) else "FAIL"
    report = {
        "schema_version": 1,
        "mode": "live-full-contract-pqa",
        "status": overall,
        "exe_path": str(exe_path),
        "exe_sha256": sha256_file(exe_path),
        "dwg_core": args.dwg_core,
        "hkcu_unchanged": hkcu_unchanged,
        "flight_events_count": len(flight_events),
        "flight_stalls_ge_600ms": len(stalls_600),
        "flight_gui_thread_heavy_tool": len(heavy_gui),
        "started_at_utc": started_utc,
        "finished_at_utc": utc_now(),
        "checks": checks,
        "errors": errors,
    }
    report_path = ui_dir / "full_gui_pqa_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")

    (out_dir / "manifest.json").write_text(
        json.dumps(
            {
                "schema_version": 1,
                "qa_run_id": out_dir.name,
                "scenario": "PQA-01,PQA-02,PQA-03,PQA-05",
                "repos": git_info(REPO_ROOT),
                "data_profile": "synthetic",
                "started_at_utc": started_utc,
                "finished_at_utc": utc_now(),
            },
            indent=2,
            ensure_ascii=False,
        ),
        encoding="utf-8",
    )
    (out_dir / "results.json").write_text(
        json.dumps(
            {
                "schema_version": 1,
                "overall_status": overall,
                "checks": checks,
                "errors": errors,
                "hkcu_unchanged": hkcu_unchanged,
            },
            indent=2,
            ensure_ascii=False,
        ),
        encoding="utf-8",
    )

    print(
        f"FULL_GUI_PQA {overall}: hkcu_unchanged={hkcu_unchanged}, "
        f"stalls>=600ms={len(stalls_600)}, heavy_on_gui={len(heavy_gui)}, report={report_path}"
    )
    for k, v in checks.items():
        print(f"  {k}: {v.get('status')}")
    if errors:
        for e in errors:
            print(f"  ERROR: {e}", file=sys.stderr)
    return 0 if overall == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
