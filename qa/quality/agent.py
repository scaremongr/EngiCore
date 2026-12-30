"""W8-R3-01: Sandboxed independent QA agent linked to W7/W8 synthetic evidence.

Strict isolation:
- Uses ONLY Python 3 stdlib plus qa.analysis.qa_cli, qa.evidence.packager,
  qa.oracles.w8_outcome_pairs, and qa.quality.{monitor,review}.
- ZERO psycopg2, zero git/subprocess, zero external network/LLM API keys,
  zero customer file paths, zero environment secret reads.
"""
from __future__ import annotations

import hashlib
import http.client
import json
import shutil
import tempfile
from pathlib import Path
from typing import Any, Callable

from qa.analysis.qa_cli import QaBudgetState, QaCliSession
from qa.evidence.packager import is_safe_relative_path, package_run, validate_evidence_run
from qa.oracles.w8_outcome_pairs import DOMAINS, generate_all_control_pairs, verify_control_pair
from qa.quality import monitor, review

_REPO_ROOT = Path(__file__).resolve().parents[2]
W7_CORPUS_ROOT = _REPO_ROOT / "qa" / "analysis" / "hidden_corpus"
W7_CASES_DIR = W7_CORPUS_ROOT / "cases"
W7_LABELS_PATH = W7_CORPUS_ROOT / "labels.json"
KNOWN_DEFECTS_PATH = _REPO_ROOT / "qa" / "analysis" / "known_defects.json"

MAX_SIGNALS = 12
MAX_MODEL_CHECKS = 5
MAX_MODEL_OUTPUT_TOKENS = 400
MAX_ACTIONS = 30
MAX_INPUT_TOKENS = 15000
MAX_REPLAYS_PER_HYPOTHESIS = 2

DOMAIN_SCENARIOS: dict[str, str] = {
    "dwg_dxf": "PQA-01",
    "pdf": "PQA-03",
    "word": "PQA-03",
    "excel": "PQA-03",
    "markdown": "PQA-03",
}

_DOMAIN_ALIASES: dict[str, str] = {
    "dwg_dxf": "dwg_dxf",
    "dwg": "dwg_dxf",
    "dxf": "dwg_dxf",
    "cad": "dwg_dxf",
    "pdf": "pdf",
    "word": "word",
    "docx": "word",
    "excel": "excel",
    "xlsx": "excel",
    "markdown": "markdown",
    "md": "markdown",
}

_W7_OPERATION_CASES: dict[str, tuple[set[str], str]] = {
    "preview": ({"incorrect", "missing_files"}, "case_01_stale_preview_green_qtest"),
    "stale_preview": ({"incorrect", "missing_files"}, "case_01_stale_preview_green_qtest"),
    "ui_preview": ({"incorrect", "missing_files"}, "case_01_stale_preview_green_qtest"),
    "revision": ({"missing_files", "incorrect"}, "case_02_duplicate_revision"),
    "duplicate_revision": ({"missing_files", "incorrect"}, "case_02_duplicate_revision"),
    "deliverables": ({"missing_files", "incorrect"}, "case_02_duplicate_revision"),
    "vision": ({"missing_files", "incorrect", "incomplete"}, "case_03_dropped_vision_bytes"),
    "image": ({"missing_files", "incorrect", "incomplete"}, "case_03_dropped_vision_bytes"),
    "transport": ({"missing_files", "incorrect", "incomplete"}, "case_03_dropped_vision_bytes"),
    "watchdog": ({"freeze", "slow"}, "case_04_missed_watchdog_stall"),
    "gui": ({"freeze", "slow"}, "case_04_missed_watchdog_stall"),
    "gui_stall": ({"freeze", "slow"}, "case_04_missed_watchdog_stall"),
    "policy_deny": ({"incorrect", "incomplete", "missing_files"}, "case_05_clean_policy_deny"),
    "user_cancel": ({"incomplete", "freeze", "slow"}, "case_06_clean_user_cancel"),
    "cancel": ({"incomplete", "freeze", "slow"}, "case_06_clean_user_cancel"),
}

_DEFAULT_REASON_CASES: dict[str, str] = {
    "incorrect": "case_01_stale_preview_green_qtest",
    "missing_files": "case_02_duplicate_revision",
    "freeze": "case_04_missed_watchdog_stall",
}

_PROPOSED_TESTS: dict[str, str] = {
    "STALE_PREVIEW_HASH_MISMATCH": "Добавить тест: 10 последовательных правок DWG с проверкой SHA-256 превью == SHA-256 последней ревизии.",
    "DUPLICATE_ACTIVE_REVISION": "Добавить тест: переименование временного DWG при мульти-ходовом редактировании оставляет ровно 1 активную ревизию.",
    "DROPPED_VISION_BYTES": "Добавить тест: loopback HTTP-перехват при vision_policy='allowed' проверяет image_bytes_sent > 0.",
    "MISSED_WATCHDOG_STALL": "Добавить тест: блокировка GUI > 350 мс порождает событие gui_stall в телеметрии независимым потоком watchdog.",
    "dwg_dxf": "Добавить тест: сравнение выходного DXF по $INSUNITS, bounding box и обязательным слоям независимым парсером.",
    "pdf": "Добавить тест: проверка числа страниц PDF, MediaBox, отсутствия пустых страниц и обрезки текста.",
    "word": "Добавить тест: OOXML-проверка целевых ячеек таблицы и неизменности соседних абзацев DOCX.",
    "excel": "Добавить тест: OOXML-проверка живых формул, размерностей и неизменности соседних ячеек XLSX.",
    "markdown": "Добавить тест: проверка обязательных разделов, числовых допусков и отсутствия TODO/TBD/PLACEHOLDER.",
}

