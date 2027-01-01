"""W8. Daily engineering outcome reports from opt-in snapshots or PostgreSQL aggregates."""
import argparse
from collections import Counter
from datetime import date, datetime, timedelta, timezone
import json
import os
from pathlib import Path
import re
import tempfile
from uuid import UUID


DELIVERIES = {"answer", "verified_delivery", "draft", "partial_result", "error"}
REASONS = {
    "incorrect": "Неверный результат",
    "incomplete": "Задача не выполнена",
    "missing_files": "Файлы потеряны или перепутаны",
    "slow": "Слишком долго",
    "freeze": "Интерфейс завис",
    "misunderstood": "Задача понята неверно",
    "other": "Другая проблема",
}
FIELDS = {"day", "build_id", "delivery", "rating", "reason"}
KEYS = FIELDS | {"schema_version", "answer_id", "revision"}
OPTIONAL_DIMS = {
    "aicore_build_id",
    "dwg_build_id",
    "app_version",
    "aicore_version",
    "dwg_core_version",
    "runner_type",
    "operation_class",
    "provider_type",
    "verification_status",
    "model_tag",
    "execution_mode",
    "reasoning_effort",
    "outcome_signal",
}
OPTIONAL_INT_METRICS = {
    "turn_ms",
    "ttft_ms",
    "tool_calls",
    "tool_errors",
    "max_gui_stall_ms",
}
VERIFICATION_STATUSES = {"verified", "unverified", "failed", "not_applicable", "unknown"}
OUTCOME_SIGNALS = {
    "none",
    "plan_staged",
    "plan_approved",
    "plan_discarded",
    "plan_abandoned",
    "artifact_opened",
    "turn_undone",
}
DIM_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$")
INCIDENT_STR_LIMITS = {
    "comment": 2000,
    "model_id": 160,
    "execution_mode": 32,
    "reasoning_effort": 24,
    "file_name": 260,
    "session_id": 96,
    "prompt_excerpt": 4000,
    "answer_excerpt": 4000,
    "w7_run_id": 64,
}
INCIDENT_INT_KEYS = {
    "project_id",
    "plot_id",
    "turn_ms",
    "ttft_ms",
    "prompt_tokens",
    "completion_tokens",
    "compaction_count",
    "max_gui_stall_ms",
}
INCIDENT_KEYS = set(INCIDENT_STR_LIMITS) | INCIDENT_INT_KEYS | {"dlp_redacted", "tool_trace"}


def _validate_incident_details(det):
    if not isinstance(det, dict):
        raise ValueError("incident_details must be an object")
    if not set(det).issubset(INCIDENT_KEYS):
        raise ValueError("unexpected incident_details field")
    for k, max_len in INCIDENT_STR_LIMITS.items():
        if k in det and (type(det[k]) is not str or len(det[k]) > max_len):
            raise ValueError(f"invalid incident_details field: {k}")
    for k in INCIDENT_INT_KEYS:
        if k in det and (type(det[k]) is not int or det[k] < 0):
            raise ValueError(f"invalid incident_details integer: {k}")
    if "dlp_redacted" in det and type(det["dlp_redacted"]) is not bool:
        raise ValueError("invalid incident_details dlp_redacted")
    if "tool_trace" in det:
        if not isinstance(det["tool_trace"], list) or len(json.dumps(det["tool_trace"], ensure_ascii=False).encode("utf-8")) > 16384:
            raise ValueError("invalid incident_details tool_trace")


def validate_group(row):
    if any(type(row[k]) is not str for k in FIELDS):
        raise ValueError("invalid dimension")
    if date.fromisoformat(row["day"]).isoformat() != row["day"]:
        raise ValueError("expected day in YYYY-MM-DD")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}", row["build_id"]):
        raise ValueError("invalid build")
    if row["delivery"] not in DELIVERIES:
        raise ValueError("invalid delivery")
    if row["rating"] == "negative":
        if row["reason"] not in REASONS:
            raise ValueError("negative rating needs a known reason")
    elif row["rating"] not in {"positive", "unrated"} or row["reason"] != "none":
        raise ValueError("inconsistent rating and reason")


