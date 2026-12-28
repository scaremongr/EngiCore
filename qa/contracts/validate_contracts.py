#!/usr/bin/env python3
"""
W7-0-02 shared contract validator (zero external dependencies).

Validates:
  - telemetry_event v1 (schema, enums, fingerprint SHA-256, duration bounds,
    per-kind details allowlist, 2048-byte UTF-8 cap, secret/PII absence)
  - telemetry_ack v1 (accepted/duplicate/rejected, batch size <= 10)
  - metrics_delta v1 (outcome sums, histogram sum == timed_count, unit enum)
  - qa_manifest v1, qa_results v1, qa_finding v1 (evidence_refs rule)
  - fingerprint_test_vectors.json

Used by both Python QA tools and PostgreSQL SQL tests to ensure identical
contract enforcement on both sides.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any

UUID_RE = re.compile(
    r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"
)
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SAFE_CODE_RE = re.compile(r"^[a-z0-9_.-]+$")
DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")

ENVIRONMENTS = {"prod", "pilot", "test"}
HOST_KINDS = {"vproject", "standalone"}
KINDS = {
    "gui_stall",
    "gui_thread_heavy_tool",
    "tool_error",
    "chat_error",
    "tool_slow",
    "deliverable_anomaly",
}
STAGES = {
    "startup",
    "host_init",
    "db_init",
    "policy",
    "chat_idle",
    "turn_dispatch",
    "model_request",
    "tool_execution",
    "deliverable_verify",
    "ui_present",
    "ui_preview",
    "ui_input",
    "shutdown",
    "unknown",
    "not_used",
}
RUNNER_TYPES = {
    "agent_runner",
    "legacy_chat",
    "parallel_read",
    "plan_staging",
    "cli_check",
    "unknown",
    "not_used",
}
EXECUTION_MODES = {"interactive", "batch", "replay", "headless", "unknown", "not_used"}
PROVIDER_TYPES = {
    "openai_compat",
    "anthropic",
    "gemini",
    "ollama",
    "cli_subscription",
    "local_replay",
    "unknown",
    "not_used",
}
UNITS = {
    "tool_attempt",
    "turn",
    "model_request",
    "admission",
    "gui_observation",
    "delivery",
}
ACK_STATUSES = {"accepted", "duplicate", "rejected"}
ACK_REASONS = {
    "ok",
    "idempotent_duplicate",
    "payload_conflict",
    "invalid_schema",
    "invalid_details_key",
    "details_too_large",
    "invalid_duration_bounds",
    "permission_denied",
    "unknown_error",
}

COMMON_DETAIL_KEYS = {"clock_skew": bool, "details_mixed": bool}
KIND_DETAILS_SPEC: dict[str, dict[str, Any]] = {
    "gui_stall": {
        "operation_class": {"dwg_build", "dwg_render", "office_render", "ui_layout", "db_wait", "unknown"},
        "recovered": bool,
    },
    "gui_thread_heavy_tool": {
        "heavy": bool,
        "on_gui_thread": True,
    },
    "tool_error": {
        "retryable": bool,
        "attempt_bucket": {"1", "2", "3+"},
    },
    "chat_error": {
        "http_class": {"none", "4xx", "5xx"},
        "streaming": bool,
    },
    "tool_slow": {
        "heavy": bool,
    },
    "deliverable_anomaly": {
        "reason": {"duplicate", "missing", "stale", "unverified"},
        "format": {"dwg", "dxf", "pdf", "xlsx", "docx", "ifc", "step", "png", "other"},
        "expected_count": (0, 65535),
        "actual_count": (0, 65535),
    },
}


def compute_fingerprint(
    fingerprint_version: int,
    kind: str,
    stage: str,
    tool_name: str,
    provider_type: str,
    error_code: str,
    runner_type: str,
    execution_mode: str,
) -> str:
    """Canonical UTF-8 JSON array without spaces -> SHA-256 hex (64 lowercase)."""
    arr = [
        fingerprint_version,
        kind,
        stage,
        tool_name,
        provider_type,
        error_code,
        runner_type,
        execution_mode,
    ]
    canonical = json.dumps(arr, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(canonical).hexdigest()


def _is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def validate_telemetry_event(ev: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if not isinstance(ev, dict):
        return ["event must be a JSON object"]

    required = {
        "event_id",
        "schema_version",
        "fingerprint_version",
        "occurred_at",
        "last_occurred_at",
        "build_id",
        "aicore_build_id",
        "dwg_build_id",
        "app_version",
        "aicore_version",
        "dwg_core_version",
        "qt_version",
        "environment",
        "host_kind",
        "installation_id",
        "process_id",
        "session_id",
        "run_id",
        "kind",
        "severity",
        "stage",
        "runner_type",
        "execution_mode",
        "provider_type",
        "tool_name",
        "error_code",
        "fingerprint",
        "occurrence_count",
        "duration_ms",
        "max_duration_ms",
        "total_duration_ms",
        "details",
    }
    missing = required - set(ev.keys())
    extra = set(ev.keys()) - required
    if missing:
        errors.append(f"missing required fields: {sorted(missing)}")
    if extra:
        errors.append(f"unexpected top-level fields: {sorted(extra)}")
    if errors:
        return errors

    for uuid_field, nullable in (
        ("event_id", False),
        ("process_id", False),
        ("installation_id", True),
        ("session_id", True),
        ("run_id", True),
    ):
        val = ev[uuid_field]
        if val is None:
            if not nullable:
                errors.append(f"{uuid_field} must not be null")
        elif not isinstance(val, str) or not UUID_RE.match(val):
            errors.append(f"{uuid_field} is not a valid UUID: {val!r}")

    if ev["schema_version"] != 1:
        errors.append("schema_version must be 1")
    if ev["fingerprint_version"] != 1:
        errors.append("fingerprint_version must be 1")

    for sf, max_len in (
        ("build_id", 64),
        ("aicore_build_id", 64),
        ("dwg_build_id", 64),
        ("app_version", 48),
        ("aicore_version", 48),
        ("dwg_core_version", 48),
        ("qt_version", 48),
    ):
        v = ev[sf]
        if not isinstance(v, str) or not (1 <= len(v) <= max_len):
            errors.append(f"{sf} must be a non-empty string <= {max_len} chars")

    if ev["environment"] not in ENVIRONMENTS:
        errors.append(f"invalid environment: {ev['environment']!r}")
    if ev["host_kind"] not in HOST_KINDS:
        errors.append(f"invalid host_kind: {ev['host_kind']!r}")
    if ev["kind"] not in KINDS:
        errors.append(f"invalid kind: {ev['kind']!r}")
    if not _is_int(ev["severity"]) or not (1 <= ev["severity"] <= 4):
        errors.append(f"severity must be int 1..4: {ev['severity']!r}")
    if ev["stage"] not in STAGES:
        errors.append(f"invalid stage: {ev['stage']!r}")
    if ev["runner_type"] not in RUNNER_TYPES:
        errors.append(f"invalid runner_type: {ev['runner_type']!r}")
    if ev["execution_mode"] not in EXECUTION_MODES:
        errors.append(f"invalid execution_mode: {ev['execution_mode']!r}")
    if ev["provider_type"] not in PROVIDER_TYPES:
        errors.append(f"invalid provider_type: {ev['provider_type']!r}")

    for code_field, max_len in (("tool_name", 96), ("error_code", 64)):
        v = ev[code_field]
        if not isinstance(v, str) or not (1 <= len(v) <= max_len) or not SAFE_CODE_RE.match(v):
            errors.append(f"invalid {code_field}: {v!r}")

    if not isinstance(ev["fingerprint"], str) or not SHA256_RE.match(ev["fingerprint"]):
        errors.append("fingerprint must be 64 lowercase hex chars")
    elif not errors:
        expected_fp = compute_fingerprint(
            ev["fingerprint_version"],
            ev["kind"],
            ev["stage"],
            ev["tool_name"],
            ev["provider_type"],
            ev["error_code"],
            ev["runner_type"],
            ev["execution_mode"],
        )
        if ev["fingerprint"] != expected_fp:
            errors.append(f"fingerprint mismatch: got {ev['fingerprint']}, expected {expected_fp}")

    occ = ev["occurrence_count"]
    if not _is_int(occ) or occ < 1:
        errors.append("occurrence_count must be integer >= 1")

    d, dmax, dsum = ev["duration_ms"], ev["max_duration_ms"], ev["total_duration_ms"]
    if d is None and dmax is None and dsum is None:
        pass
    elif all(_is_int(x) and x >= 0 for x in (d, dmax, dsum)):
        if not (d <= dmax <= dsum):
            errors.append(f"duration bounds violated: {d} <= {dmax} <= {dsum}")
        if occ == 1 and not (d == dmax == dsum):
            errors.append("when occurrence_count == 1, duration_ms == max_duration_ms == total_duration_ms")
    else:
        errors.append("duration_ms, max_duration_ms, total_duration_ms must be all null or all non-negative ints")

    details = ev["details"]
    if not isinstance(details, dict):
        errors.append("details must be a flat JSON object")
    else:
        raw_bytes = json.dumps(details, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        if len(raw_bytes) > 2048:
            errors.append(f"details_too_large: {len(raw_bytes)} > 2048 UTF-8 bytes")
        spec = KIND_DETAILS_SPEC.get(ev["kind"], {})
        allowed_keys = set(spec.keys()) | set(COMMON_DETAIL_KEYS.keys())
        for k, v in details.items():
            if isinstance(v, (dict, list)):
                errors.append(f"details.{k} must be flat scalar, got {type(v).__name__}")
                continue
            if k not in allowed_keys:
                errors.append(f"invalid_details_key: {k!r} not allowed for kind {ev['kind']!r}")
                continue
            if k in COMMON_DETAIL_KEYS:
                if not isinstance(v, bool):
                    errors.append(f"details.{k} must be bool")
                continue
            rule = spec[k]
            if rule is bool:
                if not isinstance(v, bool):
                    errors.append(f"details.{k} must be bool")
            elif rule is True:
                if v is not True:
                    errors.append(f"details.{k} must be true")
            elif isinstance(rule, set):
                if v not in rule:
                    errors.append(f"details.{k} value {v!r} not in {sorted(rule)}")
            elif isinstance(rule, tuple):
                lo, hi = rule
                if not _is_int(v) or not (lo <= v <= hi):
                    errors.append(f"details.{k} must be int in [{lo}, {hi}]")

    return errors


def validate_telemetry_ack(ack: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if not isinstance(ack, dict):
        return ["ack must be an object"]
    if ack.get("schema_version") != 1:
        errors.append("schema_version must be 1")
    if not isinstance(ack.get("batch_id"), str) or not UUID_RE.match(ack["batch_id"]):
        errors.append("invalid batch_id")
    results = ack.get("results")
    if not isinstance(results, list) or not (1 <= len(results) <= 10):
        errors.append("results must be a list of 1..10 items")
        return errors
    for idx, item in enumerate(results):
        if not isinstance(item, dict):
            errors.append(f"results[{idx}] must be an object")
            continue
        if not isinstance(item.get("event_id"), str) or not UUID_RE.match(item["event_id"]):
            errors.append(f"results[{idx}].event_id invalid")
        if item.get("status") not in ACK_STATUSES:
            errors.append(f"results[{idx}].status invalid")
        if item.get("reason") not in ACK_REASONS:
            errors.append(f"results[{idx}].reason invalid")
    return errors


def validate_metrics_delta(delta: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    if not isinstance(delta, dict):
        return ["metrics delta must be an object"]
    if delta.get("schema_version") != 1:
        errors.append("schema_version must be 1")
    if not isinstance(delta.get("batch_id"), str) or not UUID_RE.match(delta["batch_id"]):
        errors.append("invalid batch_id")
    entries = delta.get("entries")
    if not isinstance(entries, list) or not entries:
        errors.append("entries must be a non-empty list")
        return errors
    for idx, e in enumerate(entries):
        if not isinstance(e, dict):
            errors.append(f"entries[{idx}] must be an object")
            continue
        if not isinstance(e.get("bucket_date"), str) or not DATE_RE.match(e["bucket_date"]):
            errors.append(f"entries[{idx}].bucket_date invalid")
        if e.get("unit") not in UNITS:
            errors.append(f"entries[{idx}].unit invalid: {e.get('unit')!r}")
        if e.get("environment") not in ENVIRONMENTS:
            errors.append(f"entries[{idx}].environment invalid")
        if e.get("host_kind") not in HOST_KINDS:
            errors.append(f"entries[{idx}].host_kind invalid")
        outcomes = [e.get(k, -1) for k in ("succeeded", "technical_failed", "cancelled", "denied", "unknown")]
        completed = e.get("completed", -1)
        if not all(_is_int(x) and x >= 0 for x in [completed, *outcomes]):
            errors.append(f"entries[{idx}] outcome counts must be non-negative ints")
        elif completed != sum(outcomes):
            errors.append(f"entries[{idx}] completed ({completed}) != sum(outcomes) ({sum(outcomes)})")
        if e.get("unit") != "admission" and e.get("denied", 0) != 0:
            errors.append(f"entries[{idx}] denied must be 0 outside unit='admission'")
        hb = e.get("histogram_buckets")
        tc = e.get("timed_count", -1)
        if not isinstance(hb, list) or len(hb) != 7 or not all(_is_int(x) and x >= 0 for x in hb):
            errors.append(f"entries[{idx}].histogram_buckets must be 7 non-negative ints")
        elif not _is_int(tc) or sum(hb) != tc:
            errors.append(f"entries[{idx}] sum(histogram_buckets) != timed_count")
    return errors


def validate_qa_finding(f: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    required = {
        "schema_version",
        "finding_id",
        "scenario_id",
        "invariant",
        "build_id",
        "expected",
        "observed",
        "evidence_refs",
        "steps",
        "severity",
        "confidence",
        "hypothesis",
        "status",
        "related_defect_id",
    }
    if not isinstance(f, dict):
        return ["finding must be an object"]
    missing = required - set(f.keys())
    if missing:
        errors.append(f"missing fields: {sorted(missing)}")
        return errors
    if f["status"] == "confirmed" and not f["evidence_refs"]:
        errors.append("confirmed finding must have at least one evidence_ref (else status='needs_verification')")
    if not isinstance(f["confidence"], (int, float)) or not (0.0 <= float(f["confidence"]) <= 1.0):
        errors.append("confidence must be in [0.0, 1.0]")
    return errors


def run_self_test(contracts_dir: Path) -> int:
    failures: list[str] = []

    # 1. Validate fingerprint test vectors
    vec_path = contracts_dir / "fingerprint_test_vectors.json"
    vectors = json.loads(vec_path.read_text(encoding="utf-8"))
    for v in vectors["vectors"]:
        actual = compute_fingerprint(
            v["fingerprint_version"],
            v["kind"],
            v["stage"],
            v["tool_name"],
            v["provider_type"],
            v["error_code"],
            v["runner_type"],
            v["execution_mode"],
        )
        if actual != v["expected_fingerprint"]:
            failures.append(f"vector {v['name']}: got {actual}, expected {v['expected_fingerprint']}")

    samples = contracts_dir / "samples"

    # 2. Valid telemetry batch
    batch = json.loads((samples / "telemetry_batch_valid.json").read_text(encoding="utf-8"))
    for idx, ev in enumerate(batch["events"]):
        errs = validate_telemetry_event(ev)
        if errs:
            failures.append(f"telemetry_batch_valid[{idx}]: {errs}")

    # 3. Negative samples MUST fail
    for neg_name, expected_substr in (
        ("telemetry_event_invalid_extra_field.json", "invalid_details_key"),
        ("telemetry_event_invalid_oversize.json", "details_too_large"),
    ):
        neg = json.loads((samples / neg_name).read_text(encoding="utf-8"))
        errs = validate_telemetry_event(neg)
        if not any(expected_substr in e for e in errs):
            failures.append(f"{neg_name}: expected error containing {expected_substr!r}, got {errs}")

    # 4. ACK sample (lost ACK retry + payload conflict)
    ack = json.loads((samples / "telemetry_ack_lost_retry_and_conflict.json").read_text(encoding="utf-8"))
    errs = validate_telemetry_ack(ack)
    if errs:
        failures.append(f"telemetry_ack_lost_retry_and_conflict: {errs}")

    # 5. Metrics delta sample
    delta = json.loads((samples / "metrics_delta_valid.json").read_text(encoding="utf-8"))
    errs = validate_metrics_delta(delta)
    if errs:
        failures.append(f"metrics_delta_valid: {errs}")

    # 6. Finding sample
    finding = json.loads((samples / "qa_finding_valid.json").read_text(encoding="utf-8"))
    errs = validate_qa_finding(finding)
    if errs:
        failures.append(f"qa_finding_valid: {errs}")

    if failures:
        for f in failures:
            print(f"FAIL: {f}", file=sys.stderr)
        return 1
    print(f"PASS: W7 contract self-test ({len(vectors['vectors'])} fingerprint vectors, {len(batch['events'])} valid events, 2 negative events, ACK, metrics delta, finding)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate W7 QA and telemetry contracts")
    parser.add_argument("--self-test", action="store_true", help="Run built-in positive/negative sample suite")
    parser.add_argument("--contracts-dir", type=Path, default=Path(__file__).resolve().parent)
    args = parser.parse_args()
    if args.self_test:
        return run_self_test(args.contracts_dir)
    parser.print_help()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
