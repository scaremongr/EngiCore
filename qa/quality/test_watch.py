from datetime import date
from pathlib import Path
import tempfile
import json
import unittest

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


if __name__ == "__main__":
    unittest.main()