def validate(row):
    if not isinstance(row, dict):
        raise ValueError("unexpected or missing snapshot fields")
    keys = set(row)
    allowed_keys = KEYS | OPTIONAL_DIMS | OPTIONAL_INT_METRICS | {"incident_details"}
    if not KEYS.issubset(keys) or not keys.issubset(allowed_keys):
        raise ValueError("unexpected or missing snapshot fields")
    if type(row["schema_version"]) is not int or row["schema_version"] != 1:
        raise ValueError("unsupported schema")
    if type(row["revision"]) is not int or not 1 <= row["revision"] <= 2147483647:
        raise ValueError("invalid revision")
    key = row["answer_id"]
    if not isinstance(key, str) or str(UUID(key)) != key or UUID(key).version != 4:
        raise ValueError("invalid answer ID")
    validate_group(row)
    for k in OPTIONAL_DIMS & keys:
        val = row[k]
        if type(val) is not str or not DIM_RE.fullmatch(val):
            raise ValueError(f"invalid optional dimension: {k}")
        if k == "verification_status" and val not in VERIFICATION_STATUSES:
            raise ValueError("invalid verification_status")
        if k == "outcome_signal" and val not in OUTCOME_SIGNALS:
            raise ValueError("invalid outcome_signal")
    for k in OPTIONAL_INT_METRICS & keys:
        val = row[k]
        if type(val) is not int or not 0 <= val <= 86400000:
            raise ValueError(f"invalid optional metric: {k}")
    if "incident_details" in row:
        _validate_incident_details(row["incident_details"])


def snapshots(folder):
    if not folder.is_dir():
        raise ValueError("input directory unavailable")
    for path in sorted(folder.glob("*.json")):
        if not path.is_file() or path.is_symlink() or path.stat().st_size > 32768:
            raise ValueError("unsafe snapshot")
        row = json.loads(path.read_text(encoding="utf-8"))
        validate(row)
        if path.stem != row["answer_id"]:
            raise ValueError("snapshot filename mismatch")
        yield row


def analyze(rows):
    latest = {}
    seen = {}
    for row in rows:
        validate(row)
        key = row["answer_id"]
        old = latest.get(key)
        identity = ("build_id", "day", "delivery")
        if old and any(row[k] != old[k] for k in identity):
            raise ValueError("immutable answer fields changed")
        if seen.setdefault((key, row["revision"]), row) != row:
            raise ValueError("revision conflict")
        if not old or old["revision"] < row["revision"]:
            latest[key] = row
    return aggregate(({k: r[k] for k in FIELDS}, 1) for r in latest.values())


def analyze_dimensions(rows):
    latest = {}
    seen = {}
    for row in rows:
        validate(row)
        key = row["answer_id"]
        old = latest.get(key)
        identity = ("build_id", "day", "delivery")
        if old and any(row[k] != old[k] for k in identity):
            raise ValueError("immutable answer fields changed")
        if seen.setdefault((key, row["revision"]), row) != row:
            raise ValueError("revision conflict")
        if not old or old["revision"] < row["revision"]:
            latest[key] = row
    counts = {}
    for row in latest.values():
        k = (
            row["day"],
            row["build_id"],
            row.get("aicore_build_id", "unknown"),
            row.get("runner_type", "unknown"),
            row.get("operation_class", "unknown"),
            row.get("verification_status", "not_applicable"),
        )
        c = counts.setdefault(k, Counter())
        c["total"] += 1
        c[row["delivery"]] += 1
        c[row["rating"]] += 1
        if row["rating"] == "negative" and row["delivery"] in ("answer", "verified_delivery"):
            c["negative_after_success"] += 1
    result = []
    for (day, build_id, aicore_build_id, runner_type, operation_class, verification_status), c in sorted(counts.items()):
        rated = c["positive"] + c["negative"]
        result.append(dict(
            day=day,
            build_id=build_id,
            aicore_build_id=aicore_build_id,
            runner_type=runner_type,
            operation_class=operation_class,
            verification_status=verification_status,
            total=c["total"],
            rated=rated,
            positive=c["positive"],
            negative=c["negative"],
            unrated=c["unrated"],
            errors=c["error"],
            negative_after_success=c["negative_after_success"],
            negative_pct=pct(c["negative"], rated),
        ))
    return result


