#!/usr/bin/env python3
"""W7-2: External Windows GUI PQA Runner & Synthetic UI Harness.

CLI contract (backwards-compatible with tools/verify_product.ps1):
  --out-dir <path>              (required)
  --build-dir <path>            (optional; accepts build root OR bin/Release)
  --exe <path>                  (optional; explicit AiEngineer.exe path)
  --qt-bin <path>               (optional; Qt DLL bin dir prepended to PATH)
  --dwg-core <path>             (optional; explicit AiDwgCore.exe path)
  --smoke-test                  (optional; run AiEngineer.exe --smoke-test, HKCU-isolated)
  --local-pilot                 (optional; pass --local-pilot & AICORE_LOCAL_PILOT=1)
  --skip-first-run              (optional; set AICORE_SKIP_FIRST_RUN=1)
  --allow-real-hkcu             (optional; allow non-smoke-test launch when HKCU key exists)
  --no-loopback                 (optional; skip starting local HTTP replay server)
  --window-class <name>         (optional; filter top-level window Win32 class)
  --window-title-contains <s>   (optional; filter top-level window title substring)
  --self-test                   (optional; run synthetic WinForms fixture self-test)

Exit codes:
  0 = PASS
  2 = BLOCKED (e.g., AiEngineer.exe missing, or HKCU isolation guard blocked unsafe run)
  1 = FAIL
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import platform
import subprocess
import sys
import time
import uuid
from pathlib import Path
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
UIA_DRIVER_PS1 = SCRIPT_DIR / "uia_driver.ps1"
SYNTHETIC_FIXTURE_PS1 = SCRIPT_DIR / "synthetic_ui_fixture.ps1"

DEFAULT_QT_BIN_CANDIDATES = (
    Path("C:/Qt/6.10.1/msvc2022_64/bin"),
    Path("C:/Qt/6.9.1/msvc2022_64/bin"),
)
HKCU_AICORE_SUBKEY = r"Software\AiCore\AiAssistant"

if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))


def utc_now() -> str:
    return dt.datetime.now(dt.timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def git_info(repo: Path) -> dict[str, Any]:
    sha = "unknown"
    branch = "unknown"
    dirty = False
    try:
        sha = subprocess.check_output(
            ["git", "-C", str(repo), "rev-parse", "--short", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        branch = subprocess.check_output(
            ["git", "-C", str(repo), "rev-parse", "--abbrev-ref", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        dirty = bool(
            subprocess.check_output(
                ["git", "-C", str(repo), "status", "--short"],
                text=True,
                stderr=subprocess.DEVNULL,
            ).strip()
        )
    except Exception:
        pass
    return {"aicore_sha": sha, "aicore_branch": branch, "aicore_dirty": dirty}


def hkcu_aicore_exists() -> bool:
    """Read-only check whether the current Windows user already has HKCU\\Software\\AiCore\\AiAssistant."""
    if os.name != "nt":
        return False
    try:
        import winreg

        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, HKCU_AICORE_SUBKEY, 0, winreg.KEY_READ):
            return True
    except FileNotFoundError:
        return False
    except OSError:
        return False


class TimelineWriter:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._t0 = time.monotonic()
        self._seq = 0
        self.path.write_text("", encoding="utf-8")

    def emit(self, source: str, kind: str, **fields: Any) -> None:
        self._seq += 1
        rec = {
            "seq": self._seq,
            "utc": utc_now(),
            "monotonic_ms": int((time.monotonic() - self._t0) * 1000),
            "source": source,
            "kind": kind,
            **fields,
        }
        with self.path.open("a", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(rec, ensure_ascii=False) + "\n")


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
    target_pid: int = 0,
    *,
    out_dir: Path | None = None,
    json_out: Path | None = None,
    timeout_ms: int = 15000,
    extra_args: list[str] | None = None,
    env: dict[str, str] | None = None,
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
        "-TimeoutMs",
        str(timeout_ms),
    ]
    if target_pid > 0:
        cmd.extend(["-TargetPid", str(target_pid)])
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
        env=env,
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


def qt_version_from_bin(qt_bin: Path | None) -> str:
    if qt_bin is None:
        return "unknown"
    # C:/Qt/6.10.1/msvc2022_64/bin -> 6.10.1
    if len(qt_bin.parents) >= 2:
        return qt_bin.parents[1].name
    return qt_bin.name


def write_manifest(
    out_dir: Path,
    run_id: str,
    started_utc: str,
    finished_utc: str,
    *,
    scenario: str,
    seed: int = 20261228,
    artifacts_hashes: dict[str, str] | None = None,
    environment: dict[str, Any] | None = None,
    missing_sources: list[dict[str, str]] | None = None,
) -> Path:
    files: list[dict[str, Any]] = []
    for p in sorted(out_dir.rglob("*")):
        if not p.is_file() or p.name == "manifest.json":
            continue
        rel = p.relative_to(out_dir).as_posix()
        files.append({"rel_path": rel, "sha256": sha256_file(p), "bytes": p.stat().st_size})
    manifest = {
        "schema_version": 1,
        "qa_run_id": run_id,
        "scenario": scenario,
        "seed": seed,
        "repos": {**git_info(REPO_ROOT), "vproject_sha": "unavailable"},
        "artifacts_hashes": artifacts_hashes or {},
        "data_profile": "synthetic",
        "environment": environment or {"os": platform.platform(), "python": sys.version.split()[0]},
        "started_at_utc": started_utc,
        "finished_at_utc": finished_utc,
        "files": files,
        "missing_sources": missing_sources or [],
    }
    manifest_path = out_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return manifest_path


def run_self_test(out_dir: Path) -> tuple[int, dict[str, Any]]:
    ui_dir = out_dir / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)

    started_utc = utc_now()
    checks: dict[str, Any] = {}
    errors: list[str] = []
    proc1: subprocess.Popen[str] | None = None
    proc2: subprocess.Popen[str] | None = None

    try:
        ready1 = ui_dir / "fixture_ready_1.json"
        proc1 = launch_synthetic_fixture(ready1, stall_ms=700)
        pid1 = proc1.pid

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
        inspect_pass = (
            rc_ins == 0
            and ins_data.get("status") == "PASS"
            and not missing_ids
            and shot_ok
            and dpi_ok
            and screen_ok
        )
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
            errors.append(
                f"PQA-03 failed: hide_rc={rc_hide}, restore_accessible={restore_accessible}, "
                f"rest_rc={rc_rest}, err={hide_err or rest_err}"
            )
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
        b = Path(build_dir_arg)
        candidates.append(b / "AiEngineer.exe")
        candidates.append(b / "bin" / "Release" / "AiEngineer.exe")
    candidates.append(REPO_ROOT / "build_cmake" / "bin" / "Release" / "AiEngineer.exe")

    searched = [str(p) for p in candidates]
    for p in candidates:
        if p.is_file():
            return p.resolve(), searched
    return None, searched


def resolve_qt_bin(qt_bin_arg: str | None) -> Path | None:
    if qt_bin_arg:
        p = Path(qt_bin_arg)
        return p.resolve() if p.is_dir() else None
    for cand in DEFAULT_QT_BIN_CANDIDATES:
        if cand.is_dir():
            return cand.resolve()
    return None


def resolve_dwg_core(dwg_core_arg: str | None, exe_path: Path) -> Path | None:
    candidates: list[Path] = []
    if dwg_core_arg:
        candidates.append(Path(dwg_core_arg))
    # Infer sibling build root: <root>/build_cmake/bin/Release/AiEngineer.exe
    for up in (exe_path.parents[3] if len(exe_path.parents) > 3 else None, REPO_ROOT):
        if up is None:
            continue
        candidates.append(up / "dwg_core" / "bin" / "Release" / "net48" / "AiDwgCore.exe")
        candidates.append(up / "dwg_core" / "bin" / "Release" / "AiDwgCore.exe")
    for p in candidates:
        if p.is_file():
            return p.resolve()
    return None


def run_live_exe(
    exe_path: Path,
    out_dir: Path,
    *,
    qt_bin: Path | None = None,
    dwg_core: Path | None = None,
    smoke_test: bool = False,
    local_pilot: bool = False,
    skip_first_run: bool = False,
    allow_real_hkcu: bool = False,
    use_loopback: bool = True,
    window_class: str = "",
    window_title_contains: str = "",
) -> tuple[int, dict[str, Any]]:
    run_id = out_dir.name or ("qa-gui-" + uuid.uuid4().hex[:8])
    ui_dir = out_dir / "ui"
    transport_dir = out_dir / "transport"
    telemetry_path = out_dir / "telemetry" / "flight.jsonl"
    profile_dir = out_dir / "isolated_profile"
    appdata = profile_dir / "AppData" / "Roaming"
    localappdata = profile_dir / "AppData" / "Local"
    tmp_dir = profile_dir / "tmp"
    for d in (ui_dir, transport_dir, telemetry_path.parent, appdata, localappdata, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)

    timeline = TimelineWriter(out_dir / "timeline.jsonl")
    started_utc = utc_now()

    env = os.environ.copy()
    if qt_bin is not None:
        env["PATH"] = str(qt_bin) + os.pathsep + env.get("PATH", "")
    env["APPDATA"] = str(appdata)
    env["LOCALAPPDATA"] = str(localappdata)
    env["USERPROFILE"] = str(profile_dir)
    env["HOME"] = str(profile_dir)
    env["XDG_CONFIG_HOME"] = str(profile_dir / "config")
    env["TMP"] = str(tmp_dir)
    env["TEMP"] = str(tmp_dir)
    env["AICORE_TELEMETRY_PATH"] = str(telemetry_path)
    if dwg_core is not None:
        env["AICORE_DWG_CORE"] = str(dwg_core)
    if skip_first_run:
        env["AICORE_SKIP_FIRST_RUN"] = "1"
    if local_pilot:
        env["AICORE_LOCAL_PILOT"] = "1"
    else:
        env.pop("AICORE_LOCAL_PILOT", None)

    artifacts_hashes: dict[str, str] = {"AiEngineer.exe": sha256_file(exe_path)}
    for sibling in ("AiCore.dll", "AiCoreUi.dll"):
        sp = exe_path.parent / sibling
        if sp.is_file():
            artifacts_hashes[sibling] = sha256_file(sp)
    if dwg_core is not None:
        artifacts_hashes["AiDwgCore.exe"] = sha256_file(dwg_core)

    hkcu_present = hkcu_aicore_exists()
    missing_sources: list[dict[str, str]] = []
    if dwg_core is None:
        missing_sources.append({"source": "AiDwgCore.exe", "reason": "Not found; AICORE_DWG_CORE not set"})

    # Fail closed if non-smoke-test launch would touch an existing user HKCU registry key.
    if not smoke_test and hkcu_present and not allow_real_hkcu:
        reason = (
            f"Safety guard blocked non-smoke-test launch: HKCU\\{HKCU_AICORE_SUBKEY} already exists and "
            "AiEngineer.exe only isolates QSettings via RegOverridePredefKey under --smoke-test. "
            "Re-run with --smoke-test for HKCU-isolated inspection, or pass --allow-real-hkcu only on a "
            "dedicated clean QA account/VM."
        )
        timeline.emit("harness", "hkcu_isolation_guard_blocked", hkcu_key=f"HKCU\\{HKCU_AICORE_SUBKEY}")
        finished_utc = utc_now()
        results_obj = {
            "schema_version": 1,
            "qa_run_id": run_id,
            "overall_status": "BLOCKED",
            "levels": {"Gui": {"status": "BLOCKED", "mandatory": True, "reason": reason, "duration_ms": 0}},
            "checks": [
                {
                    "check_id": sid,
                    "level": "Gui",
                    "expected": desc,
                    "observed": reason,
                    "status": "BLOCKED",
                    "duration_ms": 0,
                    "evidence_refs": ["timeline.jsonl"],
                    "uncovered_levels": ["Live-GUI-Isolated-Profile"],
                }
                for sid, desc in (
                    ("PQA-01", "10-turn DWG revision lineage & preview consistency in live GUI"),
                    ("PQA-02", "Input/UI latency <350ms, watchdog stall detection, and cancel during heavy DWG"),
                    ("PQA-03", "Preview open/hide/restore, chat focus return, and restart persistence"),
                    ("PQA-05", "SSE abort/retry/duplicate/late response recovery and restart in live GUI"),
                )
            ],
        }
        (out_dir / "results.json").write_text(json.dumps(results_obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        report = {
            "schema_version": 1,
            "mode": "live-exe-blocked-hkcu",
            "status": "BLOCKED",
            "reason": reason,
            "exe_path": str(exe_path),
            "hkcu_key_exists": hkcu_present,
            "started_at_utc": started_utc,
            "finished_at_utc": finished_utc,
        }
        (ui_dir / "gui_pqa_report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        write_manifest(
            out_dir,
            run_id,
            started_utc,
            finished_utc,
            scenario="live-exe-blocked-hkcu",
            artifacts_hashes=artifacts_hashes,
            environment={
                "os": platform.platform(),
                "qt_version": qt_version_from_bin(qt_bin),
                "python": sys.version.split()[0],
                "qt_bin": str(qt_bin or ""),
            },
            missing_sources=missing_sources,
        )
        return 2, report

    loopback_srv = None
    if use_loopback:
        from qa.replay.loopback_server import LoopbackReplayServer

        loopback_srv = LoopbackReplayServer(transport_dir=transport_dir)
        loopback_srv.start()
        timeline.emit("loopback", "server_started", base_url=loopback_srv.base_url)

    checks: dict[str, Any] = {}
    pqa_checks: list[dict[str, Any]] = []
    errors: list[str] = []
    proc1: subprocess.Popen[Any] | None = None
    proc2: subprocess.Popen[Any] | None = None
    win_filter_args: list[str] = []
    if window_class:
        win_filter_args.extend(["-WindowClassName", window_class])
    if window_title_contains:
        win_filter_args.extend(["-WindowTitleContains", window_title_contains])

    launch_args_list: list[str] = []
    if smoke_test:
        launch_args_list.append("--smoke-test")
    if local_pilot:
        launch_args_list.append("--local-pilot")
    launch_args_str = " ".join(launch_args_list)

    try:
        if smoke_test:
            # 1. First HKCU-isolated launch-and-inspect
            t0 = time.monotonic()
            timeline.emit("gui", "launch_start", run=1, mode="smoke-test", args=launch_args_str)
            rc_ins, ins_data, ins_err = run_uia_driver(
                "launch-and-inspect",
                out_dir=ui_dir,
                json_out=ui_dir / "live_inspect_initial.json",
                timeout_ms=15000,
                extra_args=[
                    "-LaunchExe", str(exe_path),
                    "-LaunchArgs", launch_args_str,
                    "-SettleMs", "120",
                    "-ScreenshotPrefix", "live_smoke_1",
                    *win_filter_args,
                ],
                env=env,
            )
            dur1 = int((time.monotonic() - t0) * 1000)
            pid1 = ins_data.get("pid")
            shot1 = ins_data.get("screenshot") or {}
            ins_pass = (
                rc_ins == 0
                and ins_data.get("status") == "PASS"
                and ins_data.get("natural_exit") is True
                and ins_data.get("exit_code") == 0
                and bool(shot1)
                and shot1.get("blank_detected") is False
            )
            timeline.emit(
                "gui",
                "launch_inspect_done",
                run=1,
                pid=pid1,
                status="PASS" if ins_pass else "FAIL",
                element_count=ins_data.get("element_count", 0),
                first_window_ms=ins_data.get("first_window_ms"),
                exit_code=ins_data.get("exit_code"),
                screenshot_non_black_pct=shot1.get("non_black_pct"),
            )
            if not ins_pass:
                errors.append(f"smoke launch-and-inspect #1 failed: rc={rc_ins}, err={ins_err or ins_data.get('error')}")
            checks["live_smoke_inspect"] = {
                "status": "PASS" if ins_pass else "FAIL",
                "pid": pid1,
                "window_title": ins_data.get("window_title"),
                "window_class": ins_data.get("window_class"),
                "windows_seen": ins_data.get("windows_seen"),
                "first_window_ms": ins_data.get("first_window_ms"),
                "element_count": ins_data.get("element_count", 0),
                "natural_exit": ins_data.get("natural_exit"),
                "exit_code": ins_data.get("exit_code"),
                "screen": ins_data.get("screen"),
                "dpi": ins_data.get("dpi"),
                "screenshot": shot1,
                "duration_ms": dur1,
            }

            # 2. Second HKCU-isolated process restart verification
            t1 = time.monotonic()
            timeline.emit("gui", "launch_start", run=2, mode="smoke-test", args=launch_args_str)
            rc_ins2, ins2_data, ins2_err = run_uia_driver(
                "launch-and-inspect",
                out_dir=ui_dir,
                json_out=ui_dir / "live_inspect_restarted.json",
                timeout_ms=15000,
                extra_args=[
                    "-LaunchExe", str(exe_path),
                    "-LaunchArgs", launch_args_str,
                    "-SettleMs", "0",
                    "-UiaFirst",
                    "-ScreenshotPrefix", "live_smoke_2",
                    *win_filter_args,
                ],
                env=env,
            )
            dur2 = int((time.monotonic() - t1) * 1000)
            pid2 = ins2_data.get("pid")
            restart_pass = (
                rc_ins2 == 0
                and ins2_data.get("status") == "PASS"
                and ins2_data.get("natural_exit") is True
                and ins2_data.get("exit_code") == 0
                and pid2 != pid1
                and int(ins2_data.get("element_count", 0)) > 0
            )
            timeline.emit(
                "gui",
                "launch_inspect_done",
                run=2,
                pid=pid2,
                status="PASS" if restart_pass else "FAIL",
                element_count=ins2_data.get("element_count", 0),
                first_window_ms=ins2_data.get("first_window_ms"),
                exit_code=ins2_data.get("exit_code"),
            )
            if not restart_pass:
                errors.append(f"smoke restart #2 failed: rc={rc_ins2}, err={ins2_err or ins2_data.get('error')}")
            checks["live_smoke_restart"] = {
                "status": "PASS" if restart_pass else "FAIL",
                "first_pid": pid1,
                "second_pid": pid2,
                "window_title": ins2_data.get("window_title"),
                "element_count": ins2_data.get("element_count", 0),
                "natural_exit": ins2_data.get("natural_exit"),
                "exit_code": ins2_data.get("exit_code"),
                "screenshot": ins2_data.get("screenshot"),
                "duration_ms": dur2,
            }

            pqa_checks.extend([
                {
                    "check_id": "LIVE-STARTUP-UIA",
                    "level": "Gui",
                    "expected": "AiEngineer.exe --smoke-test launches cleanly with isolated HKCU, exposes UIA tree, and exits 0",
                    "observed": f"pid={pid1}, elements={ins_data.get('element_count', 0)}, exit={ins_data.get('exit_code')}, non_black={shot1.get('non_black_pct')}%",
                    "status": "PASS" if ins_pass else "FAIL",
                    "duration_ms": dur1,
                    "evidence_refs": ["ui/live_inspect_initial.json", "timeline.jsonl"],
                    "uncovered_levels": ["Interactive-MultiTurn-Live-Session"],
                },
                {
                    "check_id": "LIVE-RESTART-UIA",
                    "level": "Gui",
                    "expected": "Second isolated AiEngineer.exe --smoke-test process starts cleanly with distinct PID and exits 0",
                    "observed": f"pid1={pid1}, pid2={pid2}, elements={ins2_data.get('element_count', 0)}, exit={ins2_data.get('exit_code')}",
                    "status": "PASS" if restart_pass else "FAIL",
                    "duration_ms": dur2,
                    "evidence_refs": ["ui/live_inspect_restarted.json", "timeline.jsonl"],
                    "uncovered_levels": ["Session-State-Persistence-Across-Restart"],
                },
                {
                    "check_id": "PQA-01",
                    "level": "Gui",
                    "expected": "10-turn DWG revision lineage & preview consistency in live GUI",
                    "observed": "BLOCKED: AiEngineer.exe lacks non-smoke-test HKCU/QSettings isolation flag (--smoke-test closes in 350ms)",
                    "status": "BLOCKED",
                    "duration_ms": 0,
                    "evidence_refs": ["timeline.jsonl"],
                    "uncovered_levels": ["Live-GUI-10-Turn-DWG"],
                },
                {
                    "check_id": "PQA-02",
                    "level": "Gui",
                    "expected": "Input/UI latency <350ms, watchdog stall detection, and cancel during heavy DWG",
                    "observed": "BLOCKED: --smoke-test exits in 350ms and AiRuntimeTelemetry::startGuiWatchdog() is never called in app/src production code",
                    "status": "BLOCKED",
                    "duration_ms": 0,
                    "evidence_refs": ["timeline.jsonl"],
                    "uncovered_levels": ["Live-GUI-Latency-Probe", "Production-GUI-Watchdog"],
                },
                {
                    "check_id": "PQA-03",
                    "level": "Gui",
                    "expected": "Preview open/hide/restore, chat focus return, and restart persistence",
                    "observed": "BLOCKED: --smoke-test exits in 350ms before interactive preview toggle & restart persistence can execute",
                    "status": "BLOCKED",
                    "duration_ms": 0,
                    "evidence_refs": ["ui/live_inspect_initial.json"],
                    "uncovered_levels": ["Live-GUI-Preview-Hide-Restore"],
                },
                {
                    "check_id": "PQA-05",
                    "level": "Gui",
                    "expected": "SSE abort/retry/duplicate/late response recovery and restart in live GUI",
                    "observed": "BLOCKED: requires interactive isolated provider profile configured against loopback replay server",
                    "status": "BLOCKED",
                    "duration_ms": 0,
                    "evidence_refs": ["transport/summary.json"] if use_loopback else ["timeline.jsonl"],
                    "uncovered_levels": ["Live-GUI-Loopback-SSE-Faults"],
                },
            ])
        else:
            # Non-smoke-test live launch (clean QA account/VM or explicit --allow-real-hkcu)
            timeline.emit("gui", "launch_start", run=1, mode="live-exe", args=launch_args_str)
            proc1 = subprocess.Popen([str(exe_path), *launch_args_list], env=env)
            pid1 = proc1.pid

            rc_ins, ins_data, ins_err = run_uia_driver(
                "inspect",
                pid1,
                out_dir=ui_dir,
                json_out=ui_dir / "live_inspect_initial.json",
                timeout_ms=20000,
                extra_args=win_filter_args,
            )
            ins_pass = rc_ins == 0 and ins_data.get("status") == "PASS" and int(ins_data.get("element_count", 0)) > 0
            timeline.emit("gui", "inspect_done", run=1, pid=pid1, status="PASS" if ins_pass else "FAIL", element_count=ins_data.get("element_count", 0))
            if not ins_pass:
                errors.append(f"live inspect failed: rc={rc_ins}, err={ins_err}")
            checks["live_inspect"] = {
                "status": "PASS" if ins_pass else "FAIL",
                "pid": pid1,
                "window_title": ins_data.get("window_title"),
                "window_class": ins_data.get("window_class"),
                "windows_seen": ins_data.get("windows_seen"),
                "element_count": ins_data.get("element_count", 0),
                "screen": ins_data.get("screen"),
                "dpi": ins_data.get("dpi"),
                "screenshot": ins_data.get("screenshot"),
            }

            rc_lat, lat_data, lat_err = run_uia_driver(
                "probe-latency",
                pid1,
                json_out=ui_dir / "live_probe_latency.json",
                extra_args=["-DurationMs", "2000", "-IntervalMs", "50", *win_filter_args],
            )
            lat_max = float(lat_data.get("max_latency_ms", 9999.0))
            lat_pass = rc_lat == 0 and lat_data.get("process_alive") is True and lat_max < 350.0
            timeline.emit("gui", "latency_probe_done", pid=pid1, status="PASS" if lat_pass else "FAIL", max_latency_ms=lat_max, p95_latency_ms=lat_data.get("p95_latency_ms"))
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
            timeline.emit("gui", "process_terminated", run=1, pid=pid1, result=term1)

            proc2 = subprocess.Popen([str(exe_path), *launch_args_list], env=env)
            pid2 = proc2.pid
            timeline.emit("gui", "launch_start", run=2, mode="live-exe", pid=pid2)
            rc_ins2, ins2_data, ins2_err = run_uia_driver(
                "inspect",
                pid2,
                out_dir=ui_dir,
                json_out=ui_dir / "live_inspect_restarted.json",
                timeout_ms=20000,
                extra_args=win_filter_args,
            )
            restart_pass = term1.get("terminated") is True and pid2 != pid1 and rc_ins2 == 0 and ins2_data.get("status") == "PASS"
            timeline.emit("gui", "inspect_done", run=2, pid=pid2, status="PASS" if restart_pass else "FAIL", element_count=ins2_data.get("element_count", 0))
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
        timeline.emit("harness", "exception", error=str(exc))
    finally:
        terminate_process_cleanly(proc1)
        terminate_process_cleanly(proc2)
        if loopback_srv is not None:
            loopback_srv.stop()
            timeline.emit("loopback", "server_stopped")

    telemetry_present = telemetry_path.exists() and telemetry_path.stat().st_size > 0
    if not telemetry_present:
        missing_sources.append({
            "source": "telemetry/flight.jsonl",
            "reason": "No telemetry events written during run (startGuiWatchdog is not invoked in production app/src)",
        })

    all_pass = not errors and bool(checks) and all(c.get("status") == "PASS" for c in checks.values())
    finished_utc = utc_now()
    mode_label = "live-exe-smoke" if smoke_test else "live-exe"
    report = {
        "schema_version": 1,
        "mode": mode_label,
        "status": "PASS" if all_pass else "FAIL",
        "exe_path": str(exe_path),
        "exe_sha256": sha256_file(exe_path),
        "qt_bin": str(qt_bin) if qt_bin else "",
        "dwg_core": str(dwg_core) if dwg_core else "",
        "isolated_profile": str(profile_dir),
        "telemetry_path": str(telemetry_path),
        "telemetry_written": telemetry_present,
        "hkcu_isolated": bool(smoke_test or not hkcu_present),
        "started_at_utc": started_utc,
        "finished_at_utc": finished_utc,
        "checks": checks,
        "screenshots": collect_screenshots_meta(ui_dir),
        "errors": errors,
    }
    (ui_dir / "gui_pqa_report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    overall_status = "FAIL" if not all_pass else ("INCOMPLETE" if missing_sources else "PASS")
    results_obj = {
        "schema_version": 1,
        "qa_run_id": run_id,
        "overall_status": overall_status,
        "levels": {
            "Gui": {
                "status": "PASS" if all_pass else "FAIL",
                "mandatory": True,
                "reason": f"{mode_label} checks: {sum(1 for c in checks.values() if c.get('status') == 'PASS')}/{len(checks)} PASS",
                "duration_ms": sum(int(c.get("duration_ms", 0)) for c in checks.values()),
            }
        },
        "checks": pqa_checks,
    }
    (out_dir / "results.json").write_text(json.dumps(results_obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    env_meta = {
        "os": platform.platform(),
        "qt_version": qt_version_from_bin(qt_bin),
        "python": sys.version.split()[0],
        "qt_bin": str(qt_bin) if qt_bin else "",
        "dwg_core": str(dwg_core) if dwg_core else "",
        "smoke_test": smoke_test,
        "local_pilot": local_pilot,
        "skip_first_run": skip_first_run,
        "hkcu_present_on_host": hkcu_present,
    }
    write_manifest(
        out_dir,
        run_id,
        started_utc,
        finished_utc,
        scenario=mode_label,
        artifacts_hashes=artifacts_hashes,
        environment=env_meta,
        missing_sources=missing_sources,
    )
    return (0 if all_pass else 1), report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="W7-2 External Windows GUI PQA Runner")
    parser.add_argument("--out-dir", required=True, help="Output directory for UI evidence and report")
    parser.add_argument("--build-dir", default="", help="Optional CMake build root OR bin/Release directory")
    parser.add_argument("--exe", default="", help="Optional explicit path to AiEngineer.exe")
    parser.add_argument("--qt-bin", default="", help="Optional Qt bin dir prepended to PATH")
    parser.add_argument("--dwg-core", default="", help="Optional path to AiDwgCore.exe (AICORE_DWG_CORE)")
    parser.add_argument("--smoke-test", action="store_true", help="Launch AiEngineer.exe --smoke-test (HKCU-isolated)")
    parser.add_argument("--local-pilot", action="store_true", help="Launch with --local-pilot and AICORE_LOCAL_PILOT=1")
    parser.add_argument("--skip-first-run", action="store_true", help="Set AICORE_SKIP_FIRST_RUN=1")
    parser.add_argument("--allow-real-hkcu", action="store_true", help="Allow non-smoke-test launch when HKCU\\Software\\AiCore\\AiAssistant exists")
    parser.add_argument("--no-loopback", action="store_true", help="Skip starting local loopback HTTP replay server")
    parser.add_argument("--window-class", default="", help="Optional Win32 window class filter")
    parser.add_argument("--window-title-contains", default="", help="Optional window title substring filter")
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

    qt_bin = resolve_qt_bin(args.qt_bin or None)
    dwg_core = resolve_dwg_core(args.dwg_core or None, exe_path)
    rc, report = run_live_exe(
        exe_path,
        out_dir,
        qt_bin=qt_bin,
        dwg_core=dwg_core,
        smoke_test=args.smoke_test,
        local_pilot=args.local_pilot,
        skip_first_run=args.skip_first_run,
        allow_real_hkcu=args.allow_real_hkcu,
        use_loopback=not args.no_loopback,
        window_class=args.window_class,
        window_title_contains=args.window_title_contains,
    )
    print(f"GUI_LIVE {report['status']}: mode={report.get('mode')}, exe={exe_path}, report={out_dir / 'ui' / 'gui_pqa_report.json'}")
    return rc


if __name__ == "__main__":
    sys.exit(main())
