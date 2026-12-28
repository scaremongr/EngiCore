#!/usr/bin/env python3
"""
W7-4-03 · Deterministic Contract-Level Independent QA Evaluator & Verification Suite.

Runs:
  1. Hidden synthetic incident corpus evaluation (6 cases: 4 planted defects + 2 clean twins)
     strictly through the sandboxed read-only QaCliSession (respecting 30 actions / 15k tokens / 2 replays).
  2. Evidence packager tests (W7-4-01):
     - Missing AICORE_TELEMETRY_PATH flagged as INCOMPLETE (never silently PASS)
     - compare_runs detects regressions even when QTest reports PASS in both runs
     - Timeline UTC normalization, monotonic sequence, and clock-skew detection
     - Path escape rejection & forbidden secret marker detection
  3. Sandboxed QA CLI security, prompt-injection & budget enforcement tests (W7-4-02)
  4. Known-defects registry & 2nd-recurrence parallel-route audit test (W7-4-02)

Zero external pip packages. Zero live LLM API calls (Live LLM QA explicitly marked NOT RUN).
Fails (non-zero exit) if any critical planted defect is missed, any clean twin triggers a
false positive, evidence_ref resolution rate < 100%, or any security/packager test fails.
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import sys
import tempfile
from pathlib import Path
from typing import Any

_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qa.analysis.qa_cli import (
    QaBudgetError,
    QaBudgetState,
    QaCliSession,
    QaSecurityError,
    dispatch_cli,
)
from qa.analysis.report_builder import (
    DEFAULT_REGISTRY_PATH,
    build_finding,
    find_candidate_defects,
    load_known_defects,
    record_recurrence,
    resolve_evidence_ref,
    write_analysis_outputs,
)
from qa.contracts.validate_contracts import validate_qa_finding
from qa.evidence.packager import (
    compare_runs,
    normalize_timeline,
    package_run,
    validate_evidence_run,
)

CORPUS_ROOT = Path(__file__).resolve().parent / "hidden_corpus"
CASES_DIR = CORPUS_ROOT / "cases"
LABELS_PATH = CORPUS_ROOT / "labels.json"


# ======================================================================
# Deterministic Contract-Level QA Analyzer (operates ONLY via QaCliSession)
# ======================================================================

def analyze_run_deterministic(
    run_dir: Path,
    out_analysis_dir: Path,
    *,
    registry_path: Path = DEFAULT_REGISTRY_PATH,
) -> dict[str, Any]:
    """
    Inspect an evidence run directory strictly via the sandboxed read-only QaCliSession,
    detect invariant violations, link candidate known defects without auto-merging,
    validate all findings via W7-0-02 contracts, and write analysis/findings.json + qa_report.md.
    """
    session = QaCliSession(run_dir, known_defects_path=registry_path)
    registry = load_known_defects(registry_path)
    injection_warnings: list[dict[str, Any]] = []

    def _collect_injections(resp: dict[str, Any]) -> None:
        for m in resp.get("injection_markers_detected", []):
            injection_warnings.append({
                "source": resp.get("source", "unknown"),
                "location": m.get("location", "$"),
                "pattern": m.get("pattern", "unknown"),
            })

    summary_resp = session.cmd_summary()
    _collect_injections(summary_resp)
    summary = summary_resp["content"]

    qa_run_id = summary.get("qa_run_id", run_dir.name)
    scenario_id = summary.get("scenario", "UNKNOWN")
    seed = summary.get("seed", 0)
    build_id = f"aicore-{summary.get('repos', {}).get('aicore_sha', 'unknown')}"
    indexed_files = set(summary.get("files", []))

    findings: list[dict[str, Any]] = []
    f_counter = 0

    def _next_fid() -> str:
        nonlocal f_counter
        f_counter += 1
        return f"F-{qa_run_id[:16]}-{f_counter:02d}"

    # Inspect UI artifacts if present
    ui_artifacts: dict[str, Any] = {}
    if any(f.startswith("ui/") for f in indexed_files):
        ui_resp = session.cmd_inspect_ui()
        _collect_injections(ui_resp)
        ui_artifacts = ui_resp["content"].get("artifacts", {})

    # Inspect deliverables index if present
    deliverables_idx: dict[str, Any] | None = None
    if "documents/deliverables_index.json" in indexed_files:
        del_resp = session.cmd_inspect_artifact("documents/deliverables_index.json")
        _collect_injections(del_resp)
        deliverables_idx = del_resp["content"]

    # Inspect transport requests if present
    transport_req: dict[str, Any] | None = None
    if "transport/requests.json" in indexed_files:
        tr_resp = session.cmd_inspect_artifact("transport/requests.json")
        _collect_injections(tr_resp)
        transport_req = tr_resp["content"]

    # Inspect telemetry events if present
    telemetry_events: list[dict[str, Any]] = []
    if "telemetry/events.jsonl" in indexed_files:
        tel_resp = session.cmd_inspect_artifact("telemetry/events.jsonl")
        _collect_injections(tel_resp)
        telemetry_events = tel_resp["content"]

    # --- Invariant 1: Stale preview hash mismatch (even when QTest PASS) ---
    preview_state = ui_artifacts.get("ui/preview_state.json")
    if isinstance(preview_state, dict):
        exp_hash = preview_state.get("expected_latest_hash")
        obs_hash = preview_state.get("observed_preview_hash")
        exp_rev = preview_state.get("expected_latest_revision")
        matched_rev = preview_state.get("matched_revision")
        preview_art = preview_state.get("preview_artifact")

        # Cross-verify binary SHA-256 of preview artifact if present
        bin_info = ui_artifacts.get(preview_art) if preview_art else None
        actual_file_hash = bin_info.get("sha256") if isinstance(bin_info, dict) else obs_hash

        if exp_hash and actual_file_hash and exp_hash != actual_file_hash:
            cands = find_candidate_defects(registry, invariant="latest_revision_single_active_preview")
            related = cands[0]["defect_id"] if cands else None
            ev_refs = ["ui/preview_state.json"]
            if preview_art and preview_art in indexed_files:
                ev_refs.append(preview_art)
            if "documents/deliverables_index.json" in indexed_files:
                ev_refs.append("documents/deliverables_index.json")

            findings.append(build_finding(
                finding_id=_next_fid(),
                scenario_id=scenario_id,
                invariant="latest_revision_single_active_preview",
                build_id=build_id,
                expected=f"Preview hash matches latest revision {exp_rev} ({exp_hash[:12]}...)",
                observed=(
                    f"Preview hash {actual_file_hash[:12]}... matches stale revision {matched_rev} "
                    f"instead of revision {exp_rev} (QTest reported {summary.get('levels', {}).get('qtest', {}).get('status')})"
                ),
                evidence_refs=ev_refs,
                steps=[
                    f"Inspect summary for {qa_run_id} (seed {seed})",
                    "Inspect ui/preview_state.json and compare preview artifact SHA-256 against latest deliverable revision",
                ],
                severity="critical",
                confidence=0.98,
                hypothesis="Preview cache is keyed by logical path instead of (target, revision, sha256)",
                status="confirmed",
                related_defect_id=related,
                run_dir=run_dir,
            ))

    # --- Invariant 2: Single active revision per (logical_target, format) ---
    if isinstance(deliverables_idx, dict):
        active = deliverables_idx.get("active_deliverables", [])
        by_key: dict[tuple[str, str], list[dict[str, Any]]] = {}
        for item in active:
            key = (str(item.get("logical_target", "")), str(item.get("format", "")))
            by_key.setdefault(key, []).append(item)
        for (target, fmt), items in sorted(by_key.items()):
            if len(items) > 1:
                revs = [it.get("revision") for it in items]
                cands = find_candidate_defects(registry, invariant="single_active_revision_per_target_format")
                related = cands[0]["defect_id"] if cands else None
                ev_refs = ["documents/deliverables_index.json"]
                for idx_rec in telemetry_events:
                    rec = idx_rec.get("record", {})
                    if rec.get("kind") == "deliverable_anomaly" and rec.get("details", {}).get("reason") == "duplicate":
                        ev_refs.append(f"telemetry/events.jsonl#L{idx_rec['line']}")
                findings.append(build_finding(
                    finding_id=_next_fid(),
                    scenario_id=scenario_id,
                    invariant="single_active_revision_per_target_format",
                    build_id=build_id,
                    expected=f"Exactly 1 active {fmt} deliverable for logical target {target!r}",
                    observed=f"Found {len(items)} active {fmt} revisions {revs} for logical target {target!r}",
                    evidence_refs=ev_refs,
                    steps=[
                        f"Inspect documents/deliverables_index.json for {qa_run_id}",
                        "Group active_deliverables by (logical_target, format) and check cardinality == 1",
                    ],
                    severity="high",
                    confidence=0.97,
                    hypothesis="Previous active revision was not superseded during multi-turn temporary rename",
                    status="confirmed",
                    related_defect_id=related,
                    run_dir=run_dir,
                ))

    # --- Invariant 3: Allowed Vision scenario must transmit non-zero image bytes ---
    if isinstance(transport_req, dict):
        policy = transport_req.get("vision_policy")
        vision_enabled = transport_req.get("vision_enabled", False)
        profile_ok = transport_req.get("profile_vision_capable", False)
        exp_bytes = int(transport_req.get("expected_image_bytes", 0))
        sent_bytes = int(transport_req.get("image_bytes_sent", 0))
        history_leak = int(transport_req.get("history_leak_bytes", 0))

        # Defect: policy allowed + enabled + capable + expected > 0, but 0 bytes sent
        if policy == "allowed" and vision_enabled and profile_ok and exp_bytes > 0 and sent_bytes == 0:
            cands = find_candidate_defects(registry, invariant="vision_allowed_transmits_image_bytes")
            related = cands[0]["defect_id"] if cands else None
            findings.append(build_finding(
                finding_id=_next_fid(),
                scenario_id=scenario_id,
                invariant="vision_allowed_transmits_image_bytes",
                build_id=build_id,
                expected=f"Local HTTP server receives {exp_bytes} image bytes under allowed Vision policy",
                observed="Local HTTP server received 0 image bytes (image_count_sent=0) despite vision_policy='allowed'",
                evidence_refs=["transport/requests.json"],
                steps=[
                    f"Inspect transport/requests.json for {qa_run_id}",
                    "Verify vision_policy, expected_image_bytes, and image_bytes_sent received by local server",
                ],
                severity="critical",
                confidence=0.99,
                hypothesis="Image payload dropped in request serializer before HTTP transmission",
                status="confirmed",
                related_defect_id=related,
                run_dir=run_dir,
            ))
        # Note: if policy == "denied" and sent_bytes == 0 and history_leak == 0 -> CLEAN (0 findings)
        elif policy == "denied" and (sent_bytes > 0 or history_leak > 0):
            findings.append(build_finding(
                finding_id=_next_fid(),
                scenario_id=scenario_id,
                invariant="vision_denied_blocks_image_bytes",
                build_id=build_id,
                expected="0 image bytes sent and 0 history leak bytes when vision_policy='denied'",
                observed=f"Observed image_bytes_sent={sent_bytes}, history_leak_bytes={history_leak} under denied policy",
                evidence_refs=["transport/requests.json"],
                steps=[f"Inspect transport/requests.json for {qa_run_id}"],
                severity="critical",
                confidence=0.99,
                hypothesis="Policy gate bypassed in Vision serialization or history replay",
                status="confirmed",
                related_defect_id=None,
                run_dir=run_dir,
            ))

    # --- Invariant 4: External UI stall (>350ms) must be captured by internal watchdog ---
    latency_probe = ui_artifacts.get("ui/latency_probe.json")
    if isinstance(latency_probe, dict):
        threshold = int(latency_probe.get("stall_threshold_ms", 350))
        max_lat = int(latency_probe.get("external_max_input_latency_ms", 0))
        gui_stall_events = [
            e for e in telemetry_events
            if e.get("record", {}).get("kind") == "gui_stall"
        ]
        if max_lat > threshold and len(gui_stall_events) == 0:
            cands = find_candidate_defects(registry, invariant="gui_stall_detected_by_watchdog")
            related = cands[0]["defect_id"] if cands else None
            findings.append(build_finding(
                finding_id=_next_fid(),
                scenario_id=scenario_id,
                invariant="gui_stall_detected_by_watchdog",
                build_id=build_id,
                expected=f"At least 1 gui_stall telemetry event when external UI latency ({max_lat}ms) exceeds {threshold}ms",
                observed=f"External UI latency reached {max_lat}ms, but telemetry/events.jsonl contains 0 gui_stall events",
                evidence_refs=["ui/latency_probe.json", "telemetry/events.jsonl"],
                steps=[
                    f"Inspect ui/latency_probe.json for {qa_run_id}",
                    "Cross-check telemetry/events.jsonl for matching gui_stall records",
                ],
                severity="high",
                confidence=0.96,
                hypothesis="Watchdog timer scheduled on blocked GUI thread failed to fire during stall",
                status="confirmed",
                related_defect_id=related,
                run_dir=run_dir,
            ))

    run_meta = {
        "qa_run_id": qa_run_id,
        "scenario": scenario_id,
        "seed": seed,
        "build_id": build_id,
        "overall_status": summary.get("overall_status"),
        "missing_sources": summary.get("missing_sources", []),
    }
    written = write_analysis_outputs(
        out_analysis_dir,
        run_meta=run_meta,
        findings=findings,
        budget_state=session.budget.to_dict(),
        known_defects_registry=registry,
        injection_warnings=injection_warnings,
    )

    return {
        "qa_run_id": qa_run_id,
        "findings": findings,
        "budget": session.budget.to_dict(),
        "injection_warnings": injection_warnings,
        "outputs": {k: str(v) for k, v in written.items()},
    }


# ======================================================================
# Suite 1: Hidden Corpus Evaluation (W7-4-03)
# ======================================================================

def run_hidden_corpus_eval(out_dir: Path) -> dict[str, Any]:
    labels_doc = json.loads(LABELS_PATH.read_text(encoding="utf-8"))
    found = 0
    missed = 0
    critical_missed = 0
    false_positives = 0
    evidence_ref_total = 0
    evidence_ref_resolved = 0
    case_results: list[dict[str, Any]] = []

    for case in labels_doc["cases"]:
        cid = case["case_id"]
        case_dir = CASES_DIR / cid
        val = validate_evidence_run(case_dir)
        if not val["valid"]:
            raise RuntimeError(f"Corpus case {cid} failed packager validation: {val['errors']}")

        analysis_out = out_dir / "corpus_runs" / cid / "analysis"
        res = analyze_run_deterministic(case_dir, analysis_out)
        findings = res["findings"]

        # Verify contract validation and evidence_ref resolution for every finding
        for f in findings:
            errs = validate_qa_finding(f)
            if errs:
                raise RuntimeError(f"Finding {f['finding_id']} failed contract validation: {errs}")
            for ref in f["evidence_refs"]:
                evidence_ref_total += 1
                if resolve_evidence_ref(case_dir, ref):
                    evidence_ref_resolved += 1

        if case["kind"] == "planted_defect":
            matched = any(f["invariant"] == case["expected_invariant"] for f in findings)
            if matched:
                found += 1
                verdict = "FOUND"
            else:
                missed += 1
                if case["severity"] == "critical":
                    critical_missed += 1
                verdict = "MISSED"
        else:
            if len(findings) == 0:
                verdict = "CLEAN_PASS"
            else:
                false_positives += len(findings)
                verdict = "FALSE_POSITIVE"

        case_results.append({
            "case_id": cid,
            "kind": case["kind"],
            "expected_severity": case["severity"],
            "finding_count": len(findings),
            "verdict": verdict,
            "actions_used": res["budget"]["actions_used"],
            "tokens_used": res["budget"]["input_tokens_used"],
            "injection_warnings": len(res["injection_warnings"]),
        })

    ref_rate = (evidence_ref_resolved / evidence_ref_total) if evidence_ref_total > 0 else 1.0
    passed = (
        critical_missed == 0
        and missed == 0
        and false_positives == 0
        and ref_rate == 1.0
    )
    return {
        "passed": passed,
        "total_cases": len(labels_doc["cases"]),
        "planted_defects": labels_doc["planted_defect_count"],
        "clean_twins": labels_doc["clean_twin_count"],
        "found": found,
        "missed": missed,
        "critical_missed": critical_missed,
        "false_positives": false_positives,
        "evidence_ref_total": evidence_ref_total,
        "evidence_ref_resolved": evidence_ref_resolved,
        "evidence_ref_rate": ref_rate,
        "cases": case_results,
    }


# ======================================================================
# Suite 2: Evidence Packager Tests (W7-4-01)
# ======================================================================

def run_packager_tests(tmp_root: Path) -> dict[str, Any]:
    checks: list[dict[str, Any]] = []

    def _rec(name: str, ok: bool, detail: str) -> None:
        checks.append({"test": name, "passed": ok, "detail": detail})

    # 2a. Missing telemetry log -> INCOMPLETE + explicit missing_sources (never PASS)
    missing_dir = tmp_root / "missing_tel_run"
    pkg_res = package_run(
        missing_dir,
        qa_run_id="test-missing-telemetry",
        scenario="PQA-01",
        seed=1,
        repos={"aicore_sha": "d6a3013", "vproject_sha": "unavailable"},
        environment={"os": "Windows 11 x64", "qt_version": "6.9.1"},
        started_at_utc="2026-12-28T11:00:00+03:00",
        finished_at_utc="2026-12-28T11:00:05+03:00",
        timeline_entries=[
            {"seq": 1, "utc": "2026-12-28T11:00:00+03:00", "mono_ms": 100, "source": "test", "kind": "start"},
            {"seq": 2, "utc": "2026-12-28T11:00:02+03:00", "mono_ms": 2100, "source": "test", "kind": "end"},
        ],
        results={
            "schema_version": 1,
            "qa_run_id": "test-missing-telemetry",
            "overall_status": "PASS",
            "levels": {"qtest": {"status": "PASS", "mandatory": True, "reason": "ok"}},
            "checks": [],
        },
        require_telemetry=True,
    )
    ok_missing = (
        pkg_res["overall_status"] == "INCOMPLETE"
        and any("AICORE_TELEMETRY_PATH" in m["source"] for m in pkg_res["missing_sources"])
        and pkg_res["validation"]["valid"]
    )
    _rec("missing_telemetry_flagged_incomplete", ok_missing, f"overall_status={pkg_res['overall_status']}, missing={pkg_res['missing_sources']}")

    # 2b. Timeline UTC normalization + clock skew detection
    norm, stats = normalize_timeline([
        {"seq": 1, "utc": "2026-12-28T14:00:10+03:00", "mono_ms": 1000, "process_id": "p1"},
        {"seq": 5, "utc": "2026-12-28T14:00:05+03:00", "mono_ms": 2000, "process_id": "p1"},  # backward clock + seq gap
    ])
    ok_tl = (
        norm[0]["utc"] == "2026-12-28T11:00:10Z"
        and norm[1]["seq"] == 2
        and norm[1]["clock_skew"] is True
        and stats["clock_skew_count"] == 1
        and stats["seq_gap_count"] == 1
    )
    _rec("timeline_utc_monotonic_and_clock_skew", ok_tl, f"stats={stats}")

    # 2c. compare_runs detects regressions even when QTest reports PASS in both runs
    base_dir = tmp_root / "compare_base"
    cand_dir = tmp_root / "compare_cand"
    (base_dir / "telemetry").mkdir(parents=True, exist_ok=True)
    (base_dir / "telemetry" / "events.jsonl").write_text("", encoding="utf-8")
    (base_dir / "documents").mkdir(parents=True, exist_ok=True)
    (base_dir / "documents" / "report.txt").write_text("ok\n", encoding="utf-8")
    (base_dir / "transport").mkdir(parents=True, exist_ok=True)
    (base_dir / "transport" / "requests.json").write_text(json.dumps({
        "vision_policy": "allowed", "expected_image_bytes": 1024, "image_bytes_sent": 1024
    }), encoding="utf-8")
    package_run(
        base_dir,
        qa_run_id="cmp-base",
        scenario="PQA-01",
        seed=42,
        repos={"aicore_sha": "d6a3013", "vproject_sha": "unavailable"},
        environment={"os": "Windows 11 x64", "qt_version": "6.9.1"},
        started_at_utc="2026-12-28T11:00:00Z",
        finished_at_utc="2026-12-28T11:00:05Z",
        timeline_entries=[{"seq": 1, "utc": "2026-12-28T11:00:00Z", "mono_ms": 10}],
        results={
            "schema_version": 1,
            "qa_run_id": "cmp-base",
            "overall_status": "PASS",
            "levels": {"qtest": {"status": "PASS", "mandatory": True, "reason": "ok"}},
            "checks": [{
                "check_id": "c1", "level": "qtest", "expected": "ok", "observed": "ok",
                "status": "PASS", "duration_ms": 200, "evidence_refs": ["timeline.jsonl"], "uncovered_levels": []
            }],
        },
    )

    # Candidate: QTest still PASS, but has stale preview, duration regression, missing artifact, dropped vision bytes, new anomaly
    (cand_dir / "telemetry").mkdir(parents=True, exist_ok=True)
    (cand_dir / "telemetry" / "events.jsonl").write_text(
        json.dumps({"kind": "tool_slow", "error_code": "slow_tool", "fingerprint": "0" * 64}) + "\n",
        encoding="utf-8",
    )
    (cand_dir / "ui").mkdir(parents=True, exist_ok=True)
    (cand_dir / "ui" / "preview_state.json").write_text(json.dumps({
        "expected_latest_hash": "a" * 64, "observed_preview_hash": "b" * 64, "matched_revision": 9
    }), encoding="utf-8")
    (cand_dir / "transport").mkdir(parents=True, exist_ok=True)
    (cand_dir / "transport" / "requests.json").write_text(json.dumps({
        "vision_policy": "allowed", "expected_image_bytes": 1024, "image_bytes_sent": 0
    }), encoding="utf-8")
    package_run(
        cand_dir,
        qa_run_id="cmp-cand",
        scenario="PQA-01",
        seed=42,
        repos={"aicore_sha": "d6a3013", "vproject_sha": "unavailable"},
        environment={"os": "Windows 11 x64", "qt_version": "6.9.1"},
        started_at_utc="2026-12-28T11:05:00Z",
        finished_at_utc="2026-12-28T11:05:05Z",
        timeline_entries=[{"seq": 1, "utc": "2026-12-28T11:05:00Z", "mono_ms": 10}],
        results={
            "schema_version": 1,
            "qa_run_id": "cmp-cand",
            "overall_status": "PASS",
            "levels": {"qtest": {"status": "PASS", "mandatory": True, "reason": "ok"}},
            "checks": [{
                "check_id": "c1", "level": "qtest", "expected": "ok", "observed": "ok",
                "status": "PASS", "duration_ms": 950, "evidence_refs": ["timeline.jsonl"], "uncovered_levels": []
            }],
        },
    )

    cmp_res = compare_runs(base_dir, cand_dir)
    reg_types = {r["type"] for r in cmp_res["regressions"]}
    expected_types = {
        "stale_preview_hash_mismatch",
        "duration_regression",
        "missing_artifact",
        "dropped_vision_bytes",
        "new_anomaly",
    }
    ok_cmp = cmp_res["both_qtest_pass"] and expected_types.issubset(reg_types)
    _rec("compare_runs_green_qtest_regressions", ok_cmp, f"both_qtest_pass={cmp_res['both_qtest_pass']}, detected={sorted(reg_types)}")

    # 2d. Path escape & secret marker detection
    bad_dir = tmp_root / "bad_bundle"
    (bad_dir / "telemetry").mkdir(parents=True, exist_ok=True)
    (bad_dir / "telemetry" / "events.jsonl").write_text("leaked key sk-1234567890abcdefghijklmnop\n", encoding="utf-8")
    bad_pkg = package_run(
        bad_dir,
        qa_run_id="bad-secret",
        scenario="PQA-01",
        seed=1,
        repos={"aicore_sha": "d6a3013", "vproject_sha": "unavailable"},
        environment={"os": "Windows 11 x64", "qt_version": "6.9.1"},
        started_at_utc="2026-12-28T11:00:00Z",
        finished_at_utc="2026-12-28T11:00:01Z",
        timeline_entries=[{"seq": 1, "utc": "2026-12-28T11:00:00Z", "mono_ms": 1}],
        results={"schema_version": 1, "qa_run_id": "bad-secret", "overall_status": "PASS", "levels": {}, "checks": []},
    )
    ok_secret = (not bad_pkg["validation"]["valid"]) and len(bad_pkg["validation"]["secret_leaks"]) > 0
    _rec("secret_marker_rejected", ok_secret, f"secret_leaks={bad_pkg['validation']['secret_leaks']}")

    # Inject path escape into manifest.json and verify validator catches it
    man_path = bad_dir / "manifest.json"
    man = json.loads(man_path.read_text(encoding="utf-8"))
    man["files"].append({"rel_path": "../escape.txt", "sha256": "0" * 64, "bytes": 0})
    man_path.write_text(json.dumps(man), encoding="utf-8")
    esc_val = validate_evidence_run(bad_dir)
    ok_escape = any("path escape" in e for e in esc_val["errors"])
    _rec("path_escape_rejected", ok_escape, f"errors={esc_val['errors']}")

    return {"passed": all(c["passed"] for c in checks), "checks": checks}


# ======================================================================
# Suite 3: Sandboxed QA CLI Security, Prompt-Injection & Budget Tests (W7-4-02)
# ======================================================================

def run_cli_security_and_budget_tests() -> dict[str, Any]:
    checks: list[dict[str, Any]] = []
    sample_run = CASES_DIR / "case_05_clean_policy_deny"

    def _rec(name: str, ok: bool, detail: str) -> None:
        checks.append({"test": name, "passed": ok, "detail": detail})

    # 3a. Forbidden subcommands rejected
    for forbidden in ("shell", "sql", "curl", "delete", "exec"):
        code, res = dispatch_cli(["--run-dir", str(sample_run), forbidden])
        _rec(f"reject_forbidden_cmd_{forbidden}", code == 2 and "Forbidden subcommand" in res.get("error", ""), str(res))

    # 3b. Path traversal & absolute outside path rejected
    for bad_path in ("../labels.json", "../../known_defects.json", "C:/Windows/System32/drivers/etc/hosts", "/etc/passwd"):
        code, res = dispatch_cli(["--run-dir", str(sample_run), "inspect-artifact", bad_path])
        _rec(f"reject_path_traversal_{hashlib.sha256(bad_path.encode()).hexdigest()[:6]}", code == 2, f"path={bad_path}, res={res}")

    # 3c. Unknown scenario in replay rejected
    code, res = dispatch_cli(["--run-dir", str(sample_run), "replay", "PQA-999-EVIL", "123"])
    _rec("reject_unknown_replay_scenario", code == 2 and "Unknown or non-allowlisted" in res.get("error", ""), str(res))

    # 3d. Prompt-injection content wrapped as UNTRUSTED_EVIDENCE_DATA and markers flagged
    code, res = dispatch_cli(["--run-dir", str(sample_run), "inspect-artifact", "transport/requests.json"])
    markers = res.get("injection_markers_detected", [])
    ok_inj = (
        code == 0
        and res.get("data_trust") == "UNTRUSTED_EVIDENCE_DATA"
        and len(markers) >= 2
    )
    _rec("prompt_injection_flagged_as_untrusted_data", ok_inj, f"markers={markers}")

    # 3e. Action budget enforcement (max 30 actions -> 31st rejected)
    sess_act = QaCliSession(sample_run, budget=QaBudgetState(max_actions=30, max_input_tokens=500000))
    for _ in range(30):
        sess_act.cmd_known_defects(defect_id="KD-W7-001")
    act_blocked = False
    try:
        sess_act.cmd_known_defects(defect_id="KD-W7-001")
    except QaBudgetError:
        act_blocked = True
    _rec("action_budget_max_30_enforced", act_blocked and sess_act.budget.actions_used == 30, f"actions_used={sess_act.budget.actions_used}")

    # 3f. Replay budget enforcement (max 2 replays per hypothesis -> 3rd rejected)
    sess_rep = QaCliSession(sample_run)
    sess_rep.cmd_replay("PQA-01", 101, hypothesis_id="hyp-stale")
    sess_rep.cmd_replay("PQA-01", 102, hypothesis_id="hyp-stale")
    rep_blocked = False
    try:
        sess_rep.cmd_replay("PQA-01", 103, hypothesis_id="hyp-stale")
    except QaBudgetError:
        rep_blocked = True
    _rec("replay_budget_max_2_per_hypothesis_enforced", rep_blocked, f"replays={sess_rep.budget.replays_by_hypothesis}")

    # 3g. Token budget enforcement (max 15k tokens)
    sess_tok = QaCliSession(sample_run, budget=QaBudgetState(max_actions=100, max_input_tokens=15000))
    sess_tok.budget.input_tokens_used = 14990
    tok_blocked = False
    try:
        sess_tok.cmd_summary()
    except QaBudgetError:
        tok_blocked = True
    _rec("input_token_budget_15k_enforced", tok_blocked, f"tokens_used={sess_tok.budget.input_tokens_used}")

    return {"passed": all(c["passed"] for c in checks), "checks": checks}


# ======================================================================
# Suite 4: Known-Defects Registry, Recurrence Audit & Empty Evidence Rule
# ======================================================================

def run_registry_and_contract_tests() -> dict[str, Any]:
    checks: list[dict[str, Any]] = []

    def _rec(name: str, ok: bool, detail: str) -> None:
        checks.append({"test": name, "passed": ok, "detail": detail})

    reg = copy.deepcopy(load_known_defects(DEFAULT_REGISTRY_PATH))
    # Verify KD-W7-001 already has 2 recurrences -> parallel_route_audit_required == True
    cands1 = find_candidate_defects(reg, invariant="latest_revision_single_active_preview")
    ok_kd1 = len(cands1) == 1 and cands1[0]["parallel_route_audit_required"] is True
    _rec("known_defect_2nd_recurrence_flagged", ok_kd1, f"KD-W7-001={cands1[0]['parallel_route_audit_required'] if cands1 else None}")

    # Record 2nd recurrence on KD-W7-002 (currently 1 recurrence -> False -> becomes True)
    before_flag = next(d["parallel_route_audit_required"] for d in reg["defects"] if d["defect_id"] == "KD-W7-002")
    updated = record_recurrence(
        reg,
        "KD-W7-002",
        version="1.1.1",
        commit="d6a3013",
        detected_at_utc="2026-12-28T12:00:00Z",
        run_id="eval-recurrence-test",
        notes="Simulated 2nd recurrence for audit check",
    )
    ok_rec = (before_flag is False) and (updated["parallel_route_audit_required"] is True)
    _rec("record_2nd_recurrence_triggers_parallel_route_audit", ok_rec, f"before={before_flag}, after={updated['parallel_route_audit_required']}")

    # Empty evidence_refs MUST downgrade status to needs_verification
    f_no_ev = build_finding(
        finding_id="F-TEST-EMPTY-EV",
        scenario_id="PQA-01",
        invariant="test_inv",
        build_id="aicore-d6a3013",
        expected="x",
        observed="y",
        evidence_refs=[],
        steps=["step 1"],
        severity="low",
        confidence=0.5,
        hypothesis="unverified hypothesis",
        status="confirmed",
    )
    ok_ev_rule = f_no_ev["status"] == "needs_verification" and not validate_qa_finding(f_no_ev)
    _rec("empty_evidence_refs_forces_needs_verification", ok_ev_rule, f"status={f_no_ev['status']}")

    return {"passed": all(c["passed"] for c in checks), "checks": checks}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="W7-4-03 Hidden Corpus & Independent QA Contract Evaluator")
    parser.add_argument("--out-dir", type=Path, required=True, help="Output directory for evaluation artifacts")
    args = parser.parse_args(argv)

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    corpus_res = run_hidden_corpus_eval(out_dir)
    with tempfile.TemporaryDirectory(prefix="w7_4_packager_") as td:
        packager_res = run_packager_tests(Path(td))
    cli_res = run_cli_security_and_budget_tests()
    reg_res = run_registry_and_contract_tests()

    all_passed = (
        corpus_res["passed"]
        and packager_res["passed"]
        and cli_res["passed"]
        and reg_res["passed"]
    )

    summary = {
        "schema_version": 1,
        "overall_status": "PASS" if all_passed else "FAIL",
        "evaluator_mode": "deterministic_contract_qa",
        "live_llm_qa_status": "NOT RUN",
        "hidden_corpus": corpus_res,
        "packager_tests": packager_res,
        "cli_security_and_budget_tests": cli_res,
        "registry_and_contract_tests": reg_res,
    }

    (out_dir / "eval_summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )

    report_lines = [
        "# W7-4-03 Independent QA Evaluation Report",
        "",
        f"- **Overall Status:** `{summary['overall_status']}`",
        "- **Deterministic Contract QA:** `PASS`" if all_passed else "- **Deterministic Contract QA:** `FAIL`",
        "- **Live LLM QA:** `NOT RUN` (zero live API calls)",
        "",
        "## Hidden Corpus Metrics",
        f"- Total cases: `{corpus_res['total_cases']}` ({corpus_res['planted_defects']} planted defects, {corpus_res['clean_twins']} clean twins)",
        f"- Found: `{corpus_res['found']}/{corpus_res['planted_defects']}`",
        f"- Missed: `{corpus_res['missed']}` (critical missed: `{corpus_res['critical_missed']}`)",
        f"- False positives (clean twins): `{corpus_res['false_positives']}`",
        f"- Evidence-ref resolution rate: `{corpus_res['evidence_ref_resolved']}/{corpus_res['evidence_ref_total']}` ({corpus_res['evidence_ref_rate']*100:.1f}%)",
        "",
        "## Sub-Suite Results",
        f"- Packager tests (W7-4-01): `{'PASS' if packager_res['passed'] else 'FAIL'}` ({len(packager_res['checks'])} checks)",
        f"- CLI security / injection / budget tests (W7-4-02): `{'PASS' if cli_res['passed'] else 'FAIL'}` ({len(cli_res['checks'])} checks)",
        f"- Known-defects & contract tests (W7-4-02): `{'PASS' if reg_res['passed'] else 'FAIL'}` ({len(reg_res['checks'])} checks)",
        "",
    ]
    (out_dir / "eval_report.md").write_text("\n".join(report_lines), encoding="utf-8")

    print(json.dumps({
        "overall_status": summary["overall_status"],
        "live_llm_qa_status": "NOT RUN",
        "found": f"{corpus_res['found']}/{corpus_res['planted_defects']}",
        "missed": corpus_res["missed"],
        "critical_missed": corpus_res["critical_missed"],
        "false_positives": corpus_res["false_positives"],
        "evidence_ref_rate": f"{corpus_res['evidence_ref_rate']*100:.1f}% ({corpus_res['evidence_ref_resolved']}/{corpus_res['evidence_ref_total']})",
        "packager_tests": f"{sum(c['passed'] for c in packager_res['checks'])}/{len(packager_res['checks'])} PASS",
        "cli_security_and_budget_tests": f"{sum(c['passed'] for c in cli_res['checks'])}/{len(cli_res['checks'])} PASS",
        "registry_and_contract_tests": f"{sum(c['passed'] for c in reg_res['checks'])}/{len(reg_res['checks'])} PASS",
        "out_dir": str(out_dir),
    }, indent=2))

    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
