"""Disposable PG12 check. Does not read any user database."""
from pathlib import Path
import json
import os
import time
from unittest.mock import patch
import unittest
from datetime import date, datetime, timedelta, timezone

from qa.db.test_pg_telemetry import DisposablePg12
from qa.quality import monitor, watch
from qa.quality.test_outcomes import example

MIGRATION = Path(__file__).with_name("outcomes.sql")
ROLLBACK = Path(__file__).with_name("outcomes_disable_rollback.sql")
LEGACY_W8_1_SQL = """
CREATE TABLE public.ai_user_feedback (
    answer_id uuid PRIMARY KEY,
    revision integer NOT NULL CHECK (revision > 0),
    day date NOT NULL,
    build_id varchar(64) NOT NULL CHECK (build_id ~ '^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$'),
    delivery text NOT NULL CHECK (delivery IN ('answer','verified_delivery','draft','partial_result','error')),
    rating text NOT NULL,
    reason text NOT NULL,
    received_at timestamptz NOT NULL DEFAULT now(),
    CHECK ((rating IN ('unrated','positive') AND reason='none') OR
           (rating='negative' AND reason IN
            ('incorrect','incomplete','missing_files','slow','freeze','misunderstood','other')))
);
CREATE INDEX ix_ai_feedback_day ON public.ai_user_feedback(day,build_id);
REVOKE ALL ON public.ai_user_feedback FROM PUBLIC;
"""