def analyze_models(rows):
    latest = {}
    seen = {}
    for row in rows:
        validate(row)
        key = row["answer_id"]
        old = latest.get(key)
        identity = ("build_id", "day", "delivery")
        if old and any(row[k] != old[k] for k in identity):
            raise ValueError("immutable answer fields changed")
        if seen.setdefault((key, row["revision"]), row) != row:
            raise ValueError("revision conflict")
        if not old or old["revision"] < row["revision"]:
            if old:
                merged = dict(old, **row)
                for mk in ("turn_ms", "ttft_ms", "tool_calls", "tool_errors"):
                    if not merged.get(mk) and old.get(mk):
                        merged[mk] = old[mk]
                merged["max_gui_stall_ms"] = max(int(old.get("max_gui_stall_ms", 0)), int(row.get("max_gui_stall_ms", 0)))
                latest[key] = merged
            else:
                latest[key] = dict(row)
    by_model = {}
    for row in latest.values():
        mtag = row.get("model_tag", "unknown")
        c = by_model.setdefault(mtag, Counter())
        c["total"] += 1
        c[row["rating"]] += 1
        if row["rating"] == "negative" and row["delivery"] in ("answer", "verified_delivery"):
            c["negative_after_success"] += 1
        sig = row.get("outcome_signal", "none")
        if sig in ("plan_staged", "plan_approved", "plan_discarded", "plan_abandoned"):
            c["plans_staged"] += 1
        c[sig] += 1
        tms = int(row.get("turn_ms", 0))
        if tms > 0:
            c["timed_answers"] += 1
            c["sum_turn_ms"] += tms
        ttft = int(row.get("ttft_ms", 0))
        if ttft > 0:
            c["ttft_answers"] += 1
            c["sum_ttft_ms"] += ttft
        c["tool_calls"] += int(row.get("tool_calls", 0))
        c["tool_errors"] += int(row.get("tool_errors", 0))
        c["peak_gui_stall_ms"] = max(c["peak_gui_stall_ms"], int(row.get("max_gui_stall_ms", 0)))
    out = []
    for mtag, c in sorted(by_model.items(), key=lambda kv: (-kv[1]["total"], kv[0])):
        rated = c["positive"] + c["negative"]
        out.append(dict(
            model_tag=mtag,
            total=c["total"],
            rated=rated,
            positive=c["positive"],
            negative=c["negative"],
            unrated=c["unrated"],
            negative_after_success=c["negative_after_success"],
            plans_staged=c["plans_staged"],
            plans_approved=c["plan_approved"],
            plans_discarded=c["plan_discarded"],
            plans_abandoned=c["plan_abandoned"],
            artifacts_opened=c["artifact_opened"],
            turns_undone=c["turn_undone"],
            avg_turn_ms=round(c["sum_turn_ms"] / c["timed_answers"]) if c["timed_answers"] else 0,
            avg_ttft_ms=round(c["sum_ttft_ms"] / c["ttft_answers"]) if c["ttft_answers"] else 0,
            tool_calls=c["tool_calls"],
            tool_errors=c["tool_errors"],
            peak_gui_stall_ms=c["peak_gui_stall_ms"],
        ))
    return out


def local_runtime_rows(source_folder, start_day=None, end_day=None):
    path = Path(source_folder) / "runtime" / "daily_metrics.json"
    if not path.is_file() or path.is_symlink():
        return []
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema_version") != 1 or not isinstance(data.get("entries"), list):
        raise ValueError("invalid local daily_metrics.json schema")
    start_str = start_day.isoformat() if isinstance(start_day, date) else start_day
    end_str = end_day.isoformat() if isinstance(end_day, date) else end_day
    out = []
    for entry in data["entries"]:
        if not isinstance(entry, dict):
            continue
        bday = entry.get("bucket_date")
        if not isinstance(bday, str):
            continue
        if date.fromisoformat(bday).isoformat() != bday:
            raise ValueError("invalid bucket_date in daily_metrics.json")
        if start_str and bday < start_str:
            continue
        if end_str and bday > end_str:
            continue
        out.append(entry)
    return out


def pct(numerator, denominator):
    return round(100 * numerator / denominator, 1) if denominator else None


