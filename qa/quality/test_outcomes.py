"""W8 regression oracle. Run from the repository root with unittest."""
import json
import unittest
import uuid
from datetime import date

from qa.quality import monitor


def example(**changes):
    row = dict(schema_version=1, answer_id=str(uuid.uuid4()), revision=1,
               day="2026-12-30", build_id="build1", delivery="answer",
               rating="unrated", reason="none")
    return {**row, **changes}


class OutcomeTests(unittest.TestCase):
    def test_green_but_wrong(self):
        bad = example(delivery="verified_delivery", rating="negative", reason="incorrect")
        rows = [bad, bad, example(), example(rating="positive")]
        report = monitor.analyze(rows)
        cohort, = report["groups"]
        self.assertEqual((cohort["total"], cohort["errors"], cohort["rated"]), (3, 0, 2))
        self.assertEqual(cohort["negative_pct"], 50)
        self.assertEqual(cohort["negative_after_success"], 1)
        self.assertEqual(cohort["response_pct"], 66.7)
        self.assertEqual(report["findings"][0]["reason"], "incorrect")
        self.assertNotIn(bad["answer_id"], json.dumps(report))

    def test_latest_revision_wins_and_conflicts_fail(self):
        row = example(rating="negative", reason="missing_files")
        newer = dict(row, revision=2, rating="positive", reason="none")
        self.assertEqual(monitor.analyze([newer, row])["findings"], [])
        with self.assertRaises(ValueError):
            monitor.analyze([row, dict(row, reason="slow")])
        with self.assertRaises(ValueError):
            monitor.analyze([row, dict(newer, build_id="other")])

    def test_unrated_and_partial(self):
        report = monitor.analyze([example(), example(delivery="draft"),
                                  example(delivery="error"), example(delivery="partial_result")])
        group, = report["groups"]
        self.assertIsNone(group["negative_pct"])
        self.assertEqual(group["errors"], 1)
        self.assertEqual(group["partial"], 1)
        self.assertEqual(group["drafts"], 1)
        self.assertEqual(monitor.analyze([])["status"], "NO_DATA")

    def test_invalid_data_never_becomes_a_report(self):
        for bad in ({"text": "SECRET"}, {"answer_id": "name"}, {"rating": "negative"},
                    {"reason": "incorrect"}, {"day": "2026-02-30"}, {"revision": True},
                    {"revision": 0}, {"delivery": "waiting"}, {"build_id": "../file"}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                monitor.analyze([example(**bad)])

    def test_no_cross_build_averaging(self):
        report = monitor.analyze([example(), example(build_id="other"),
                                  example(day=str(date(2026, 12, 29)))])
        self.assertEqual(len(report["groups"]), 3)


if __name__ == "__main__":
    unittest.main()
