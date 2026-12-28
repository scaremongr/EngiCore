#!/usr/bin/env python3
"""W7-2: External Windows GUI PQA Runner & Synthetic UI Harness.

CLI contract (matching tools/verify_product.ps1):
  --out-dir <path>      (required)
  --build-dir <path>    (optional)
  --exe <path>          (optional)
  --self-test           (optional)

Exit codes:
  0 = PASS
  2 = BLOCKED (e.g., AiEngineer.exe not built/supplied; harness self-test still ran)
  1 = FAIL
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
UIA_DRIVER_PS1 = SCRIPT_DIR / "uia_driver.ps1"
SYNTHETIC_FIXTURE_PS1 = SCRIPT_DIR / "synthetic_ui_fixture.ps1"


def utc_now() -> str:
    return dt.datetime.now(dt.timezone.utc).isoformat()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def terminate_process_cleanly(proc: subprocess.Popen[Any] | None) -> dict[str, Any]:
    """Terminate ONLY the exact child PID launched by this controller."""
    if proc is None:
        return {"terminated": False, "pid": None, "reason": "no_process"}
    pid = proc.pid
    if proc.poll() is not None:
        return {"terminated": True, "pid": pid, "returncode": proc.returncode, "forced": False}
    forced = False
    try:
        proc.terminate()
        try:
            proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            forced = True
            proc.kill()
            proc.wait(timeout=3.0)
    except Exception as exc:
        return {"terminated": False, "pid": pid, "error": str(exc)}
    return {"terminated": True, "pid": pid, "returncode": proc.returncode, "forced": forced}


def run_uia_driver(
    action: str,
    target_pid: int,
    *,
    out_dir: Path | None = None,
    json_out: Path | None = None,
    timeout_ms: int = 15000,
    extra_args: list[str] | None = None,
) -> tuple[int, dict[str, Any], str]:
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-STA",
        "-File",
        str(UIA_DRIVER_PS1),
        "-Action",
        action,
        "-TargetPid",
        str(target_pid),
        "-TimeoutMs",
        str(timeout_ms),
    ]
    if out_dir is not None:
        cmd.extend(["-OutDir", str(out_dir)])
    if json_out is not None:
        cmd.extend(["-JsonOut", str(json_out)])
    if extra_args:
        cmd.extend(extra_args)

    completed = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=max(30, timeout_ms // 1000 + 25),
    )
    raw = completed.stdout.strip()
    parsed: dict[str, Any] = {}
    if json_out is not None and json_out.exists():
        try:
            parsed = json.loads(json_out.read_text(encoding="utf-8-sig"))
        except Exception:
            parsed = {}
    if not parsed and raw:
        try:
            parsed = json.loads(raw)
        except Exception:
            parsed = {"status": "FAIL", "raw_stdout": raw, "raw_stderr": completed.stderr.strip()}
    if not parsed:
        parsed = {"status": "FAIL", "raw_stderr": completed.stderr.strip()}
    return completed.returncode, parsed, completed.stderr.strip()


def spawn_uia_driver(
    action: str,
    target_pid: int,
    *,
    out_dir: Path | None = None,
    json_out: Path | None = None,
    timeout_ms: int = 15000,
    extra_args: list[str] | None = None,
) -> subprocess.Popen[str]:
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-STA",
        "-File",
        str(UIA_DRIVER_PS1),
        "-Action",
        action,
        "-TargetPid",
        str(target_pid),
        "-TimeoutMs",
        str(timeout_ms),
    ]
    if out_dir is not None:
        cmd.extend(["-OutDir", str(out_dir)])
    if json_out is not None:
        cmd.extend(["-JsonOut", str(json_out)])
    if extra_args:
        cmd.extend(extra_args)
    return subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def launch_synthetic_fixture(ready_file: Path, stall_ms: int = 700) -> subprocess.Popen[str]:
    if ready_file.exists():
        ready_file.unlink()
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-STA",
        "-File",
        str(SYNTHETIC_FIXTURE_PS1),
        "-StallMs",
        str(stall_ms),
        "-ReadyFile",
        str(ready_file),
    ]
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            out, err = proc.communicate(timeout=2)
            raise RuntimeError(f"Synthetic fixture exited prematurely ({proc.returncode}): {err or out}")
        if ready_file.exists() and ready_file.stat().st_size > 0:
            break
        time.sleep(0.1)
    return proc


def collect_screenshots_meta(ui_dir: Path) -> list[dict[str, Any]]:
    shots: list[dict[str, Any]] = []
    for p in sorted(ui_dir.glob("*.png")):
        shots.append(
            {
                "file": p.name,
                "bytes": p.stat().st_size,
                "sha256": sha256_file(p),
            }
        )
    return shots


def run_self_test(out_dir: Path) -> tuple[int, dict[str, Any]]:
    ui_dir = out_dir / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)

    started_utc = utc_now()
    checks: dict[str, Any] = {}
    errors: list[str] = []
    proc1: subprocess.Popen[str] | None = None
    proc2: subprocess.Popen[str] | None = None

    try:
        # 1. Launch synthetic fixture (first PID)
        ready1 = ui_dir / "fixture_ready_1.json"
        proc1 = launch_synthetic_fixture(ready1, stall_ms=700)
        pid1 = proc1.pid

        # 1a. Inspect: window & accessibility tree discovery + DPI/resolution + screenshot
        rc_ins, ins_data, ins_err = run_uia_driver(
            "inspect",
            pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "inspect_initial.json",
        )
        elements = ins_data.get("elements", [])
        auto_ids = {el.get("AutomationId", "") for el in elements if isinstance(el, dict)}
        required_ids = {"btnTogglePreview", "lblPreviewState", "txtChatInput", "btnTriggerStall"}
        missing_ids = sorted(required_ids - auto_ids)
        shot_ok = bool(ins_data.get("screenshot") and Path(ins_data["screenshot"]["path"]).exists())
        dpi_ok = bool(ins_data.get("dpi", {}).get("window_dpi", 0) > 0)
        screen_ok = bool(ins_data.get("screen", {}).get("width", 0) > 0)
        inspect_pass = (rc_ins == 0 and ins_data.get("status") == "PASS" and not missing_ids and shot_ok and dpi_ok and screen_ok)
        if not inspect_pass:
            errors.append(f"inspect failed: rc={rc_ins}, missing_ids={missing_ids}, shot_ok={shot_ok}, err={ins_err}")
        checks["inspect_and_dpi"] = {
            "status": "PASS" if inspect_pass else "FAIL",
            "pid": pid1,
            "window_title": ins_data.get("window_title"),
            "element_count": ins_data.get("element_count", 0),
            "required_ids_found": sorted(required_ids - set(missing_ids)),
            "missing_ids": missing_ids,
            "screen": ins_data.get("screen"),
            "dpi": ins_data.get("dpi"),
            "screenshot": ins_data.get("screenshot"),
        }

        # 2. PQA-03: Hide preview and restore preview via UI Automation InvokePattern
        rc_hide, hide_data, hide_err = run_uia_driver(
            "click-and-verify",
            pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_hide.json",
            extra_args=[
                "-AutomationId", "btnTogglePreview",
                "-VerifyAutomationId", "lblPreviewState",
                "-ExpectedTextContains", "Hidden",
                "-ScreenshotPrefix", "pqa03_hide",
            ],
        )
        # Verify restore button stays visible & enabled after hiding preview
        restore_accessible = bool(
            hide_data.get("after", {}).get("target_enabled") is True
            and hide_data.get("after", {}).get("target_offscreen") is False
            and "Restore" in str(hide_data.get("after", {}).get("target_name", ""))
        )

        rc_rest, rest_data, rest_err = run_uia_driver(
            "click-and-verify",
            pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "pqa03_restore.json",
            extra_args=[
                "-AutomationId", "btnTogglePreview",
                "-VerifyAutomationId", "lblPreviewState",
                "-ExpectedTextContains", "Visible",
                "-ScreenshotPrefix", "pqa03_restore",
            ],
        )
        pqa03_pass = (
            rc_hide == 0
            and hide_data.get("verified") is True
            and restore_accessible
            and rc_rest == 0
            and rest_data.get("verified") is True
        )
        if not pqa03_pass:
            errors.append(f"PQA-03 failed: hide_rc={rc_hide}, restore_accessible={restore_accessible}, rest_rc={rc_rest}, err={hide_err or rest_err}")
        checks["pqa03_preview_hide_restore"] = {
            "status": "PASS" if pqa03_pass else "FAIL",
            "hide": {
                "verified": hide_data.get("verified"),
                "before": hide_data.get("before"),
                "after": hide_data.get("after"),
                "restore_button_accessible": restore_accessible,
            },
            "restore": {
                "verified": rest_data.get("verified"),
                "before": rest_data.get("before"),
                "after": rest_data.get("after"),
            },
        }

        # 3a. PQA-02: Normal input/UI latency (<350ms)
        rc_norm, norm_data, norm_err = run_uia_driver(
            "probe-latency",
            pid1,
            json_out=ui_dir / "pqa02_normal_latency.json",
            extra_args=["-DurationMs", "1500", "-IntervalMs", "50"],
        )
        norm_max = float(norm_data.get("max_latency_ms", 9999.0))
        norm_p95 = float(norm_data.get("p95_latency_ms", 9999.0))
        norm_pass = (
            rc_norm == 0
            and norm_data.get("process_alive") is True
            and int(norm_data.get("sample_count", 0)) >= 10
            and norm_max < 350.0
            and int(norm_data.get("stalls_over_350ms", 1)) == 0
        )
        if not norm_pass:
            errors.append(f"PQA-02 normal latency failed: max={norm_max}ms, samples={norm_data.get('sample_count')}, err={norm_err}")
        checks["pqa02_normal_latency"] = {
            "status": "PASS" if norm_pass else "FAIL",
            "sample_count": norm_data.get("sample_count", 0),
            "min_latency_ms": norm_data.get("min_latency_ms"),
            "median_latency_ms": norm_data.get("median_latency_ms"),
            "p95_latency_ms": norm_p95,
            "max_latency_ms": norm_max,
            "stalls_over_350ms": norm_data.get("stalls_over_350ms"),
            "stalls_over_600ms": norm_data.get("stalls_over_600ms"),
            "process_alive": norm_data.get("process_alive"),
        }

        # 3b. PQA-02 sensitivity test: trigger 700ms UI thread stall during external probe
        sens_json = ui_dir / "pqa02_stall_sensitivity.json"
        probe_proc = spawn_uia_driver(
            "probe-latency",
            pid1,
            json_out=sens_json,
            extra_args=["-DurationMs", "6000", "-IntervalMs", "50"],
        )
        try:
            time.sleep(0.35)
            rc_stall, stall_click_data, stall_click_err = run_uia_driver(
                "click-and-verify",
                pid1,
                out_dir=ui_dir,
                json_out=ui_dir / "pqa02_trigger_stall_click.json",
                extra_args=[
                    "-AutomationId", "btnTriggerStall",
                    "-VerifyAutomationId", "lblStallStatus",
                    "-ExpectedTextContains", "Stalls: 1",
                    "-ScreenshotPrefix", "pqa02_stall",
                ],
            )
            probe_out, probe_err = probe_proc.communicate(timeout=30)
            rc_sens = probe_proc.returncode
        finally:
            if probe_proc.poll() is None:
                terminate_process_cleanly(probe_proc)

        sens_data: dict[str, Any] = {}
        if sens_json.exists():
            sens_data = json.loads(sens_json.read_text(encoding="utf-8-sig"))
        elif probe_out.strip():
            try:
                sens_data = json.loads(probe_out.strip())
            except Exception:
                sens_data = {}

        sens_max = float(sens_data.get("max_latency_ms", 0.0))
        sens_p95 = float(sens_data.get("p95_latency_ms", 0.0))
        sens_stalls_600 = int(sens_data.get("stalls_over_600ms", 0))
        sens_pass = (
            rc_sens == 0
            and rc_stall == 0
            and stall_click_data.get("verified") is True
            and sens_data.get("process_alive") is True
            and sens_max >= 600.0
            and sens_stalls_600 >= 1
        )
        if not sens_pass:
            errors.append(
                f"PQA-02 stall sensitivity failed: sens_max={sens_max}ms, stalls>=600={sens_stalls_600}, "
                f"rc_sens={rc_sens}, rc_stall={rc_stall}, err={stall_click_err or probe_err}"
            )
        checks["pqa02_stall_sensitivity"] = {
            "status": "PASS" if sens_pass else "FAIL",
            "injected_stall_ms": 700,
            "sample_count": sens_data.get("sample_count", 0),
            "p95_latency_ms": sens_p95,
            "max_latency_ms": sens_max,
            "stalls_over_350ms": sens_data.get("stalls_over_350ms"),
            "stalls_over_600ms": sens_stalls_600,
            "process_alive": sens_data.get("process_alive"),
            "click_verified": stall_click_data.get("verified"),
        }

        # 4. Process restart check: cleanly terminate first PID, relaunch fresh PID, verify clean state
        term1 = terminate_process_cleanly(proc1)
        proc1 = None

        ready2 = ui_dir / "fixture_ready_2.json"
        proc2 = launch_synthetic_fixture(ready2, stall_ms=700)
        pid2 = proc2.pid

        rc_ins2, ins2_data, ins2_err = run_uia_driver(
            "inspect",
            pid2,
            out_dir=ui_dir,
            json_out=ui_dir / "inspect_restarted.json",
        )
        preview_lbl_clean = False
        stall_lbl_clean = False
        for el in ins2_data.get("elements", []):
            if not isinstance(el, dict):
                continue
            if el.get("AutomationId") == "lblPreviewState" and "Visible" in str(el.get("Name", "")):
                preview_lbl_clean = True
            if el.get("AutomationId") == "lblStallStatus" and "Stalls: 0" in str(el.get("Name", "")):
                stall_lbl_clean = True

        restart_pass = (
            term1.get("terminated") is True
            and pid2 != pid1
            and rc_ins2 == 0
            and preview_lbl_clean
            and stall_lbl_clean
        )
        if not restart_pass:
            errors.append(
                f"restart check failed: pid1={pid1}, pid2={pid2}, rc_ins2={rc_ins2}, "
                f"preview_clean={preview_lbl_clean}, stall_clean={stall_lbl_clean}, err={ins2_err}"
            )
        checks["process_restart"] = {
            "status": "PASS" if restart_pass else "FAIL",
            "first_pid": pid1,
            "second_pid": pid2,
            "first_termination": term1,
            "clean_preview_state": preview_lbl_clean,
            "clean_stall_state": stall_lbl_clean,
        }
    except Exception as exc:
        errors.append(f"unhandled exception: {exc}")
    finally:
        terminate_process_cleanly(proc1)
        terminate_process_cleanly(proc2)

    all_pass = (
        not errors
        and len(checks) == 5
        and all(c.get("status") == "PASS" for c in checks.values())
    )
    report = {
        "schema_version": 1,
        "mode": "self-test",
        "status": "PASS" if all_pass else "FAIL",
        "started_at_utc": started_utc,
        "finished_at_utc": utc_now(),
        "checks": checks,
        "screenshots": collect_screenshots_meta(ui_dir),
        "errors": errors,
    }
    report_path = ui_dir / "gui_pqa_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    return (0 if all_pass else 1), report


def resolve_ai_engineer_exe(exe_arg: str | None, build_dir_arg: str | None) -> tuple[Path | None, list[str]]:
    candidates: list[Path] = []
    if exe_arg:
        candidates.append(Path(exe_arg))
    if build_dir_arg:
        candidates.append(Path(build_dir_arg) / "bin" / "Release" / "AiEngineer.exe")
    candidates.append(REPO_ROOT / "build_cmake" / "bin" / "Release" / "AiEngineer.exe")

    searched = [str(p) for p in candidates]
    for p in candidates:
        if p.is_file():
            return p.resolve(), searched
    return None, searched


def run_live_exe(exe_path: Path, out_dir: Path) -> tuple[int, dict[str, Any]]:
    ui_dir = out_dir / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)
    profile_dir = out_dir / "isolated_profile"
    appdata = profile_dir / "AppData" / "Roaming"
    localappdata = profile_dir / "AppData" / "Local"
    telemetry_path = out_dir / "telemetry" / "runtime_telemetry.jsonl"
    appdata.mkdir(parents=True, exist_ok=True)
    localappdata.mkdir(parents=True, exist_ok=True)
    telemetry_path.parent.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env["APPDATA"] = str(appdata)
    env["LOCALAPPDATA"] = str(localappdata)
    env["AICORE_TELEMETRY_PATH"] = str(telemetry_path)

    started_utc = utc_now()
    checks: dict[str, Any] = {}
    errors: list[str] = []
    proc1: subprocess.Popen[Any] | None = None
    proc2: subprocess.Popen[Any] | None = None

    try:
        proc1 = subprocess.Popen([str(exe_path)], env=env)
        pid1 = proc1.pid

        rc_ins, ins_data, ins_err = run_uia_driver(
            "inspect",
            pid1,
            out_dir=ui_dir,
            json_out=ui_dir / "live_inspect_initial.json",
            timeout_ms=20000,
        )
        ins_pass = rc_ins == 0 and ins_data.get("status") == "PASS" and int(ins_data.get("element_count", 0)) > 0
        if not ins_pass:
            errors.append(f"live inspect failed: rc={rc_ins}, err={ins_err}")
        checks["live_inspect"] = {
            "status": "PASS" if ins_pass else "FAIL",
            "pid": pid1,
            "window_title": ins_data.get("window_title"),
            "element_count": ins_data.get("element_count", 0),
            "screen": ins_data.get("screen"),
            "dpi": ins_data.get("dpi"),
            "screenshot": ins_data.get("screenshot"),
        }

        rc_lat, lat_data, lat_err = run_uia_driver(
            "probe-latency",
            pid1,
            json_out=ui_dir / "live_probe_latency.json",
            extra_args=["-DurationMs", "2000", "-IntervalMs", "50"],
        )
        lat_max = float(lat_data.get("max_latency_ms", 9999.0))
        lat_pass = rc_lat == 0 and lat_data.get("process_alive") is True and lat_max < 350.0
        if not lat_pass:
            errors.append(f"live probe-latency failed: max={lat_max}ms, err={lat_err}")
        checks["live_probe_latency"] = {
            "status": "PASS" if lat_pass else "FAIL",
            "sample_count": lat_data.get("sample_count", 0),
            "p95_latency_ms": lat_data.get("p95_latency_ms"),
            "max_latency_ms": lat_max,
            "stalls_over_350ms": lat_data.get("stalls_over_350ms"),
            "stalls_over_600ms": lat_data.get("stalls_over_600ms"),
            "process_alive": lat_data.get("process_alive"),
        }

        term1 = terminate_process_cleanly(proc1)
        proc1 = None

        proc2 = subprocess.Popen([str(exe_path)], env=env)
        pid2 = proc2.pid
        rc_ins2, ins2_data, ins2_err = run_uia_driver(
            "inspect",
            pid2,
            out_dir=ui_dir,
            json_out=ui_dir / "live_inspect_restarted.json",
            timeout_ms=20000,
        )
        restart_pass = term1.get("terminated") is True and pid2 != pid1 and rc_ins2 == 0 and ins2_data.get("status") == "PASS"
        if not restart_pass:
            errors.append(f"live restart failed: rc={rc_ins2}, err={ins2_err}")
        checks["live_restart"] = {
            "status": "PASS" if restart_pass else "FAIL",
            "first_pid": pid1,
            "second_pid": pid2,
            "first_termination": term1,
            "window_title": ins2_data.get("window_title"),
        }
    except Exception as exc:
        errors.append(f"unhandled exception: {exc}")
    finally:
        terminate_process_cleanly(proc1)
        terminate_process_cleanly(proc2)

    all_pass = not errors and all(c.get("status") == "PASS" for c in checks.values())
    report = {
        "schema_version": 1,
        "mode": "live-exe",
        "status": "PASS" if all_pass else "FAIL",
        "exe_path": str(exe_path),
        "exe_sha256": sha256_file(exe_path),
        "isolated_profile": str(profile_dir),
        "telemetry_path": str(telemetry_path),
        "started_at_utc": started_utc,
        "finished_at_utc": utc_now(),
        "checks": checks,
        "screenshots": collect_screenshots_meta(ui_dir),
        "errors": errors,
    }
    report_path = ui_dir / "gui_pqa_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    return (0 if all_pass else 1), report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="W7-2 External Windows GUI PQA Runner")
    parser.add_argument("--out-dir", required=True, help="Output directory for UI evidence and report")
    parser.add_argument("--build-dir", default="", help="Optional CMake build directory containing bin/Release/AiEngineer.exe")
    parser.add_argument("--exe", default="", help="Optional explicit path to AiEngineer.exe")
    parser.add_argument("--self-test", action="store_true", help="Run synthetic WinForms fixture self-test")
    args = parser.parse_args(argv)

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    if args.self_test:
        rc, report = run_self_test(out_dir)
        norm = report.get("checks", {}).get("pqa02_normal_latency", {})
        sens = report.get("checks", {}).get("pqa02_stall_sensitivity", {})
        print(
            f"GUI_SELFTEST {report['status']}: "
            f"normal_max={norm.get('max_latency_ms')}ms (p95={norm.get('p95_latency_ms')}ms), "
            f"stall_max={sens.get('max_latency_ms')}ms (stalls>=600ms={sens.get('stalls_over_600ms')}), "
            f"report={out_dir / 'ui' / 'gui_pqa_report.json'}"
        )
        return rc

    exe_path, searched = resolve_ai_engineer_exe(args.exe or None, args.build_dir or None)
    if exe_path is None:
        selftest_dir = out_dir / "ui" / "harness_selftest"
        st_rc, st_report = run_self_test(selftest_dir)
        ui_dir = out_dir / "ui"
        ui_dir.mkdir(parents=True, exist_ok=True)
        blocked_report = {
            "schema_version": 1,
            "mode": "live-exe-blocked",
            "status": "BLOCKED" if st_rc == 0 else "FAIL",
            "reason": "AiEngineer.exe not found; external GUI controller self-test verified separately",
            "target_exe_found": False,
            "searched_paths": searched,
            "harness_selftest_status": st_report.get("status"),
            "harness_selftest_report": str(selftest_dir / "ui" / "gui_pqa_report.json"),
            "finished_at_utc": utc_now(),
        }
        (ui_dir / "gui_pqa_report.json").write_text(
            json.dumps(blocked_report, indent=2, ensure_ascii=False), encoding="utf-8"
        )
        if st_rc != 0:
            print(f"FAIL: AiEngineer.exe missing AND harness self-test failed ({st_report.get('errors')})")
            return 1
        print(
            "BLOCKED: AiEngineer.exe not found (searched: "
            + ", ".join(searched)
            + "); external GUI harness self-test PASS"
        )
        return 2

    rc, report = run_live_exe(exe_path, out_dir)
    print(f"GUI_LIVE {report['status']}: exe={exe_path}, report={out_dir / 'ui' / 'gui_pqa_report.json'}")
    return rc


if __name__ == "__main__":
    sys.exit(main())
