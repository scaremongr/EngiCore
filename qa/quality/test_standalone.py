"""W8-R5-01 standalone parity tests: R2-01 dimensions, local runtime.html, offline watch, upload dry-run & incremental PG12 sync."""
from datetime import date, datetime, timedelta, timezone
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import uuid

from qa.db.test_pg_telemetry import DisposablePg12
from qa.quality import decisions, monitor, upload, watch
from qa.quality.test_outcomes import example

MIGRATION = Path(__file__).with_name("outcomes.sql")


def _write_snapshot(folder: Path, row: dict) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / f"{row['answer_id']}.json"
    path.write_text(json.dumps(row, ensure_ascii=False), encoding="utf-8")
    return path


def _write_daily_metrics(folder: Path, entries: list[dict]) -> Path:
    runtime_dir = folder / "runtime"
    runtime_dir.mkdir(parents=True, exist_ok=True)
    path = runtime_dir / "daily_metrics.json"
    path.write_text(json.dumps({"schema_version": 1, "entries": entries}, ensure_ascii=False), encoding="utf-8")
    return path


class StandaloneParityTests(unittest.TestCase):
    def test_extended_r201_dimensions_and_unknown_key_rejection(self):
        today = date.today().isoformat()
        rich_good = example(
            day=today,
            build_id="AiEngineer-1.0.0-abc1234",
            delivery="verified_delivery",
            rating="positive",
            reason="none",
            aicore_build_id="aicore-abc1234",
            dwg_build_id="dwg-1.0",
            app_version="1.0.0",
            aicore_version="1.0.0",
            dwg_core_version="1.0.0",
            runner_type="agent_runner",
            operation_class="dwg",
            provider_type="local",
            verification_status="verified",
        )
        rich_bad = example(
            day=today,
            build_id="AiEngineer-1.0.0-abc1234",
            delivery="answer",
            rating="negative",
            reason="incorrect",
            runner_type="agent_runner",
            operation_class="pdf",
            verification_status="unverified",
        )
        report = monitor.analyze([rich_good, rich_bad])
        self.assertEqual(report["status"], "OBSERVED")
        self.assertEqual(report["groups"][0]["total"], 2)
        self.assertEqual(report["groups"][0]["negative_after_success"], 1)

        dims = monitor.analyze_dimensions([rich_good, rich_bad])
        self.assertEqual(len(dims), 2)
        by_op = {d["operation_class"]: d for d in dims}
        self.assertEqual(by_op["dwg"]["verification_status"], "verified")
        self.assertEqual(by_op["dwg"]["positive"], 1)
        self.assertEqual(by_op["pdf"]["negative_after_success"], 1)
        self.assertEqual(by_op["pdf"]["negative_pct"], 100.0)

        for bad in (
            dict(rich_good, prompt="SECRET"),
            dict(rich_good, file_path="C:/secret.dwg"),
            dict(rich_good, verification_status="bogus"),
            dict(rich_good, operation_class="../bad"),
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                monitor.validate(bad)

    def test_offline_watch_with_local_runtime_dimensions_and_decisions(self):
        today = datetime.now(timezone.utc).date()
        today_str = today.isoformat()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "quality_src"
            out = Path(tmp) / "watch_out"

            s1 = example(
                day=today_str,
                build_id="AiEngineer-1.0.0-a1",
                delivery="verified_delivery",
                rating="negative",
                reason="incorrect",
                runner_type="agent_runner",
                operation_class="dwg",
                verification_status="verified",
            )
            s2 = example(
                day=today_str,
                build_id="AiEngineer-1.0.0-a1",
                delivery="answer",
                rating="positive",
                reason="none",
                runner_type="agent_runner",
                operation_class="word",
                verification_status="verified",
            )
            _write_snapshot(src, s1)
            _write_snapshot(src, s2)
            _write_daily_metrics(src, [
                {
                    "bucket_date": today_str,
                    "build_id": "AiEngineer-1.0.0-a1",
                    "aicore_build_id": "aicore-a1",
                    "unit": "turn",
                    "completed": 4,
                    "technical_failed": 1,
                },
                {
                    "bucket_date": today_str,
                    "build_id": "AiEngineer-1.0.0-a1",
                    "aicore_build_id": "aicore-a1",
                    "unit": "tool_attempt",
                    "completed": 6,
                    "technical_failed": 2,
                },
                {
                    "bucket_date": today_str,
                    "build_id": "AiEngineer-1.0.0-a1",
                    "aicore_build_id": "aicore-a1",
                    "unit": "gui_observation",
                    "observed_ms": 12500,
                    "stalls": 1,
                },
                {
                    "bucket_date": today_str,
                    "build_id": "AiEngineer-1.0.0-a1",
                    "aicore_build_id": "aicore-a1",
                    "unit": "admission",
                    "dropped": 3,
                },
            ])

            rc = watch.run_once(src, None, out, lookback=2, runtime=True)
            self.assertEqual(rc, 0)
            for name in ("index.html", "runtime.html", "dimensions.json", "findings.json", "queue.json", "tasks.md", "review.md"):
                self.assertTrue((out / name).is_file(), f"missing {name}")

            index_html = (out / "index.html").read_text(encoding="utf-8")
            self.assertIn("runtime.html", index_html)
            self.assertIn("Разрез по операциям и проверке артефактов", index_html)
            self.assertIn("dwg", index_html)

            runtime_html = (out / "runtime.html").read_text(encoding="utf-8")
            self.assertIn("Локальная телеметрия AiEngineer (W7)", runtime_html)
            self.assertIn("AiEngineer-1.0.0-a1", runtime_html)
            self.assertIn("12500", runtime_html)
            self.assertIn(">3<", runtime_html)  # turns failed 1 + tool_attempt failed 2

            dims = json.loads((out / "dimensions.json").read_text(encoding="utf-8"))
            self.assertEqual(len(dims), 2)

            # Link defect across standalone builds via decisions.py
            queue_v1 = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            self.assertEqual(len(queue_v1), 1)
            rec = decisions.record_decision(
                out,
                signal_id=queue_v1[0]["id"],
                state="reproduced",
                actor="qa_bot",
                note="Standalone repro",
                build_id="AiEngineer-1.0.0-a1",
                scenario_signature="dwg-wrong-units",
                qa_evidence_ref="qa://synthetic/dwg-wrong-units-1",
            )
            decisions.record_decision(
                out,
                defect_id=rec["defect_id"],
                state="assigned",
                actor="triage",
                assignee="dev_a",
            )
            decisions.record_decision(
                out,
                defect_id=rec["defect_id"],
                state="fixed",
                actor="dev_a",
                developer_actor="dev_a",
                fix_build_id="AiEngineer-1.0.0-a1",
            )
            s3 = example(
                day=today_str,
                build_id="AiEngineer-1.0.1-a2",
                delivery="verified_delivery",
                rating="negative",
                reason="incorrect",
                operation_class="dwg",
                verification_status="verified",
            )
            _write_snapshot(src, s3)
            self.assertEqual(watch.run_once(src, None, out, lookback=2, runtime=True), 0)
            queue_v2 = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            sig_v2 = next(item for item in queue_v2 if item["build_id"] == "AiEngineer-1.0.1-a2")
            decisions.record_decision(
                out,
                defect_id=rec["defect_id"],
                signal_id=sig_v2["id"],
                state="recurred",
                actor="qa_bot",
                note="Still reproduces on next standalone build",
                build_id="AiEngineer-1.0.1-a2",
                scenario_signature="dwg-wrong-units",
                qa_evidence_ref="qa://synthetic/dwg-wrong-units-2",
            )
            defect = decisions.load_defects(out)[rec["defect_id"]]
            self.assertIn("AiEngineer-1.0.0-a1", defect["builds"])
            self.assertIn("AiEngineer-1.0.1-a2", defect["builds"])

    def test_upload_dry_run_and_incremental_pg12_sync(self):
        today = datetime.now(timezone.utc).date().isoformat()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "pilot_src"
            r1 = example(day=today, build_id="standalone-1", rating="positive", operation_class="dwg", verification_status="verified")
            r2 = example(day=today, build_id="standalone-1", rating="negative", reason="slow", operation_class="pdf")
            _write_snapshot(src, r1)
            _write_snapshot(src, r2)

            # Dry-run requires zero DB / psycopg2
            dry = upload.sync(src, dry_run=True)
            self.assertEqual(dry, {"dry_run": True, "total": 2, "pending": 2, "skipped_synced": 0})

            pg = DisposablePg12()
            pg.start()
            try:
                pg.run_sql("CREATE DATABASE w7_telemetry_test", dbname="postgres")
                pg.run_sql("CREATE ROLE w8_writer LOGIN; REVOKE CREATE ON SCHEMA public FROM PUBLIC;")
                pg.run_file(MIGRATION, user="postgres")
                pg.run_sql("GRANT EXECUTE ON FUNCTION public.fn_ai_quality_feedback_v1(jsonb) TO w8_writer;")

                service_file = pg.tmp_dir / "pg_service.conf"
                service_file.write_text(
                    f"[w8up]\nhost=127.0.0.1\nport={pg.port}\nuser=w8_writer\ndbname=w7_telemetry_test\n",
                    encoding="ascii",
                )
                with patch.dict(os.environ, {"PGSERVICEFILE": str(service_file)}):
                    first = upload.sync(src, "w8up", incremental=True)
                    self.assertEqual(first, {"accepted": 2})
                    # State file must not break subsequent snapshots() reads
                    self.assertEqual(len(list(monitor.snapshots(src))), 2)
                    self.assertTrue((src / ".upload_state").is_file())

                    second = upload.sync(src, "w8up", incremental=True)
                    self.assertEqual(second, {"skipped_synced": 2})

                    full = upload.sync(src, "w8up", full=True)
                    self.assertEqual(full, {"duplicate": 2})

                    # Revise r2 and ensure only r2 is uploaded
                    r2_rev = dict(r2, revision=2, rating="positive", reason="none")
                    _write_snapshot(src, r2_rev)
                    third = upload.sync(src, "w8up", incremental=True)
                    self.assertEqual(third, {"accepted": 1, "skipped_synced": 1})

                    # Rate limit graceful stop
                    pg.run_sql("UPDATE public.ai_quality_config SET rate_limit_per_min = 1 WHERE id = 1;", user="postgres")
                    r3 = example(day=today, build_id="standalone-1", rating="positive")
                    r4 = example(day=today, build_id="standalone-1", rating="positive")
                    _write_snapshot(src, r3)
                    _write_snapshot(src, r4)
                    limited = upload.sync(src, "w8up", incremental=True)
                    self.assertEqual(limited.get("rate_limited"), 1)
                    self.assertEqual(limited.get("skipped_synced"), 2)

                    # Disabled config graceful stop
                    pg.run_sql("UPDATE public.ai_quality_config SET feedback_enabled = false WHERE id = 1;", user="postgres")
                    disabled = upload.sync(src, "w8up", incremental=True)
                    self.assertEqual(disabled.get("disabled"), 1)
            finally:
                pg.stop_and_cleanup()


if __name__ == "__main__":
    unittest.main()
