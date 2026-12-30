from datetime import date, datetime, timedelta, timezone
from pathlib import Path
import hashlib
import shutil
import subprocess
import sys
import tempfile
import json
import unittest
from unittest.mock import patch

from qa.quality import monitor, watch
from qa.quality.test_outcomes import example


class WatchTests(unittest.TestCase):
    def test_idempotent_revision_and_recurrence(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            day = date(2026, 12, 30)
            bad = example(rating="negative", reason="incorrect")
            report = monitor.analyze([bad])
            self.assertTrue(watch.publish(out, day, report))
            self.assertFalse(watch.publish(out, day, report))
            self.assertTrue((out / "index.html").exists())
            issue, = watch.history(out)
            self.assertEqual(issue["days"], 1)
            self.assertEqual(issue["count"], 1)
            task, = json.loads((out / "queue.json").read_text(encoding="utf8"))
            self.assertEqual(task["state"], "needs_verification")
            self.assertNotIn(bad["answer_id"], (out / "index.html").read_text(encoding="utf8"))
            next_day = date(2026, 12, 31)
            watch.publish(out, next_day, monitor.analyze([dict(bad, day=next_day.isoformat())]))
            issue, = watch.history(out)
            self.assertEqual(issue["days"], 2)
            second, = json.loads((out / "queue.json").read_text(encoding="utf8"))
            self.assertEqual(second["id"], task["id"])
            self.assertEqual(second["count"], 2)
            watch.publish(out, day, monitor.analyze([dict(bad, rating="positive", reason="none")]))
            issue, = watch.history(out)
            self.assertEqual(issue["days"], 1)
            self.assertEqual(issue["count"], 1)
            self.assertIn("2026-12-31", (out / "index.html").read_text(encoding="utf8"))

    def test_no_mixing_of_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a, b, out = root / "a", root / "b", root / "out"
            a.mkdir()
            b.mkdir()
            self.assertEqual(watch.run_once(a, None, out, 1), 2)
            self.assertEqual(watch.run_once(b, None, out, 1), 1)
            self.assertNotIn(str(a), (out / "source.id").read_text())
            self.assertEqual(watch.run_once(a, None, out, 1), 2)

    def test_baseline_needs_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            day = date(2026, 12, 30)
            watch.publish(out, day, monitor.analyze([]))
            self.assertIn("NO_DATA", (out / "index.html").read_text(encoding="utf8"))
            self.assertEqual(watch.history(out), [])
            self.assertNotIn("P0", (out / "tasks.md").read_text(encoding="utf8"))
            with self.assertRaises(ValueError):
                watch.publish(out, date(2026, 12, 29), monitor.analyze([example()]))

    def test_admin_answers_are_grounded_in_current_week(self):
        day = date(2026, 12, 30)
        reports = {day: monitor.analyze([example(), example(rating="negative", reason="incorrect")])}
        answers = watch.questions(reports)
        self.assertIn("1 из 2", answers["coverage"])
        self.assertIn("Неверный результат", answers["success"])
        self.assertIn("Недостаточно", answers["trend"])
        self.assertIn("Нет данных", watch.questions({})["success"])


    def test_mixed_rate_and_sensitive_fields(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            day = date(2026, 12, 30)
            report = monitor.analyze([example(rating="negative", reason="freeze"), example()])
            report["groups"][0]["prompt"] = "must not be stored"
            with self.assertRaises(ValueError):
                watch.publish(out, day, report)
            self.assertEqual(list(out.iterdir()), [])

    def test_outage_marks_previous_page(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "out"
            day = date(2026, 12, 30)
            watch.publish(out, day, monitor.analyze([example()]))
            self.assertEqual(watch.run_once(root / "missing", None, out, 1), 1)
            self.assertIn("Данные не обновились", (out / "index.html").read_text(encoding="utf8"))
            self.assertTrue((out / "days" / "2026-12-30.json").exists())
            (root / "missing").mkdir()
            self.assertEqual(watch.run_once(root / "missing", None, out, 1), 2)
            self.assertNotIn("Данные не обновились", (out / "index.html").read_text(encoding="utf8"))

    def test_writer_lock_blocks_second_writer_without_touching_outputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, out = root / "src", root / "out"
            src.mkdir()
            today = datetime.now(timezone.utc).date()
            watch.publish(out, today, monitor.analyze([example(day=today.isoformat())]))
            monitor.save(out / "last_check.json", json.dumps({"utc": datetime.now(timezone.utc).isoformat(), "status": "OBSERVED"}))
            html_before = (out / "index.html").read_bytes()
            check_before = (out / "last_check.json").read_bytes()

            with watch.acquire_writer_lock(out):
                self.assertTrue((out / ".watch.lock").exists())
                with self.assertRaises((BlockingIOError, RuntimeError)):
                    with watch.acquire_writer_lock(out):
                        pass
                self.assertEqual(watch.run_once(src, None, out, 1), 1)
                self.assertEqual((out / "index.html").read_bytes(), html_before)
                self.assertEqual((out / "last_check.json").read_bytes(), check_before)

            self.assertEqual(watch.run_once(src, None, out, 1), 2)

    def test_interrupted_staging_recovery_and_publish_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, out = root / "src", root / "out"
            src.mkdir()
            stale_next = out / ".staging_next"
            stale_old = out / ".staging_prev"
            stale_next.mkdir(parents=True)
            stale_old.mkdir(parents=True)
            (stale_next / "partial.html").write_text("corrupt partial", encoding="utf-8")
            (stale_old / "junk.txt").write_text("junk", encoding="utf-8")

            today = datetime.now(timezone.utc).date().isoformat()
            row = example(day=today, rating="negative", reason="incorrect")
            (src / f"{row['answer_id']}.json").write_text(json.dumps(row), encoding="utf-8")

            self.assertEqual(watch.run_once(src, None, out, 1), 0)
            self.assertFalse(stale_next.exists())
            self.assertFalse(stale_old.exists())
            self.assertFalse(list(out.glob(".staging_*")))

            manifest_path = out / "publish_manifest.json"
            self.assertTrue(manifest_path.exists())
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(manifest["schema_version"], 1)
            for name in ("queue.json", "findings.json", "tasks.md", "index.html"):
                self.assertIn(name, manifest["files"])
                digest = hashlib.sha256((out / name).read_bytes()).hexdigest()
                self.assertEqual(manifest["files"][name]["sha256"], digest)

    def test_history_pruning_and_low_disk_space(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, out = root / "src", root / "out"
            src.mkdir()
            today = datetime.now(timezone.utc).date()
            old_day = today - timedelta(days=100)
            recent_day = today - timedelta(days=10)
            watch.publish(out, old_day, monitor.analyze([example(day=old_day.isoformat())]), refresh=False)
            watch.publish(out, recent_day, monitor.analyze([example(day=recent_day.isoformat())]), refresh=True)
            budget = out / "budget"
            budget.mkdir(parents=True, exist_ok=True)
            old_lock = budget / f"{old_day.isoformat()}.lock"
            recent_lock = budget / f"{recent_day.isoformat()}.lock"
            old_lock.touch()
            recent_lock.touch()

            self.assertEqual(watch.run_once(src, None, out, 1, max_history_days=90), 2)
            self.assertFalse((out / "days" / f"{old_day.isoformat()}.json").exists())
            self.assertTrue((out / "days" / f"{recent_day.isoformat()}.json").exists())
            self.assertFalse(old_lock.exists())
            self.assertTrue(recent_lock.exists())

            html_before = (out / "index.html").read_bytes()
            usage = shutil._ntuple_diskusage(1000 * 1024 * 1024, 990 * 1024 * 1024, 10 * 1024 * 1024)
            with patch("shutil.disk_usage", return_value=usage):
                self.assertEqual(watch.run_once(src, None, out, 1, min_free_mb=50), 1)
            self.assertEqual((out / "index.html").read_bytes(), html_before)
            last = json.loads((out / "last_check.json").read_text(encoding="utf-8"))
            self.assertEqual(last["status"], "ERROR DiskSpaceLow")

    def test_equal_window_compare_and_small_sample(self):
        today = date(2026, 12, 31)
        reports = {}
        # Current 7 days: total=10, rated=5 (2 negative, 3 positive) -> small sample
        for i in range(7):
            d = today - timedelta(days=i)
            rows = []
            if i < 2:
                rows.append(example(day=d.isoformat(), rating="negative", reason="incorrect"))
            elif i < 5:
                rows.append(example(day=d.isoformat(), rating="positive"))
            else:
                rows.append(example(day=d.isoformat(), rating="unrated"))
            if i in (0, 1, 2):
                rows.append(example(day=d.isoformat(), rating="unrated"))
            reports[d] = monitor.analyze(rows)
        # Previous 7 days: rated=12 (1 negative, 11 positive)
        for i in range(7, 14):
            d = today - timedelta(days=i)
            rows = [example(day=d.isoformat(), rating="positive")]
            if i == 7:
                rows.append(example(day=d.isoformat(), rating="negative", reason="slow"))
            elif i < 12:
                rows.append(example(day=d.isoformat(), rating="positive"))
            reports[d] = monitor.analyze(rows)

        comp = watch.compare_windows(reports, window_days=7, today=today)
        self.assertTrue(comp["comparable"])
        self.assertTrue(comp["small_sample"])
        self.assertEqual(comp["current"]["rated"], 5)
        self.assertEqual(comp["current"]["negative"], 2)
        self.assertTrue(comp["current"]["small_sample"])
        self.assertEqual(comp["previous"]["rated"], 12)
        self.assertEqual(comp["previous"]["negative"], 1)
        self.assertFalse(comp["previous"]["small_sample"])

        answers = watch.questions(reports, today=today)
        self.assertIn("5 из 10", answers["coverage"])
        self.assertIn("малая выборка", answers["coverage"])
        self.assertIn("2 из 5", answers["trend"])
        self.assertIn("1 из 12", answers["trend"])
        self.assertIn("малая выборка", answers["trend"])

        # Unequal day counts (missing one day in previous window) must NOT compare
        unequal = {d: r for d, r in reports.items() if d != today - timedelta(days=13)}
        comp_unequal = watch.compare_windows(unequal, window_days=7, today=today)
        self.assertFalse(comp_unequal["comparable"])
        self.assertIn("Недостаточно", watch.questions(unequal, today=today)["trend"])

        # Sufficient sample in both windows -> no small_sample warning
        large = {}
        for i in range(14):
            d = today - timedelta(days=i)
            rows = [example(day=d.isoformat(), rating="positive"), example(day=d.isoformat(), rating="positive")]
            large[d] = monitor.analyze(rows)
        comp_large = watch.compare_windows(large, window_days=7, today=today)
        self.assertTrue(comp_large["comparable"])
        self.assertFalse(comp_large["small_sample"])
        self.assertNotIn("малая выборка", watch.questions(large, today=today)["trend"])

    def test_check_health_states_and_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            now = datetime.now(timezone.utc)

            # Missing last_check.json -> COLLECTOR_STOPPED
            h = watch.check_health(out, max_age_minutes=35)
            self.assertEqual(h["status"], "COLLECTOR_STOPPED")
            self.assertEqual(h["exit_code"], 1)

            def write_status(ts, status):
                monitor.save(out / "last_check.json", json.dumps({"utc": ts.isoformat(), "status": status}))

            # Stale -> COLLECTOR_STOPPED
            write_status(now - timedelta(minutes=40), "OBSERVED")
            h = watch.check_health(out, max_age_minutes=35)
            self.assertEqual(h["status"], "COLLECTOR_STOPPED")
            self.assertEqual(h["exit_code"], 1)

            # Permission / DB errors -> ACCESS_ERROR
            for err in ("ERROR InsufficientPrivilege", "ERROR OperationalError", "ERROR PermissionError", "ERROR InvalidPassword"):
                write_status(now, err)
                h = watch.check_health(out, max_age_minutes=35)
                self.assertEqual(h["status"], "ACCESS_ERROR", err)
                self.assertEqual(h["exit_code"], 1)

            # Other errors -> COLLECTOR_ERROR
            write_status(now, "ERROR ValueError")
            h = watch.check_health(out, max_age_minutes=35)
            self.assertEqual(h["status"], "COLLECTOR_ERROR")
            self.assertEqual(h["exit_code"], 1)

            # Fresh NO_DATA -> NO_ANSWERS (exit code 2)
            write_status(now, "NO_DATA")
            h = watch.check_health(out, max_age_minutes=35)
            self.assertEqual(h["status"], "NO_ANSWERS")
            self.assertEqual(h["exit_code"], 2)

            # Fresh OBSERVED -> HEALTHY (exit code 0)
            write_status(now, "OBSERVED")
            h = watch.check_health(out, max_age_minutes=35)
            self.assertEqual(h["status"], "HEALTHY")
            self.assertEqual(h["exit_code"], 0)

            # CLI verification for HEALTHY, NO_ANSWERS, ACCESS_ERROR
            for raw, expected_status, expected_rc in (
                ("OBSERVED", "HEALTHY", 0),
                ("NO_DATA", "NO_ANSWERS", 2),
                ("ERROR InsufficientPrivilege", "ACCESS_ERROR", 1),
            ):
                write_status(now, raw)
                proc = subprocess.run(
                    [sys.executable, "-m", "qa.quality.watch", "--check-health", "--out", str(out)],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(proc.returncode, expected_rc, proc.stderr + proc.stdout)
                payload = json.loads(proc.stdout)
                self.assertEqual(payload["status"], expected_status)


if __name__ == "__main__":
    unittest.main()
