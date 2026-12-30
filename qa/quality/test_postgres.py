"""Disposable PG12 check. Does not read any user database."""
from pathlib import Path
import json
import sys
import unittest
from datetime import date

from qa.db.test_pg_telemetry import DisposablePg12
from qa.quality import monitor
from qa.quality.test_outcomes import example


class RoundTrip(unittest.TestCase):
    def test_feedback(self):
        pg = DisposablePg12()
        try:
            pg.start()
            pg.run_sql("CREATE DATABASE w7_telemetry_test", dbname="postgres")
            pg.run_sql("""
              CREATE ROLE w8_writer LOGIN;
              CREATE ROLE w8_reader LOGIN;
              REVOKE CREATE ON SCHEMA public FROM PUBLIC;
            """)
            migration = Path(__file__).with_name("outcomes.sql")
            self.assertTrue(migration.exists(), "W8 migration missing")
            for _ in range(2):
                pg.run_file(migration, user="postgres")
            call = "public.fn_ai_quality_feedback_v1(jsonb)"
            pg.run_sql(f"""GRANT EXECUTE ON FUNCTION {call} TO w8_writer;
                          GRANT SELECT ON public.v_ai_task_metrics_daily TO w8_reader;""")

            def send(row, error=False):
                doc = json.dumps(row).replace("'", "''")
                return pg.run_sql(f"SELECT public.fn_ai_quality_feedback_v1('{doc}'::jsonb)",
                                  user="w8_writer", expect_error=error).stdout.strip()

            ok = example(rating="positive")
            bad = example(delivery="verified_delivery", rating="negative", reason="incorrect")
            newer = dict(ok, revision=2, rating="unrated")
            self.assertEqual(send(bad), "accepted")
            self.assertEqual(send(bad), "duplicate")
            self.assertEqual(send(dict(bad, reason="slow")), "conflict")
            self.assertEqual(send(dict(bad, revision=2, day="2026-12-31")), "conflict")
            self.assertEqual(send(ok), "accepted")
            self.assertEqual(send(newer), "accepted")
            self.assertEqual(send(ok), "stale")
            for data in (dict(ok, text="secret"), dict(ok, rating="negative"),
                         dict(ok, build_id="bad path"), dict(ok, revision=True)):
                send(data, error=True)
            for role in ("w8_reader", "w8_writer"):
                pg.run_sql("SELECT * FROM public.ai_user_feedback", user=role, expect_error=True)
            pg.run_sql("SELECT * FROM public.v_ai_task_metrics_daily", user="w8_writer", expect_error=True)
            pg.run_sql("SELECT public.fn_ai_quality_feedback_v1('{}')", user="w8_reader", expect_error=True)
            service = pg.tmp_dir / "service.conf"
            service.write_text(f"[w8test]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_reader\n"
                               "dbname=w7_telemetry_test\n", encoding="ascii")
            from unittest.mock import patch
            import os
            d = date(2026, 12, 30)
            with patch.dict(os.environ, PGSERVICEFILE=str(service)):
                self.assertEqual(monitor.from_db("w8test", d, d), monitor.analyze([bad, newer]))
        finally:
            pg.stop_and_cleanup()


if __name__ == "__main__":
    unittest.main()