class RoundTrip(unittest.TestCase):
    def _start_pg(self):
        pg = DisposablePg12()
        pg.start()
        pg.run_sql("CREATE DATABASE w7_telemetry_test", dbname="postgres")
        pg.run_sql("""
          CREATE ROLE w8_writer LOGIN;
          CREATE ROLE w8_writer_b LOGIN;
          CREATE ROLE w8_reader LOGIN;
          REVOKE CREATE ON SCHEMA public FROM PUBLIC;
        """)
        return pg

    def _grant(self, pg):
        call = "public.fn_ai_quality_feedback_v1(jsonb)"
        pg.run_sql(f"""GRANT EXECUTE ON FUNCTION {call} TO w8_writer;
                      GRANT EXECUTE ON FUNCTION {call} TO w8_writer_b;
                      GRANT SELECT ON public.v_ai_task_metrics_daily TO w8_reader;""")

    def _send(self, pg, row, user="w8_writer", error=False):
        doc = json.dumps(row).replace("'", "''")
        return pg.run_sql(f"SELECT public.fn_ai_quality_feedback_v1('{doc}'::jsonb)",
                          user=user, expect_error=error).stdout.strip()

    def test_feedback(self):
        pg = self._start_pg()
        try:
            self.assertTrue(MIGRATION.exists(), "W8 migration missing")
            for _ in range(2):
                pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)

            def send(row, error=False):
                return self._send(pg, row, user="w8_writer", error=error)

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
            d = date(2026, 12, 30)
            with patch.dict(os.environ, PGSERVICEFILE=str(service)):
                self.assertEqual(monitor.from_db("w8test", d, d), monitor.analyze([bad, newer]))
                service.write_text(service.read_text(encoding="ascii") +
                                   f"[writer]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_writer\n"
                                   "dbname=w7_telemetry_test\n", encoding="ascii")
                from qa.quality import upload
                data = pg.tmp_dir / "feedback"
                data.mkdir()
                snapshot = example(day="2026-12-29", rating="negative", reason="missing_files")
                if "W8_SYNTHETIC_QTEST_LOG" in os.environ:
                    lines = Path(os.environ["W8_SYNTHETIC_QTEST_LOG"]).read_text(encoding="utf-8").splitlines()
                    line, = [line for line in lines if "W8_FIXTURE " in line]
                    snapshot = json.loads(line.split("W8_FIXTURE ", 1)[1])
                    self.assertEqual(snapshot["rating"], "negative")
                    self.assertEqual(snapshot["reason"], "incorrect")
                    self.assertEqual(snapshot["delivery"], "answer")
                file = data / (snapshot["answer_id"] + ".json")
                file.write_text(json.dumps(snapshot), encoding="utf-8")
                self.assertEqual(upload.sync(data, "writer"), {"accepted": 1})
                self.assertEqual(upload.sync(data, "writer"), {"duplicate": 1})
                file.write_text(json.dumps(dict(snapshot, reason="slow")), encoding="utf-8")
                with self.assertRaises(ValueError):
                    upload.sync(data, "writer")
                prev = date.fromisoformat(snapshot["day"])
                expected = [snapshot] + ([bad, newer] if prev == d else [])
                self.assertEqual(monitor.from_db("w8test", prev, prev), monitor.analyze(expected))
        finally:
            pg.stop_and_cleanup()

    def test_legacy_upgrade_and_double_apply(self):
        pg = self._start_pg()
        try:
            today = datetime.now(timezone.utc).date().isoformat()
            pg.run_sql(LEGACY_W8_1_SQL)
            legacy_row = example(day=today, rating="positive", reason="none")
            pg.run_sql(
                "INSERT INTO public.ai_user_feedback(answer_id, revision, day, build_id, delivery, rating, reason) "
                f"VALUES ('{legacy_row['answer_id']}'::uuid, 1, '{today}'::date, "
                f"'{legacy_row['build_id']}', '{legacy_row['delivery']}', 'positive', 'none')"
            )
            for _ in range(2):
                pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)

            # New 8-field v1 client payload still works after legacy upgrade
            fresh = example(day=today, rating="negative", reason="incomplete")
            self.assertEqual(self._send(pg, fresh, user="w8_writer"), "accepted")
            count = pg.run_sql("SELECT count(*) FROM public.ai_user_feedback").stdout.strip()
            self.assertEqual(count, "2")
            legacy_cols = pg.run_sql(
                "SELECT org_id, environment, actor_hash IS NULL FROM public.ai_user_feedback "
                f"WHERE answer_id = '{legacy_row['answer_id']}'::uuid"
            ).stdout.strip()
            self.assertEqual(legacy_cols, "default_test_org|test|t")
        finally:
            pg.stop_and_cleanup()

    def test_ownership_boundaries_rate_limit_disable_and_isolation(self):
        pg = self._start_pg()
        try:
            for _ in range(2):
                pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            today = datetime.now(timezone.utc).date()
            today_s = today.isoformat()

            # Cross-user tamper rejection (both same revision and higher revision)
            row_a = example(day=today_s, rating="positive", reason="none")
            self.assertEqual(self._send(pg, row_a, user="w8_writer"), "accepted")
            self.assertEqual(self._send(pg, row_a, user="w8_writer_b"), "conflict")
            self.assertEqual(
                self._send(pg, dict(row_a, revision=2, rating="negative", reason="incorrect"), user="w8_writer_b"),
                "conflict",
            )
            stored = pg.run_sql(
                "SELECT revision, rating, reason FROM public.ai_user_feedback "
                f"WHERE answer_id = '{row_a['answer_id']}'::uuid"
            ).stdout.strip()
            self.assertEqual(stored, "1|positive|none")

            # Out-of-range dates and revision=33 must be rejected
            for bad_row in (
                example(day=(today - timedelta(days=45)).isoformat()),
                example(day=(today + timedelta(days=3)).isoformat()),
                example(day=today_s, revision=33),
            ):
                self._send(pg, bad_row, user="w8_writer", error=True)

            # Rate limit trigger & duplicate retry does not consume rate limit
            pg.run_sql("UPDATE public.ai_quality_config SET rate_limit_per_min = 3 WHERE id = 1")
            pg.run_sql("DELETE FROM public.ai_quality_rate_limits")
            r1 = example(day=today_s, rating="positive")
            r2 = example(day=today_s, rating="positive")
            r3 = example(day=today_s, rating="positive")
            r4 = example(day=today_s, rating="positive")
            self.assertEqual(self._send(pg, r1, user="w8_writer"), "accepted")
            # Post-disconnect idempotent retries must NOT consume rate limit
            for _ in range(5):
                self.assertEqual(self._send(pg, r1, user="w8_writer"), "duplicate")
            self.assertEqual(self._send(pg, r2, user="w8_writer"), "accepted")
            self.assertEqual(self._send(pg, r3, user="w8_writer"), "accepted")
            self.assertEqual(self._send(pg, r4, user="w8_writer"), "rate_limited")
            # Duplicate retry still succeeds even while rate-limited
            self.assertEqual(self._send(pg, r1, user="w8_writer"), "duplicate")
            # Verify r4 was not inserted
            r4_cnt = pg.run_sql(
                f"SELECT count(*) FROM public.ai_user_feedback WHERE answer_id = '{r4['answer_id']}'::uuid"
            ).stdout.strip()
            self.assertEqual(r4_cnt, "0")

            # Consent disable (feedback_enabled = false) inserts/updates nothing
            pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = false WHERE id = 1")
            disabled_row = example(day=today_s, rating="negative", reason="incorrect")
            self.assertEqual(self._send(pg, disabled_row, user="w8_writer"), "disabled")
            self.assertEqual(
                self._send(pg, dict(r1, revision=2, rating="negative", reason="slow"), user="w8_writer"),
                "disabled",
            )
            disabled_cnt = pg.run_sql(
                f"SELECT count(*) FROM public.ai_user_feedback WHERE answer_id = '{disabled_row['answer_id']}'::uuid"
            ).stdout.strip()
            self.assertEqual(disabled_cnt, "0")
            self.assertEqual(
                pg.run_sql(
                    f"SELECT revision, rating FROM public.ai_user_feedback WHERE answer_id = '{r1['answer_id']}'::uuid"
                ).stdout.strip(),
                "1|positive",
            )

            # Prod environment is now allowed when feedback_enabled = true; Tier-2 incident_details is gated by allow_details
            pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = true, allow_details = true, environment = 'prod', rate_limit_per_min = 30 WHERE id = 1")
            pg.run_sql("GRANT SELECT ON TABLE public.v_ai_quality_incidents TO w8_reader")
            prod_row = example(day=today_s, rating="negative", reason="incorrect")
            prod_row["incident_details"] = {
                "comment": "Неверные единицы измерения в штампе",
                "model_id": "qwen3:32b",
                "execution_mode": "autonomous",
                "reasoning_effort": "medium",
                "project_id": 42,
                "plot_id": 1001,
                "file_name": "plan_ov.dwg",
                "session_id": "sess-1",
                "dlp_redacted": True,
                "prompt_excerpt": "Проверь [ORG_1]",
                "answer_excerpt": "Готово",
                "tool_trace": [{"tool": "inspect_dwg", "ok": True, "ms": 120}],
            }
            self.assertEqual(self._send(pg, prod_row, user="w8_writer"), "accepted")
            inc_row = pg.run_sql(
                f"SELECT user_login, model_id, project_id, plot_id, dlp_redacted, user_comment "
                f"FROM public.v_ai_quality_incidents WHERE answer_id = '{prod_row['answer_id']}'::uuid",
                user="w8_reader",
            ).stdout.strip()
            self.assertEqual(inc_row, "w8_writer|qwen3:32b|42|1001|t|Неверные единицы измерения в штампе")

            # Unknown key inside incident_details must be rejected
            bad_det = example(day=today_s, rating="negative", reason="incorrect")
            bad_det["incident_details"] = {"secret_key": "nope"}
            self._send(pg, bad_det, user="w8_writer", error=True)

            # Revising to positive without incident_details removes the Tier-2 detail row
            self.assertEqual(
                self._send(pg, dict(prod_row, revision=2, rating="positive", reason="none"), user="w8_writer")
                if "incident_details" not in dict(prod_row, revision=2, rating="positive", reason="none")
                else self._send(pg, {k: v for k, v in dict(prod_row, revision=2, rating="positive", reason="none").items() if k != "incident_details"}, user="w8_writer"),
                "accepted",
            )
            inc_cnt = pg.run_sql(
                f"SELECT count(*) FROM public.ai_user_feedback_details WHERE answer_id = '{prod_row['answer_id']}'::uuid"
            ).stdout.strip()
            self.assertEqual(inc_cnt, "0")

            # When allow_details = false, Tier-1 rating is accepted and incident_details is dropped
            pg.run_sql("UPDATE public.ai_quality_config SET allow_details = false WHERE id = 1")
            no_det_row = example(day=today_s, rating="negative", reason="slow")
            no_det_row["incident_details"] = {"comment": "Should not be stored"}
            self.assertEqual(self._send(pg, no_det_row, user="w8_writer"), "accepted")
            self.assertEqual(
                pg.run_sql(f"SELECT count(*) FROM public.ai_user_feedback_details WHERE answer_id = '{no_det_row['answer_id']}'::uuid").stdout.strip(),
                "0",
            )
            pg.run_sql("UPDATE public.ai_quality_config SET allow_details = true WHERE id = 1")

            # Role isolation across all tables and purge function
            for role in ("w8_writer", "w8_writer_b", "w8_reader"):
                for tbl in ("public.ai_user_feedback", "public.ai_user_feedback_details", "public.ai_quality_config", "public.ai_quality_rate_limits"):
                    pg.run_sql(f"SELECT * FROM {tbl}", user=role, expect_error=True)
                    pg.run_sql(f"UPDATE {tbl} SET org_id = 'x'" if tbl in ("public.ai_user_feedback", "public.ai_quality_config")
                               else (f"UPDATE {tbl} SET write_count = 0" if tbl == "public.ai_quality_rate_limits" else f"UPDATE {tbl} SET user_comment = 'x'"),
                               user=role, expect_error=True)
                pg.run_sql("SELECT public.fn_ai_quality_purge_expired_v1()", user=role, expect_error=True)
            for writer_role in ("w8_writer", "w8_writer_b"):
                pg.run_sql("SELECT * FROM public.v_ai_quality_incidents", user=writer_role, expect_error=True)

            # View must strictly expose (day, build_id, delivery, rating, reason, answers) with zero PII
            cols = pg.run_sql(
                "SELECT column_name FROM information_schema.columns "
                "WHERE table_schema = 'public' AND table_name = 'v_ai_task_metrics_daily' "
                "ORDER BY ordinal_position"
            ).stdout.strip().splitlines()
            self.assertEqual(cols, ["day", "build_id", "delivery", "rating", "reason", "answers"])
            self.assertNotIn("actor_hash", cols)
            self.assertNotIn("org_id", cols)
        finally:
            pg.stop_and_cleanup()

    def test_retention_purge(self):
        pg = self._start_pg()
        try:
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            today = datetime.now(timezone.utc).date().isoformat()
            fresh = example(day=today, rating="positive")
            old1 = example(day=today, rating="negative", reason="slow")
            old2 = example(day=today, rating="unrated")
            self.assertEqual(self._send(pg, fresh), "accepted")
            self.assertEqual(self._send(pg, old1), "accepted")
            self.assertEqual(self._send(pg, old2), "accepted")

            pg.run_sql("UPDATE public.ai_quality_config SET retention_days = 30 WHERE id = 1")
            pg.run_sql(
                "UPDATE public.ai_user_feedback SET received_at = now() - interval '45 days' "
                f"WHERE answer_id IN ('{old1['answer_id']}'::uuid, '{old2['answer_id']}'::uuid)"
            )
            pg.run_sql(
                "INSERT INTO public.ai_quality_rate_limits(actor_hash, window_start, write_count) VALUES "
                f"('{('a' * 64)}', now() - interval '2 hours', 5), "
                f"('{('b' * 64)}', now() - interval '10 minutes', 1)"
            )

            deleted = pg.run_sql("SELECT public.fn_ai_quality_purge_expired_v1()").stdout.strip()
            self.assertEqual(deleted, "2")
            remaining_fb = pg.run_sql("SELECT answer_id FROM public.ai_user_feedback").stdout.strip()
            self.assertEqual(remaining_fb, fresh["answer_id"])
            remaining_rl = pg.run_sql(
                f"SELECT count(*) FROM public.ai_quality_rate_limits WHERE actor_hash IN ('{'a' * 64}', '{'b' * 64}')"
            ).stdout.strip()
            self.assertEqual(remaining_rl, "1")
        finally:
            pg.stop_and_cleanup()

    def test_rollback_preserves_data_and_reapply_restores(self):
        pg = self._start_pg()
        try:
            pg.run_sql("CREATE VIEW public.v_ai_audit_log AS SELECT 'sentinel_ok'::text AS status")
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            today = datetime.now(timezone.utc).date().isoformat()
            row = example(day=today, rating="negative", reason="incorrect")
            self.assertEqual(self._send(pg, row, user="w8_writer"), "accepted")

            self.assertTrue(ROLLBACK.exists(), "Rollback script missing")
            pg.run_file(ROLLBACK, user="postgres")
            # Idempotent double rollback
            pg.run_file(ROLLBACK, user="postgres")

            # Function and view must be dropped
            self.assertEqual(
                pg.run_sql("SELECT to_regprocedure('public.fn_ai_quality_feedback_v1(jsonb)') IS NULL").stdout.strip(),
                "t",
            )
            self.assertEqual(
                pg.run_sql("SELECT to_regclass('public.v_ai_task_metrics_daily') IS NULL").stdout.strip(),
                "t",
            )
            # All feedback rows and sentinel view remain intact
            self.assertEqual(
                pg.run_sql("SELECT answer_id FROM public.ai_user_feedback").stdout.strip(),
                row["answer_id"],
            )
            self.assertEqual(
                pg.run_sql("SELECT status FROM public.v_ai_audit_log").stdout.strip(),
                "sentinel_ok",
            )

            # Re-applying outcomes.sql restores function and view on top of preserved rows
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            metrics = pg.run_sql(
                "SELECT day, build_id, delivery, rating, reason, answers FROM public.v_ai_task_metrics_daily",
                user="w8_reader",
            ).stdout.strip()
            self.assertEqual(metrics, f"{today}|build1|answer|negative|incorrect|1")
            # Rollback disabled collection; stays disabled until explicitly re-enabled
            self.assertEqual(self._send(pg, example(day=today), user="w8_writer"), "disabled")
            pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = true WHERE id = 1")
            self.assertEqual(self._send(pg, example(day=today), user="w8_writer"), "accepted")
            self.assertEqual(
                pg.run_sql("SELECT count(*) FROM public.ai_user_feedback").stdout.strip(),
                "2",
            )
        finally:
            pg.stop_and_cleanup()

    def test_dimensions_view_and_changed_days_v1_compat(self):
        pg = self._start_pg()
        try:
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            pg.run_sql("""
                GRANT SELECT ON public.v_ai_quality_dimensions_daily TO w8_reader;
                GRANT SELECT ON public.v_ai_feedback_changed_days TO w8_reader;
            """)
            today = datetime.now(timezone.utc).date().isoformat()
            # Legacy 8-field payload stays valid with defaults
            v1_row = example(day=today, rating="positive")
            self.assertEqual(self._send(pg, v1_row, user="w8_writer"), "accepted")
            # Extended payload with component versions and verification status
            ext_row = example(
                day=today,
                delivery="verified_delivery",
                rating="negative",
                reason="incorrect",
                aicore_build_id="aicore-b4e2045",
                dwg_build_id="dwg-1.1.0",
                app_version="2.1.6285",
                aicore_version="1.0.0",
                dwg_core_version="1.1.0",
                runner_type="agent_runner",
                operation_class="dwg",
                provider_type="openai_compat",
                verification_status="failed",
            )
            self.assertEqual(self._send(pg, ext_row, user="w8_writer"), "accepted")
            # Invalid verification_status rejected
            self._send(pg, dict(ext_row, answer_id=example()["answer_id"], verification_status="bogus"),
                       user="w8_writer", error=True)

            dims = pg.run_sql("""
                SELECT aicore_build_id, operation_class, verification_status, answers
                FROM public.v_ai_quality_dimensions_daily
                WHERE rating = 'negative'
            """, user="w8_reader").stdout.strip()
            self.assertEqual(dims, "aicore-b4e2045|dwg|failed|1")

            v1_dims = pg.run_sql("""
                SELECT aicore_build_id, runner_type, verification_status, answers
                FROM public.v_ai_quality_dimensions_daily
                WHERE rating = 'positive'
            """, user="w8_reader").stdout.strip()
            self.assertEqual(v1_dims, "unknown|unknown|not_applicable|1")

            changed = pg.run_sql(
                "SELECT day, max_received_at IS NOT NULL FROM public.v_ai_feedback_changed_days",
                user="w8_reader",
            ).stdout.strip()
            self.assertEqual(changed, f"{today}|t")
            # Rollback drops new views too while keeping data
            pg.run_file(ROLLBACK, user="postgres")
            self.assertEqual(
                pg.run_sql("SELECT to_regclass('public.v_ai_quality_dimensions_daily') IS NULL AND to_regclass('public.v_ai_feedback_changed_days') IS NULL").stdout.strip(),
                "t",
            )
        finally:
            pg.stop_and_cleanup()

    def test_single_snapshot_late_revision_cursor_and_permission_loss(self):
        pg = self._start_pg()
        try:
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            pg.run_sql("GRANT SELECT ON public.v_ai_feedback_changed_days TO w8_reader;")
            service = pg.tmp_dir / "service.conf"
            service.write_text(
                f"[w8reader]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_reader\ndbname=w7_telemetry_test\n",
                encoding="ascii",
            )
            out = pg.tmp_dir / "watch_out"
            today = datetime.now(timezone.utc).date()
            old_day = today - timedelta(days=7)

            # Insert answer on today - 7 days (positive, rev 1)
            old_row = example(day=old_day.isoformat(), rating="positive", reason="none")
            self.assertEqual(self._send(pg, old_row, user="w8_writer"), "accepted")

            with patch.dict(os.environ, PGSERVICEFILE=str(service)):
                # First run with lookback=2 writes cursor.json with server_now_utc; old_day is outside lookback
                rc1 = watch.run_once(None, "w8reader", out, lookback=2)
                self.assertEqual(rc1, 2)
                self.assertEqual(watch.check_health(out)["status"], "NO_ANSWERS")
                self.assertTrue((out / "cursor.json").exists())
                cursor_1 = json.loads((out / "cursor.json").read_text(encoding="utf-8"))["server_now_utc"]
                self.assertFalse((out / "days" / f"{old_day.isoformat()}.json").exists())

                # Insert an answer on today so status becomes OBSERVED / HEALTHY
                today_row = example(day=today.isoformat(), rating="positive", reason="none")
                self.assertEqual(self._send(pg, today_row, user="w8_writer"), "accepted")
                rc2 = watch.run_once(None, "w8reader", out, lookback=2)
                self.assertEqual(rc2, 0)
                self.assertEqual(watch.check_health(out)["status"], "HEALTHY")
                cursor_before = json.loads((out / "cursor.json").read_text(encoding="utf-8"))["server_now_utc"]

                # Late revision on today - 7 days (rev 2: negative / incorrect)
                time.sleep(0.05)
                late_rev = dict(old_row, revision=2, rating="negative", reason="incorrect")
                self.assertEqual(self._send(pg, late_rev, user="w8_writer"), "accepted")

                # Verify monitor.from_db_snapshot returns server_now_utc, changed_days, and days in one snapshot
                snap = monitor.from_db_snapshot("w8reader", today - timedelta(days=1), today, cursor_utc=cursor_before)
                self.assertIn("server_now_utc", snap)
                self.assertIn(old_day, snap["changed_days"])
                self.assertIn(old_day, snap["days"])
                self.assertEqual(snap["days"][old_day]["findings"][0]["reason"], "incorrect")

                # Second run_once with lookback=2 MUST pick up the late revision via server cursor
                rc3 = watch.run_once(None, "w8reader", out, lookback=2)
                self.assertEqual(rc3, 0)
                old_day_path = out / "days" / f"{old_day.isoformat()}.json"
                self.assertTrue(old_day_path.exists())
                old_day_report = json.loads(old_day_path.read_text(encoding="utf-8"))
                self.assertEqual(old_day_report["groups"][0]["negative"], 1)
                self.assertEqual(old_day_report["findings"][0]["reason"], "incorrect")
                findings = json.loads((out / "findings.json").read_text(encoding="utf-8"))
                self.assertTrue(any(f["reason"] == "incorrect" and f["last"] == old_day.isoformat() for f in findings))
                cursor_after = json.loads((out / "cursor.json").read_text(encoding="utf-8"))["server_now_utc"]
                self.assertGreaterEqual(cursor_after, cursor_before)
                self.assertGreaterEqual(cursor_after, cursor_1)

                # Permission loss mid-run -> rc=1, stale alert banner, ERROR status, ACCESS_ERROR health
                pg.run_sql("REVOKE SELECT ON public.v_ai_task_metrics_daily FROM w8_reader;")
                rc4 = watch.run_once(None, "w8reader", out, lookback=2)
                self.assertEqual(rc4, 1)
                self.assertIn("Данные не обновились", (out / "index.html").read_text(encoding="utf-8"))
                last_check = json.loads((out / "last_check.json").read_text(encoding="utf-8"))
                self.assertTrue(last_check["status"].startswith("ERROR "), last_check)
                self.assertEqual(watch.check_health(out)["status"], "ACCESS_ERROR")
                # Cursor must not be overwritten/corrupted on failed run
                self.assertEqual(
                    json.loads((out / "cursor.json").read_text(encoding="utf-8"))["server_now_utc"],
                    cursor_after,
                )
        finally:
            pg.stop_and_cleanup()

    def test_from_db_snapshot_legacy_schema_without_changed_days_view(self):
        pg = self._start_pg()
        try:
            pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            pg.run_sql("DROP VIEW public.v_ai_feedback_changed_days;")
            service = pg.tmp_dir / "service.conf"
            service.write_text(
                f"[w8reader]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_reader\ndbname=w7_telemetry_test\n",
                encoding="ascii",
            )
            today = datetime.now(timezone.utc).date()
            row = example(day=today.isoformat(), rating="positive", reason="none")
            self.assertEqual(self._send(pg, row, user="w8_writer"), "accepted")
            with patch.dict(os.environ, PGSERVICEFILE=str(service)):
                snap = monitor.from_db_snapshot(
                    "w8reader",
                    today,
                    today,
                    cursor_utc=(datetime.now(timezone.utc) - timedelta(hours=1)).isoformat(),
                )
            self.assertEqual(snap["changed_days"], [])
            self.assertEqual(snap["days"][today]["groups"][0]["total"], 1)
        finally:
            pg.stop_and_cleanup()

    def test_model_metrics_outcome_signals_and_w7_link_roundtrip(self):
        pg = self._start_pg()
        try:
            for _ in range(2):
                pg.run_file(MIGRATION, user="postgres")
            self._grant(pg)
            pg.run_sql("""
                GRANT SELECT ON public.v_ai_model_quality_daily TO w8_reader;
                GRANT SELECT ON public.v_ai_quality_incidents TO w8_reader;
            """)
            today = datetime.now(timezone.utc).date().isoformat()

            # Turn 1: PlanStaging draft on qwen3-32b -> later abandoned on chat close (silent unrated)
            plan_row = example(
                day=today,
                delivery="draft",
                rating="unrated",
                reason="none",
                model_tag="qwen3-32b",
                execution_mode="plan_staging",
                reasoning_effort="medium",
                outcome_signal="plan_staged",
                turn_ms=4200,
                ttft_ms=650,
                tool_calls=2,
                tool_errors=0,
                max_gui_stall_ms=95,
            )
            self.assertEqual(self._send(pg, plan_row, user="w8_writer"), "accepted")
            # Duplicate same revision & outcome_signal
            self.assertEqual(self._send(pg, plan_row, user="w8_writer"), "duplicate")
            # Revision 2: user closes chat without applying -> plan_abandoned (preserves turn_ms=4200!)
            abandoned = dict(plan_row, revision=2, outcome_signal="plan_abandoned", turn_ms=0, ttft_ms=0)
            self.assertEqual(self._send(pg, abandoned, user="w8_writer"), "accepted")

            # Turn 2: Negative incident with W7 run_id correlation + subsequent plan_discarded revision
            inc_row = example(
                day=today,
                delivery="verified_delivery",
                rating="negative",
                reason="slow",
                model_tag="qwen3-32b",
                execution_mode="autonomous",
                reasoning_effort="high",
                outcome_signal="none",
                turn_ms=18500,
                ttft_ms=6100,
                tool_calls=3,
                tool_errors=1,
                max_gui_stall_ms=410,
                incident_details={
                    "comment": "Долгий старт генерации",
                    "model_id": "qwen3:32b",
                    "execution_mode": "autonomous",
                    "reasoning_effort": "high",
                    "w7_run_id": "run-w7-corr-001",
                    "turn_ms": 18500,
                    "ttft_ms": 6100,
                    "prompt_tokens": 12400,
                    "completion_tokens": 920,
                    "compaction_count": 1,
                    "max_gui_stall_ms": 410,
                    "tool_trace": [{"tool": "build_dwg_drawing", "ok": True, "ms": 3120}],
                },
            )
            self.assertEqual(self._send(pg, inc_row, user="w8_writer"), "accepted")
            # Revision 2 updates outcome_signal to turn_undone without wiping Tier-2 incident details
            undone = dict(inc_row, revision=2, outcome_signal="turn_undone")
            undone.pop("incident_details", None)
            self.assertEqual(self._send(pg, undone, user="w8_writer"), "accepted")

            # Invalid outcome_signal / negative turn_ms rejected
            self._send(pg, example(day=today, outcome_signal="hacked_signal"), user="w8_writer", error=True)
            self._send(pg, example(day=today, turn_ms=-5), user="w8_writer", error=True)

            mrows = pg.run_sql("""
                SELECT model_tag, sum(answers), sum(sum_turn_ms), sum(sum_ttft_ms),
                       sum(answers) FILTER (WHERE outcome_signal = 'plan_abandoned'),
                       sum(answers) FILTER (WHERE outcome_signal = 'turn_undone'),
                       max(peak_gui_stall_ms)
                FROM public.v_ai_model_quality_daily
                GROUP BY model_tag
            """, user="w8_reader").stdout.strip()
            self.assertEqual(mrows, "qwen3-32b|2|22700|6750|1|1|410")

            inc_check = pg.run_sql("""
                SELECT model_tag, outcome_signal, w7_run_id, turn_ms, ttft_ms,
                       prompt_tokens, completion_tokens, compaction_count, max_gui_stall_ms
                FROM public.v_ai_quality_incidents
            """, user="w8_reader").stdout.strip()
            self.assertEqual(inc_check, "qwen3-32b|turn_undone|run-w7-corr-001|18500|6100|12400|920|1|410")

            py_models = monitor.analyze_models([plan_row, abandoned, inc_row, undone])
            self.assertEqual(len(py_models), 1)
            self.assertEqual(py_models[0]["model_tag"], "qwen3-32b")
            self.assertEqual(py_models[0]["plans_abandoned"], 1)
            self.assertEqual(py_models[0]["turns_undone"], 1)
            self.assertEqual(py_models[0]["avg_turn_ms"], 11350)

            pg.run_file(ROLLBACK, user="postgres")
            self.assertEqual(
                pg.run_sql("SELECT to_regclass('public.v_ai_model_quality_daily') IS NULL").stdout.strip(),
                "t",
            )
        finally:
            pg.stop_and_cleanup()


if __name__ == "__main__":
    unittest.main()
