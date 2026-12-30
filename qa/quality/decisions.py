"""W8-R3-03: Separate decision journal, cross-build defect lifecycle & dry-run previews.

Strict isolation:
- Pure Python 3 stdlib only (no urllib, http, socket, psycopg2, or external calls).
- Owns ONLY decisions.jsonl, defects.json, export_ledger.json, and previews/.
- Never mutates or deletes watch.py derived report files.
"""
from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import tempfile
from typing import Any

JOURNAL_FILE = "decisions.jsonl"
DEFECTS_FILE = "defects.json"
LEDGER_FILE = "export_ledger.json"
PREVIEWS_DIR = "previews"

STATES = frozenset({
    "needs_verification",
    "reproduced",
    "assigned",
    "fixed",
    "independently_verified",
    "recurred",
    "rejected",
})

ALLOWED_TRANSITIONS: dict[str, frozenset[str]] = {
    "needs_verification": frozenset({"reproduced", "rejected"}),
    "reproduced": frozenset({"assigned", "rejected"}),
    "assigned": frozenset({"fixed", "rejected"}),
    "fixed": frozenset({"independently_verified", "recurred"}),
    "independently_verified": frozenset({"recurred"}),
    "recurred": frozenset({"assigned", "rejected"}),
    "rejected": frozenset(),
}

PREVIEW_TARGETS = frozenset({"tracker", "notification"})
_NON_EMPTY_SAFE_ID = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}$")
_TOKEN_RE = re.compile(r"(\d+|\D+)")


def _now_iso(now_utc: str | None = None) -> str:
    if now_utc is not None:
        return str(now_utc)
    return datetime.now(timezone.utc).isoformat()


def _require_text(value: Any, field: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f"{field} must be a non-empty string")
    return value.strip()


def _opt_text(value: Any) -> str | None:
    if value is None:
        return None
    if not isinstance(value, str):
        raise ValueError(f"expected string or None, got {type(value).__name__}")
    stripped = value.strip()
    return stripped or None


