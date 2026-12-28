#!/usr/bin/env python3
"""
W7-4-01 · Evidence Packager, Integrity Validator, Timeline Normalizer & Run Comparator.

Pure Python 3 stdlib (zero external dependencies).
Builds and validates evidence run directories conforming to:
  - qa/contracts/qa_manifest.schema.json
  - qa/contracts/qa_results.schema.json
  - docs/specs/W7_PRODUCT_ACCEPTANCE.md
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

# Ensure repo root is importable for qa.contracts.validate_contracts if needed
_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")

ALLOWED_DATA_PROFILES = {"synthetic", "redacted_export"}
ALLOWED_OVERALL_STATUSES = {"PASS", "FAIL", "INCOMPLETE", "BLOCKED"}
ALLOWED_ITEM_STATUSES = {"PASS", "FAIL", "NOT RUN", "BLOCKED"}

# Forbidden secret / credential markers that must never appear in exported bundles
FORBIDDEN_SECRET_PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    ("openai_api_key", re.compile(r"\bsk-[A-Za-z0-9_-]{20,}\b")),
    ("google_api_key", re.compile(r"\bAIza[0-9A-Za-z_-]{25,}\b")),
    ("github_pat", re.compile(r"\bgh[pousr]_[A-Za-z0-9]{20,}\b")),
    ("private_key_block", re.compile(r"-----BEGIN (?:RSA |EC |DSA |OPENSSH )?PRIVATE KEY-----")),
    ("bearer_token", re.compile(r"\bBearer\s+[A-Za-z0-9._-]{24,}\b")),
    ("env_secret_assignment", re.compile(
        r"\b(?:OPENAI_API_KEY|ANTHROPIC_API_KEY|GEMINI_API_KEY|AWS_SECRET_ACCESS_KEY|DATABASE_PASSWORD)\s*=\s*\S+"
    )),
]

TEXT_SCAN_EXTENSIONS = {
    ".json", ".jsonl", ".txt", ".log", ".md", ".csv", ".xml", ".yaml", ".yml", ".ini", ".cfg"
}


def sha256_file(path: Path) -> tuple[str, int]:
    """Return (hex_sha256, byte_size) for a file."""
    h = hashlib.sha256()
    size = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def parse_utc_timestamp(ts: str) -> datetime:
    """Parse an ISO-8601 timestamp string and normalize to timezone-aware UTC."""
    if not isinstance(ts, str) or not ts.strip():
        raise ValueError(f"Invalid timestamp: {ts!r}")
    s = ts.strip()
    if s.endswith("Z"):
        s = s[:-1] + "+00:00"
    dt = datetime.fromisoformat(s)
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    else:
        dt = dt.astimezone(timezone.utc)
    return dt


def format_utc_timestamp(dt: datetime) -> str:
    """Format a timezone-aware datetime as canonical UTC ISO-8601 with Z suffix."""
    utc_dt = dt.astimezone(timezone.utc)
    ms = utc_dt.microsecond // 1000
    if ms:
        return utc_dt.strftime("%Y-%m-%dT%H:%M:%S") + f".{ms:03d}Z"
    return utc_dt.strftime("%Y-%m-%dT%H:%M:%SZ")


def is_safe_relative_path(run_dir: Path, rel_path: str) -> bool:
    """Return True iff rel_path is a clean relative path that resolves strictly inside run_dir."""
    if not isinstance(rel_path, str) or not rel_path or "\x00" in rel_path:
        return False
    # Strip optional line/fragment anchor (e.g. timeline.jsonl#L42)
    clean = rel_path.split("#", 1)[0]
    if not clean:
        return False
    # Reject Windows drive letters, UNC paths, leading slashes
    if clean.startswith(("/", "\\")) or re.match(r"^[A-Za-z]:", clean):
        return False
    parts = Path(clean.replace("\\", "/")).parts
    if any(p in ("..", "") for p in parts):
        return False
    try:
        root = run_dir.resolve()
        target = (root / clean).resolve()
        target.relative_to(root)
        return True
    except Exception:
        return False


def scan_for_secrets(run_dir: Path) -> list[dict[str, str]]:
    """Scan text files in run_dir for forbidden secret/credential markers."""
    findings: list[dict[str, str]] = []
    root = run_dir.resolve()
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        if path.suffix.lower() not in TEXT_SCAN_EXTENSIONS:
            continue
        rel = path.relative_to(root).as_posix()
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for rule_name, pattern in FORBIDDEN_SECRET_PATTERNS:
            if pattern.search(text):
                findings.append({"rel_path": rel, "rule": rule_name})
    return findings


def normalize_timeline(
    entries: list[dict[str, Any]],
    clock_skew_threshold_ms: int = 5000,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """
    Normalize timeline entries:
      - Enforce monotonic sequence numbers (seq: 1..N), recording any input seq gaps
      - Normalize utc timestamps to canonical ISO-8601 Z format
      - Detect backward wall-clock jumps and wall-vs-monotonic clock skew
      - Detect process restarts (process_id change or monotonic reset)
    Returns (normalized_entries, stats).
    """
    normalized: list[dict[str, Any]] = []
    clock_skew_events: list[dict[str, Any]] = []
    seq_gaps: list[dict[str, Any]] = []
    restarts: list[dict[str, Any]] = []

    prev_utc: datetime | None = None
    prev_mono_ms: int | None = None
    prev_pid: str | None = None
    prev_input_seq: int | None = None

    for idx, raw in enumerate(entries, start=1):
        entry = dict(raw)
        input_seq = entry.get("seq")
        if isinstance(input_seq, int) and prev_input_seq is not None and input_seq != prev_input_seq + 1:
            seq_gaps.append({
                "at_seq": idx,
                "prev_input_seq": prev_input_seq,
                "input_seq": input_seq,
            })
            entry["seq_gap_before"] = True
        if isinstance(input_seq, int):
            prev_input_seq = input_seq

        entry["seq"] = idx

        # Normalize UTC timestamp
        raw_utc = entry.get("utc") or entry.get("timestamp") or entry.get("occurred_at")
        dt = parse_utc_timestamp(raw_utc)
        entry["utc"] = format_utc_timestamp(dt)

        mono_ms = entry.get("mono_ms")
        pid = entry.get("process_id")

        restarted = False
        if prev_pid is not None and pid is not None and pid != prev_pid:
            restarted = True
        elif (
            isinstance(mono_ms, (int, float))
            and prev_mono_ms is not None
            and mono_ms < prev_mono_ms
        ):
            restarted = True

        if restarted:
            entry["restart_detected"] = True
            restarts.append({"at_seq": idx, "prev_pid": prev_pid, "pid": pid})

        # Clock skew detection
        skew_detected = False
        skew_reason = ""
        if prev_utc is not None:
            wall_delta_ms = int((dt - prev_utc).total_seconds() * 1000)
            if wall_delta_ms < 0:
                skew_detected = True
                skew_reason = f"backward_wall_clock_{wall_delta_ms}ms"
            elif (
                not restarted
                and isinstance(mono_ms, (int, float))
                and prev_mono_ms is not None
            ):
                mono_delta_ms = int(mono_ms - prev_mono_ms)
                drift = abs(wall_delta_ms - mono_delta_ms)
                if drift > clock_skew_threshold_ms:
                    skew_detected = True
                    skew_reason = f"wall_mono_drift_{drift}ms"

        if skew_detected:
            entry["clock_skew"] = True
            entry["clock_skew_reason"] = skew_reason
            clock_skew_events.append({"at_seq": idx, "reason": skew_reason})
        else:
            entry.setdefault("clock_skew", False)

        prev_utc = dt
        if isinstance(mono_ms, (int, float)):
            prev_mono_ms = int(mono_ms)
        if pid is not None:
            prev_pid = str(pid)

        normalized.append(entry)

    stats = {
        "total_entries": len(normalized),
        "clock_skew_count": len(clock_skew_events),
        "clock_skew_events": clock_skew_events,
        "seq_gap_count": len(seq_gaps),
        "seq_gaps": seq_gaps,
        "restart_count": len(restarts),
        "restarts": restarts,
    }
    return normalized, stats


def build_file_index(run_dir: Path, exclude_prefixes: tuple[str, ...] = ("analysis/",)) -> list[dict[str, Any]]:
    """Build deterministic SHA-256 index of all relative files in run_dir (excluding manifest.json)."""
    root = run_dir.resolve()
    entries: list[dict[str, Any]] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if rel == "manifest.json":
            continue
        if any(rel.startswith(pref) for pref in exclude_prefixes):
            continue
        digest, size = sha256_file(path)
        entries.append({"rel_path": rel, "sha256": digest, "bytes": size})
    return entries


def package_run(
    run_dir: Path,
    *,
    qa_run_id: str,
    scenario: str,
    seed: int,
    repos: dict[str, Any],
    environment: dict[str, Any],
    started_at_utc: str,
    finished_at_utc: str,
    timeline_entries: list[dict[str, Any]],
    results: dict[str, Any],
    artifacts_hashes: dict[str, str] | None = None,
    data_profile: str = "synthetic",
    telemetry_path: Path | None = None,
    require_telemetry: bool = True,
    extra_missing_sources: list[dict[str, str]] | None = None,
) -> dict[str, Any]:
    """
    Package an evidence run directory:
      - Normalizes and writes timeline.jsonl
      - Checks telemetry source presence (AICORE_TELEMETRY_PATH / telemetry/*.jsonl)
      - Flags missing telemetry as INCOMPLETE with explicit missing_sources entry
      - Writes results.json and manifest.json with SHA-256 index
      - Validates the resulting directory
    """
    run_dir = Path(run_dir)
    run_dir.mkdir(parents=True, exist_ok=True)

    missing_sources: list[dict[str, str]] = list(extra_missing_sources or [])

    # Check telemetry availability
    telemetry_dir = run_dir / "telemetry"
    existing_telemetry_files = (
        sorted(telemetry_dir.glob("*.jsonl")) if telemetry_dir.exists() else []
    )
    telemetry_present = False
    if telemetry_path is not None and Path(telemetry_path).is_file():
        telemetry_dir.mkdir(parents=True, exist_ok=True)
        dest = telemetry_dir / Path(telemetry_path).name
        if dest.resolve() != Path(telemetry_path).resolve():
            dest.write_bytes(Path(telemetry_path).read_bytes())
        telemetry_present = True
    elif existing_telemetry_files:
        telemetry_present = True

    if require_telemetry and not telemetry_present:
        missing_sources.append({
            "source": "telemetry:AICORE_TELEMETRY_PATH",
            "reason": "AICORE_TELEMETRY_PATH is absent or telemetry log file is missing",
        })

    # Normalize and write timeline.jsonl
    norm_timeline, timeline_stats = normalize_timeline(timeline_entries)
    timeline_file = run_dir / "timeline.jsonl"
    timeline_lines = [json.dumps(e, ensure_ascii=False, separators=(",", ":")) for e in norm_timeline]
    timeline_file.write_text("\n".join(timeline_lines) + ("\n" if timeline_lines else ""), encoding="utf-8")

    # Adjust results.json if mandatory sources are missing (never silently PASS)
    final_results = json.loads(json.dumps(results))
    final_results["schema_version"] = 1
    final_results["qa_run_id"] = qa_run_id

    if missing_sources:
        if final_results.get("overall_status") == "PASS":
            final_results["overall_status"] = "INCOMPLETE"
        levels = final_results.setdefault("levels", {})
        if "telemetry" not in levels or levels["telemetry"].get("status") == "PASS":
            levels["telemetry"] = {
                "status": "NOT RUN",
                "mandatory": True,
                "reason": "; ".join(m["reason"] for m in missing_sources),
            }

    results_file = run_dir / "results.json"
    results_file.write_text(json.dumps(final_results, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    # Build SHA-256 index of all relative files (after writing timeline.jsonl and results.json)
    file_index = build_file_index(run_dir)

    manifest: dict[str, Any] = {
        "schema_version": 1,
        "qa_run_id": qa_run_id,
        "scenario": scenario,
        "seed": int(seed),
        "repos": repos,
        "artifacts_hashes": artifacts_hashes or {},
        "data_profile": data_profile,
        "environment": environment,
        "started_at_utc": format_utc_timestamp(parse_utc_timestamp(started_at_utc)),
        "finished_at_utc": format_utc_timestamp(parse_utc_timestamp(finished_at_utc)),
        "files": file_index,
        "missing_sources": missing_sources,
    }
    manifest_file = run_dir / "manifest.json"
    manifest_file.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    validation = validate_evidence_run(run_dir)
    return {
        "run_dir": str(run_dir),
        "overall_status": final_results["overall_status"],
        "missing_sources": missing_sources,
        "timeline_stats": timeline_stats,
        "validation": validation,
    }


def validate_manifest_dict(manifest: dict[str, Any]) -> list[str]:
    """Validate manifest dict against qa_manifest.schema.json constraints."""
    errors: list[str] = []
    if not isinstance(manifest, dict):
        return ["manifest must be a JSON object"]
    required = {
        "schema_version", "qa_run_id", "scenario", "seed", "repos",
        "artifacts_hashes", "data_profile", "environment",
        "started_at_utc", "finished_at_utc", "files", "missing_sources",
    }
    missing = required - set(manifest.keys())
    extra = set(manifest.keys()) - required
    if missing:
        errors.append(f"manifest missing required fields: {sorted(missing)}")
    if extra:
        errors.append(f"manifest has unexpected fields: {sorted(extra)}")
    if errors:
        return errors

    if manifest["schema_version"] != 1:
        errors.append("manifest.schema_version must be 1")
    if not isinstance(manifest["qa_run_id"], str) or not (1 <= len(manifest["qa_run_id"]) <= 128):
        errors.append("manifest.qa_run_id invalid")
    if not isinstance(manifest["scenario"], str) or not (1 <= len(manifest["scenario"]) <= 128):
        errors.append("manifest.scenario invalid")
    if not isinstance(manifest["seed"], int) or isinstance(manifest["seed"], bool):
        errors.append("manifest.seed must be integer")

    repos = manifest["repos"]
    if not isinstance(repos, dict):
        errors.append("manifest.repos must be an object")
    else:
        for rk in ("aicore_sha", "vproject_sha"):
            if not isinstance(repos.get(rk), str) or not repos[rk]:
                errors.append(f"manifest.repos.{rk} must be non-empty string")
        allowed_repo_keys = {"aicore_sha", "aicore_branch", "aicore_dirty", "vproject_sha", "vproject_branch"}
        extra_rk = set(repos.keys()) - allowed_repo_keys
        if extra_rk:
            errors.append(f"manifest.repos unexpected keys: {sorted(extra_rk)}")

    if manifest["data_profile"] not in ALLOWED_DATA_PROFILES:
        errors.append(f"manifest.data_profile invalid: {manifest['data_profile']!r}")

    env = manifest["environment"]
    if not isinstance(env, dict) or not isinstance(env.get("os"), str) or not isinstance(env.get("qt_version"), str):
        errors.append("manifest.environment must contain os and qt_version strings")

    for tk in ("started_at_utc", "finished_at_utc"):
        try:
            parse_utc_timestamp(manifest[tk])
        except ValueError as exc:
            errors.append(f"manifest.{tk}: {exc}")

    if not isinstance(manifest["files"], list):
        errors.append("manifest.files must be a list")
    else:
        for i, item in enumerate(manifest["files"]):
            if not isinstance(item, dict):
                errors.append(f"manifest.files[{i}] must be object")
                continue
            if set(item.keys()) != {"rel_path", "sha256", "bytes"}:
                errors.append(f"manifest.files[{i}] must have exact keys rel_path, sha256, bytes")
                continue
            if not isinstance(item["sha256"], str) or not SHA256_RE.match(item["sha256"]):
                errors.append(f"manifest.files[{i}].sha256 invalid")
            if not isinstance(item["bytes"], int) or isinstance(item["bytes"], bool) or item["bytes"] < 0:
                errors.append(f"manifest.files[{i}].bytes invalid")

    if not isinstance(manifest["missing_sources"], list):
        errors.append("manifest.missing_sources must be a list")
    else:
        for i, ms in enumerate(manifest["missing_sources"]):
            if not isinstance(ms, dict) or set(ms.keys()) != {"source", "reason"}:
                errors.append(f"manifest.missing_sources[{i}] must have exact keys source, reason")

    return errors


def validate_results_dict(results: dict[str, Any]) -> list[str]:
    """Validate results dict against qa_results.schema.json constraints."""
    errors: list[str] = []
    if not isinstance(results, dict):
        return ["results must be a JSON object"]
    required = {"schema_version", "qa_run_id", "overall_status", "levels", "checks"}
    missing = required - set(results.keys())
    extra = set(results.keys()) - required
    if missing:
        errors.append(f"results missing required fields: {sorted(missing)}")
    if extra:
        errors.append(f"results has unexpected fields: {sorted(extra)}")
    if errors:
        return errors

    if results["schema_version"] != 1:
        errors.append("results.schema_version must be 1")
    if results["overall_status"] not in ALLOWED_OVERALL_STATUSES:
        errors.append(f"results.overall_status invalid: {results['overall_status']!r}")
    if not isinstance(results["levels"], dict):
        errors.append("results.levels must be an object")
    else:
        for lvl_name, lvl in results["levels"].items():
            if not isinstance(lvl, dict):
                errors.append(f"results.levels[{lvl_name}] must be object")
                continue
            if lvl.get("status") not in ALLOWED_ITEM_STATUSES:
                errors.append(f"results.levels[{lvl_name}].status invalid")
            if not isinstance(lvl.get("mandatory"), bool):
                errors.append(f"results.levels[{lvl_name}].mandatory must be bool")
            if not isinstance(lvl.get("reason"), str):
                errors.append(f"results.levels[{lvl_name}].reason must be string")
    if not isinstance(results["checks"], list):
        errors.append("results.checks must be a list")
    else:
        req_ck = {
            "check_id", "level", "expected", "observed",
            "status", "duration_ms", "evidence_refs", "uncovered_levels",
        }
        for i, ck in enumerate(results["checks"]):
            if not isinstance(ck, dict):
                errors.append(f"results.checks[{i}] must be object")
                continue
            miss_ck = req_ck - set(ck.keys())
            extra_ck = set(ck.keys()) - req_ck
            if miss_ck or extra_ck:
                errors.append(f"results.checks[{i}] keys mismatch (missing={sorted(miss_ck)}, extra={sorted(extra_ck)})")
                continue
            if ck["status"] not in ALLOWED_ITEM_STATUSES:
                errors.append(f"results.checks[{i}].status invalid")
            if not isinstance(ck["duration_ms"], int) or isinstance(ck["duration_ms"], bool) or ck["duration_ms"] < 0:
                errors.append(f"results.checks[{i}].duration_ms invalid")
    return errors


def validate_evidence_run(run_dir: Path) -> dict[str, Any]:
    """
    Validate an evidence run directory end-to-end:
      - Schema validation of manifest.json and results.json
      - Path-escape check on all manifest file entries and check evidence_refs
      - SHA-256 and byte-size verification of all indexed files
      - Timeline monotonic sequence and UTC format check
      - Missing-sources consistency (never PASS when missing_sources is non-empty)
      - Secret marker scan
    """
    run_dir = Path(run_dir)
    errors: list[str] = []
    warnings: list[str] = []

    manifest_path = run_dir / "manifest.json"
    results_path = run_dir / "results.json"
    timeline_path = run_dir / "timeline.jsonl"

    for req_file in (manifest_path, results_path, timeline_path):
        if not req_file.is_file():
            errors.append(f"missing required file: {req_file.name}")

    if errors:
        return {"valid": False, "errors": errors, "warnings": warnings, "secret_leaks": []}

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    results = json.loads(results_path.read_text(encoding="utf-8"))

    errors.extend(validate_manifest_dict(manifest))
    errors.extend(validate_results_dict(results))

    if manifest.get("qa_run_id") != results.get("qa_run_id"):
        errors.append("qa_run_id mismatch between manifest.json and results.json")

    # Missing sources must never silently produce PASS
    if manifest.get("missing_sources") and results.get("overall_status") == "PASS":
        errors.append("overall_status cannot be PASS when manifest.missing_sources is non-empty")

    # Verify manifest file index: path safety + SHA-256 + bytes
    root = run_dir.resolve()
    for item in manifest.get("files", []):
        rel = item.get("rel_path", "")
        if not is_safe_relative_path(root, rel):
            errors.append(f"path escape detected in manifest.files: {rel!r}")
            continue
        target = root / rel
        if not target.is_file():
            errors.append(f"indexed file missing on disk: {rel}")
            continue
        actual_sha, actual_bytes = sha256_file(target)
        if actual_sha != item["sha256"]:
            errors.append(f"sha256 mismatch for {rel}: expected {item['sha256']}, got {actual_sha}")
        if actual_bytes != item["bytes"]:
            errors.append(f"byte size mismatch for {rel}: expected {item['bytes']}, got {actual_bytes}")

    # Verify check evidence_refs do not escape run_dir
    for ck in results.get("checks", []):
        for ref in ck.get("evidence_refs", []):
            if not is_safe_relative_path(root, ref):
                errors.append(f"path escape detected in check {ck.get('check_id')} evidence_ref: {ref!r}")

    # Verify timeline.jsonl monotonic sequence & UTC format
    prev_seq = 0
    for line_no, line in enumerate(timeline_path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip():
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError as exc:
            errors.append(f"timeline.jsonl line {line_no} invalid JSON: {exc}")
            continue
        seq = obj.get("seq")
        if not isinstance(seq, int) or seq <= prev_seq:
            errors.append(f"timeline.jsonl line {line_no} non-monotonic seq: {seq} (prev {prev_seq})")
        else:
            prev_seq = seq
        try:
            parse_utc_timestamp(obj.get("utc", ""))
        except ValueError:
            errors.append(f"timeline.jsonl line {line_no} invalid UTC timestamp: {obj.get('utc')!r}")
        if obj.get("clock_skew"):
            warnings.append(f"timeline.jsonl line {line_no} flagged clock_skew: {obj.get('clock_skew_reason', 'unknown')}")

    # Scan for forbidden secret markers
    secret_leaks = scan_for_secrets(root)
    if secret_leaks:
        for leak in secret_leaks:
            errors.append(f"forbidden secret marker ({leak['rule']}) found in {leak['rel_path']}")

    return {
        "valid": len(errors) == 0,
        "errors": errors,
        "warnings": warnings,
        "secret_leaks": secret_leaks,
    }


def _read_json_if_exists(path: Path) -> Any:
    if path.is_file():
        return json.loads(path.read_text(encoding="utf-8"))
    return None


def _read_jsonl_if_exists(path: Path) -> list[dict[str, Any]]:
    if not path.is_file():
        return []
    out: list[dict[str, Any]] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            out.append(json.loads(line))
    return out


def compare_runs(
    run_a_dir: Path,
    run_b_dir: Path,
    *,
    duration_regression_ratio: float = 1.5,
    duration_regression_min_delta_ms: int = 100,
) -> dict[str, Any]:
    """
    Compare baseline run A against candidate run B.
    Detects regressions EVEN WHEN QTest reports PASS in both runs:
      - stale_preview_hash_mismatch
      - duration_regression
      - missing_artifact
      - dropped_vision_bytes
      - new_anomaly
    """
    run_a = Path(run_a_dir)
    run_b = Path(run_b_dir)

    man_a = _read_json_if_exists(run_a / "manifest.json") or {}
    man_b = _read_json_if_exists(run_b / "manifest.json") or {}
    res_a = _read_json_if_exists(run_a / "results.json") or {}
    res_b = _read_json_if_exists(run_b / "results.json") or {}

    qtest_a = (res_a.get("levels", {}).get("qtest") or {}).get("status")
    qtest_b = (res_b.get("levels", {}).get("qtest") or {}).get("status")
    both_qtest_pass = (qtest_a == "PASS" and qtest_b == "PASS")

    regressions: list[dict[str, Any]] = []

    # 1. Missing artifacts (files indexed in A that disappeared in B)
    files_a = {f["rel_path"]: f for f in man_a.get("files", [])}
    files_b = {f["rel_path"]: f for f in man_b.get("files", [])}
    for rel_path in sorted(files_a.keys()):
        if rel_path not in files_b:
            regressions.append({
                "type": "missing_artifact",
                "severity": "high",
                "detail": f"Artifact {rel_path!r} present in baseline run A is missing in run B",
                "evidence_ref": rel_path,
            })

    # 2. Stale preview hash mismatch
    preview_b = _read_json_if_exists(run_b / "ui" / "preview_state.json")
    if isinstance(preview_b, dict):
        expected_hash = preview_b.get("expected_latest_hash")
        observed_hash = preview_b.get("observed_preview_hash")
        if expected_hash and observed_hash and expected_hash != observed_hash:
            regressions.append({
                "type": "stale_preview_hash_mismatch",
                "severity": "critical",
                "detail": (
                    f"Preview hash mismatch in run B: expected latest hash {expected_hash!r}, "
                    f"observed {observed_hash!r} (matched revision: {preview_b.get('matched_revision', 'unknown')})"
                ),
                "evidence_ref": "ui/preview_state.json",
            })

    # 3. Duration regression across matching check_ids
    checks_a = {c["check_id"]: c for c in res_a.get("checks", []) if "check_id" in c}
    checks_b = {c["check_id"]: c for c in res_b.get("checks", []) if "check_id" in c}
    for cid, ca in checks_a.items():
        if cid not in checks_b:
            continue
        cb = checks_b[cid]
        da = ca.get("duration_ms", 0)
        db = cb.get("duration_ms", 0)
        if db - da >= duration_regression_min_delta_ms and db >= max(da, 1) * duration_regression_ratio:
            regressions.append({
                "type": "duration_regression",
                "severity": "medium",
                "detail": f"Check {cid!r} duration regressed from {da}ms (run A) to {db}ms (run B)",
                "evidence_ref": "results.json",
            })

    # 4. Dropped Vision bytes
    transport_a = _read_json_if_exists(run_a / "transport" / "requests.json")
    transport_b = _read_json_if_exists(run_b / "transport" / "requests.json")
    if isinstance(transport_b, dict):
        policy_b = transport_b.get("vision_policy")
        expected_bytes_b = transport_b.get("expected_image_bytes", 0)
        sent_bytes_b = transport_b.get("image_bytes_sent", 0)
        if policy_b == "allowed" and expected_bytes_b > 0 and sent_bytes_b == 0:
            regressions.append({
                "type": "dropped_vision_bytes",
                "severity": "critical",
                "detail": (
                    f"Vision allowed in run B with expected_image_bytes={expected_bytes_b}, "
                    f"but local server received image_bytes_sent=0"
                ),
                "evidence_ref": "transport/requests.json",
            })
        elif isinstance(transport_a, dict):
            sent_a = transport_a.get("image_bytes_sent", 0)
            if sent_a > 0 and sent_bytes_b == 0 and policy_b != "denied":
                regressions.append({
                    "type": "dropped_vision_bytes",
                    "severity": "critical",
                    "detail": f"Vision bytes dropped from {sent_a} (run A) to 0 (run B)",
                    "evidence_ref": "transport/requests.json",
                })

    # 5. New telemetry anomalies in run B not present in run A
    tel_a = _read_jsonl_if_exists(run_a / "telemetry" / "events.jsonl")
    tel_b = _read_jsonl_if_exists(run_b / "telemetry" / "events.jsonl")
    fp_a = {(e.get("kind"), e.get("error_code"), e.get("fingerprint")) for e in tel_a}
    for idx, ev in enumerate(tel_b, start=1):
        sig = (ev.get("kind"), ev.get("error_code"), ev.get("fingerprint"))
        if sig not in fp_a:
            regressions.append({
                "type": "new_anomaly",
                "severity": "high",
                "detail": f"New telemetry anomaly in run B: kind={ev.get('kind')!r}, error_code={ev.get('error_code')!r}",
                "evidence_ref": f"telemetry/events.jsonl#L{idx}",
            })

    return {
        "run_a": man_a.get("qa_run_id", str(run_a)),
        "run_b": man_b.get("qa_run_id", str(run_b)),
        "qtest_status_a": qtest_a,
        "qtest_status_b": qtest_b,
        "both_qtest_pass": both_qtest_pass,
        "has_regressions": len(regressions) > 0,
        "regression_count": len(regressions),
        "regressions": regressions,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="W7-4-01 Evidence Packager CLI")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_val = sub.add_parser("validate", help="Validate an evidence run directory")
    p_val.add_argument("run_dir", type=Path)

    p_cmp = sub.add_parser("compare", help="Compare two evidence run directories")
    p_cmp.add_argument("run_a", type=Path)
    p_cmp.add_argument("run_b", type=Path)

    args = parser.parse_args(argv)
    if args.cmd == "validate":
        res = validate_evidence_run(args.run_dir)
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 0 if res["valid"] else 1
    if args.cmd == "compare":
        res = compare_runs(args.run_a, args.run_b)
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 1 if res["has_regressions"] else 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