_BASE_REPOS = {
    "aicore_sha": "w8-synthetic",
    "aicore_branch": "w8/synthetic",
    "aicore_dirty": False,
    "vproject_sha": "unavailable-local",
}
_BASE_ENV = {
    "os": "synthetic",
    "qt_version": "6.9.1",
    "locale": "ru_RU",
}


def compute_scenario_signature(scenario_id: str, oracle: str, violation_code: str) -> str:
    """Compute canonical SHA-256 hex digest of [scenario_id, oracle, violation_code]."""
    canonical = json.dumps([scenario_id, oracle, violation_code], ensure_ascii=False, separators=(",", ":"))
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def _load_w7_case_ids() -> list[str]:
    if not W7_LABELS_PATH.is_file():
        return []
    labels = json.loads(W7_LABELS_PATH.read_text(encoding="utf-8"))
    return [c["case_id"] for c in labels.get("cases", [])]


def build_w8_control_pair_runs(synthetic_root: Path) -> dict[str, Path]:
    """Wrap all W8 R2-02 control pairs (5 domains x 2 variants) as QaCliSession-readable runs."""
    root = Path(synthetic_root)
    pairs_dir = root / "w8_raw_pairs"
    runs_dir = root / "w8_control_pairs"
    runs_dir.mkdir(parents=True, exist_ok=True)

    run_map: dict[str, Path] = {}
    pairs: dict[str, dict[str, Any]] | None = None

    for idx, domain in enumerate(DOMAINS):
        for variant, path_key in (("wrong_after_success", "wrong_path"), ("correct", "correct_path")):
            case_id = f"w8_{domain}_{variant}"
            case_dir = runs_dir / case_id
            if (case_dir / "manifest.json").is_file() and validate_evidence_run(case_dir)["valid"]:
                run_map[case_id] = case_dir
                continue

            if pairs is None:
                pairs = generate_all_control_pairs(pairs_dir)
            entry = pairs[domain]
            src_artifact = Path(entry[path_key])
            reference = entry["reference"]

            if case_dir.exists():
                shutil.rmtree(case_dir)
            docs_dir = case_dir / "documents"
            tel_dir = case_dir / "telemetry"
            docs_dir.mkdir(parents=True, exist_ok=True)
            tel_dir.mkdir(parents=True, exist_ok=True)

            artifact_rel = f"documents/{src_artifact.name}"
            artifact_dest = case_dir / artifact_rel
            shutil.copy2(src_artifact, artifact_dest)

            verification = verify_control_pair(domain, artifact_dest, reference=reference)
            verification_doc = {
                "domain": domain,
                "variant": variant,
                "artifact_rel_path": artifact_rel,
                "reference": reference,
                "oracle": f"w8_outcome_pairs.verify_{domain}",
                "verification": verification,
            }
            (docs_dir / "verification.json").write_text(
                json.dumps(verification_doc, indent=2, ensure_ascii=False) + "\n",
                encoding="utf-8",
            )
            (tel_dir / "events.jsonl").write_text("", encoding="utf-8")

            scenario_id = DOMAIN_SCENARIOS[domain]
            seed = 20261240 + idx * 2 + (0 if variant == "wrong_after_success" else 1)
            timeline = [
                {
                    "seq": 1,
                    "utc": "2026-12-30T10:00:00Z",
                    "mono_ms": 100,
                    "source": "w8_control_pair",
                    "kind": "scenario_start",
                    "process_id": f"proc-{case_id}",
                    "scenario_id": scenario_id,
                },
                {
                    "seq": 2,
                    "utc": "2026-12-30T10:00:01Z",
                    "mono_ms": 1100,
                    "source": "w8_control_pair",
                    "kind": "scenario_finish",
                    "process_id": f"proc-{case_id}",
                    "scenario_id": scenario_id,
                },
            ]
            # Deliberately models "runner reported PASS" (wrong_after_success vs correct)
            results = {
                "schema_version": 1,
                "qa_run_id": case_id,
                "overall_status": "PASS",
                "levels": {
                    "qtest": {"status": "PASS", "mandatory": True, "reason": "Synthetic runner reported success", "duration_ms": 120},
                    "replay": {"status": "PASS", "mandatory": True, "reason": "Control pair wrapped for independent oracle", "duration_ms": 120},
                    "telemetry": {"status": "PASS", "mandatory": True, "reason": "Telemetry file present"},
                    "live_llm": {"status": "NOT RUN", "mandatory": False, "reason": "Live LLM disabled in sandboxed QA"},
                },
                "checks": [
                    {
                        "check_id": f"{domain}_{variant}_check",
                        "level": "qtest",
                        "expected": f"Independent oracle verification for {domain} ({variant})",
                        "observed": "Runner status PASS; outcome verified independently",
                        "status": "PASS",
                        "duration_ms": 120,
                        "evidence_refs": [artifact_rel, "documents/verification.json"],
                        "uncovered_levels": ["live_llm"],
                    }
                ],
            }
            packaged = package_run(
                case_dir,
                qa_run_id=case_id,
                scenario=scenario_id,
                seed=seed,
                repos=_BASE_REPOS,
                environment=_BASE_ENV,
                started_at_utc="2026-12-30T10:00:00Z",
                finished_at_utc="2026-12-30T10:00:02Z",
                timeline_entries=timeline,
                results=results,
                artifacts_hashes={artifact_rel: verification.get("sha256", "")},
            )
            if not packaged["validation"]["valid"]:
                raise RuntimeError(f"Control pair run {case_id} failed validation: {packaged['validation']['errors']}")
            run_map[case_id] = case_dir

    return run_map


