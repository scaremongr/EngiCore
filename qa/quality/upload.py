"""Explicit opt-in transfer from an isolated W8 pilot folder, never a customer profile."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re

from qa.quality.monitor import snapshots


def sync(folder, service):
    import psycopg2
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", service):
        raise ValueError("invalid service")
    conn = psycopg2.connect(service=service, connect_timeout=5)
    results = Counter()
    try:
        with conn, conn.cursor() as c:
            c.execute("SET LOCAL statement_timeout = '10s'")
            for row in snapshots(folder):
                c.execute("SELECT public.fn_ai_quality_feedback_v1(%s::jsonb)", (json.dumps(row),))
                status, = c.fetchone()
                if status not in ("accepted", "duplicate", "stale"):
                    raise ValueError("feedback conflict")
                results[status] += 1
        return dict(results)
    finally:
        conn.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--service", required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(sync(args.input, args.service), sort_keys=True))
    except Exception as exc:
        parser.exit(1, f"Upload failed ({type(exc).__name__}). Check permissions and snapshot revisions.\n")
