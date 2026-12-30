"""Observe W8 feedback. No background service or external calls are installed on import."""
import argparse
import hashlib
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
            rows = ["<tr>" + "".join(f"<td>{escape(str(x)) if x is not None else '—'}</td>" for x in row)
                    + "</tr>" for row in c]
    finally:
        conn.close()
    return f"""<!doctype html><html lang="ru"><meta charset="utf-8"><title>Активность стенда</title>
<style>body{{font:16px/1.5 system-ui;margin:4%;color:#16344a}}td,th{{padding:.6em;border-bottom:1px solid #ddd}}</style>
<a href="index.html">Отзывы</a><h1>Телеметрия стенда test</h1><p>{start} — {today} UTC. Прочерк означает отсутствие измерения.
Счётчики W7 могут включать операции вне чата с оценками. По ним нельзя определить число пользователей.</p>
<table><thead><tr><th>Дата</th><th>VProject</th><th>AiCore</th><th>Ходы</th><th>Технические ошибки</th>
<th>Наблюдение GUI, мс</th><th>Зависания</th><th>Потери</th></tr></thead>
<tbody>{''.join(rows) or '<tr><td colspan="8">NO_DATA</td></tr>'}</tbody></table></html>"""


def questions(reports):
    last = max(reports, default=date.today())
    week = [reports.get(last - timedelta(days=i), {}) for i in range(14)]
    def total(window, field):
        return sum(g[field] for d in window for g in d.get("groups", []))
    now, previous = week[:7], week[7:]
    rated = total(now, "rated")
    n = total(now, "total")
    reasons = defaultdict(int)
    for d in now:
        for f in d.get("findings", []):
            if f["after_success"]:
                reasons[monitor.REASONS[f["reason"]]] += f["count"]
    coverage = (f"Оценено {rated} из {n} ответов. Без оценки осталось {n - rated}. "
                f"Технических ошибок — {total(now, 'errors')}.")
    success = ", ".join(f"{k} — {v}" for k, v in sorted(reasons.items(), key=lambda p: -p[1]))
    trend = "Недостаточно данных для сравнения. Нужны две полные недели с оценками."
    if rated and total(previous, "rated") and all(d.get("groups") for d in week):
        def fraction(window):
            neg, votes = total(window, "negative"), total(window, "rated")
            return f"{neg} из {votes} ({monitor.pct(neg, votes)}%)"
        trend = (f"Доля жалоб среди оценок за последние 7 дней — {fraction(now)}, "
                 f"за предыдущие — {fraction(previous)}. Состав аудитории мог измениться.")
    empty = "Нет данных за последние 7 дней."
    return {"coverage": coverage if n else empty,
            "success": (success or "Жалоб после успешной выдачи за неделю нет.") if n else empty,
            "trend": trend}


def dashboard(reports, issues, stale=False, runtime=False):
    last = max(reports) if reports else "—"
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    warning = '<p role="alert"><strong>Данные не обновились. Проверьте источник и доступ к нему.</strong></p>' if stale else ""
    rows = []
    answers = questions(reports)
    prompts = {"coverage": "Сколько ответов оценили?", "success": "Что не устроило после успешной выдачи?",
               "trend": "Как изменилась доля жалоб?"}
    controls = "".join(f'<details><summary>{prompt}</summary><p>{escape(answers[k])}</p></details>'
                       for k, prompt in prompts.items())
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
summary{{cursor:pointer;color:#006463;padding:.35em 0}}details p{{margin:.2em 1em}}
</style><main><small>AiCore · Проверка {stamp} · Последний день в отчёте {last} UTC</small>{warning}
<h1>Качество ответов инженерам</h1>
{'<a href="runtime.html">Активность, версии и сбои за неделю</a>' if runtime else ''}
<p>Оценки добровольные. Процент жалоб рассчитан только среди оценённых ответов.
Успешная выдача включает обычный ответ и подтверждённый результат.</p>
<div><table><thead><tr><th>Дата</th><th>Сборка</th><th>Ответов</th><th>Статус ошибки</th>
<th>Оценено</th><th>Отрицательные</th><th>Из них после успеха</th></tr></thead>
<tbody>{''.join(rows)}</tbody></table></div>
<h2>Вопросы за неделю</h2>{controls}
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
    queue = []
    for issue in issues:
        key = [issue[k] for k in ("build_id", "reason", "after_success")]
        ident = hashlib.sha256(json.dumps(key).encode()).hexdigest()[:20]
        queue.append(dict(issue, id="W8-" + ident, state="needs_verification",
                          check=review.DEFAULTS[issue["reason"]], evidence=f"days/{issue['last']}.json"))
    monitor.save(out / "queue.json", json.dumps(queue, indent=2))
    monitor.save(out / "findings.json", json.dumps(issues, ensure_ascii=False, indent=2))
    monitor.save(out / "tasks.md", tasks(issues))
    monitor.save(out / "index.html", dashboard(days(out), issues, stale, (out / "runtime.html").exists()))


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


def run_once(source, service, out, lookback, ask=None, runtime=False):
    now = datetime.now(timezone.utc)
    if source and source.resolve() == out.resolve():
        return 1
    scope = "file:" + str(source.resolve()) if source else "service:" + str(service)
    fingerprint = hashlib.sha256(scope.encode()).hexdigest()
    marker = out / "source.id"
    out.mkdir(parents=True, exist_ok=True)
    try:
        with marker.open("x", encoding="ascii") as f:
            f.write(fingerprint)
    except FileExistsError:
        if marker.read_text(encoding="ascii") != fingerprint:
            print("Use a dedicated output directory for each source.", file=sys.stderr)
            return 1
    try:
        status = collect(source, service, out, now.date(), lookback)
        if runtime:
            try:
                monitor.save(out / "runtime.html", runtime_page(service, now.date()))
            except Exception:
                monitor.save(out / "runtime.html", '<meta charset="utf-8">Телеметрия W7 недоступна')
                raise
            update_index(out)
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
    p.add_argument("--runtime-test", action="store_true")
    args = p.parse_args()
    if args.runtime_test and not args.service:
        p.error("--runtime-test requires --service")
    if (args.qa_port is None) != (args.qa_model is None):
        p.error("set both --qa-port and --qa-model")
    ask = review.loopback(args.qa_port, args.qa_model) if args.qa_port is not None else None
    if args.interval_minutes != 0 and args.interval_minutes < 5:
        p.error("minimum interval is 5 minutes")
    while True:
        rc = run_once(args.input, args.service, args.out, args.lookback, ask, args.runtime_test)
        if args.interval_minutes == 0:
            sys.exit(rc)
        time.sleep(60 * args.interval_minutes)
