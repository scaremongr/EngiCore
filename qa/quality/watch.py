"""Observe W8 feedback. No background service or external calls are installed on import."""
import argparse
from collections import defaultdict
from datetime import date, datetime, timedelta, timezone
from html import escape
import json
from pathlib import Path
import re
import sys
import time

from qa.quality import monitor, review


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


def tasks(issues):
    lines = ["# Проверки по отзывам", "", "Сигналы требуют воспроизведения. Жалобы сами по себе не доказывают дефект.", ""]
    for issue in issues:
        reason = monitor.REASONS[issue["reason"]]
        lines.extend([f"## {reason} · {issue['build_id']}", "",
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


def dashboard(reports, issues, stale=False):
    last = max(reports) if reports else "—"
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    warning = '<p role="alert"><strong>Данные не обновились. Проверьте источник и доступ к нему.</strong></p>' if stale else ""
    rows = []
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
    notes = "".join(f'<li>{escape(monitor.REASONS[i["reason"]])} · {i["build_id"][:12]} · '
                    f'{i["count"]} оценок за {i["days"]} дн. · последнее упоминание {i["last"]}'
                    + (" · после успешной выдачи" if i["after_success"] else "") + "</li>" for i in issues)
    return f"""<!doctype html><html lang="ru"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Качество ответов</title>
<style>
body{{margin:4% auto;padding:0 4%;max-width:1100px;color:#173145;background:#f4f7fa;font:16px/1.6 system-ui}}
a{{color:#006463}}table{{width:100%;border-collapse:collapse;background:white}}div{{overflow-x:auto}}
th,td{{padding:12px;text-align:left;border-bottom:1px solid #dae2ea}}th{{background:#16344a;color:white}}
h1,h2{{line-height:1.2}}li{{padding:.35em 0}}small{{color:#48637a}}
</style><main><small>AiCore · Проверка {stamp} · Последний день в отчёте {last} UTC</small>{warning}
<h1>Качество ответов инженерам</h1><p>Оценки добровольные. Процент жалоб рассчитан только среди оценённых ответов.
Успешная выдача включает обычный ответ и подтверждённый результат.</p>
<div><table><thead><tr><th>Дата</th><th>Сборка</th><th>Ответов</th><th>Статус ошибки</th>
<th>Оценено</th><th>Отрицательные</th><th>Из них после успеха</th></tr></thead>
<tbody>{''.join(rows)}</tbody></table></div>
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


def update_index(out, stale=False):
    issues = history(out)
    monitor.save(out / "findings.json", json.dumps(issues, ensure_ascii=False, indent=2))
    monitor.save(out / "tasks.md", tasks(issues))
    monitor.save(out / "index.html", dashboard(days(out), issues, stale))


def collect(source, service, out, today, lookback):
    start = today - timedelta(days=lookback - 1)
    by_day = defaultdict(list)
    if source:
        if source.resolve() == out.resolve():
            raise ValueError("use separate folders")
        for row in monitor.snapshots(source):
            d = date.fromisoformat(row["day"])
            if start <= d <= today:
                by_day[d].append(row)
    collected = {}
    for i in range(lookback):
        day = start + timedelta(days=i)
        report = monitor.analyze(by_day[day]) if source else monitor.from_db(service, day, day)
        collected[day] = report
    for day, report in collected.items():
        publish(out, day, report, refresh=False)
    update_index(out)
    return report["status"]


def run_once(source, service, out, lookback, ask=None):
    now = datetime.now(timezone.utc)
    try:
        status = collect(source, service, out, now.date(), lookback)
        review.run(out, ask)
        rc = 0 if status == "OBSERVED" else 2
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
    monitor.save(out / "last_check.json", json.dumps({"utc": now.isoformat(), "status": status}))
    return rc


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--input", type=Path)
    src.add_argument("--service")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--lookback", type=int, choices=range(1, 32), default=2)
    p.add_argument("--interval-minutes", type=int, default=0, help="zero for one pass")
    p.add_argument("--qa-port", type=int)
    p.add_argument("--qa-model")
    args = p.parse_args()
    if (args.qa_port is None) != (args.qa_model is None):
        p.error("set both --qa-port and --qa-model")
    ask = review.loopback(args.qa_port, args.qa_model) if args.qa_port is not None else None
    if args.interval_minutes != 0 and args.interval_minutes < 5:
        p.error("minimum interval is 5 minutes")
    while True:
        rc = run_once(args.input, args.service, args.out, args.lookback, ask)
        if args.interval_minutes == 0:
            sys.exit(rc)
        time.sleep(60 * args.interval_minutes)
