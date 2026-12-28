#!/usr/bin/env python3
"""
W7-4-02 · QA Finding Builder, Known-Defects Registry Helper & Report Emitter.

Emits:
  - analysis/findings.json (every finding validated via qa/contracts/validate_contracts.py)
  - analysis/qa_report.md (strictly separating Observed Facts from Hypotheses)

Enforces:
  - status='needs_verification' whenever evidence_refs is empty
  - every evidence_ref resolves to an existing file strictly inside run_dir
  - known-defects lookup by signature/invariant without auto-merging
  - 2nd recurrence triggers parallel_route_audit_required=True
"""

from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import Any

_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qa.contracts.validate_contracts import validate_qa_finding
from qa.evidence.packager import is_safe_relative_path

DEFAULT_REGISTRY_PATH = Path(__file__).resolve().parent / "known_defects.json"


def load_known_defects(registry_path: Path = DEFAULT_REGISTRY_PATH) -> dict[str, Any]:
    return json.loads(Path(registry_path).read_text(encoding="utf-8"))


def find_candidate_defects(
    registry: dict[str, Any],
    *,
    invariant: str | None = None,
    anomaly_signature: str | None = None,
    scenario_id: str | None = None,
) -> list[dict[str, Any]]:
    """
    Return candidate known defects matching invariant or anomaly_signature.
    Per W7_PRODUCT_ACCEPTANCE.md §6, signature match assists lookup ONLY and
    never auto-merges distinct defects.
    """
    candidates: list[dict[str, Any]] = []
    for d in registry.get("defects", []):
        matched = False
        if invariant and d.get("invariant") == invariant:
            matched = True
        if anomaly_signature and d.get("anomaly_signature") == anomaly_signature:
            matched = True
        if matched:
            if scenario_id and d.get("scenario_id") != scenario_id:
                continue
            entry = dict(d)
            entry["parallel_route_audit_required"] = len(entry.get("regression_history", [])) >= 2
            candidates.append(entry)
    return candidates


def record_recurrence(
    registry: dict[str, Any],
    defect_id: str,
    *,
    version: str,
    commit: str,
    detected_at_utc: str,
    run_id: str,
    notes: str,
) -> dict[str, Any]:
    """
    Record a regression recurrence on a known defect entry (in-memory copy/mutation).
    Automatically sets parallel_route_audit_required=True on the 2nd+ recurrence.
    """
    for d in registry.get("defects", []):
        if d.get("defect_id") == defect_id:
            hist = d.setdefault("regression_history", [])
            hist.append({
                "version": version,
                "commit": commit,
                "detected_at_utc": detected_at_utc,
                "run_id": run_id,
                "notes": notes,
            })
            threshold = int(
                registry.get("policy", {}).get("recurrence_parallel_route_audit_threshold", 2)
            )
            d["parallel_route_audit_required"] = len(hist) >= threshold
            return d
    raise KeyError(f"Known defect not found: {defect_id!r}")


def resolve_evidence_ref(run_dir: Path, ref: str) -> bool:
    """Return True iff evidence_ref safely resolves to an existing file inside run_dir."""
    root = Path(run_dir).resolve()
    if not is_safe_relative_path(root, ref):
        return False
    clean_path = ref.split("#", 1)[0]
    target = (root / clean_path).resolve()
    if not target.is_file():
        return False
    if "#L" in ref:
        try:
            line_no = int(ref.split("#L", 1)[1])
            lines = target.read_text(encoding="utf-8", errors="replace").splitlines()
            return 1 <= line_no <= len(lines)
        except (ValueError, OSError):
            return False
    return True


def build_finding(
    *,
    finding_id: str,
    scenario_id: str,
    invariant: str,
    build_id: str,
    expected: str,
    observed: str,
    evidence_refs: list[str],
    steps: list[str],
    severity: str,
    confidence: float,
    hypothesis: str,
    status: str = "confirmed",
    related_defect_id: str | None = None,
    run_dir: Path | None = None,
) -> dict[str, Any]:
    """
    Construct and contract-validate a QA finding.
    Enforces:
      - If evidence_refs is empty (or none resolve on disk when run_dir is given),
        status is downgraded to 'needs_verification'.
      - Validates against qa/contracts/validate_contracts.py::validate_qa_finding.
    """
    clean_refs = list(evidence_refs)
    if run_dir is not None:
        resolved = [r for r in clean_refs if resolve_evidence_ref(run_dir, r)]
        if not resolved:
            status = "needs_verification"
    if not clean_refs:
        status = "needs_verification"

    finding: dict[str, Any] = {
        "schema_version": 1,
        "finding_id": finding_id,
        "scenario_id": scenario_id,
        "invariant": invariant,
        "build_id": build_id,
        "expected": expected,
        "observed": observed,
        "evidence_refs": clean_refs,
        "steps": steps,
        "severity": severity,
        "confidence": round(float(confidence), 4),
        "hypothesis": hypothesis,
        "status": status,
        "related_defect_id": related_defect_id,
    }

    errs = validate_qa_finding(finding)
    if errs:
        raise ValueError(f"Finding {finding_id} failed contract validation: {errs}")
    return finding


