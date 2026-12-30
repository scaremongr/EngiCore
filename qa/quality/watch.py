"""Observe W8 feedback. No background service or external calls are installed on import."""
import argparse
from collections import defaultdict
from contextlib import contextmanager
from datetime import date, datetime, timedelta, timezone
import hashlib
from html import escape
import json
import os
from pathlib import Path
import re
import shutil
import sys
import time

from qa.quality import decisions, monitor, review


class DiskSpaceLow(RuntimeError):
    """Raised when available disk space is below the configured safety threshold."""


ACCESS_ERROR_TYPES = {
    "InsufficientPrivilege",
    "InvalidPassword",
    "InvalidAuthorizationSpecification",
    "OperationalError",
    "PermissionError",
}


@contextmanager
def acquire_writer_lock(out):
    """Acquire an exclusive non-blocking lock on out/.watch.lock."""
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    lock_path = out / ".watch.lock"
    fh = lock_path.open("a+b")
    locked = False
    try:
        if os.name == "nt":
            import msvcrt
            fh.seek(0)
            try:
                msvcrt.locking(fh.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as exc:
                raise BlockingIOError(f"writer lock already held: {lock_path}") from exc
        else:
            import fcntl
            try:
                fcntl.flock(fh.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError as exc:
                raise BlockingIOError(f"writer lock already held: {lock_path}") from exc
        locked = True
        fh.seek(0)
        fh.truncate()
        fh.write(json.dumps({
            "pid": os.getpid(),
            "started_utc": datetime.now(timezone.utc).isoformat(),
        }).encode("utf-8"))
        fh.flush()
        yield lock_path
    finally:
        if locked:
            try:
                if os.name == "nt":
                    import msvcrt
                    fh.seek(0)
                    msvcrt.locking(fh.fileno(), msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(fh.fileno(), fcntl.LOCK_UN)
            except OSError:
                pass
        fh.close()


def _cleanup_staging(out):
    for entry in Path(out).glob(".staging_*"):
        if entry.is_dir():
            shutil.rmtree(entry)
        elif entry.exists() or entry.is_symlink():
            entry.unlink(missing_ok=True)


def _stage_and_publish(out, files, *, stale=False):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    staging = out / ".staging_next"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)
    try:
        manifest_files = {}
        for name, content in files.items():
            target = staging / name
            raw = content.encode("utf-8")
            target.write_bytes(raw)
            manifest_files[name] = {
                "sha256": hashlib.sha256(raw).hexdigest(),
                "bytes": len(raw),
            }
        manifest = {
            "schema_version": 1,
            "published_utc": datetime.now(timezone.utc).isoformat(),
            "stale": bool(stale),
            "files": manifest_files,
        }
        (staging / "publish_manifest.json").write_bytes(
            json.dumps(manifest, ensure_ascii=False, indent=2).encode("utf-8")
        )
        # Validate every staged JSON file before replacing live outputs.
        for name in list(files) + ["publish_manifest.json"]:
            if name.endswith(".json"):
                json.loads((staging / name).read_text(encoding="utf-8"))
        for name in files:
            os.replace(staging / name, out / name)
        os.replace(staging / "publish_manifest.json", out / "publish_manifest.json")
    finally:
        if staging.exists():
            shutil.rmtree(staging, ignore_errors=True)


def prune_history(out, today, max_history_days=90):
    if max_history_days is None or max_history_days < 0:
        return []
    cutoff = today - timedelta(days=max_history_days)
    removed = []
    for folder, suffix in ((Path(out) / "days", ".json"), (Path(out) / "budget", ".lock")):
        if not folder.is_dir():
            continue
        for path in sorted(folder.glob(f"????-??-??{suffix}")):
            try:
                day = date.fromisoformat(path.stem)
            except ValueError:
                continue
            if day < cutoff:
                path.unlink(missing_ok=True)
                removed.append(path)
    return removed


def check_health(out, max_age_minutes=35):
    """Evaluate collector health from out/last_check.json."""
    out = Path(out)
    path = out / "last_check.json"
    now = datetime.now(timezone.utc)
    if not path.is_file():
        return {
            "status": "COLLECTOR_STOPPED",
            "reason": "missing_last_check",
            "exit_code": 1,
            "last_check_utc": None,
            "age_minutes": None,
            "collector_status": None,
        }
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        raw_utc = data["utc"]
        collector_status = data["status"]
        if not isinstance(raw_utc, str) or not isinstance(collector_status, str):
            raise ValueError("invalid last_check types")
        ts = datetime.fromisoformat(raw_utc.replace("Z", "+00:00"))
        if ts.tzinfo is None:
            ts = ts.replace(tzinfo=timezone.utc)
        else:
            ts = ts.astimezone(timezone.utc)
    except Exception as exc:
        return {
            "status": "COLLECTOR_STOPPED",
            "reason": "corrupt_last_check",
            "detail": type(exc).__name__,
            "exit_code": 1,
            "last_check_utc": None,
            "age_minutes": None,
            "collector_status": None,
        }
    age_minutes = max(0.0, (now - ts).total_seconds() / 60.0)
    base = {
        "last_check_utc": ts.isoformat(),
        "age_minutes": round(age_minutes, 2),
        "collector_status": collector_status,
    }
    if age_minutes > max_age_minutes:
        return dict(base, status="COLLECTOR_STOPPED", reason="stale", exit_code=1)
    if collector_status.startswith("ERROR "):
        err_type = collector_status.split(" ", 1)[1].strip()
        if err_type in ACCESS_ERROR_TYPES:
            return dict(base, status="ACCESS_ERROR", reason=err_type, exit_code=1)
        return dict(base, status="COLLECTOR_ERROR", reason=err_type or "unknown_error", exit_code=1)
    if collector_status == "NO_DATA":
        return dict(base, status="NO_ANSWERS", reason="no_data", exit_code=2)
    if collector_status == "OBSERVED":
        return dict(base, status="HEALTHY", reason="ok", exit_code=0)
    return dict(base, status="COLLECTOR_ERROR", reason="unexpected_status", exit_code=1)


def validate_day(day, report):
    if set(report) != {"schema_version", "status", "groups", "findings"} or report["schema_version"] != 1:
        raise ValueError("unexpected report fields")
    if report["status"] != ("OBSERVED" if report["groups"] else "NO_DATA"):
        raise ValueError("inconsistent report status")
    for group in report["groups"]:
        if set(group) != {"day", "build_id", "total", "rated", "positive", "negative", "unrated",
                          "errors", "partial", "drafts", "response_pct", "negative_pct", "negative_after_success"}:
            raise ValueError("unexpected group fields")
        if group["day"] != day.isoformat() or not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,63}", group["build_id"]):
            raise ValueError("wrong report scope")
        for key, value in group.items():
            if key in ("build_id", "day"):
                continue
            if key == "negative_pct" and value is None:
                continue
            if type(value) not in (int, float) or value < 0:
                raise ValueError("invalid group counter")
    for f in report["findings"]:
        if (set(f) != {"day", "build_id", "reason", "status", "count", "after_success"}
                or f["reason"] not in monitor.REASONS or f["day"] != day.isoformat()
                or f["status"] != "needs_verification" or type(f["after_success"]) is not bool
                or type(f["count"]) is not int or f["count"] <= 0
                or f["build_id"] not in {g["build_id"] for g in report["groups"]}):
            raise ValueError("invalid finding")


def days(out):
    reports = {}
    for path in sorted((out / "days").glob("????-??-??.json")):
        day = date.fromisoformat(path.stem)
        report = json.loads(path.read_text(encoding="utf-8"))
        validate_day(day, report)
        reports[day] = report
    return reports


def history(out):
    index = {}
    for day, report in days(out).items():
        for f in report["findings"]:
            key = f["build_id"], f["reason"], f["after_success"]
            issue = index.setdefault(key, dict(build_id=key[0], reason=key[1], after_success=key[2],
                                               days=0, count=0, first=day.isoformat()))
            issue["last"] = day.isoformat()
            issue["days"] += 1
            issue["count"] += f["count"]
    return sorted(index.values(), key=lambda x: (x["last"], x["count"]), reverse=True)


def _signal_id(issue):
    key = [issue[k] for k in ("build_id", "reason", "after_success")]
    return "W8-" + hashlib.sha256(json.dumps(key).encode()).hexdigest()[:20]


def tasks(issues, annotations=None):
    annotations = annotations or {}
    lines = ["# Проверки по отзывам", "", "Сигналы требуют воспроизведения. Жалобы сами по себе не доказывают дефект.", ""]
    for issue in issues:
        reason = monitor.REASONS[issue["reason"]]
        ann = annotations.get(_signal_id(issue))
        status_lines = [f"Дефект: `{ann['defect_id']}` · статус: `{ann['state']}`."] if ann else []
        lines.extend([f"## {reason} · {issue['build_id']}", "",
                      *status_lines,
                      f"С {issue['first']} по {issue['last']} получено {issue['count']} отрицательных оценок "
                      f"за {issue['days']} дн. " + ("Выдача была успешной." if issue["after_success"]
                                                     else "Проверьте также статус выдачи."),
                      f"Свидетельство — [последний день](days/{issue['last']}.json), причина {issue['reason']}.",
                      "", review.CHECKS[review.DEFAULTS[issue["reason"]]],
                      "", "1. Воспроизвести на копии с синтетическими данными и зафиксировать результат до правки.",
                      "2. Сверить фактический результат с ожидаемым независимо от статуса раннера.",
                      "3. Проверить успешный сценарий, ошибку и отмену. Приложить доказательства.",
                      ""])
    return "\n".join(lines)


def _render_runtime_html(rows, start, today, heading="Телеметрия стенда test",
                         note="Счётчики W7 могут включать операции вне чата с оценками. По ним нельзя определить число пользователей.",
                         app_col="VProject"):
    rendered = [
        "<tr>" + "".join(f"<td>{escape(str(x)) if x is not None else '—'}</td>" for x in row) + "</tr>"
        for row in rows
    ]
    return f"""<!doctype html><html lang="ru"><meta charset="utf-8"><title>Активность стенда</title>
<style>body{{font:16px/1.5 system-ui;margin:4%;color:#16344a}}td,th{{padding:.6em;border-bottom:1px solid #ddd}}</style>
<a href="index.html">Отзывы</a><h1>{escape(heading)}</h1><p>{start} — {today} UTC. Прочерк означает отсутствие измерения.
{escape(note)}</p>
<table><thead><tr><th>Дата</th><th>{escape(app_col)}</th><th>AiCore</th><th>Ходы</th><th>Технические ошибки</th>
<th>Наблюдение GUI, мс</th><th>Зависания</th><th>Потери</th></tr></thead>
<tbody>{''.join(rendered) or '<tr><td colspan="8">NO_DATA</td></tr>'}</tbody></table></html>"""


def runtime_page(service, today):
    import psycopg2
    start = today - timedelta(days=6)
    conn = psycopg2.connect(service=service, connect_timeout=5)
    try:
        conn.set_session(readonly=True)
        with conn, conn.cursor() as c:
            c.execute("SET LOCAL statement_timeout = '10s'")
            c.execute("""SELECT bucket_date, build_id, aicore_build_id,
                       sum(completed) FILTER (WHERE unit='turn'),
                       sum(technical_failed) FILTER (WHERE unit='turn'),
                       sum(observed_ms) FILTER (WHERE unit='gui_observation'),
                       sum(stalls) FILTER (WHERE unit='gui_observation'),
                       sum(dropped) FILTER (WHERE unit='admission')
                       FROM public.v_ai_runtime_metrics_daily
                       WHERE environment='test' AND bucket_date BETWEEN %s AND %s
                       GROUP BY 1,2,3 ORDER BY 1 DESC,2,3""", (start, today))
            rows = list(c)
    finally:
        conn.close()
    return _render_runtime_html(rows, start, today)


def runtime_page_from_local(source, today):
    start = today - timedelta(days=6)
    entries = monitor.local_runtime_rows(Path(source), start, today)
    buckets = {}
    for e in entries:
        key = (
            e.get("bucket_date", ""),
            e.get("build_id", "unknown"),
            e.get("aicore_build_id", "unknown"),
        )
        acc = buckets.setdefault(key, {
            "turns": 0,
            "model_requests": 0,
            "failed": 0,
            "observed_ms": 0,
            "stalls": 0,
            "dropped": 0,
        })
        unit = e.get("unit", "")
        completed = int(e.get("completed", 0) or 0)
        failed = int(e.get("technical_failed", 0) or 0)
        if unit == "turn":
            acc["turns"] += completed
        elif unit == "model_request":
            acc["model_requests"] += completed
        if unit in ("turn", "tool_attempt", "model_request"):
            acc["failed"] += failed
        if unit == "gui_observation":
            acc["observed_ms"] += int(e.get("observed_ms", 0) or 0)
            acc["stalls"] += int(e.get("stalls", 0) or 0)
        if unit == "admission":
            acc["dropped"] += int(e.get("dropped", 0) or 0)
    rows = []
    for (bday, build_id, aicore_build_id), acc in sorted(buckets.items(), reverse=True):
        turns_val = acc["turns"] if acc["turns"] > 0 else (acc["model_requests"] or None)
        rows.append((
            bday,
            build_id,
            aicore_build_id,
            turns_val,
            acc["failed"],
            acc["observed_ms"] if acc["observed_ms"] > 0 else None,
            acc["stalls"],
            acc["dropped"],
        ))
    return _render_runtime_html(
        rows, start, today,
        heading="Локальная телеметрия AiEngineer (W7)",
        note="Локальный файл runtime/daily_metrics.json (без PostgreSQL). Счётчики W7 включают все операции и инструменты, не только оценённые ответы.",
        app_col="Приложение",
    )


def compare_windows(reports, window_days=7, *, today=None):
    """Compare two equal-length UTC windows without comparing unequal day counts."""
    if type(window_days) is not int or window_days < 1:
        raise ValueError("invalid window_days")
    last = today if today is not None else max(reports, default=datetime.now(timezone.utc).date())
    now_days = [last - timedelta(days=i) for i in range(window_days)]
    prev_days = [last - timedelta(days=i) for i in range(window_days, 2 * window_days)]

    def summarize(day_list):
        observed = [d for d in day_list if reports.get(d, {}).get("groups")]
        total = sum(g["total"] for d in day_list for g in reports.get(d, {}).get("groups", []))
        rated = sum(g["rated"] for d in day_list for g in reports.get(d, {}).get("groups", []))
        negative = sum(g["negative"] for d in day_list for g in reports.get(d, {}).get("groups", []))
        errors = sum(g["errors"] for d in day_list for g in reports.get(d, {}).get("groups", []))
        return {
            "start": min(day_list).isoformat(),
            "end": max(day_list).isoformat(),
            "observed_days": len(observed),
            "expected_days": window_days,
            "total": total,
            "rated": rated,
            "negative": negative,
            "errors": errors,
            "negative_pct": monitor.pct(negative, rated),
            "small_sample": rated < 10,
        }

    current = summarize(now_days)
    previous = summarize(prev_days)
    comparable = (
        current["observed_days"] == window_days
        and previous["observed_days"] == window_days
        and current["rated"] > 0
        and previous["rated"] > 0
    )
    small_sample = current["small_sample"] or (comparable and previous["small_sample"])
    return {
        "window_days": window_days,
        "comparable": comparable,
        "small_sample": small_sample,
        "current": current,
        "previous": previous,
    }


def questions(reports, today=None):
    last = today if today is not None else max(reports, default=datetime.now(timezone.utc).date())
    comp = compare_windows(reports, window_days=7, today=last)
    cur = comp["current"]
    prev = comp["previous"]
    now = [reports.get(last - timedelta(days=i), {}) for i in range(7)]
    rated = cur["rated"]
    n = cur["total"]
    reasons = defaultdict(int)
    for d in now:
        for f in d.get("findings", []):
            if f["after_success"]:
                reasons[monitor.REASONS[f["reason"]]] += f["count"]
    small_note = " (малая выборка)" if cur["small_sample"] else ""
    coverage = (f"Оценено {rated} из {n} ответов. Без оценки осталось {n - rated}. "
                f"Технических ошибок — {cur['errors']}.{small_note}")
    success = ", ".join(f"{k} — {v}" for k, v in sorted(reasons.items(), key=lambda p: -p[1]))
    trend = "Недостаточно данных для сравнения. Нужны две полные недели с оценками."
    if comp["comparable"]:
        trend_note = " (малая выборка)" if comp["small_sample"] else ""
        trend = (f"Доля жалоб среди оценок за последние 7 дней — {cur['negative']} из {cur['rated']} ({cur['negative_pct']}%), "
                 f"за предыдущие — {prev['negative']} из {prev['rated']} ({prev['negative_pct']}%)."
                 f"{trend_note} Состав аудитории мог измениться.")
    elif n and cur["small_sample"]:
        trend += f" Оценено {rated} из {n} (малая выборка)."
    empty = "Нет данных за последние 7 дней."
    return {"coverage": coverage if n else empty,
            "success": (success or "Жалоб после успешной выдачи за неделю нет.") if n else empty,
            "trend": trend,
            "small_sample": comp["small_sample"]}


def dashboard(reports, issues, stale=False, runtime=False, annotations=None, dimensions=None):
    annotations = annotations or {}
    dimensions = dimensions or []
    last = max(reports) if reports else "—"
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    warning = '<p role="alert"><strong>Данные не обновились. Проверьте источник и доступ к нему.</strong></p>' if stale else ""
    rows = []
    answers = questions(reports)
    prompts = {"coverage": "Сколько ответов оценили?", "success": "Что не устроило после успешной выдачи?",
               "trend": "Как изменилась доля жалоб?"}
    controls = "".join(f'<details><summary>{prompt}</summary><p>{escape(answers[k])}</p></details>'
                       for k, prompt in prompts.items())
    dim_section = ""
    interesting_dims = [
        d for d in dimensions
        if d.get("operation_class", "unknown") != "unknown"
        or d.get("verification_status", "not_applicable") != "not_applicable"
    ]
    if interesting_dims:
        dim_rows_html = []
        for d in interesting_dims:
            rate = "Нет оценок" if not d["rated"] else f"{d['negative']} из {d['rated']} ({d['negative_pct']}%)"
            dim_rows_html.append(
                f'<tr><td>{escape(d["day"])}</td>'
                f'<td><code title="{escape(d["build_id"])}">{escape(d["build_id"][:12])}</code></td>'
                f'<td>{escape(d.get("runner_type", "unknown"))}</td>'
                f'<td>{escape(d.get("operation_class", "unknown"))}</td>'
                f'<td>{escape(d.get("verification_status", "not_applicable"))}</td>'
                f'<td>{d["total"]}</td><td>{rate}</td><td>{d["negative_after_success"]}</td></tr>'
            )
        dim_section = (
            '<details><summary>Разрез по операциям и проверке артефактов</summary>'
            '<div><table><thead><tr><th>Дата</th><th>Сборка</th><th>Раннер</th><th>Операция</th>'
            '<th>Проверка</th><th>Ответов</th><th>Отрицательные</th><th>После успеха</th></tr></thead>'
            f'<tbody>{"".join(dim_rows_html)}</tbody></table></div></details>'
        )
    for day in sorted(reports, reverse=True):
        report = reports[day]
        if not report["groups"]:
            rows.append(f'<tr><td>{day}</td><td colspan="6">NO_DATA · проверить поступление данных</td></tr>')
        for g in report["groups"]:
            rate = "Нет оценок" if not g["rated"] else f"{g['negative']} из {g['rated']} ({g['negative_pct']}%)"
            rows.append(f'<tr><td><a href="days/{day}.json">{day}</a></td>'
                        f'<td><code title="{g["build_id"]}">{g["build_id"][:12]}</code></td>'
                        f'<td>{g["total"]}</td><td>{g["errors"]}</td><td>{g["response_pct"]}%</td>'
                        f'<td>{rate}</td><td>{g["negative_after_success"]}</td></tr>')
    note_items = []
    for i in issues:
        ann = annotations.get(_signal_id(i))
        ann_suffix = (f' · <code>{escape(ann["defect_id"])}</code> ({escape(ann["state"])})'
                      if ann else "")
        note_items.append(
            f'<li>{escape(monitor.REASONS[i["reason"]])} · {i["build_id"][:12]} · '
            f'{i["count"]} оценок за {i["days"]} дн. · последнее упоминание {i["last"]}'
            + (" · после успешной выдачи" if i["after_success"] else "") + ann_suffix + "</li>"
        )
    notes = "".join(note_items)
    return f"""<!doctype html><html lang="ru"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Качество ответов</title>
<style>
body{{margin:4% auto;padding:0 4%;max-width:1100px;color:#173145;background:#f4f7fa;font:16px/1.6 system-ui}}
a{{color:#006463}}table{{width:100%;border-collapse:collapse;background:white}}div{{overflow-x:auto}}
th,td{{padding:12px;text-align:left;border-bottom:1px solid #dae2ea}}th{{background:#16344a;color:white}}
h1,h2{{line-height:1.2}}li{{padding:.35em 0}}small{{color:#48637a}}
summary{{cursor:pointer;color:#006463;padding:.35em 0}}details p{{margin:.2em 1em}}
</style><main><small>AiCore · Проверка {stamp} · Последний день в отчёте {last} UTC</small>{warning}
<h1>Качество ответов инженерам</h1>
{'<a href="runtime.html">Активность, версии и сбои за неделю</a>' if runtime else ''}
<p>Оценки добровольные. Процент жалоб рассчитан только среди оценённых ответов.
Успешная выдача включает обычный ответ и подтверждённый результат.</p>
<div><table><thead><tr><th>Дата</th><th>Сборка</th><th>Ответов</th><th>Статус ошибки</th>
<th>Оценено</th><th>Отрицательные</th><th>Из них после успеха</th></tr></thead>
<tbody>{''.join(rows)}</tbody></table></div>
<h2>Вопросы за неделю</h2>{controls}{dim_section}
<h2>Что проверить</h2><ul>{notes or '<li>В выборке нет отрицательных оценок.</li>'}</ul>
<p><a href="tasks.md">Задания для разработки</a> · <a href="findings.json">История сигналов</a> · <a href="review.md">Выбор проверок QA</a></p>
<small>Количество оценок не равно количеству пользователей. Повтор причины может относиться к разным дефектам.</small></main></html>"""


def publish(out, day, report, *, refresh=True):
    validate_day(day, report)
    path = out / "days" / f"{day}.json"
    payload = json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2)
    changed = not path.exists() or path.read_text(encoding="utf-8") != payload
    if changed:
        monitor.save(path, payload)
    if refresh:
        update_index(out)
    return changed


