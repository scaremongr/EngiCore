"""Bounded independent review of aggregate signals. No tools, SQL or transcript access."""
from datetime import datetime, timezone
import hashlib
import http.client
import json

from qa.quality import monitor


CHECKS = {
    "compare_result": "Сравнить содержимое результата с эталоном независимым парсером.",
    "scope": "Сверить все пункты задания с фактически выполненными действиями.",
    "files": "Повторить 10 итераций и проверить последний файл после перезапуска.",
    "watchdog": "Измерить паузы GUI через watchdog во время выполнения инструмента.",
    "latency": "Разделить время ожидания провайдера, очереди и выполнения инструмента.",
    "intent": "Сопоставить исходное задание с планом и аргументами инструмента.",
    "replay": "Подобрать синтетический сценарий и сравнить две сборки.",
}
DEFAULTS = dict(incorrect="compare_result", incomplete="scope", missing_files="files",
                freeze="watchdog", slow="latency", misunderstood="intent", other="replay")


def loopback(port, model):
    if not 1 <= port <= 65535 or not model or len(model) > 120:
        raise ValueError("configure a local port and model")
    def ask(batch):
        instruction = ("Act as independent QA. Select up to five engineering checks to reproduce "
                       "the most important observed complaints. Use zero-based indices. "
                       'Return only JSON {"checks":[{"index":0,"check":"compare_result"}]}. '
                       "Allowed checks: " + ", ".join(CHECKS))
        body = json.dumps(dict(model=model, temperature=0, max_tokens=400,
                               messages=[dict(role="system", content=instruction),
                                         dict(role="user", content=json.dumps(batch))]))
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
        try:
            conn.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
            response = conn.getresponse()
            if response.status != 200:
                raise ValueError("review failed")
            data = response.read(32769)
            if len(data) > 32768:
                raise ValueError("response too long")
            return json.loads(json.loads(data)["choices"][0]["message"]["content"])
        finally:
            conn.close()
    return ask


def validate(result, size):
    if type(result) is not dict or set(result) != {"checks"}:
        raise ValueError("invalid response")
    checks = result["checks"]
    if type(checks) is not list or not 1 <= len(checks) <= min(5, size):
        raise ValueError("invalid selection")
    used = set()
    for item in checks:
        if type(item) is not dict or set(item) != {"index", "check"}:
            raise ValueError("invalid suggestion")
        i = item["index"]
        if type(i) is not int or i in used or not 0 <= i < size or item["check"] not in CHECKS:
            raise ValueError("unverified suggestion")
        used.add(i)
    return checks


def run(out, ask=None, *, model_version=None, synthetic_root=None):
    from qa.quality import agent, watch
    issues = watch.history(out)[:12]
    batch = [{k: item[k] for k in ("reason", "count", "days", "after_success")} for item in issues]
    key = hashlib.sha256(json.dumps(issues, sort_keys=True).encode()).hexdigest()
    day = datetime.now(timezone.utc).date().isoformat()
    path = out / "review.json"
    previous = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
    status = "NO_SIGNALS" if not issues else "RULES_ONLY"
    checks = []
    if issues and ask:
        if previous.get("source") == key and previous.get("status") == "REVIEWED":
            checks = validate({"checks": previous["checks"]}, len(issues))
            status = "REVIEWED"
        else:
            budget = out / "budget" / (day + ".lock")
            budget.parent.mkdir(exist_ok=True)
            try:
                budget.touch(exist_ok=False)
            except FileExistsError:
                status = "REJECTED" if previous.get("source") == key and previous.get("status") == "REJECTED" else "DAILY_LIMIT"
            else:
                try:
                    checks = validate(ask(batch), len(issues))
                    status = "REVIEWED"
                except (ValueError, IndexError, TypeError, KeyError, OSError, http.client.HTTPException):
                    status = "REJECTED"
    result = dict(status=status, source=key, checks=checks)
    monitor.save(path, json.dumps(result, indent=2))
    resolved_model = model_version or ("loopback" if ask else "rules_only")
    agent_report = agent.run_agent(
        out,
        issues,
        ask=None,
        model_version=resolved_model,
        synthetic_root=synthetic_root,
        model_status=status,
        selected_checks=checks,
    )
    lines = ["# Выбор проверок QA", "", status, ""]
    for check in checks:
        issue = issues[check["index"]]
        lines.append(f"- {monitor.REASONS[issue['reason']]} · {issue['build_id']} · "
                     f"[{issue['last']}](days/{issue['last']}.json) — {CHECKS[check['check']]}")
    agent_md = agent.render_review_markdown(agent_report)
    marker = "## Анализ независимого QA-агента"
    if marker in agent_md:
        lines.extend(["", agent_md[agent_md.index(marker):].rstrip()])
    monitor.save(out / "review.md", "\n".join(lines) + "\n")
    return result
