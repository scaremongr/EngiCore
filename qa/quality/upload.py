"""Explicit opt-in transfer from an isolated W8 pilot folder, never a customer profile."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import tempfile

from qa.quality.monitor import snapshots


def _default_state_path(folder):
    # Stored outside the root *.json glob so monitor.snapshots() never treats it as feedback.
    return Path(folder) / ".upload_state"


def _load_state(path):
    if not path.is_file():
        return {"schema_version": 1, "targets": {}}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(data, dict) and isinstance(data.get("targets"), dict):
            return data
    except (OSError, ValueError):
        pass
    return {"schema_version": 1, "targets": {}}


def _save_state(path, state):
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(state, ensure_ascii=False, sort_keys=True, indent=2).encode("utf-8")
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        tmp = Path(f.name)
        try:
            f.write(raw)
        except Exception:
            f.close()
            tmp.unlink(missing_ok=True)
            raise
    try:
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def sync(folder, service=None, *, dry_run=False, full=False, incremental=False, state_path=None):
    folder = Path(folder)
    rows = list(snapshots(folder))
    state_file = Path(state_path) if state_path is not None else _default_state_path(folder)
    state = _load_state(state_file)
    target_key = f"service:{service}" if service else "dry-run"
    synced_map = state.setdefault("targets", {}).setdefault(target_key, {})

    use_ledger = (incremental or dry_run) and not full
    pending = []
    skipped_synced = 0
    for row in rows:
        aid = row["answer_id"]
        rev = row["revision"]
        if use_ledger and isinstance(synced_map.get(aid), int) and rev <= synced_map[aid]:
            skipped_synced += 1
        else:
            pending.append(row)

    if dry_run:
        return {
            "dry_run": True,
            "total": len(rows),
            "pending": len(pending),
            "skipped_synced": skipped_synced,
        }

    if not service or not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", service):
        raise ValueError("invalid service")

    import psycopg2
    conn = psycopg2.connect(service=service, connect_timeout=5)
    results = Counter()
    if skipped_synced:
        results["skipped_synced"] = skipped_synced
    try:
        with conn, conn.cursor() as c:
            c.execute("SET LOCAL statement_timeout = '10s'")
            for row in pending:
                c.execute("SELECT public.fn_ai_quality_feedback_v1(%s::jsonb)", (json.dumps(row),))
                status, = c.fetchone()
                if status in ("accepted", "duplicate", "stale"):
                    results[status] += 1
                    aid = row["answer_id"]
                    prev = synced_map.get(aid, 0)
                    if not isinstance(prev, int) or row["revision"] > prev:
                        synced_map[aid] = row["revision"]
                elif status in ("rate_limited", "disabled"):
                    results[status] += 1
                    break
                else:
                    raise ValueError(f"feedback {status}")
        _save_state(state_file, state)
        return dict(results)
    finally:
        conn.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--service")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--incremental", action="store_true")
    parser.add_argument("--full", action="store_true")
    args = parser.parse_args()
    if not args.dry_run and not args.service:
        parser.error("--service is required unless --dry-run is specified")
    try:
        print(json.dumps(
            sync(args.input, args.service, dry_run=args.dry_run, full=args.full, incremental=args.incremental),
            sort_keys=True,
        ))
    except Exception as exc:
        parser.exit(1, f"Upload failed ({type(exc).__name__}). Check permissions and snapshot revisions.\n")