def aggregate(entries):
    counts = {}
    reasons = Counter()
    for row, n in entries:
        validate_group(row)
        if type(n) is not int or n <= 0:
            raise ValueError("invalid sample size")
        key = row["day"], row["build_id"]
        c = counts.setdefault(key, Counter())
        c["total"] += n
        c[row["delivery"]] += n
        c[row["rating"]] += n
        if row["rating"] == "negative":
            success = row["delivery"] in ("answer", "verified_delivery")
            if success:
                c["negative_after_success"] += n
            reasons[key, row["reason"], success] += n
    groups = []
    for (day, build), c in sorted(counts.items()):
        rated = c["positive"] + c["negative"]
        groups.append(dict(day=day, build_id=build, total=c["total"], rated=rated,
                           positive=c["positive"], negative=c["negative"], unrated=c["unrated"],
                           errors=c["error"], partial=c["partial_result"], drafts=c["draft"],
                           response_pct=pct(rated, c["total"]), negative_pct=pct(c["negative"], rated),
                           negative_after_success=c["negative_after_success"]))
    findings = [
        dict(day=day, build_id=build, reason=reason, count=n, after_success=success,
             status="needs_verification")
        for ((day, build), reason, success), n in sorted(reasons.items(), key=lambda i: (-i[1], i[0]))
    ]
    return dict(schema_version=1, status="OBSERVED" if groups else "NO_DATA",
                groups=groups, findings=findings)


def summarize_runtime_and_quality(
    feedback_report,
    *,
    runtime_rows=None,
    verification_counts=None,
    allow_installation_id=False,
    distinct_installations=None,
    deployment_registry_total=None,
    last_event_utc=None,
    now_utc=None,
):
    """Separate runtime requests, tool attempts, deliveries, verifications, feedback, and errors.

    Never estimates machine count without allow_installation_id=True and never computes
    adoption percentage without an explicit deployment_registry_total.
    """
    runtime_rows = list(runtime_rows or [])
    by_unit = {}
    for row in runtime_rows:
        unit = row.get("unit")
        acc = by_unit.setdefault(unit, Counter())
        for key in ("completed", "succeeded", "technical_failed", "cancelled", "denied", "dropped"):
            val = row.get(key, 0)
            if type(val) is int and val > 0:
                acc[key] += val

    groups = feedback_report.get("groups", []) if isinstance(feedback_report, dict) else []
    fb_total = sum(g["total"] for g in groups)
    fb_rated = sum(g["rated"] for g in groups)
    fb_pos = sum(g["positive"] for g in groups)
    fb_neg = sum(g["negative"] for g in groups)
    fb_unrated = sum(g["unrated"] for g in groups)
    fb_errors = sum(g["errors"] for g in groups)
    fb_after_success = sum(g["negative_after_success"] for g in groups)

    ver_src = dict(verification_counts or {})
    ver_summary = {
        k: int(ver_src.get(k, 0) or 0)
        for k in ("verified", "unverified", "failed", "not_applicable", "unknown")
    }
    ver_summary["total"] = sum(ver_summary.values())

    runtime_failed = sum(c["technical_failed"] for c in by_unit.values())
    total_denied = sum(c["denied"] for c in by_unit.values())
    total_dropped = sum(c["dropped"] for c in by_unit.values())

    if allow_installation_id and type(distinct_installations) is int and distinct_installations >= 0:
        machine_count = distinct_installations
        machine_reason = "ok"
    else:
        machine_count = None
        machine_reason = "installation_id_disabled_version_activity_only"

    if (machine_count is not None and type(deployment_registry_total) is int
            and deployment_registry_total > 0):
        adoption_pct = round(100.0 * machine_count / deployment_registry_total, 1)
        adoption_reason = "ok"
    else:
        adoption_pct = None
        adoption_reason = (
            "missing_deployment_registry"
            if not (type(deployment_registry_total) is int and deployment_registry_total > 0)
            else "installation_id_disabled_version_activity_only"
        )

    lag_seconds = None
    if last_event_utc:
        last_dt = datetime.fromisoformat(last_event_utc.replace("Z", "+00:00"))
        ref_dt = (datetime.fromisoformat(now_utc.replace("Z", "+00:00"))
                  if now_utc else datetime.now(timezone.utc))
        lag_seconds = max(0, int((ref_dt - last_dt).total_seconds()))

    def _unit_block(name):
        c = by_unit.get(name, Counter())
        return {
            "total": c["completed"],
            "succeeded": c["succeeded"],
            "technical_failed": c["technical_failed"],
            "cancelled": c["cancelled"],
        }

    return {
        "schema_version": 1,
        "series": {
            "requests": _unit_block("model_request"),
            "tool_attempts": _unit_block("tool_attempt"),
            "deliveries": _unit_block("delivery"),
            "verifications": ver_summary,
            "feedback": {
                "total": fb_total,
                "rated": fb_rated,
                "positive": fb_pos,
                "negative": fb_neg,
                "unrated": fb_unrated,
                "response_pct": pct(fb_rated, fb_total),
                "negative_pct": pct(fb_neg, fb_rated),
                "negative_after_success": fb_after_success,
                "small_sample": fb_rated < 10,
            },
            "technical_errors": {
                "runtime_failed": runtime_failed,
                "feedback_delivery_errors": fb_errors,
            },
        },
        "drops_and_skips": {
            "denied": total_denied,
            "dropped": total_dropped,
            "unrated_feedback": fb_unrated,
        },
        "freshness": {
            "last_event_utc": last_event_utc,
            "lag_seconds": lag_seconds,
        },
        "coverage": {
            "distinct_builds": sorted({g["build_id"] for g in groups}),
            "allow_installation_id": bool(allow_installation_id),
            "machine_count": machine_count,
            "machine_count_reason": machine_reason,
            "deployment_registry_total": deployment_registry_total,
            "adoption_pct": adoption_pct,
            "adoption_pct_reason": adoption_reason,
        },
    }