def update_index(out, stale=False, *, cursor=None, dimensions=None):
    out = Path(out)
    issues = history(out)
    annotations = decisions.load_signal_annotations(out)
    if dimensions is None:
        dim_path = out / "dimensions.json"
        if dim_path.is_file():
            try:
                loaded = json.loads(dim_path.read_text(encoding="utf-8"))
                if isinstance(loaded, list):
                    dimensions = loaded
            except (OSError, ValueError):
                dimensions = []
    queue = []
    for issue in issues:
        sig_id = _signal_id(issue)
        ann = annotations.get(sig_id)
        item = dict(issue, id=sig_id,
                    state=ann["state"] if ann else "needs_verification",
                    check=review.DEFAULTS[issue["reason"]],
                    evidence=f"days/{issue['last']}.json")
        if ann:
            item["defect_id"] = ann["defect_id"]
            if ann.get("scenario_signature"):
                item["scenario_signature"] = ann["scenario_signature"]
        queue.append(item)
    files = {
        "queue.json": json.dumps(queue, indent=2),
        "findings.json": json.dumps(issues, ensure_ascii=False, indent=2),
        "tasks.md": tasks(issues, annotations=annotations),
        "index.html": dashboard(
            days(out), issues, stale, (out / "runtime.html").exists(),
            annotations=annotations, dimensions=dimensions,
        ),
    }
    if dimensions is not None:
        files["dimensions.json"] = json.dumps(dimensions, ensure_ascii=False, indent=2)
    if cursor is not None:
        files["cursor.json"] = json.dumps({"server_now_utc": cursor}, ensure_ascii=False, indent=2)
    _stage_and_publish(out, files, stale=stale)