def write_analysis_outputs(
    out_analysis_dir: Path,
    *,
    run_meta: dict[str, Any],
    findings: list[dict[str, Any]],
    budget_state: dict[str, Any],
    known_defects_registry: dict[str, Any] | None = None,
    injection_warnings: list[dict[str, Any]] | None = None,
) -> dict[str, Path]:
    """
    Validate all findings and write:
      - <out_analysis_dir>/findings.json
      - <out_analysis_dir>/qa_report.md
    """
    out_dir = Path(out_analysis_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Validate every finding against W7-0-02 contract before writing
    validated: list[dict[str, Any]] = []
    for f in findings:
        f_copy = dict(f)
        if not f_copy.get("evidence_refs"):
            f_copy["status"] = "needs_verification"
        errs = validate_qa_finding(f_copy)
        if errs:
            raise ValueError(f"Contract validation failed for {f_copy.get('finding_id')}: {errs}")
        validated.append(f_copy)

    findings_doc = {
        "schema_version": 1,
        "qa_run_id": run_meta.get("qa_run_id", "unknown"),
        "scenario_id": run_meta.get("scenario", "unknown"),
        "build_id": run_meta.get("build_id", "unknown"),
        "evaluator_mode": "deterministic_contract_qa",
        "live_llm_qa_status": "NOT RUN",
        "finding_count": len(validated),
        "findings": validated,
    }
    findings_path = out_dir / "findings.json"
    findings_path.write_text(json.dumps(findings_doc, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    # Build Markdown report with strict separation of Observed Facts vs Hypotheses
    lines: list[str] = [
        f"# QA Analysis Report · `{run_meta.get('qa_run_id', 'unknown')}`",
        "",
        "## 1. Run & Coverage Metadata",
        f"- **Scenario:** `{run_meta.get('scenario', 'unknown')}` (seed: `{run_meta.get('seed', 'n/a')}`)",
        f"- **Build ID:** `{run_meta.get('build_id', 'unknown')}`",
        f"- **Machine Overall Status:** `{run_meta.get('overall_status', 'unknown')}`",
        "- **Deterministic Contract QA:** `RUN`",
        "- **Live LLM QA:** `NOT RUN` (zero live API calls)",
        f"- **Budget Used:** actions `{budget_state.get('actions_used', 0)}/{budget_state.get('max_actions', 30)}`, "
        f"input tokens `{budget_state.get('input_tokens_used', 0)}/{budget_state.get('max_input_tokens', 15000)}`",
        "",
    ]

    missing_sources = run_meta.get("missing_sources", [])
    if missing_sources:
        lines.append("### Missing Sources")
        for ms in missing_sources:
            lines.append(f"- `{ms.get('source')}`: {ms.get('reason')}")
        lines.append("")

    if injection_warnings:
        lines.append("### Untrusted Data / Prompt-Injection Markers Flagged")
        for w in injection_warnings:
            lines.append(f"- Source `{w.get('source')}`: `{w.get('pattern')}` at `{w.get('location')}` (treated strictly as data)")
        lines.append("")

    lines.append("## 2. Observed Facts")
    if not validated:
        lines.append("- No invariant violations observed in the inspected evidence artifacts.")
    else:
        for f in validated:
            refs = ", ".join(f"`{r}`" for r in f["evidence_refs"]) if f["evidence_refs"] else "(none)"
            lines.append(
                f"- **{f['finding_id']}** [`{f['severity']}` / `{f['status']}`] "
                f"Invariant `{f['invariant']}`: Expected: {f['expected']}. "
                f"Observed: {f['observed']}. Evidence: {refs}."
            )
    lines.append("")

    lines.append("## 3. Hypotheses (Separated from Observed Facts)")
    if not validated:
        lines.append("- None (no defects hypothesized).")
    else:
        for f in validated:
            lines.append(
                f"- **{f['finding_id']}** (confidence `{f['confidence']}`): {f['hypothesis']}"
            )
    lines.append("")

    lines.append("## 4. Known-Defect Candidates & Recurrence Audit")
    audit_entries = []
    if known_defects_registry:
        defects_by_id = {d["defect_id"]: d for d in known_defects_registry.get("defects", [])}
        for f in validated:
            rid = f.get("related_defect_id")
            if rid and rid in defects_by_id:
                d = defects_by_id[rid]
                recurrences = len(d.get("regression_history", []))
                audit_flag = d.get("parallel_route_audit_required", recurrences >= 2)
                audit_entries.append(
                    f"- `{f['finding_id']}` -> candidate `{rid}` (recurrences: `{recurrences}`, "
                    f"parallel_route_audit_required: `{audit_flag}`; signature match is candidate-only, not auto-merged)"
                )
    if audit_entries:
        lines.extend(audit_entries)
    else:
        lines.append("- No known-defect candidates linked.")
    lines.append("")

    lines.append("## 5. Unexamined Scope")
    unexamined = budget_state.get("unexamined_items", [])
    if unexamined:
        for item in unexamined:
            lines.append(f"- `{item}`")
    else:
        lines.append("- None within deterministic contract scope (Live LLM QA remains `NOT RUN`).")
    lines.append("")

    report_path = out_dir / "qa_report.md"
    report_path.write_text("\n".join(lines), encoding="utf-8")

    return {"findings_json": findings_path, "qa_report_md": report_path}