def _atomic_write_text(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(content)
            fh.flush()
            os.fsync(fh.fileno())
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _append_journal_event(out: Path, event: dict[str, Any]) -> None:
    out.mkdir(parents=True, exist_ok=True)
    journal_path = out / JOURNAL_FILE
    line = json.dumps(event, ensure_ascii=False, separators=(",", ":")) + "\n"
    with journal_path.open("a", encoding="utf-8", newline="\n") as fh:
        fh.write(line)
        fh.flush()
        os.fsync(fh.fileno())


def defect_id_for_signature(scenario_signature: str) -> str:
    """Compute canonical cross-build defect ID from a verified scenario signature."""
    sig = _require_text(scenario_signature, "scenario_signature")
    digest = hashlib.sha256(sig.encode("utf-8")).hexdigest()[:12]
    return f"DEF-{digest}"


def _signal_scoped_id(signal_id: str) -> str:
    sig = _require_text(signal_id, "signal_id")
    digest = hashlib.sha256(sig.encode("utf-8")).hexdigest()[:12]
    return f"SIG-{digest}"


def _tokenize_build(build_id: str) -> list[tuple[bool, int | str]]:
    tokens: list[tuple[bool, int | str]] = []
    for part in _TOKEN_RE.findall(build_id):
        if part.isdigit():
            tokens.append((True, int(part)))
        else:
            tokens.append((False, part.lower()))
    return tokens


def _is_build_newer(
    candidate_build: str,
    fix_build: str,
    *,
    candidate_seq: int | None = None,
    fix_seq: int | None = None,
    pre_fix_builds: set[str] | None = None,
) -> bool:
    if candidate_build == fix_build:
        return False
    if candidate_seq is not None and fix_seq is not None:
        return candidate_seq > fix_seq
    if pre_fix_builds and candidate_build in pre_fix_builds:
        return False
    c_tokens = _tokenize_build(candidate_build)
    f_tokens = _tokenize_build(fix_build)
    if len(c_tokens) == len(f_tokens):
        same_structure = all(
            (ci == fi and (ci or cv == fv))
            for (ci, cv), (fi, fv) in zip(c_tokens, f_tokens)
        )
        if same_structure:
            c_nums = [cv for ci, cv in c_tokens if ci]
            f_nums = [fv for fi, fv in f_tokens if fi]
            if c_nums and f_nums:
                return c_nums > f_nums
    # Structurally distinct non-matching opaque build IDs (e.g. git SHAs) not seen before the fix.
    return True


def load_journal(out: Path | str) -> list[dict[str, Any]]:
    """Read append-only decisions.jsonl without modifying anything."""
    path = Path(out) / JOURNAL_FILE
    if not path.is_file():
        return []
    events: list[dict[str, Any]] = []
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line:
            continue
        try:
            event = json.loads(line)
        except json.JSONDecodeError as exc:
            raise ValueError(f"corrupt JSONL line {lineno} in {path}") from exc
        if not isinstance(event, dict):
            raise ValueError(f"invalid event at line {lineno} in {path}")
        events.append(event)
    return events


def _apply_event(defects: dict[str, dict[str, Any]], event: dict[str, Any]) -> None:
    defect_id = event["defect_id"]
    kind = event.get("event_type", "transition")
    rec = defects.get(defect_id)
    if rec is None:
        rec = {
            "defect_id": defect_id,
            "scenario_signature": event.get("scenario_signature"),
            "state": "needs_verification",
            "signal_ids": [],
            "builds": [],
            "pre_fix_builds": [],
            "evidence_refs": [],
            "qa_evidence_ref": None,
            "orig_evidence_ref": None,
            "assignee": None,
            "developer_actor": None,
            "fix_build_id": None,
            "fix_build_seq": None,
            "fix_commit": None,
            "verified_build_id": None,
            "verified_evidence_ref": None,
            "verifier_actor": None,
            "rejected_reason": None,
            "created_utc": event.get("utc"),
            "updated_utc": event.get("utc"),
            "event_count": 0,
        }
        defects[defect_id] = rec

    if event.get("scenario_signature") and not rec["scenario_signature"]:
        rec["scenario_signature"] = event["scenario_signature"]
    if event.get("signal_id") and event["signal_id"] not in rec["signal_ids"]:
        rec["signal_ids"].append(event["signal_id"])
    if event.get("build_id") and event["build_id"] not in rec["builds"]:
        rec["builds"].append(event["build_id"])
    for ref_key in ("qa_evidence_ref", "orig_evidence_ref", "verified_evidence_ref"):
        ref_val = event.get(ref_key)
        if ref_val and ref_val not in rec["evidence_refs"]:
            rec["evidence_refs"].append(ref_val)

    if kind == "transition":
        new_state = event["state"]
        rec["state"] = new_state
        if new_state == "reproduced":
            rec["qa_evidence_ref"] = event.get("qa_evidence_ref")
            if not rec["orig_evidence_ref"]:
                rec["orig_evidence_ref"] = event.get("orig_evidence_ref") or event.get("qa_evidence_ref")
        elif new_state == "assigned":
            rec["assignee"] = event.get("assignee")
        elif new_state == "fixed":
            rec["developer_actor"] = event.get("developer_actor") or event.get("actor")
            rec["fix_build_id"] = event.get("fix_build_id")
            rec["fix_build_seq"] = event.get("build_seq")
            rec["fix_commit"] = event.get("fix_commit")
            rec["pre_fix_builds"] = list(rec["builds"])
            if rec["fix_build_id"] and rec["fix_build_id"] not in rec["pre_fix_builds"]:
                rec["pre_fix_builds"].append(rec["fix_build_id"])
            # Reset prior verification metadata when a new fix lands.
            rec["verified_build_id"] = None
            rec["verified_evidence_ref"] = None
            rec["verifier_actor"] = None
        elif new_state == "independently_verified":
            rec["verifier_actor"] = event.get("actor")
            if event.get("orig_evidence_ref"):
                rec["orig_evidence_ref"] = event["orig_evidence_ref"]
            rec["verified_build_id"] = event.get("verified_build_id")
            rec["verified_evidence_ref"] = event.get("verified_evidence_ref")
        elif new_state == "recurred":
            rec["qa_evidence_ref"] = event.get("qa_evidence_ref")
        elif new_state == "rejected":
            rec["rejected_reason"] = event.get("reason")
    elif kind == "reproduction_linked":
        if event.get("qa_evidence_ref"):
            rec["qa_evidence_ref"] = event["qa_evidence_ref"]

    rec["updated_utc"] = event.get("utc")
    rec["event_count"] += 1


def _materialize_defects(events: list[dict[str, Any]]) -> dict[str, dict[str, Any]]:
    defects: dict[str, dict[str, Any]] = {}
    for event in events:
        _apply_event(defects, event)
    return defects


def _save_defects(out: Path, defects: dict[str, dict[str, Any]]) -> None:
    _atomic_write_text(
        out / DEFECTS_FILE,
        json.dumps(defects, ensure_ascii=False, sort_keys=True, indent=2) + "\n",
    )


def load_defects(out: Path | str) -> dict[str, dict[str, Any]]:
    """Return materialized defect map derived from decisions.jsonl (read-only)."""
    events = load_journal(out)
    if events:
        return _materialize_defects(events)
    path = Path(out) / DEFECTS_FILE
    if not path.is_file():
        return {}
    data = json.loads(path.read_text(encoding="utf-8"))
    return data if isinstance(data, dict) else {}


def load_signal_annotations(out: Path | str) -> dict[str, dict[str, Any]]:
    """Read-only mapping from signal_id -> {defect_id, state, ...} for watch.py."""
    defects = load_defects(out)
    annotations: dict[str, dict[str, Any]] = {}
    for defect_id, rec in defects.items():
        for signal_id in rec.get("signal_ids", []):
            annotations[signal_id] = {
                "defect_id": defect_id,
                "state": rec["state"],
                "scenario_signature": rec.get("scenario_signature"),
                "assignee": rec.get("assignee"),
                "fix_build_id": rec.get("fix_build_id"),
                "verified_build_id": rec.get("verified_build_id"),
                "rejected_reason": rec.get("rejected_reason"),
                "builds": list(rec.get("builds", [])),
            }
    return annotations


def record_decision(
    out: Path | str,
    *,
    defect_id: str | None = None,
    signal_id: str | None = None,
    build_id: str | None = None,
    state: str,
    actor: str,
    scenario_signature: str | None = None,
    qa_evidence_ref: str | None = None,
    orig_evidence_ref: str | None = None,
    assignee: str | None = None,
    developer_actor: str | None = None,
    fix_build_id: str | None = None,
    fix_commit: str | None = None,
    verified_build_id: str | None = None,
    verified_evidence_ref: str | None = None,
    reason: str | None = None,
    build_seq: int | None = None,
    note: str | None = None,
    now_utc: str | None = None,
) -> dict[str, Any]:
    """Validate and append a strict lifecycle transition to decisions.jsonl."""
    out = Path(out)
    actor_clean = _require_text(actor, "actor")
    state_clean = _require_text(state, "state")
    if state_clean not in STATES or state_clean == "needs_verification":
        raise ValueError(f"invalid target state: {state_clean}")

    sig_clean = _opt_text(scenario_signature)
    signal_clean = _opt_text(signal_id)
    build_clean = _opt_text(build_id)
    qa_ev_clean = _opt_text(qa_evidence_ref)
    orig_ev_clean = _opt_text(orig_evidence_ref)
    assignee_clean = _opt_text(assignee)
    dev_actor_clean = _opt_text(developer_actor)
    fix_build_clean = _opt_text(fix_build_id)
    fix_commit_clean = _opt_text(fix_commit)
    ver_build_clean = _opt_text(verified_build_id)
    ver_ev_clean = _opt_text(verified_evidence_ref)
    reason_clean = _opt_text(reason)
    note_clean = _opt_text(note)

    if build_seq is not None and (type(build_seq) is not int or build_seq < 0):
        raise ValueError("build_seq must be a non-negative int")

    defects = _materialize_defects(load_journal(out))

    resolved_id = _opt_text(defect_id)
    if resolved_id is None:
        if sig_clean is not None:
            resolved_id = defect_id_for_signature(sig_clean)
        elif signal_clean is not None:
            resolved_id = _signal_scoped_id(signal_clean)
        else:
            raise ValueError("defect_id, scenario_signature, or signal_id is required")

    existing = defects.get(resolved_id)
    current_state = existing["state"] if existing is not None else "needs_verification"
    if state_clean not in ALLOWED_TRANSITIONS[current_state]:
        raise ValueError(f"invalid transition: {current_state} -> {state_clean}")

    if state_clean == "reproduced":
        if not sig_clean:
            raise ValueError("reproduced requires non-empty scenario_signature")
        if not qa_ev_clean:
            raise ValueError("reproduced requires non-empty qa_evidence_ref")
    elif state_clean == "assigned":
        if not assignee_clean:
            raise ValueError("assigned requires non-empty assignee")
    elif state_clean == "fixed":
        if not (fix_build_clean or fix_commit_clean):
            raise ValueError("fixed requires non-empty fix_build_id or fix_commit")
        dev_actor_clean = dev_actor_clean or actor_clean
    elif state_clean == "independently_verified":
        assert existing is not None
        recorded_dev = existing.get("developer_actor")
        if not recorded_dev:
            raise ValueError("independently_verified requires recorded developer_actor")
        if actor_clean.lower() == recorded_dev.strip().lower():
            raise ValueError("self-verification blocked: verifier actor equals developer_actor")
        effective_orig_ev = orig_ev_clean or existing.get("orig_evidence_ref")
        if not effective_orig_ev:
            raise ValueError("independently_verified requires non-empty orig_evidence_ref")
        if not ver_build_clean:
            raise ValueError("independently_verified requires non-empty verified_build_id")
        if not ver_ev_clean:
            raise ValueError("independently_verified requires non-empty verified_evidence_ref")
        orig_ev_clean = effective_orig_ev
    elif state_clean == "recurred":
        assert existing is not None
        if not sig_clean:
            raise ValueError("recurred requires non-empty scenario_signature")
        if existing.get("scenario_signature") and sig_clean != existing["scenario_signature"]:
            raise ValueError("recurred scenario_signature does not match defect scenario_signature")
        if not qa_ev_clean:
            raise ValueError("recurred requires non-empty qa_evidence_ref")
        fix_build = existing.get("fix_build_id")
        if fix_build:
            if not build_clean:
                raise ValueError("recurred requires build_id newer than fix_build_id")
            if not _is_build_newer(
                build_clean,
                fix_build,
                candidate_seq=build_seq,
                fix_seq=existing.get("fix_build_seq"),
                pre_fix_builds=set(existing.get("pre_fix_builds", [])),
            ):
                raise ValueError(
                    f"recurred build_id ({build_clean}) is not newer than fix_build_id ({fix_build})"
                )
    elif state_clean == "rejected":
        if not reason_clean:
            raise ValueError("rejected requires non-empty reason")

    event: dict[str, Any] = {
        "schema_version": 1,
        "event_type": "transition",
        "utc": _now_iso(now_utc),
        "defect_id": resolved_id,
        "from_state": current_state,
        "state": state_clean,
        "actor": actor_clean,
        "signal_id": signal_clean,
        "build_id": build_clean,
        "build_seq": build_seq,
        "scenario_signature": sig_clean,
        "qa_evidence_ref": qa_ev_clean,
        "orig_evidence_ref": orig_ev_clean,
        "assignee": assignee_clean,
        "developer_actor": dev_actor_clean,
        "fix_build_id": fix_build_clean,
        "fix_commit": fix_commit_clean,
        "verified_build_id": ver_build_clean,
        "verified_evidence_ref": ver_ev_clean,
        "reason": reason_clean,
        "note": note_clean,
    }
    _append_journal_event(out, event)
    _apply_event(defects, event)
    _save_defects(out, defects)
    return dict(defects[resolved_id])


def record_reproduction(
    out: Path | str,
    *,
    signal_id: str,
    build_id: str,
    scenario_signature: str,
    qa_evidence_ref: str,
    actor: str,
    build_seq: int | None = None,
    note: str | None = None,
    now_utc: str | None = None,
) -> dict[str, Any]:
    """Link a verified reproduction signal to its canonical cross-build defect ID."""
    out = Path(out)
    sig_clean = _require_text(scenario_signature, "scenario_signature")
    signal_clean = _require_text(signal_id, "signal_id")
    build_clean = _require_text(build_id, "build_id")
    qa_ev_clean = _require_text(qa_evidence_ref, "qa_evidence_ref")
    actor_clean = _require_text(actor, "actor")
    note_clean = _opt_text(note)

    defect_id = defect_id_for_signature(sig_clean)
    defects = _materialize_defects(load_journal(out))
    existing = defects.get(defect_id)

    if existing is None:
        return record_decision(
            out,
            defect_id=defect_id,
            signal_id=signal_clean,
            build_id=build_clean,
            state="reproduced",
            actor=actor_clean,
            scenario_signature=sig_clean,
            qa_evidence_ref=qa_ev_clean,
            build_seq=build_seq,
            note=note_clean,
            now_utc=now_utc,
        )

    state = existing["state"]
    if state in ("fixed", "independently_verified"):
        return record_decision(
            out,
            defect_id=defect_id,
            signal_id=signal_clean,
            build_id=build_clean,
            state="recurred",
            actor=actor_clean,
            scenario_signature=sig_clean,
            qa_evidence_ref=qa_ev_clean,
            build_seq=build_seq,
            note=note_clean,
            now_utc=now_utc,
        )
    if state == "rejected":
        raise ValueError(f"defect {defect_id} is rejected; cannot link reproduction")

    event: dict[str, Any] = {
        "schema_version": 1,
        "event_type": "reproduction_linked",
        "utc": _now_iso(now_utc),
        "defect_id": defect_id,
        "state": state,
        "actor": actor_clean,
        "signal_id": signal_clean,
        "build_id": build_clean,
        "build_seq": build_seq,
        "scenario_signature": sig_clean,
        "qa_evidence_ref": qa_ev_clean,
        "note": note_clean,
    }
    _append_journal_event(out, event)
    _apply_event(defects, event)
    _save_defects(out, defects)
    return dict(defects[defect_id])


def _load_ledger(out: Path) -> dict[str, Any]:
    path = out / LEDGER_FILE
    if not path.is_file():
        return {"schema_version": 1, "entries": {}}
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or "entries" not in data or not isinstance(data["entries"], dict):
        raise ValueError(f"corrupt export ledger: {path}")
    return data


def _save_ledger(out: Path, ledger: dict[str, Any]) -> None:
    _atomic_write_text(
        out / LEDGER_FILE,
        json.dumps(ledger, ensure_ascii=False, sort_keys=True, indent=2) + "\n",
    )


def preview_outbound(
    out: Path | str,
    defect_id: str,
    target: str = "tracker",
    *,
    now_utc: str | None = None,
) -> dict[str, Any]:
    """Generate a dry-run local preview (.json + .md) with deduplication ledger."""
    out = Path(out)
    defect_clean = _require_text(defect_id, "defect_id")
    if not _NON_EMPTY_SAFE_ID.fullmatch(defect_clean):
        raise ValueError(f"unsafe defect_id: {defect_clean}")
    target_clean = _require_text(target, "target")
    if target_clean not in PREVIEW_TARGETS:
        raise ValueError(f"unsupported preview target: {target_clean}")

    defects = load_defects(out)
    if defect_clean not in defects:
        raise ValueError(f"unknown defect_id: {defect_clean}")
    rec = defects[defect_clean]
    state = rec["state"]

    dedup_key = hashlib.sha256(f"{defect_clean}:{state}:{target_clean}".encode("utf-8")).hexdigest()
    ledger = _load_ledger(out)
    if dedup_key in ledger["entries"]:
        return {
            "status": "DUPLICATE_SUPPRESSED",
            "dedup_key": dedup_key,
            "defect_id": defect_clean,
            "state": state,
            "target": target_clean,
            "dry_run": True,
            "existing": ledger["entries"][dedup_key],
        }

    stamp = _now_iso(now_utc)
    previews_dir = out / PREVIEWS_DIR
    base = f"{defect_clean}_{state}_{target_clean}_{dedup_key[:8]}"
    json_path = previews_dir / f"{base}.json"
    md_path = previews_dir / f"{base}.md"

    payload = {
        "schema_version": 1,
        "dry_run": True,
        "external_send": False,
        "created_utc": stamp,
        "dedup_key": dedup_key,
        "target": target_clean,
        "defect_id": defect_clean,
        "state": state,
        "scenario_signature": rec.get("scenario_signature"),
        "signal_ids": rec.get("signal_ids", []),
        "builds": rec.get("builds", []),
        "assignee": rec.get("assignee"),
        "developer_actor": rec.get("developer_actor"),
        "fix_build_id": rec.get("fix_build_id"),
        "fix_commit": rec.get("fix_commit"),
        "verified_build_id": rec.get("verified_build_id"),
        "evidence_refs": rec.get("evidence_refs", []),
        "rejected_reason": rec.get("rejected_reason"),
    }

    md_lines = [
        f"# Dry-run preview ({target_clean}): {defect_clean}",
        "",
        "- Режим: **DRY-RUN (внешняя отправка не выполняется)**",
        f"- Статус: `{state}`",
        f"- Dedup key: `{dedup_key}`",
        f"- Сигналы: {', '.join(rec.get('signal_ids', [])) or '—'}",
        f"- Сборки: {', '.join(rec.get('builds', [])) or '—'}",
        f"- Исполнитель: {rec.get('assignee') or '—'}",
        f"- Fix build / commit: {rec.get('fix_build_id') or '—'} / {rec.get('fix_commit') or '—'}",
        f"- Verified build: {rec.get('verified_build_id') or '—'}",
        f"- Доказательства: {', '.join(rec.get('evidence_refs', [])) or '—'}",
        "",
    ]
    if rec.get("rejected_reason"):
        md_lines.extend([f"- Причина отклонения: {rec['rejected_reason']}", ""])

    _atomic_write_text(json_path, json.dumps(payload, ensure_ascii=False, indent=2) + "\n")
    _atomic_write_text(md_path, "\n".join(md_lines))

    ledger_entry = {
        "dedup_key": dedup_key,
        "defect_id": defect_clean,
        "state": state,
        "target": target_clean,
        "created_utc": stamp,
        "json_file": f"{PREVIEWS_DIR}/{json_path.name}",
        "md_file": f"{PREVIEWS_DIR}/{md_path.name}",
        "dry_run": True,
    }
    ledger["entries"][dedup_key] = ledger_entry
    _save_ledger(out, ledger)

    return {
        "status": "PREVIEW_CREATED",
        "dedup_key": dedup_key,
        "defect_id": defect_clean,
        "state": state,
        "target": target_clean,
        "dry_run": True,
        "json_path": str(json_path),
        "md_path": str(md_path),
    }