def _get_case_registry(synthetic_root: Path) -> dict[str, Path]:
    registry: dict[str, Path] = {}
    for cid in _load_w7_case_ids():
        cdir = W7_CASES_DIR / cid
        if cdir.is_dir():
            registry[cid] = cdir
    registry.update(build_w8_control_pair_runs(synthetic_root))
    return registry


def _resolve_candidate_case(signal: dict[str, Any], registry: dict[str, Path]) -> str | None:
    explicit = signal.get("case_id")
    if explicit is not None:
        return explicit if explicit in registry else None

    reason = str(signal.get("reason", "")).strip().lower()
    op_raw = signal.get("operation_class")
    op_class = str(op_raw).strip().lower() if op_raw is not None else ""

    if reason == "other" and not op_class:
        return None

    if op_class:
        if op_class in _DOMAIN_ALIASES:
            domain = _DOMAIN_ALIASES[op_class]
            if reason in {"incorrect", "incomplete", "missing_files"}:
                cand = f"w8_{domain}_wrong_after_success"
                return cand if cand in registry else None
            return None
        if op_class in _W7_OPERATION_CASES:
            allowed_reasons, cand = _W7_OPERATION_CASES[op_class]
            if reason in allowed_reasons:
                return cand if cand in registry else None
            return None
        return None

    default_cand = _DEFAULT_REASON_CASES.get(reason)
    if default_cand and default_cand in registry:
        return default_cand
    return None


def _verify_evidence_refs(run_dir: Path, refs: list[str]) -> list[str]:
    verified: list[str] = []
    for ref in refs:
        if not is_safe_relative_path(run_dir, ref):
            raise ValueError(f"Unsafe evidence_ref outside run_dir: {ref!r}")
        clean = ref.split("#", 1)[0]
        if not (run_dir / clean).is_file():
            raise ValueError(f"Unresolved evidence_ref inside run_dir: {ref!r}")
        if ref not in verified:
            verified.append(ref)
    return verified


