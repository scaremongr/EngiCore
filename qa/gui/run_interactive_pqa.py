#!/usr/bin/env python3
"""
W7-2 Interactive Live GUI Smoke / Component Runner (NOT full PQA acceptance).

Preserves the fast isolated live-window smoke & component checks:
  - settings/workspace/MCP isolation & zero HKCU mutation
  - 1-turn loopback chat roundtrip
  - idle UIA input latency probe
  - preview pane button toggle
  - HTTP 503 auto-retry recovery
  - process restart persistence

Full contract PQA-01/02/03/05 scenarios live in qa/gui/run_full_gui_pqa.py.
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
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from qa.gui.run_gui_pqa import (  # noqa: E402
    HKCU_AICORE_SUBKEY,
    TimelineWriter,
    git_info as collect_git_info,
    resolve_ai_engineer_exe,
    run_uia_driver,
    sha256_file,
    terminate_process_cleanly,
    utc_now as utc_now_iso,
)
from qa.replay.loopback_server import LoopbackReplayServer, ScriptedResponse  # noqa: E402


def snapshot_hkcu_digest() -> str:
    """Read-only SHA-256 digest of HKCU\\Software\\AiCore\\AiAssistant keys/values."""
    if os.name != "nt":
        return "non-windows"
    try:
        import winreg
    except ImportError:
        return "no-winreg"

    h = hashlib.sha256()

    def _walk(path: str) -> None:
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0, winreg.KEY_READ) as k:
                num_sub, num_val, _ = winreg.QueryInfoKey(k)
                vals = []
                for i in range(num_val):
                    name, val, typ = winreg.EnumValue(k, i)
                    vals.append((name, typ, repr(val)))
                for name, typ, val_repr in sorted(vals):
                    h.update(f"V|{path}|{name}|{typ}|{val_repr}\n".encode("utf-8", errors="replace"))
                subs = sorted(winreg.EnumKey(k, i) for i in range(num_sub))
                for s in subs:
                    h.update(f"K|{path}\\{s}\n".encode("utf-8", errors="replace"))
                    _walk(f"{path}\\{s}")
        except OSError:
            return

    _walk(HKCU_AICORE_SUBKEY)
    return h.hexdigest()


def seed_isolated_workspace(ws_dir: Path) -> None:
    ws_dir.mkdir(parents=True, exist_ok=True)
    # 399 bytes -> "399 Б"
    (ws_dir / "note_small.txt").write_bytes(b"W7 QA synthetic engineering note.\n" * 11 + b"X" * 25)
    # ~12.0 KB -> "12 КБ"
    (ws_dir / "spec_demo.xlsx").write_bytes(b"PK\x03\x04" + b"S" * (12 * 1024 - 4))
    # ~190 KB -> "190 КБ"
    (ws_dir / "drawing_demo.dwg").write_bytes(b"AC1032" + b"D" * (190 * 1024 - 6))


def seed_isolated_settings(settings_dir: Path, ws_dir: Path, api_base_url: str) -> Path:
    ini_dir = settings_dir / "AiCore"
    ini_dir.mkdir(parents=True, exist_ok=True)
    ini_path = ini_dir / "AiAssistant.ini"
    ws_fwd = ws_dir.as_posix()
    ini_text = (
        "[General]\n"
        "profilesInitialized=true\n"
        "profileOrder=w7_loopback\n"
        "activeProfileId=w7_loopback\n"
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


def make_openai_sse_events(text: str, msg_id: str = "chatcmpl-w7-1") -> list[dict[str, Any]]:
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


def build_isolated_env(
    qt_bin: str,
    dwg_core: str,
    profile_dir: Path,
    settings_dir: Path,
    workspace_dir: Path,
    telemetry_path: Path,
) -> dict[str, str]:
    env = os.environ.copy()
    path_parts = [qt_bin] if qt_bin else []
    path_parts.append(env.get("PATH", ""))
    env["PATH"] = os.pathsep.join(path_parts)
    for sub in ("AppData/Roaming", "AppData/Local", "Documents", "Temp", "XdgConfig"):
        (profile_dir / sub).mkdir(parents=True, exist_ok=True)
    env["APPDATA"] = str(profile_dir / "AppData/Roaming")
    env["LOCALAPPDATA"] = str(profile_dir / "AppData/Local")
    env["USERPROFILE"] = str(profile_dir)
    env["HOME"] = str(profile_dir)
    env["XDG_CONFIG_HOME"] = str(profile_dir / "XdgConfig")
    env["TMP"] = str(profile_dir / "Temp")
    env["TEMP"] = str(profile_dir / "Temp")
    env["AICORE_SETTINGS_DIR"] = str(settings_dir)
    env["AICORE_WORKSPACE_DIR"] = str(workspace_dir)
    env["AICORE_MCP_PIPE_NAME"] = "aicore-qa-isolated"
    env["AICORE_SKIP_FIRST_RUN"] = "1"
    env["AICORE_TELEMETRY_PATH"] = str(telemetry_path)
    if dwg_core:
        env["AICORE_DWG_CORE"] = dwg_core
    env.pop("QT_QPA_PLATFORM", None)
    return env


def launch_and_wait_window(
    exe_path: Path,
    env: dict[str, str],
    ui_dir: Path,
    label: str,
) -> tuple[subprocess.Popen[bytes], dict[str, Any]]:
    proc = subprocess.Popen(
        [str(exe_path), "--isolated-settings"],
        env=env,
        cwd=str(exe_path.parent),
    )
    deadline = time.monotonic() + 15.0
    last_data: dict[str, Any] = {}
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"AiEngineer.exe exited early with code {proc.returncode}")
        rc, data, err = run_uia_driver(
            "inspect",
            target_pid=proc.pid,
            out_dir=ui_dir,
            json_out=ui_dir / f"{label}_inspect.json",
            timeout_ms=8000,
            extra_args=["-ScreenshotPrefix", label],
            env=env,
        )
        last_data = data
        if rc == 0 and data.get("element_count", 0) >= 15:
            return proc, data
        time.sleep(0.3)
    terminate_process_cleanly(proc)
    raise RuntimeError(f"Timed out waiting for AiEngineer.exe UIA tree ({label}): {last_data.get('error')}")


def find_el(inspect_data: dict[str, Any], *, id_suffix: str = "", name_contains: str = "") -> dict[str, Any] | None:
    for el in inspect_data.get("elements") or []:
        aid = str(el.get("AutomationId") or "")
        nm = str(el.get("Name") or "")
        if id_suffix and aid.endswith(id_suffix):
            return el
        if name_contains and name_contains in nm:
            return el
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description="W7-2 Interactive Live GUI PQA Runner")
    ap.add_argument("--build-dir", default="", help="AiCore build dir or bin/Release dir")
    ap.add_argument("--out-dir", required=True, help="Output directory for evidence bundle")
    ap.add_argument("--qt-bin", default=r"C:\Qt\6.10.1\msvc2022_64\bin")
    ap.add_argument("--dwg-core", default="")
    args = ap.parse_args()

    out_dir = Path(args.out_dir).resolve()
    ui_dir = out_dir / "ui"
    tel_dir = out_dir / "telemetry"
    tr_dir = out_dir / "transport"
    prof_dir = out_dir / "isolated_profile"
    settings_dir = out_dir / "isolated_settings"
    ws_dir = out_dir / "isolated_workspace"
    for d in (ui_dir, tel_dir, tr_dir, prof_dir, settings_dir, ws_dir):
        d.mkdir(parents=True, exist_ok=True)

    exe_path, _ = resolve_ai_engineer_exe(None, args.build_dir or None)
    if exe_path is None or not exe_path.is_file():
        print(f"ERROR: AiEngineer.exe not found (build_dir={args.build_dir})", file=sys.stderr)
        return 2

    started_utc = utc_now_iso()
    timeline = TimelineWriter(out_dir / "timeline.jsonl")
    hkcu_before = snapshot_hkcu_digest()
    telemetry_path = tel_dir / "flight.jsonl"

    seed_isolated_workspace(ws_dir)

    server = LoopbackReplayServer(transport_dir=tr_dir)
    server.set_script([
        ScriptedResponse(
            mode="sse",
            status=200,
            sse_events=make_openai_sse_events("Ответ W7-PQA-01-OK: loopback проверен.", "chatcmpl-w7-pqa01"),
        ),
        ScriptedResponse(
            mode="http_503",
            status=503,
            body={"error": {"message": "synthetic transient 503 for PQA-05"}},
        ),
        ScriptedResponse(
            mode="sse",
            status=200,
            sse_events=make_openai_sse_events("Ответ W7-PQA-05-RECOVERED: повтор успешен.", "chatcmpl-w7-pqa05"),
        ),
    ])
    server.start()
    ini_path = seed_isolated_settings(settings_dir, ws_dir, f"{server.base_url}/v1")
    env = build_isolated_env(args.qt_bin, args.dwg_core, prof_dir, settings_dir, ws_dir, telemetry_path)

    checks: dict[str, Any] = {}
    errors: list[str] = []
    proc1: subprocess.Popen[bytes] | None = None
    proc2: subprocess.Popen[bytes] | None = None

    try:
        # ── Launch #1 ────────────────────────────────────────────────────────
        timeline.emit("gui", "interactive_launch", run=1, base_url=server.base_url)
        proc1, ins1 = launch_and_wait_window(exe_path, env, ui_dir, "pqa_01_initial")
        pid1 = proc1.pid
        timeline.emit("gui", "window_ready", run=1, pid=pid1, element_count=ins1.get("element_count"))

        # Check isolation (workspace path, MCP pipe, profile combo, DWG core)
        ws_label = find_el(ins1, id_suffix="wsPathLabel")
        mcp_btn = find_el(ins1, id_suffix="aiMcpStatusBtn")
        dwg_btn = find_el(ins1, id_suffix="aiDwgStatusBtn")
        prof_cb = find_el(ins1, id_suffix="aiProfileCombo")
        ws_text = str((ws_label or {}).get("Name") or "")
        mcp_text = str((mcp_btn or {}).get("Name") or "")
        dwg_text = str((dwg_btn or {}).get("Name") or "")
        prof_text = str((prof_cb or {}).get("Name") or (prof_cb or {}).get("Value") or "")

        iso_ws_ok = "isolated_workspace" in ws_text
        iso_mcp_ok = "aicore-qa-isolated" in mcp_text and "scaremongr" not in mcp_text.lower()
        dwg_ok = "AiDwgCore: готов" in dwg_text
        prof_ok = "W7 Loopback" in prof_text

        checks["isolation_and_accessibility"] = {
            "status": "PASS" if (iso_ws_ok and iso_mcp_ok and dwg_ok) else "FAIL",
            "ws_path_label": ws_text,
            "ws_isolated": iso_ws_ok,
            "mcp_status": mcp_text,
            "mcp_isolated": iso_mcp_ok,
            "dwg_status": dwg_text,
            "dwg_ready": dwg_ok,
            "profile_combo": prof_text,
            "profile_loaded": prof_ok,
            "element_count": ins1.get("element_count"),
            "dpi": ins1.get("dpi"),
            "screenshot": ins1.get("screenshot"),
        }
        if not (iso_ws_ok and iso_mcp_ok and dwg_ok):
            errors.append(f"isolation check failed: ws={iso_ws_ok} ({ws_text}) mcp={iso_mcp_ok} ({mcp_text}) dwg={dwg_ok} ({dwg_text})")

        # ── PQA-01: Live chat turn against loopback replay server ────────────
        rc1, send1, err1 = run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa_01_send.json",
            timeout_ms=20000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "W7 QA PQA-01 loopback check",
                "-VerifyAutomationIdSuffix", "aiChatTranscript",
                "-ExpectedTextContains", "W7-PQA-01-OK",
                "-WaitReplyMs", "12000",
                "-ScreenshotPrefix", "pqa_01_reply",
            ],
            env=env,
        )
        recs_after_1 = server.get_records()
        pqa01_ok = rc1 == 0 and send1.get("verified") is True and len(recs_after_1) >= 1
        checks["smoke_loopback_chat"] = {
            "status": "PASS" if pqa01_ok else "FAIL",
            "scope": "smoke/component",
            "loopback_requests": len(recs_after_1),
            "uia_rc": rc1,
            "method": send1.get("method"),
            "verify_wait_ms": send1.get("verify_wait_ms"),
            "verified": send1.get("verified"),
            "screenshot": send1.get("after_screenshot"),
            "error": err1 or send1.get("error"),
        }
        timeline.emit("smoke", "smoke_loopback_chat", status=checks["smoke_loopback_chat"]["status"], reqs=len(recs_after_1))
        if not pqa01_ok:
            errors.append(f"smoke_loopback_chat failed: rc={rc1}, reqs={len(recs_after_1)}, err={err1 or send1.get('error')}")

        # ── PQA-02: Live input latency & stall check ─────────────────────────
        rc2, lat2, err2 = run_uia_driver(
            "probe-latency",
            target_pid=pid1,
            json_out=ui_dir / "pqa_02_latency.json",
            timeout_ms=15000,
            extra_args=["-DurationMs", "2500", "-IntervalMs", "50"],
            env=env,
        )
        max_lat = float(lat2.get("max_latency_ms") or lat2.get("max_ms") or 9999.0)
        p95_lat = float(lat2.get("p95_latency_ms") or lat2.get("p95_ms") or 0.0)
        stalls_600 = int(lat2.get("stalls_ge_600ms") or 0)
        pqa02_ok = rc2 == 0 and max_lat < 600.0 and stalls_600 == 0
        checks["smoke_idle_latency"] = {
            "status": "PASS" if pqa02_ok else "FAIL",
            "scope": "smoke/component",
            "max_latency_ms": max_lat,
            "p95_latency_ms": p95_lat,
            "samples": lat2.get("sample_count") or lat2.get("samples"),
            "stalls_ge_600ms": stalls_600,
            "error": err2 or lat2.get("error"),
        }
        timeline.emit("smoke", "smoke_idle_latency", status=checks["smoke_idle_latency"]["status"], max_ms=max_lat, stalls=stalls_600)
        if not pqa02_ok:
            errors.append(f"smoke_idle_latency failed: max_ms={max_lat}, stalls_600={stalls_600}")

        # ── PQA-03: Live preview pane toggle open/hide/restore ───────────────
        rc3a, clk_open, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa_03_open.json",
            timeout_ms=12000,
            extra_args=[
                "-AutomationIdSuffix", "aiPreviewStatusBtn",
                "-ScreenshotPrefix", "pqa_03_open",
            ],
            env=env,
        )
        rc3b, clk_hide, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa_03_hide.json",
            timeout_ms=12000,
            extra_args=[
                "-AutomationIdSuffix", "aiPreviewStatusBtn",
                "-ScreenshotPrefix", "pqa_03_hide",
            ],
            env=env,
        )
        rc3c, clk_restore, _ = run_uia_driver(
            "click-and-verify",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa_03_restore.json",
            timeout_ms=12000,
            extra_args=[
                "-AutomationIdSuffix", "aiPreviewStatusBtn",
                "-ScreenshotPrefix", "pqa_03_restore",
            ],
            env=env,
        )
        pqa03_ok = rc3a == 0 and rc3b == 0 and rc3c == 0
        checks["smoke_preview_toggle"] = {
            "status": "PASS" if pqa03_ok else "FAIL",
            "scope": "smoke/component",
            "open_rc": rc3a,
            "hide_rc": rc3b,
            "restore_rc": rc3c,
            "open_screenshot": clk_open.get("after_screenshot"),
            "restore_screenshot": clk_restore.get("after_screenshot"),
        }
        timeline.emit("smoke", "smoke_preview_toggle", status=checks["smoke_preview_toggle"]["status"])
        if not pqa03_ok:
            errors.append(f"smoke_preview_toggle failed: open={rc3a}, hide={rc3b}, restore={rc3c}")

        # ── PQA-05: Live transport error (503) auto-retry & SSE recovery ─────
        reqs_before_5 = len(server.get_records())
        rc5, send5, err5 = run_uia_driver(
            "send-chat",
            target_pid=pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa_05_recover.json",
            timeout_ms=25000,
            extra_args=[
                "-AutomationIdSuffix", "aiComposerInput",
                "-InputText", "W7 QA PQA-05 trigger 503 auto-retry",
                "-VerifyAutomationIdSuffix", "aiChatTranscript",
                "-ExpectedTextContains", "W7-PQA-05-RECOVERED",
                "-WaitReplyMs", "15000",
                "-ScreenshotPrefix", "pqa_05_recovered",
            ],
            env=env,
        )
        reqs_after_5 = len(server.get_records())
        alive_after_5 = proc1.poll() is None
        pqa05_ok = alive_after_5 and rc5 == 0 and send5.get("verified") is True and (reqs_after_5 - reqs_before_5) >= 2
        checks["smoke_503_auto_retry"] = {
            "status": "PASS" if pqa05_ok else "FAIL",
            "scope": "smoke/component",
            "alive_after_503": alive_after_5,
            "new_requests": reqs_after_5 - reqs_before_5,
            "auto_retry_detected": (reqs_after_5 - reqs_before_5) >= 2,
            "recovery_verified": send5.get("verified"),
            "verify_wait_ms": send5.get("verify_wait_ms"),
            "recovery_screenshot": send5.get("after_screenshot"),
            "error": err5 or send5.get("error"),
        }
        timeline.emit("smoke", "smoke_503_auto_retry", status=checks["smoke_503_auto_retry"]["status"], new_reqs=reqs_after_5 - reqs_before_5)
        if not pqa05_ok:
            errors.append(f"smoke_503_auto_retry failed: alive={alive_after_5}, new_reqs={reqs_after_5 - reqs_before_5}, rc5={rc5}")

        # ── Clean shutdown #1 & Restart persistence #2 ───────────────────────
        term1 = terminate_process_cleanly(proc1)
        proc1 = None
        proc2, ins2 = launch_and_wait_window(exe_path, env, ui_dir, "pqa_restarted")
        pid2 = proc2.pid
        ws2_text = str(((find_el(ins2, id_suffix="wsPathLabel")) or {}).get("Name") or "")
        mcp2_text = str(((find_el(ins2, id_suffix="aiMcpStatusBtn")) or {}).get("Name") or "")
        restart_ok = (pid2 != pid1) and ("isolated_workspace" in ws2_text) and ("aicore-qa-isolated" in mcp2_text)
        checks["restart_persistence"] = {
            "status": "PASS" if restart_ok else "FAIL",
            "first_pid": pid1,
            "second_pid": pid2,
            "first_exit": term1,
            "ws_path_after_restart": ws2_text,
            "mcp_after_restart": mcp2_text,
            "screenshot": ins2.get("screenshot"),
        }
        if not restart_ok:
            errors.append(f"restart persistence failed: pid1={pid1}, pid2={pid2}, ws2={ws2_text}")
        terminate_process_cleanly(proc2)
        proc2 = None
    finally:
        if proc1 is not None:
            terminate_process_cleanly(proc1)
        if proc2 is not None:
            terminate_process_cleanly(proc2)
        reqs_dump = server.get_records()
        (tr_dir / "requests.json").write_text(json.dumps(reqs_dump, indent=2, ensure_ascii=False), encoding="utf-8")
        server.stop()

    hkcu_after = snapshot_hkcu_digest()
    hkcu_unchanged = hkcu_before == hkcu_after
    if not hkcu_unchanged:
        errors.append("HKCU\\Software\\AiCore\\AiAssistant changed during isolated QA run!")

    flight_lines: list[dict[str, Any]] = []
    if telemetry_path.is_file():
        for ln in telemetry_path.read_text(encoding="utf-8", errors="replace").splitlines():
            ln = ln.strip()
            if ln:
                try:
                    flight_lines.append(json.loads(ln))
                except json.JSONDecodeError:
                    pass
    stalls_ge_600 = [e for e in flight_lines if e.get("kind") == "gui_stall" and int(e.get("stall_ms", 0)) >= 600]
    overall = "PASS" if (not errors and hkcu_unchanged and not stalls_ge_600) else "FAIL"

    report = {
        "schema_version": 1,
        "mode": "live-interactive-smoke",
        "scope": "smoke/component (NOT full PQA-01..05 acceptance)",
        "status": overall,
        "exe_path": str(exe_path),
        "exe_sha256": sha256_file(exe_path),
        "ini_path": str(ini_path),
        "hkcu_unchanged": hkcu_unchanged,
        "flight_events": flight_lines,
        "flight_stalls_ge_600ms": len(stalls_ge_600),
        "started_at_utc": started_utc,
        "finished_at_utc": utc_now_iso(),
        "checks": checks,
        "errors": errors,
    }
    report_path = ui_dir / "interactive_pqa_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")

    # Minimal manifest & results for W7 consistency
    git_info = collect_git_info(REPO_ROOT)
    (out_dir / "manifest.json").write_text(
        json.dumps(
            {
                "schema_version": 1,
                "qa_run_id": out_dir.name,
                "scenario": "live-interactive-smoke",
                "repos": git_info,
                "data_profile": "synthetic",
                "started_at_utc": started_utc,
                "finished_at_utc": utc_now_iso(),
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

    print(f"INTERACTIVE_PQA {overall}: hkcu_unchanged={hkcu_unchanged}, stalls>=600ms={len(stalls_ge_600)}, report={report_path}")
    for k, v in checks.items():
        print(f"  {k}: {v.get('status')}")
    if errors:
        for e in errors:
            print(f"  ERROR: {e}", file=sys.stderr)
    return 0 if overall == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