def render(report):
    lines = ["# Качество ответов инженерам", ""]
    if not report["groups"]:
        lines.append("Данных за период нет. Проверьте включение сбора и доставку.")
    else:
        lines += ["День UTC | Сборка | Ответов | Ошибки | Частично | Черновики | Оценено | Отрицательных среди оценённых | Из них после успешной выдачи",
                  "---|---|---:|---:|---:|---:|---:|---:|---:"]
    for g in report["groups"]:
        fraction = "нет оценок" if not g["rated"] else f"{g['negative']} / {g['rated']} ({g['negative_pct']}%)"
        lines.append(f"{g['day']} | {g['build_id']} | {g['total']} | {g['errors']} | {g['partial']} | "
                     f"{g['drafts']} | {g['rated']} / {g['total']} | {fraction} | {g['negative_after_success']}")
    lines += ["", "Оценки добровольные. По ответам без оценки нельзя судить о качестве.",
              "Успешная выдача означает статус answer или verified_delivery.", "",
              "## Задания на проверку", ""]
    if not report["findings"]:
        lines.append("Отрицательных оценок в выборке нет.")
    for issue in report["findings"]:
        context = "после успешной выдачи" if issue["after_success"] else "при другой выдаче"
        lines.append(f"- {issue['day']} · {issue['build_id']} · {REASONS[issue['reason']]} "
                     f"({context}), ответов {issue['count']}. Проверить на синтетическом примере.")
    return "\n".join(lines) + "\n"


def from_db(service, start, end):
    import psycopg2
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", service):
        raise ValueError("invalid service name")
    conn = psycopg2.connect(service=service, connect_timeout=5)
    try:
        conn.set_session(readonly=True)
        with conn, conn.cursor() as c:
            c.execute("SET LOCAL statement_timeout = '15s'")
            c.execute("""SELECT day, build_id, delivery, rating, reason, answers
                         FROM public.v_ai_task_metrics_daily
                         WHERE day BETWEEN %s AND %s""", (start, end))
            return aggregate((dict(day=d.isoformat(), build_id=b, delivery=t, rating=r, reason=s), n)
                             for d, b, t, r, s, n in c)
    finally:
        conn.close()


def _parse_utc(value):
    if value is None:
        return None
    if isinstance(value, datetime):
        dt = value
    elif isinstance(value, str):
        dt = datetime.fromisoformat(value.replace("Z", "+00:00"))
    else:
        raise ValueError("invalid UTC cursor")
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return dt.astimezone(timezone.utc)