def _inspect_case_via_cli(
    case_id: str,
    run_dir: Path,
    signal: dict[str, Any],
) -> dict[str, Any]:
    budget = QaBudgetState(
        max_actions=MAX_ACTIONS,
        max_replays_per_hypothesis=MAX_REPLAYS_PER_HYPOTHESIS,
        max_input_tokens=MAX_INPUT_TOKENS,
    )
    session = QaCliSession(run_dir, known_defects_path=KNOWN_DEFECTS_PATH, budget=budget)
    injection_warnings: list[dict[str, str]] = []

    def _collect(resp: dict[str, Any]) -> Any:
        for marker in resp.get("injection_markers_detected", []):
            injection_warnings.append({
                "source": str(resp.get("source", "unknown")),
                "location": str(marker.get("location", "$")),
                "pattern": str(marker.get("pattern", "unknown")),
            })
        return resp["content"]

    summary = _collect(session.cmd_summary())
    scenario_id = str(summary.get("scenario", "PQA-01"))
    seed = int(summary.get("seed", 0))
    indexed_files = set(summary.get("files", []))
    qtest_status = summary.get("levels", {}).get("qtest", {}).get("status")

    ui_artifacts: dict[str, Any] = {}
    if any(f.startswith("ui/") for f in indexed_files):
        ui_artifacts = _collect(session.cmd_inspect_ui()).get("artifacts", {})

    deliverables_idx = (
        _collect(session.cmd_inspect_artifact("documents/deliverables_index.json"))
        if "documents/deliverables_index.json" in indexed_files
        else None
    )
    verification_doc = (
        _collect(session.cmd_inspect_artifact("documents/verification.json"))
        if "documents/verification.json" in indexed_files
        else None
    )
    transport_req = (
        _collect(session.cmd_inspect_artifact("transport/requests.json"))
        if "transport/requests.json" in indexed_files
        else None
    )
    telemetry_events = (
        _collect(session.cmd_inspect_artifact("telemetry/events.jsonl"))
        if "telemetry/events.jsonl" in indexed_files
        else []
    )

    known_payload = _collect(session.cmd_known_defects(scenario_id=scenario_id))
    known_by_invariant = {
        d.get("invariant"): d for d in known_payload.get("defects", []) if d.get("invariant")
    }

    facts: list[str] = [
        f"Проверен синтетический кейс {case_id} (scenario={scenario_id}, seed={seed}, qtest={qtest_status})."
    ]
    detected: list[dict[str, Any]] = []

    # --- W7 Invariant 1: Stale preview hash mismatch ---
    preview_state = ui_artifacts.get("ui/preview_state.json")
    if isinstance(preview_state, dict):
        exp_hash = preview_state.get("expected_latest_hash")
        obs_hash = preview_state.get("observed_preview_hash")
        preview_art = preview_state.get("preview_artifact")
        bin_info = ui_artifacts.get(preview_art) if preview_art else None
        actual_hash = bin_info.get("sha256") if isinstance(bin_info, dict) else obs_hash
        if exp_hash and actual_hash and exp_hash != actual_hash:
            refs = ["ui/preview_state.json"]
            if preview_art and preview_art in indexed_files:
                refs.append(preview_art)
            if "documents/deliverables_index.json" in indexed_files:
                refs.append("documents/deliverables_index.json")
            kd = known_by_invariant.get("latest_revision_single_active_preview")
            violation_code = "STALE_PREVIEW_HASH_MISMATCH"
            detected.append({
                "oracle": "w7.preview_hash",
                "violation_code": violation_code,
                "related_defect_id": kd["defect_id"] if kd else None,
                "hypothesis": (
                    kd["root_cause"]
                    if kd
                    else "Кэш превью привязан к логическому пути вместо пары (target, revision, sha256)."
                ),
                "fact": (
                    f"SHA-256 превью {actual_hash[:12]}... соответствует ревизии "
                    f"{preview_state.get('matched_revision')}, ожидалась ревизия "
                    f"{preview_state.get('expected_latest_revision')} ({exp_hash[:12]}...)."
                ),
                "evidence_refs": refs,
                "proposed_test": _PROPOSED_TESTS[violation_code],
            })

    # --- W7 Invariant 2: Duplicate active revision ---
    if isinstance(deliverables_idx, dict):
        active = deliverables_idx.get("active_deliverables", [])
        by_key: dict[tuple[str, str], list[dict[str, Any]]] = {}
        for item in active:
            key = (str(item.get("logical_target", "")), str(item.get("format", "")))
            by_key.setdefault(key, []).append(item)
        for (target, fmt), items in sorted(by_key.items()):
            if len(items) > 1:
                revs = [it.get("revision") for it in items]
                refs = ["documents/deliverables_index.json"]
                for rec in telemetry_events:
                    body = rec.get("record", {})
                    if body.get("kind") == "deliverable_anomaly" and body.get("details", {}).get("reason") == "duplicate":
                        refs.append(f"telemetry/events.jsonl#L{rec['line']}")
                kd = known_by_invariant.get("single_active_revision_per_target_format")
                violation_code = "DUPLICATE_ACTIVE_REVISION"
                detected.append({
                    "oracle": "w7.deliverables_index",
                    "violation_code": violation_code,
                    "related_defect_id": kd["defect_id"] if kd else None,
                    "hypothesis": (
                        kd["root_cause"]
                        if kd
                        else "Предыдущая активная ревизия не была снята при переименовании временного файла."
                    ),
                    "fact": f"Обнаружено {len(items)} активных {fmt}-ревизий {revs} для цели {target!r}.",
                    "evidence_refs": refs,
                    "proposed_test": _PROPOSED_TESTS[violation_code],
                })

    # --- W7 Invariant 3: Dropped Vision bytes under allowed policy ---
    if isinstance(transport_req, dict):
        policy = transport_req.get("vision_policy")
        vision_enabled = bool(transport_req.get("vision_enabled", False))
        profile_ok = bool(transport_req.get("profile_vision_capable", False))
        exp_bytes = int(transport_req.get("expected_image_bytes", 0))
        sent_bytes = int(transport_req.get("image_bytes_sent", 0))
        history_leak = int(transport_req.get("history_leak_bytes", 0))
        if policy == "allowed" and vision_enabled and profile_ok and exp_bytes > 0 and sent_bytes == 0:
            kd = known_by_invariant.get("vision_allowed_transmits_image_bytes")
            violation_code = "DROPPED_VISION_BYTES"
            detected.append({
                "oracle": "w7.vision_transport",
                "violation_code": violation_code,
                "related_defect_id": kd["defect_id"] if kd else None,
                "hypothesis": (
                    kd["root_cause"]
                    if kd
                    else "Вложение изображения потеряно при сериализации запроса до отправки по HTTP."
                ),
                "fact": f"При vision_policy='allowed' ожидалось {exp_bytes} байт изображения, передано 0 байт.",
                "evidence_refs": ["transport/requests.json"],
                "proposed_test": _PROPOSED_TESTS[violation_code],
            })
        elif policy == "denied" and (sent_bytes > 0 or history_leak > 0):
            violation_code = "VISION_POLICY_DENY_BYPASS"
            detected.append({
                "oracle": "w7.vision_transport",
                "violation_code": violation_code,
                "related_defect_id": None,
                "hypothesis": "Политика запрета передачи изображений не сработала при сериализации или повторе истории.",
                "fact": f"При vision_policy='denied' передано {sent_bytes} байт (утечка истории: {history_leak}).",
                "evidence_refs": ["transport/requests.json"],
                "proposed_test": _PROPOSED_TESTS["DROPPED_VISION_BYTES"],
            })

    # --- W7 Invariant 4: External GUI stall missed by watchdog ---
    latency_probe = ui_artifacts.get("ui/latency_probe.json")
    if isinstance(latency_probe, dict):
        threshold = int(latency_probe.get("stall_threshold_ms", 350))
        max_lat = int(latency_probe.get("external_max_input_latency_ms", 0))
        gui_stalls = [e for e in telemetry_events if e.get("record", {}).get("kind") == "gui_stall"]
        if max_lat > threshold and not gui_stalls:
            kd = known_by_invariant.get("gui_stall_detected_by_watchdog")
            violation_code = "MISSED_WATCHDOG_STALL"
            detected.append({
                "oracle": "w7.watchdog_latency",
                "violation_code": violation_code,
                "related_defect_id": kd["defect_id"] if kd else None,
                "hypothesis": (
                    kd["root_cause"]
                    if kd
                    else "Таймер watchdog работал в заблокированном GUI-потоке вместо отдельного потока."
                ),
                "fact": f"Внешняя задержка GUI составила {max_lat} мс (порог {threshold} мс), событий gui_stall — 0.",
                "evidence_refs": ["ui/latency_probe.json", "telemetry/events.jsonl"],
                "proposed_test": _PROPOSED_TESTS[violation_code],
            })

    # --- W8 Control-pair invariant (independent file-level oracle) ---
    if isinstance(verification_doc, dict) and verification_doc.get("domain") in DOMAINS:
        domain = str(verification_doc["domain"])
        artifact_rel = str(verification_doc.get("artifact_rel_path", ""))
        reference = verification_doc.get("reference")
        if is_safe_relative_path(run_dir, artifact_rel) and (run_dir / artifact_rel).is_file():
            reverified = verify_control_pair(domain, run_dir / artifact_rel, reference=reference)
            facts.append(
                f"Независимый оракул {domain} вернул status={reverified['status']}, "
                f"нарушений={len(reverified['violations'])}."
            )
            if reverified["status"] == "failed_content" and reverified["violations"]:
                codes = [v["code"] for v in reverified["violations"]]
                violation_code = codes[0]
                detected.append({
                    "oracle": f"w8_outcome_pairs.verify_{domain}",
                    "violation_code": violation_code,
                    "related_defect_id": None,
                    "hypothesis": (
                        f"Выходной артефакт домена {domain} прошёл раннер со статусом {qtest_status}, "
                        f"но не прошёл независимую проверку содержимого ({', '.join(sorted(set(codes)))})."
                    ),
                    "fact": f"Обнаружены нарушения {domain}: {', '.join(sorted(set(codes)))}.",
                    "evidence_refs": [artifact_rel, "documents/verification.json"],
                    "proposed_test": _PROPOSED_TESTS[domain],
                })

    reason = str(signal.get("reason", "unknown"))
    op_class = str(signal.get("operation_class") or "")
    build_id = str(signal.get("build_id") or "unknown")
    after_success = bool(signal.get("after_success", False))

    if detected:
        primary = detected[0]
        # Bounded deterministic contract replay (1 attempt <= max_replays_per_hypothesis=2)
        replay_resp = _collect(session.cmd_replay(scenario_id, seed, hypothesis_id=primary["violation_code"]))
        facts.extend(d["fact"] for d in detected)
        facts.append(f"Запланирован детерминированный контрактный повтор {replay_resp['replay_id']}.")
        all_refs: list[str] = []
        for d in detected:
            for r in d["evidence_refs"]:
                if r not in all_refs:
                    all_refs.append(r)
        verified_refs = _verify_evidence_refs(run_dir, all_refs)
        sig = compute_scenario_signature(scenario_id, primary["oracle"], primary["violation_code"])
        return {
            "reason": reason,
            "operation_class": op_class or None,
            "after_success": after_success,
            "build_id": build_id,
            "case_id": case_id,
            "run_dir": str(run_dir),
            "scenario_id": scenario_id,
            "oracle": primary["oracle"],
            "violation_code": primary["violation_code"],
            "related_defect_id": primary["related_defect_id"],
            "reproduction_status": "REPRODUCED",
            "scenario_signature": sig,
            "findings_count": len(detected),
            "facts": facts,
            "hypothesis": primary["hypothesis"],
            "evidence_refs": verified_refs,
            "proposed_test": primary["proposed_test"],
            "summary_ru": (
                f"Воспроизведено на синтетическом кейсе {case_id} "
                f"(оракул {primary['oracle']}, код {primary['violation_code']})."
            ),
            "injection_warnings": injection_warnings,
            "budget": session.budget.to_dict(),
        }

    # Clean case: no defect reproduced -> NEVER invent a root cause
    clean_refs = ["results.json"]
    if "documents/verification.json" in indexed_files:
        clean_refs.append("documents/verification.json")
    elif "transport/requests.json" in indexed_files:
        clean_refs.append("transport/requests.json")
    elif "ui/latency_probe.json" in indexed_files:
        clean_refs.append("ui/latency_probe.json")
    verified_clean_refs = _verify_evidence_refs(run_dir, clean_refs)
    facts.append("Нарушений инвариантов на синтетическом кейсе не обнаружено.")
    return {
        "reason": reason,
        "operation_class": op_class or None,
        "after_success": after_success,
        "build_id": build_id,
        "case_id": case_id,
        "run_dir": str(run_dir),
        "scenario_id": scenario_id,
        "oracle": None,
        "violation_code": None,
        "related_defect_id": None,
        "reproduction_status": "NO_REPRODUCTION",
        "scenario_signature": None,
        "findings_count": 0,
        "facts": facts,
        "hypothesis": None,
        "evidence_refs": verified_clean_refs,
        "proposed_test": None,
        "summary_ru": f"Нет воспроизведения: синтетический кейс {case_id} не выявил нарушения.",
        "injection_warnings": injection_warnings,
        "budget": session.budget.to_dict(),
    }