def _read_cursor(out):
    cursor_path = Path(out) / "cursor.json"
    if not cursor_path.is_file():
        return None
    try:
        data = json.loads(cursor_path.read_text(encoding="utf-8"))
        value = data.get("server_now_utc")
        return value if isinstance(value, str) and value else None
    except (OSError, ValueError, AttributeError):
        return None


def _collect_with_cursor(source, service, out, today, lookback):
    start = today - timedelta(days=lookback - 1)
    server_now_utc = None
    if source:
        if source.resolve() == out.resolve():
            raise ValueError("use separate folders")
        by_day = defaultdict(list)
        for row in monitor.snapshots(source):
            d = date.fromisoformat(row["day"])
            if start <= d <= today:
                by_day[d].append(row)
        collected = {
            start + timedelta(days=i): monitor.analyze(by_day[start + timedelta(days=i)])
            for i in range(lookback)
        }
    else:
        cursor_utc = _read_cursor(out)
        snap = monitor.from_db_snapshot(service, start, today, cursor_utc=cursor_utc, max_lookback_days=31)
        collected = snap["days"]
        server_now_utc = snap["server_now_utc"]
    for day, report in sorted(collected.items()):
        publish(out, day, report, refresh=False)
    status = collected[today]["status"] if today in collected else "NO_DATA"
    return status, server_now_utc


