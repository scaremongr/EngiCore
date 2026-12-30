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

    def test_separated_series_and_coverage_guardrails(self):
        feedback_report = monitor.analyze([
            example(delivery="answer", rating="positive"),
            example(delivery="verified_delivery", rating="negative", reason="incorrect"),
            example(delivery="error", rating="unrated"),
        ])
        runtime_rows = [
            dict(unit="model_request", completed=20, succeeded=18, technical_failed=2, cancelled=0, denied=0, dropped=0),
            dict(unit="tool_attempt", completed=15, succeeded=14, technical_failed=1, cancelled=0, denied=0, dropped=0),
            dict(unit="delivery", completed=5, succeeded=4, technical_failed=1, cancelled=0, denied=0, dropped=0),
            dict(unit="admission", completed=2, succeeded=0, technical_failed=0, cancelled=0, denied=2, dropped=3),
        ]
        summary = monitor.summarize_runtime_and_quality(
            feedback_report,
            runtime_rows=runtime_rows,
            verification_counts={"verified": 2, "failed": 1, "unverified": 1, "not_applicable": 0, "unknown": 0},
            allow_installation_id=False,
            distinct_installations=7,
            deployment_registry_total=None,
            last_event_utc="2026-12-30T14:00:00+00:00",
            now_utc="2026-12-30T14:05:00+00:00",
        )
        self.assertEqual(summary["series"]["requests"]["total"], 20)
        self.assertEqual(summary["series"]["tool_attempts"]["total"], 15)
        self.assertEqual(summary["series"]["deliveries"]["total"], 5)
        self.assertEqual(summary["series"]["verifications"]["verified"], 2)
        self.assertEqual(summary["series"]["feedback"]["total"], 3)
        self.assertEqual(summary["series"]["technical_errors"]["runtime_failed"], 4)
        self.assertEqual(summary["drops_and_skips"]["denied"], 2)
        self.assertEqual(summary["drops_and_skips"]["dropped"], 3)
        self.assertEqual(summary["freshness"]["lag_seconds"], 300)
        # Guardrails: no machine count without installation ID permission; no adoption % without registry
        self.assertIsNone(summary["coverage"]["machine_count"])
        self.assertEqual(summary["coverage"]["machine_count_reason"],
                         "installation_id_disabled_version_activity_only")
        self.assertIsNone(summary["coverage"]["adoption_pct"])
        self.assertEqual(summary["coverage"]["adoption_pct_reason"],
                         "missing_deployment_registry")

        allowed = monitor.summarize_runtime_and_quality(
            feedback_report,
            runtime_rows=runtime_rows,
            allow_installation_id=True,
            distinct_installations=4,
            deployment_registry_total=10,
        )
        self.assertEqual(allowed["coverage"]["machine_count"], 4)
        self.assertEqual(allowed["coverage"]["adoption_pct"], 40.0)


if __name__ == "__main__":
    unittest.main()