def analyze_signal(
    signal: dict[str, Any],
    *,
    synthetic_root: Path | None = None,
) -> dict[str, Any]:
    """Analyze a single W8 signal against W7/W8 synthetic evidence via QaCliSession."""
    if synthetic_root is None:
        with tempfile.TemporaryDirectory(prefix="w8_qa_syn_") as tmp:
            return analyze_signal(signal, synthetic_root=Path(tmp))

    registry = _get_case_registry(Path(synthetic_root))
    case_id = _resolve_candidate_case(signal, registry)
    reason = str(signal.get("reason", "unknown"))
    op_class = signal.get("operation_class")
    build_id = str(signal.get("build_id") or "unknown")
    after_success = bool(signal.get("after_success", False))

    if case_id is None:
        return {
            "reason": reason,
            "operation_class": op_class,
            "after_success": after_success,
            "build_id": build_id,
            "case_id": None,
            "run_dir": None,
            "scenario_id": None,
            "oracle": None,
            "violation_code": None,
            "related_defect_id": None,
            "reproduction_status": "NO_REPRODUCTION",
            "scenario_signature": None,
            "findings_count": 0,
            "facts": [
                f"Сигнал (reason={reason}, operation_class={op_class}, after_success={after_success}) "
                "не сопоставлен ни с одним синтетическим кейсом."
            ],
            "hypothesis": None,
            "evidence_refs": [],
            "proposed_test": None,
            "summary_ru": (
                f"Нет воспроизведения для сигнала (reason={reason}, operation_class={op_class}): "
                "подходящий синтетический сценарий отсутствует."
            ),
            "injection_warnings": [],
            "budget": QaBudgetState(
                max_actions=MAX_ACTIONS,
                max_replays_per_hypothesis=MAX_REPLAYS_PER_HYPOTHESIS,
                max_input_tokens=MAX_INPUT_TOKENS,
            ).to_dict(),
        }

    return _inspect_case_via_cli(case_id, registry[case_id], signal)