def collect(source, service, out, today, lookback):
    status, server_now_utc = _collect_with_cursor(source, service, out, today, lookback)
    update_index(out, cursor=server_now_utc)
    return status


def run_once(source, service, out, lookback, ask=None, runtime=False, min_free_mb=50, max_history_days=90):
    now = datetime.now(timezone.utc)
    out = Path(out)
    if source and source.resolve() == out.resolve():
        return 1
    try:
        lock_ctx = acquire_writer_lock(out)
        lock_ctx.__enter__()
    except BlockingIOError as exc:
        print(str(exc), file=sys.stderr)
        return 1
    try:
        _cleanup_staging(out)
        scope = "file:" + str(source.resolve()) if source else "service:" + str(service)
        fingerprint = hashlib.sha256(scope.encode()).hexdigest()
        marker = out / "source.id"
        try:
            with marker.open("x", encoding="ascii") as f:
                f.write(fingerprint)
        except FileExistsError:
            if marker.read_text(encoding="ascii") != fingerprint:
                print("Use a dedicated output directory for each source.", file=sys.stderr)
                return 1
        disk_low = False
        try:
            free_bytes = shutil.disk_usage(out).free
            if free_bytes < min_free_mb * 1024 * 1024:
                raise DiskSpaceLow(f"free space below {min_free_mb} MB")
            status, server_now_utc = _collect_with_cursor(source, service, out, now.date(), lookback)
            dim_rows = None
            if source:
                start = now.date() - timedelta(days=lookback - 1)
                in_window = [
                    row for row in monitor.snapshots(source)
                    if start <= date.fromisoformat(row["day"]) <= now.date()
                ]
                dim_rows = monitor.analyze_dimensions(in_window)
            prune_history(out, now.date(), max_history_days=max_history_days)
            has_local_runtime = bool(source and (Path(source) / "runtime" / "daily_metrics.json").is_file())
            if runtime or has_local_runtime:
                try:
                    page = runtime_page_from_local(source, now.date()) if source else runtime_page(service, now.date())
                    monitor.save(out / "runtime.html", page)
                except Exception:
                    monitor.save(out / "runtime.html", '<meta charset="utf-8">Телеметрия W7 недоступна')
                    raise
            update_index(out, stale=False, cursor=server_now_utc, dimensions=dim_rows)
            review.run(out, ask)
            rc = 0 if status == "OBSERVED" else 2
        except DiskSpaceLow as exc:
            disk_low = True
            status = "ERROR " + type(exc).__name__
            rc = 1
        except Exception as exc:
            status = "ERROR " + type(exc).__name__
            rc = 1
            if source and source.resolve() == out.resolve():
                return rc
            try:
                update_index(out, stale=True)
            except (OSError, ValueError, TypeError, KeyError):
                monitor.save(out / "index.html", dashboard({}, [], stale=True))
        print(now.isoformat(), status, flush=True)
        try:
            monitor.save(out / "last_check.json", json.dumps({"utc": now.isoformat(), "status": status}))
        except OSError:
            if not disk_low:
                raise
        return rc
    finally:
        lock_ctx.__exit__(None, None, None)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--input", type=Path)
    src.add_argument("--service")
    src.add_argument("--check-health", action="store_true")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--lookback", type=int, choices=range(1, 32), default=2)
    p.add_argument("--interval-minutes", type=int, default=0, help="zero for one pass")
    p.add_argument("--qa-port", type=int)
    p.add_argument("--qa-model")
    p.add_argument("--runtime-test", action="store_true")
    p.add_argument("--max-age-minutes", type=float, default=35)
    p.add_argument("--min-free-mb", type=float, default=50)
    p.add_argument("--max-history-days", type=int, default=90)
    args = p.parse_args()
    if args.check_health:
        if args.runtime_test or args.qa_port is not None or args.qa_model is not None or args.interval_minutes != 0:
            p.error("--check-health cannot be combined with collector flags")
        if args.max_age_minutes < 0:
            p.error("--max-age-minutes must be non-negative")
        health = check_health(args.out, max_age_minutes=args.max_age_minutes)
        print(json.dumps(health, ensure_ascii=False, indent=2))
        sys.exit(health["exit_code"])
    if (args.qa_port is None) != (args.qa_model is None):
        p.error("set both --qa-port and --qa-model")
    if args.min_free_mb < 0:
        p.error("--min-free-mb must be non-negative")
    if args.max_history_days < 0:
        p.error("--max-history-days must be non-negative")
    ask = review.loopback(args.qa_port, args.qa_model) if args.qa_port is not None else None
    if args.interval_minutes != 0 and args.interval_minutes < 5:
        p.error("minimum interval is 5 minutes")
    while True:
        rc = run_once(
            args.input,
            args.service,
            args.out,
            args.lookback,
            ask,
            args.runtime_test,
            min_free_mb=args.min_free_mb,
            max_history_days=args.max_history_days,
        )
        if args.interval_minutes == 0:
            sys.exit(rc)
        time.sleep(60 * args.interval_minutes)
