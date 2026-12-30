"""W8. Daily engineering outcome reports from opt-in snapshots or PostgreSQL aggregates."""
import argparse
from collections import Counter
from datetime import date, datetime, timezone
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
    if not isinstance(row, dict) or set(row) != KEYS:
        raise ValueError("unexpected or missing snapshot fields")
    if type(row["schema_version"]) is not int or row["schema_version"] != 1:
        raise ValueError("unsupported schema")
    if type(row["revision"]) is not int or not 1 <= row["revision"] <= 2147483647:
        raise ValueError("invalid revision")
    key = row["answer_id"]
    if not isinstance(key, str) or str(UUID(key)) != key or UUID(key).version != 4:
        raise ValueError("invalid answer ID")
    validate_group(row)


def snapshots(folder):
    if not folder.is_dir():
        raise ValueError("input directory unavailable")
    for path in sorted(folder.glob("*.json")):
        if not path.is_file() or path.is_symlink() or path.stat().st_size > 2048:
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