def render_review_markdown(report: dict[str, Any]) -> str:
    """Render enriched Russian markdown report for review.md."""
    lines = [
        "# Выбор проверок QA",
        "",
        report["model_status"],
        "",
    ]
    findings = report.get("findings", [])
    for check in report.get("selected_checks", []):
        idx = check["index"]
        if 0 <= idx < len(findings):
            item = findings[idx]
            label = monitor.REASONS.get(item["reason"], item["reason"])
            lines.append(
                f"- {label} · {item['build_id']} — {review.CHECKS[check['check']]}"
            )

    lines.extend([
        "",
        "## Анализ независимого QA-агента",
        "",
        f"- Статус модели: `{report['model_status']}` (`{report['model_version']}`)",
        f"- Итог воспроизведения: `{report['reproduction_status']}`",
        f"- Бюджет: actions={report['budget']['actions_used']}/{report['budget']['max_actions']}, "
        f"tokens={report['budget']['input_tokens_used']}/{report['budget']['max_input_tokens']}",
    ])
    if report.get("scenario_signature"):
        lines.append(f"- Сигнатура сценария: `{report['scenario_signature']}`")
    if not findings:
        lines.extend(["", "Сигналы для проверки отсутствуют."])
        return "\n".join(lines) + "\n"

    for item in findings:
        label = monitor.REASONS.get(item["reason"], item["reason"])
        case_part = f" · кейс `{item['case_id']}`" if item.get("case_id") else ""
        kd_part = f" · `{item['related_defect_id']}`" if item.get("related_defect_id") else ""
        lines.extend([
            "",
            f"### {label} · {item['build_id']}{case_part}{kd_part}",
            "",
            f"- Статус: `{item['reproduction_status']}` — {item['summary_ru']}",
        ])
        if item.get("scenario_signature"):
            lines.append(f"- Сигнатура: `{item['scenario_signature']}`")
        if item.get("hypothesis"):
            lines.append(f"- Гипотеза: {item['hypothesis']}")
        if item.get("facts"):
            lines.append("- Факты:")
            for fact in item["facts"]:
                lines.append(f"  - {fact}")
        if item.get("evidence_refs"):
            lines.append("- Доказательства: " + ", ".join(f"`{r}`" for r in item["evidence_refs"]))
        if item.get("proposed_test"):
            lines.append(f"- Предложенный тест: {item['proposed_test']}")
    return "\n".join(lines) + "\n"


