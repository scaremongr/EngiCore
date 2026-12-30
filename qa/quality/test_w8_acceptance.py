"""W8-R4-01 end-to-end acceptance suite on disposable PostgreSQL 12.

Exercises clean install, legacy W8-1 upgrade, W7 migrations 001/002 idempotency,
rollback/restore preserving data & audit sentinel, role isolation, before-vs-after
fix counter reconciliation across PG12 + watch.py + agent.py + decisions.py +
R2-02 oracles, and the 4-link severed-connection visibility matrix.
"""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from qa.db.test_pg_telemetry import DisposablePg12
from qa.oracles import w8_outcome_pairs
from qa.quality import agent, decisions, review, watch
from qa.quality.test_outcomes import example

QUALITY_DIR = Path(__file__).resolve().parent
OUTCOMES_SQL = QUALITY_DIR / "outcomes.sql"
ROLLBACK_SQL = QUALITY_DIR / "outcomes_disable_rollback.sql"
W7_MIG_001 = QUALITY_DIR.parent / "db" / "migrations" / "001_w7_runtime_anomalies.sql"
W7_MIG_002 = QUALITY_DIR.parent / "db" / "migrations" / "002_w7_runtime_metrics_daily.sql"


class W8AcceptanceTests(unittest.TestCase):
    def _start_cluster(self) -> DisposablePg12:
        pg = DisposablePg12()
        pg.start()
        pg.run_sql("CREATE DATABASE w7_telemetry_test;", dbname="postgres")
        pg.run_sql("""
            CREATE ROLE w8_writer_a LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
            CREATE ROLE w8_writer_b LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
            CREATE ROLE w8_reader   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
            CREATE ROLE w8_nobody   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
            GRANT CONNECT ON DATABASE w7_telemetry_test TO w8_writer_a, w8_writer_b, w8_reader, w8_nobody;
            REVOKE CREATE ON SCHEMA public FROM PUBLIC;
            GRANT USAGE ON SCHEMA public TO w8_writer_a, w8_writer_b, w8_reader, w8_nobody;
            CREATE TABLE public.ai_audit_log (
                id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
                event_type text NOT NULL,
                payload text NOT NULL
            );
            INSERT INTO public.ai_audit_log(event_type, payload)
            VALUES ('security_policy_check', 'w8_r401_sentinel');
            CREATE VIEW public.v_ai_audit_log AS
                SELECT id, event_type, payload FROM public.ai_audit_log;
            REVOKE ALL ON TABLE public.ai_audit_log, public.v_ai_audit_log FROM PUBLIC;
        """)
        return pg

    def _grant_w8(self, pg: DisposablePg12) -> None:
        pg.run_sql("""
            GRANT EXECUTE ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) TO w8_writer_a, w8_writer_b;
            GRANT SELECT ON public.v_ai_task_metrics_daily TO w8_reader;
            GRANT SELECT ON public.v_ai_quality_dimensions_daily TO w8_reader;
            GRANT SELECT ON public.v_ai_feedback_changed_days TO w8_reader;
            GRANT SELECT ON public.v_ai_runtime_metrics_daily TO w8_reader;
        """)

    def _send(self, pg: DisposablePg12, row: dict, user: str = "w8_writer_a", expect_error: bool = False) -> str:
        doc = json.dumps(row).replace("'", "''")
        return pg.run_sql(
            f"SELECT public.fn_ai_quality_feedback_v1('{doc}'::jsonb);",
            user=user,
            expect_error=expect_error,
        ).stdout.strip()

    def _write_service_file(self, pg: DisposablePg12) -> Path:
        svc = pg.tmp_dir / "w8_accept.conf"
        svc.write_text(
            f"[w8accept_reader]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_reader\ndbname=w7_telemetry_test\n"
            f"[w8accept_missing]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_nobody\ndbname=w7_telemetry_test\n",
            encoding="ascii",
        )
        return svc

    def _assert_sentinel(self, pg: DisposablePg12) -> None:
        val = pg.run_sql(
            "SELECT count(*), min(event_type), min(payload) FROM public.v_ai_audit_log;",
            user="postgres",
        ).stdout.strip()
        self.assertEqual(val, "1|security_policy_check|w8_r401_sentinel")

    def test_full_closed_loop_upgrade_reconciliation_and_four_link_breaks(self):
        pg = self._start_cluster()
        try:
            today = datetime.now(timezone.utc).date()
            today_iso = today.isoformat()

            # 1. Seed legacy W8-1 8-column table + row, then upgrade via outcomes.sql twice
            #    and apply W7 migrations 001 & 002 twice (idempotency check).
            pg.run_sql("""
                CREATE TABLE public.ai_user_feedback (
                    answer_id uuid PRIMARY KEY,
                    revision integer NOT NULL CHECK (revision > 0),
                    day date NOT NULL,
                    build_id varchar(64) NOT NULL,
                    delivery text NOT NULL,
                    rating text NOT NULL,
                    reason text NOT NULL,
                    received_at timestamptz NOT NULL DEFAULT now()
                );
            """)
            legacy_row = example(day=today_iso, build_id="legacy-0.9", delivery="answer", rating="positive")
            pg.run_sql(f"""
                INSERT INTO public.ai_user_feedback(answer_id, revision, day, build_id, delivery, rating, reason)
                VALUES ('{legacy_row["answer_id"]}'::uuid, 1, '{today_iso}', 'legacy-0.9', 'answer', 'positive', 'none');
            """)
            for _ in range(2):
                pg.run_file(W7_MIG_001, user="postgres")
                pg.run_file(W7_MIG_002, user="postgres")
                pg.run_file(OUTCOMES_SQL, user="postgres")
            self._grant_w8(pg)
            self._assert_sentinel(pg)

            # Rollback preserves data & sentinel; re-apply restores API (fail-closed until re-enabled)
            pg.run_file(ROLLBACK_SQL, user="postgres")
            self.assertEqual(pg.run_sql("SELECT count(*) FROM public.ai_user_feedback;").stdout.strip(), "1")
            self._assert_sentinel(pg)
            pg.run_file(OUTCOMES_SQL, user="postgres")
            self._grant_w8(pg)
            self.assertEqual(self._send(pg, example(day=today_iso)), "disabled")
            pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = true WHERE id = 1;")

            # 2. Role isolation & cross-user ownership tamper rejection
            owner_row = example(
                day=today_iso,
                build_id="build-1.0",
                delivery="verified_delivery",
                rating="negative",
                reason="incorrect",
                aicore_build_id="aicore-r401",
                dwg_build_id="dwg-1.0",
                app_version="2.1.0",
                aicore_version="1.0.0",
                dwg_core_version="1.0.0",
                runner_type="agent_runner",
                operation_class="dwg",
                provider_type="openai_compat",
                verification_status="failed",
            )
            self.assertEqual(self._send(pg, owner_row, user="w8_writer_a"), "accepted")
            tamper = dict(owner_row, revision=2, rating="positive", reason="none")
            self.assertEqual(self._send(pg, tamper, user="w8_writer_b"), "conflict")
            self._send(pg, example(day=today_iso), user="w8_nobody", expect_error=True)
            pg.run_sql("SELECT * FROM public.v_ai_task_metrics_daily;", user="w8_nobody", expect_error=True)

            # Seed remaining build-1.0 answers (total 5: 3 pos, 1 unrated, 1 neg after success)
            for _ in range(3):
                self.assertEqual(
                    self._send(pg, example(day=today_iso, build_id="build-1.0", delivery="answer", rating="positive")),
                    "accepted",
                )
            self.assertEqual(
                self._send(pg, example(day=today_iso, build_id="build-1.0", delivery="answer", rating="unrated")),
                "accepted",
            )

            svc = self._write_service_file(pg)
            with tempfile.TemporaryDirectory(prefix="w8_r401_accept_") as tmp:
                root = Path(tmp)
                report_dir = root / "report"
                synth_root = root / "synth"

                # 3. Monitor run on build-1.0
                with patch.dict(os.environ, PGSERVICEFILE=str(svc)):
                    rc = watch.run_once(None, "w8accept_reader", report_dir, lookback=7, runtime=True)
                self.assertEqual(rc, 0)
                self.assertEqual(watch.check_health(report_dir)["status"], "HEALTHY")
                self.assertTrue((report_dir / "runtime.html").is_file())
                self.assertTrue((report_dir / "publish_manifest.json").is_file())

                queue_v1 = json.loads((report_dir / "queue.json").read_text(encoding="utf-8"))
                b1_signals = [q for q in queue_v1 if q["build_id"] == "build-1.0"]
                self.assertEqual(len(b1_signals), 1)
                sig_id = b1_signals[0]["id"]

                # 4. QA Agent reproduces build-1.0 defect on synthetic R2-02 DWG control pair
                agent_report = agent.run_agent(
                    report_dir,
                    [{
                        "id": sig_id,
                        "build_id": "build-1.0",
                        "reason": "incorrect",
                        "operation_class": "dwg",
                        "after_success": True,
                        "count": 1,
                        "days": 1,
                    }],
                    synthetic_root=synth_root,
                )
                self.assertEqual(agent_report["findings"][0]["reproduction_status"], "REPRODUCED")
                finding = agent_report["findings"][0]
                sig_hash = finding["scenario_signature"]
                orig_ev_ref = finding["evidence_refs"][0]

                # 5. Decisions lifecycle: reproduced -> assigned -> fixed (no self-verify, no silence close)
                rep_ev = decisions.record_decision(
                    report_dir,
                    signal_id=sig_id,
                    build_id="build-1.0",
                    build_seq=1,
                    state="reproduced",
                    actor="qa_triage",
                    scenario_signature=sig_hash,
                    qa_evidence_ref=orig_ev_ref,
                )
                defect_id = rep_ev["defect_id"]
                decisions.record_decision(
                    report_dir, defect_id=defect_id, state="assigned",
                    actor="lead_eng", assignee="dev_alice",
                )
                decisions.record_decision(
                    report_dir, defect_id=defect_id, state="fixed",
                    actor="dev_alice", fix_build_id="build-1.1", fix_commit="abc1234",
                    build_seq=2,
                )
                # Self-verification blocked
                with self.assertRaises(ValueError):
                    decisions.record_decision(
                        report_dir, defect_id=defect_id, state="independently_verified",
                        actor="dev_alice", verified_build_id="build-1.1",
                        verified_evidence_ref="documents/correct.dxf",
                    )
                # Silence across 7 positive-only days never auto-closes the defect
                for offset in range(1, 8):
                    d_silent = today + timedelta(days=offset)
                    watch.publish(report_dir, d_silent, {"schema_version": 1, "status": "NO_DATA", "groups": [], "findings": []})
                defects_mid = json.loads((report_dir / "defects.json").read_text(encoding="utf-8"))
                self.assertEqual(defects_mid[defect_id]["state"], "fixed")

                # 6. Verify build-1.1 synthetic fix passes R2-02 oracle & ingest build-1.1 answers
                pairs = w8_outcome_pairs.generate_all_control_pairs(root / "pairs_v11")
                dwg_check = w8_outcome_pairs.verify_control_pair(
                    "dwg_dxf", pairs["dwg_dxf"]["correct_path"], pairs["dwg_dxf"]["reference"],
                )
                self.assertEqual(dwg_check["status"], "verified")
                self.assertEqual(dwg_check["completeness"], "full")

                for _ in range(3):
                    self.assertEqual(
                        self._send(pg, example(day=today_iso, build_id="build-1.1", delivery="verified_delivery", rating="positive")),
                        "accepted",
                    )
                self.assertEqual(
                    self._send(pg, example(day=today_iso, build_id="build-1.1", delivery="answer", rating="unrated")),
                    "accepted",
                )
                decisions.record_decision(
                    report_dir, defect_id=defect_id, state="independently_verified",
                    actor="qa_verifier_bob", verified_build_id="build-1.1",
                    verified_evidence_ref="pairs_v11/dwg_dxf/correct.dxf",
                )

                # Dry-run outbound preview + deduplication
                p1 = decisions.preview_outbound(report_dir, defect_id, target="tracker")
                p2 = decisions.preview_outbound(report_dir, defect_id, target="tracker")
                self.assertEqual(p1["status"], "PREVIEW_CREATED")
                self.assertEqual(p2["status"], "DUPLICATE_SUPPRESSED")

                # Re-run watch.py and reconcile counters across PG12, watch JSON/HTML, and decisions
                with patch.dict(os.environ, PGSERVICEFILE=str(svc)):
                    rc2 = watch.run_once(None, "w8accept_reader", report_dir, lookback=7, runtime=True)
                self.assertEqual(rc2, 0)
                day_doc = json.loads((report_dir / "days" / f"{today_iso}.json").read_text(encoding="utf-8"))
                by_build = {g["build_id"]: g for g in day_doc["groups"]}
                self.assertEqual((by_build["build-1.0"]["total"], by_build["build-1.0"]["negative_after_success"]), (5, 1))
                self.assertEqual((by_build["build-1.1"]["total"], by_build["build-1.1"]["negative_after_success"]), (4, 0))
                self.assertEqual(by_build["legacy-0.9"]["total"], 1)

                pg_totals = pg.run_sql("""
                    SELECT build_id, sum(answers)
                    FROM public.v_ai_task_metrics_daily
                    GROUP BY build_id ORDER BY build_id;
                """, user="w8_reader").stdout.strip().splitlines()
                self.assertEqual(pg_totals, ["build-1.0|5", "build-1.1|4", "legacy-0.9|1"])

                pg_dim = pg.run_sql("""
                    SELECT aicore_build_id, operation_class, verification_status, answers
                    FROM public.v_ai_quality_dimensions_daily
                    WHERE build_id = 'build-1.0' AND rating = 'negative';
                """, user="w8_reader").stdout.strip()
                self.assertEqual(pg_dim, "aicore-r401|dwg|failed|1")

                # Queue annotation preserves defect_id and independently_verified state
                queue_v2 = json.loads((report_dir / "queue.json").read_text(encoding="utf-8"))
                sig_after = [q for q in queue_v2 if q["id"] == sig_id][0]
                self.assertEqual(sig_after["defect_id"], defect_id)
                self.assertEqual(sig_after["state"], "independently_verified")

                # 7. 4-Link severed-connection visibility matrix
                # Link 1: Chat/Sink disabled via config
                pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = false WHERE id = 1;")
                self.assertEqual(self._send(pg, example(day=today_iso, build_id="build-1.1")), "disabled")
                # Link 2: Sink -> PG revoked EXECUTE
                pg.run_sql("REVOKE EXECUTE ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) FROM w8_writer_a;")
                self._send(pg, example(day=today_iso, build_id="build-1.1"), user="w8_writer_a", expect_error=True)
                # Link 3: PG -> Monitor revoked SELECT -> ACCESS_ERROR + stale HTML banner
                pg.run_sql("REVOKE SELECT ON public.v_ai_task_metrics_daily FROM w8_reader;")
                with patch.dict(os.environ, PGSERVICEFILE=str(svc)):
                    rc_broken = watch.run_once(None, "w8accept_reader", report_dir, lookback=7, runtime=True)
                self.assertEqual(rc_broken, 1)
                self.assertEqual(watch.check_health(report_dir)["status"], "ACCESS_ERROR")
                self.assertIn("Данные не обновились", (report_dir / "index.html").read_text(encoding="utf-8"))
                # Link 4: Monitor -> QA Agent unreachable loopback port -> fallback keeps rule findings
                dead_ask = review.loopback(1, "local-qa-test")
                fb = agent.run_agent(
                    root / "agent_fallback",
                    [{
                        "id": sig_id,
                        "build_id": "build-1.0",
                        "reason": "incorrect",
                        "operation_class": "dwg",
                        "after_success": True,
                        "count": 1,
                        "days": 1,
                    }],
                    ask=dead_ask,
                    synthetic_root=synth_root,
                )
                self.assertEqual(fb["model_status"], "UNAVAILABLE_FALLBACK_RULES")
                self.assertEqual(fb["findings"][0]["reproduction_status"], "REPRODUCED")

            self._assert_sentinel(pg)
        finally:
            pg.stop_and_cleanup()


if __name__ == "__main__":
    unittest.main()