def from_db_snapshot(service, start, end, cursor_utc=None, max_lookback_days=31):
    """Fetch [start, end] plus late-revised days in one REPEATABLE READ READ ONLY snapshot."""
    import psycopg2
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", service):
        raise ValueError("invalid service name")
    if start > end:
        raise ValueError("invalid date range")
    if type(max_lookback_days) is not int or max_lookback_days < 0:
        raise ValueError("invalid max_lookback_days")
    cursor_dt = _parse_utc(cursor_utc)
    conn = psycopg2.connect(service=service, connect_timeout=5)
    try:
        conn.set_session(readonly=True)
        with conn, conn.cursor() as c:
            c.execute("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY")
            c.execute("SET LOCAL statement_timeout = '15s'")
            c.execute("SELECT pg_catalog.now() AT TIME ZONE 'UTC'")
            server_now = c.fetchone()[0]
            if server_now.tzinfo is None:
                server_now = server_now.replace(tzinfo=timezone.utc)
            else:
                server_now = server_now.astimezone(timezone.utc)
            server_today = server_now.date()

            changed_days = []
            if cursor_dt is not None:
                c.execute("SELECT pg_catalog.to_regclass('public.v_ai_feedback_changed_days') IS NOT NULL")
                if bool(c.fetchone()[0]):
                    cutoff = cursor_dt - timedelta(seconds=5)
                    min_day = server_today - timedelta(days=max_lookback_days)
                    c.execute(
                        """SELECT day FROM public.v_ai_feedback_changed_days
                           WHERE max_received_at >= %s
                             AND day BETWEEN %s AND %s
                           ORDER BY day""",
                        (cutoff, min_day, server_today),
                    )
                    changed_days = [row[0] for row in c]

            target_days = {start + timedelta(days=i) for i in range((end - start).days + 1)}
            target_days.update(changed_days)
            ordered_days = sorted(target_days)
            by_day = {d: [] for d in ordered_days}
            if ordered_days:
                c.execute(
                    """SELECT day, build_id, delivery, rating, reason, answers
                       FROM public.v_ai_task_metrics_daily
                       WHERE day = ANY(%s)""",
                    (ordered_days,),
                )
                for d, b, t, r, s, n in c:
                    by_day.setdefault(d, []).append(
                        (dict(day=d.isoformat(), build_id=b, delivery=t, rating=r, reason=s), n)
                    )
            return {
                "server_now_utc": server_now.isoformat(),
                "days": {d: aggregate(by_day[d]) for d in ordered_days},
                "changed_days": changed_days,
            }
    finally:
        conn.close()


def save(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as f:
        tmp = Path(f.name)
        try:
            f.write(text)
        except Exception:
            f.close()
            tmp.unlink(missing_ok=True)
            raise
    try:
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--input", type=Path)
    src.add_argument("--service", help="PostgreSQL service from pg_service.conf")
    parser.add_argument("--out", required=True, type=Path)
    today = datetime.now(timezone.utc).date()
    parser.add_argument("--start", type=date.fromisoformat, default=today)
    parser.add_argument("--end", type=date.fromisoformat, default=today)
    args = parser.parse_args()
    if args.start > args.end:
        parser.error("invalid date range")
    if args.input and args.input.resolve() == args.out.resolve():
        parser.error("choose a separate output directory")
    try:
        if args.service:
            report = from_db(args.service, args.start, args.end)
        else:
            report = analyze(row for row in snapshots(args.input)
                             if args.start.isoformat() <= row["day"] <= args.end.isoformat())
        stem = f"quality_{args.start}_{args.end}"
        report.update(start=str(args.start), end=str(args.end), source="postgresql" if args.service else "pilot")
        save(args.out / (stem + ".md"), render(report))
        save(args.out / (stem + ".json"), json.dumps(report, indent=2, ensure_ascii=False))
    except Exception as exc:
        parser.exit(1, f"Report unavailable ({type(exc).__name__}). Check input, access and configuration.\n")
    print(report["status"], len(report["groups"]), "groups")
    return 0 if report["groups"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