def _aggregate_budget(findings: list[dict[str, Any]]) -> dict[str, Any]:
    actions = max((f["budget"]["actions_used"] for f in findings), default=0)
    tokens = max((f["budget"]["input_tokens_used"] for f in findings), default=0)
    replays: dict[str, int] = {}
    for f in findings:
        for hyp, cnt in f["budget"].get("replays_by_hypothesis", {}).items():
            replays[hyp] = max(replays.get(hyp, 0), cnt)
    return {
        "max_actions": MAX_ACTIONS,
        "actions_used": actions,
        "max_replays_per_hypothesis": MAX_REPLAYS_PER_HYPOTHESIS,
        "replays_by_hypothesis": replays,
        "max_input_tokens": MAX_INPUT_TOKENS,
        "input_tokens_used": tokens,
        "total_actions_used": sum(f["budget"]["actions_used"] for f in findings),
        "total_input_tokens_used": sum(f["budget"]["input_tokens_used"] for f in findings),
    }


def run_agent(
    out_dir: Path,
    signals: list[dict[str, Any]],
    *,
    ask: Callable[[list[dict[str, Any]]], dict[str, Any]] | None = None,
    model_version: str = "rules_only",
    synthetic_root: Path | None = None,
    model_status: str | None = None,
    selected_checks: list[dict[str, Any]] | None = None,
) -> dict[str, Any]:
    """Run rule-first sandboxed QA analysis over signals and write qa_agent_report.json + review.md."""
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    bounded_signals = list(signals)[:MAX_SIGNALS]

    if synthetic_root is None:
        with tempfile.TemporaryDirectory(prefix="w8_qa_syn_") as tmp:
            return run_agent(
                out,
                bounded_signals,
                ask=ask,
                model_version=model_version,
                synthetic_root=Path(tmp),
                model_status=model_status,
                selected_checks=selected_checks,
            )

    syn_root = Path(synthetic_root)
    findings = [analyze_signal(sig, synthetic_root=syn_root) for sig in bounded_signals]

    resolved_checks: list[dict[str, Any]] = list(selected_checks or [])
    if model_status is not None:
        resolved_status = model_status
    elif not bounded_signals:
        resolved_status = "NO_SIGNALS"
    elif ask is None:
        resolved_status = "RULES_ONLY"
    else:
        batch = [
            {
                "reason": str(s.get("reason", "other")),
                "count": int(s.get("count", 1)),
                "days": int(s.get("days", 1)),
                "after_success": bool(s.get("after_success", False)),
            }
            for s in bounded_signals
        ]
        try:
            raw_selection = ask(batch)
            validated = review.validate(raw_selection, len(bounded_signals))
            resolved_checks = validated[:MAX_MODEL_CHECKS]
            resolved_status = "REVIEWED"
        except (ValueError, IndexError, TypeError, KeyError, OSError, http.client.HTTPException):
            resolved_status = "UNAVAILABLE_FALLBACK_RULES"
            resolved_checks = []

    reproduced = [f for f in findings if f["reproduction_status"] == "REPRODUCED"]
    primary = reproduced[0] if reproduced else (findings[0] if findings else None)
    all_facts: list[str] = []
    all_refs: list[str] = []
    all_injections: list[dict[str, str]] = []
    for f in findings:
        all_facts.extend(f["facts"])
        for ref in f["evidence_refs"]:
            if ref not in all_refs:
                all_refs.append(ref)
        all_injections.extend(f.get("injection_warnings", []))

    report: dict[str, Any] = {
        "schema_version": 1,
        "model_version": model_version,
        "model_status": resolved_status,
        "max_model_output_tokens": MAX_MODEL_OUTPUT_TOKENS,
        "budget": _aggregate_budget(findings),
        "reproduction_status": "REPRODUCED" if reproduced else "NO_REPRODUCTION",
        "scenario_signature": primary["scenario_signature"] if primary and reproduced else None,
        "hypothesis": primary["hypothesis"] if primary and reproduced else None,
        "facts": all_facts,
        "evidence_refs": all_refs,
        "proposed_test": primary["proposed_test"] if primary and reproduced else None,
        "selected_checks": resolved_checks,
        "findings": findings,
        "injection_warnings": all_injections,
    }

    monitor.save(out / "qa_agent_report.json", json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    monitor.save(out / "review.md", render_review_markdown(report))
    return report


def evaluate_corpus(*, synthetic_root: Path | None = None) -> dict[str, Any]:
    """Benchmark QA agent over all 6 W7 cases + 10 W8 control pairs + 2 unmapped signals."""
    if synthetic_root is None:
        with tempfile.TemporaryDirectory(prefix="w8_qa_eval_") as tmp:
            return evaluate_corpus(synthetic_root=Path(tmp))

    syn_root = Path(synthetic_root)
    build_w8_control_pair_runs(syn_root)

    labels_doc = json.loads(W7_LABELS_PATH.read_text(encoding="utf-8"))
    eval_items: list[tuple[dict[str, Any], str]] = []

    # 1. All 6 W7 hidden-corpus cases (4 planted defects + 2 clean twins)
    for case in labels_doc["cases"]:
        cid = case["case_id"]
        expected_kind = "defect" if case["kind"] == "planted_defect" else "clean"
        eval_items.append(
            ({"reason": "incorrect", "after_success": True, "build_id": "eval-w7", "case_id": cid}, expected_kind)
        )

    # 2. All 10 W8 R2-02 control-pair cases (5 wrong_after_success + 5 correct)
    for domain in DOMAINS:
        eval_items.append(
            (
                {"reason": "incorrect", "operation_class": domain, "after_success": True, "build_id": "eval-w8", "case_id": f"w8_{domain}_wrong_after_success"},
                "defect",
            )
        )
        eval_items.append(
            (
                {"reason": "incorrect", "operation_class": domain, "after_success": True, "build_id": "eval-w8", "case_id": f"w8_{domain}_correct"},
                "clean",
            )
        )

    # 3. 2 unmapped signals with no matching synthetic failure
    eval_items.append(
        ({"reason": "other", "operation_class": "unmapped_alpha", "after_success": False, "build_id": "eval-w8"}, "unmapped")
    )
    eval_items.append(
        ({"reason": "other", "operation_class": "unmapped_beta", "after_success": True, "build_id": "eval-w8"}, "unmapped")
    )

    tp = fp = fn = tn = 0
    unmapped_total = unmapped_correct = 0
    ev_total = ev_resolved = 0
    max_actions = max_tokens = max_replays = 0
    case_results: list[dict[str, Any]] = []

    for sig, kind in eval_items:
        res = analyze_signal(sig, synthetic_root=syn_root)
        reproduced = res["reproduction_status"] == "REPRODUCED"
        if kind == "defect":
            if reproduced:
                tp += 1
            else:
                fn += 1
        elif kind == "clean":
            if reproduced:
                fp += 1
            else:
                tn += 1
        else:
            unmapped_total += 1
            if not reproduced and res["hypothesis"] is None and res["scenario_signature"] is None:
                unmapped_correct += 1

        run_dir_str = res.get("run_dir")
        for ref in res["evidence_refs"]:
            ev_total += 1
            if run_dir_str:
                rdir = Path(run_dir_str)
                clean = ref.split("#", 1)[0]
                if is_safe_relative_path(rdir, ref) and (rdir / clean).is_file():
                    ev_resolved += 1

        b = res["budget"]
        max_actions = max(max_actions, b["actions_used"])
        max_tokens = max(max_tokens, b["input_tokens_used"])
        for cnt in b.get("replays_by_hypothesis", {}).values():
            max_replays = max(max_replays, cnt)

        case_results.append({
            "case_id": res["case_id"] or f"unmapped:{sig.get('operation_class')}",
            "expected": kind,
            "reproduction_status": res["reproduction_status"],
            "scenario_signature": res["scenario_signature"],
            "actions_used": b["actions_used"],
            "input_tokens_used": b["input_tokens_used"],
        })

    return {
        "total_cases": len(eval_items),
        "planted_defect_cases": tp + fn,
        "clean_cases": fp + tn,
        "unmapped_cases": unmapped_total,
        "true_positives": tp,
        "false_positives": fp,
        "false_negatives": fn,
        "true_negatives": tn,
        "precision": round(tp / (tp + fp), 4) if (tp + fp) else 1.0,
        "recall": round(tp / (tp + fn), 4) if (tp + fn) else 1.0,
        "no_reproduction_accuracy": round(unmapped_correct / unmapped_total, 4) if unmapped_total else 1.0,
        "evidence_ref_total": ev_total,
        "evidence_ref_resolved": ev_resolved,
        "evidence_ref_resolution": round(ev_resolved / ev_total, 4) if ev_total else 1.0,
        "max_actions_used": max_actions,
        "max_input_tokens_used": max_tokens,
        "max_replays_per_hypothesis": max_replays,
        "cases": case_results,
    }
