import ast
from datetime import date, timedelta
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from qa.quality import agent, decisions, monitor, watch
from qa.quality.test_outcomes import example


def _sig(scenario_id="PQA-01", oracle="w8_outcome_pairs.verify_dwg_dxf", code="UNIT_MISMATCH"):
    return agent.compute_scenario_signature(scenario_id, oracle, code)


class DecisionsTests(unittest.TestCase):
    def test_zero_network_imports_in_decisions_module(self):
        path = Path(decisions.__file__)
        tree = ast.parse(path.read_text(encoding="utf-8"))
        forbidden = {"urllib", "http", "socket", "psycopg2"}
        imported = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    imported.add(alias.name.split(".")[0])
            elif isinstance(node, ast.ImportFrom) and node.module:
                imported.add(node.module.split(".")[0])
        self.assertEqual(imported & forbidden, set(), f"Forbidden imports: {imported & forbidden}")

    def test_separation_from_regenerated_reports_and_prune(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, out = root / "src", root / "out"
            src.mkdir()
            day = date(2026, 12, 30)
            row = example(day=day.isoformat(), build_id="build_v1", rating="negative", reason="incorrect")
            watch.publish(out, day, monitor.analyze([row]))

            queue = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            self.assertEqual(len(queue), 1)
            sig_id = queue[0]["id"]
            self.assertEqual(queue[0]["state"], "needs_verification")

            sig = _sig()
            rec = decisions.record_reproduction(
                out,
                signal_id=sig_id,
                build_id="build_v1",
                scenario_signature=sig,
                qa_evidence_ref="qa_runs/run_01/documents/verification.json",
                actor="qa_bot",
            )
            defect_id = rec["defect_id"]
            decisions.preview_outbound(out, defect_id, target="tracker")

            journal_path = out / "decisions.jsonl"
            defects_path = out / "defects.json"
            ledger_path = out / "export_ledger.json"
            journal_before = journal_path.read_bytes()
            defects_before = defects_path.read_bytes()
            ledger_before = ledger_path.read_bytes()
            previews_before = sorted(p.name for p in (out / "previews").iterdir())

            # Run update_index and run_once 5 times total
            for i in range(3):
                watch.update_index(out)
            for i in range(2):
                watch.run_once(src, None, out, 1, max_history_days=90)
            watch.prune_history(out, day + timedelta(days=120), max_history_days=90)

            self.assertEqual(journal_path.read_bytes(), journal_before)
            self.assertEqual(defects_path.read_bytes(), defects_before)
            self.assertEqual(ledger_path.read_bytes(), ledger_before)
            self.assertEqual(sorted(p.name for p in (out / "previews").iterdir()), previews_before)

            # Re-publish day so queue/tasks/index include the signal and verify annotations
            watch.publish(out, day, monitor.analyze([row]))
            queue_after = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            self.assertEqual(queue_after[0]["id"], sig_id)
            self.assertEqual(queue_after[0]["defect_id"], defect_id)
            self.assertEqual(queue_after[0]["state"], "reproduced")

            tasks_md = (out / "tasks.md").read_text(encoding="utf-8")
            self.assertIn(defect_id, tasks_md)
            self.assertIn("reproduced", tasks_md)

            index_html = (out / "index.html").read_text(encoding="utf-8")
            self.assertIn(defect_id, index_html)
            self.assertIn("reproduced", index_html)

    def test_cross_build_signals_link_to_same_defect_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            day1 = date(2026, 12, 29)
            day2 = date(2026, 12, 30)
            r1 = example(day=day1.isoformat(), build_id="build_v1", rating="negative", reason="incorrect")
            r2 = example(day=day2.isoformat(), build_id="build_v2", rating="negative", reason="incorrect")
            watch.publish(out, day1, monitor.analyze([r1]), refresh=False)
            watch.publish(out, day2, monitor.analyze([r2]), refresh=True)

            queue = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            self.assertEqual(len(queue), 2)
            by_build = {item["build_id"]: item["id"] for item in queue}
            self.assertNotEqual(by_build["build_v1"], by_build["build_v2"])

            sig = _sig(code="DUPLICATE_ACTIVE_REVISION")
            d1 = decisions.record_reproduction(
                out,
                signal_id=by_build["build_v1"],
                build_id="build_v1",
                scenario_signature=sig,
                qa_evidence_ref="qa_runs/b1/verification.json",
                actor="qa_agent",
            )
            d2 = decisions.record_reproduction(
                out,
                signal_id=by_build["build_v2"],
                build_id="build_v2",
                scenario_signature=sig,
                qa_evidence_ref="qa_runs/b2/verification.json",
                actor="qa_agent",
            )
            self.assertEqual(d1["defect_id"], d2["defect_id"])

            defects = json.loads((out / "defects.json").read_text(encoding="utf-8"))
            self.assertEqual(len(defects), 1)
            entry = defects[d1["defect_id"]]
            self.assertEqual(set(entry["signal_ids"]), {by_build["build_v1"], by_build["build_v2"]})
            self.assertEqual(set(entry["builds"]), {"build_v1", "build_v2"})

            watch.update_index(out)
            queue_after = json.loads((out / "queue.json").read_text(encoding="utf-8"))
            self.assertEqual({item["defect_id"] for item in queue_after}, {d1["defect_id"]})

    def test_valid_full_lifecycle_and_recurrence(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            sig = _sig(code="STALE_PREVIEW_HASH_MISMATCH")

            d = decisions.record_decision(
                out,
                signal_id="W8-sig-1",
                build_id="build_v1",
                state="reproduced",
                actor="qa_agent",
                scenario_signature=sig,
                qa_evidence_ref="evidence/run1/verify.json",
            )
            defect_id = d["defect_id"]
            self.assertEqual(d["state"], "reproduced")

            d = decisions.record_decision(
                out,
                defect_id=defect_id,
                state="assigned",
                actor="triage_lead",
                assignee="dev_alice",
            )
            self.assertEqual(d["state"], "assigned")
            self.assertEqual(d["assignee"], "dev_alice")

            d = decisions.record_decision(
                out,
                defect_id=defect_id,
                state="fixed",
                actor="dev_alice",
                fix_build_id="build_v2",
                fix_commit="abc1234",
            )
            self.assertEqual(d["state"], "fixed")
            self.assertEqual(d["developer_actor"], "dev_alice")
            self.assertEqual(d["fix_build_id"], "build_v2")

            d = decisions.record_decision(
                out,
                defect_id=defect_id,
                state="independently_verified",
                actor="qa_bob",
                orig_evidence_ref="evidence/run1/verify.json",
                verified_build_id="build_v2",
                verified_evidence_ref="evidence/run2/verify.json",
            )
            self.assertEqual(d["state"], "independently_verified")

            # Recurrence via record_reproduction on build_v3 (> build_v2)
            d = decisions.record_reproduction(
                out,
                signal_id="W8-sig-3",
                build_id="build_v3",
                scenario_signature=sig,
                qa_evidence_ref="evidence/run3/verify.json",
                actor="qa_agent",
            )
            self.assertEqual(d["defect_id"], defect_id)
            self.assertEqual(d["state"], "recurred")

            # Re-assign, fix on build_v4, independently verify, then recur via record_decision
            decisions.record_decision(out, defect_id=defect_id, state="assigned", actor="triage_lead", assignee="dev_carol")
            decisions.record_decision(out, defect_id=defect_id, state="fixed", actor="dev_carol", fix_build_id="build_v4")
            decisions.record_decision(
                out,
                defect_id=defect_id,
                state="independently_verified",
                actor="qa_bob",
                verified_build_id="build_v4",
                verified_evidence_ref="evidence/run4/verify.json",
            )
            d = decisions.record_decision(
                out,
                defect_id=defect_id,
                signal_id="W8-sig-5",
                build_id="build_v5",
                state="recurred",
                actor="qa_agent",
                scenario_signature=sig,
                qa_evidence_ref="evidence/run5/verify.json",
            )
            self.assertEqual(d["defect_id"], defect_id)
            self.assertEqual(d["state"], "recurred")

    def test_reject_paths_and_invalid_transitions(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            sig_a = _sig(code="ERR_A")
            sig_b = _sig(code="ERR_B")

            # Cannot skip reproduction/assignment: needs_verification -> fixed
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    signal_id="W8-skip",
                    build_id="build_v1",
                    state="fixed",
                    actor="dev_alice",
                    fix_build_id="build_v2",
                )

            # reproduced missing scenario_signature or qa_evidence_ref
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    signal_id="W8-nosig",
                    build_id="build_v1",
                    state="reproduced",
                    actor="qa_agent",
                    scenario_signature="",
                    qa_evidence_ref="evidence/x.json",
                )
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    signal_id="W8-noev",
                    build_id="build_v1",
                    state="reproduced",
                    actor="qa_agent",
                    scenario_signature=sig_a,
                    qa_evidence_ref="   ",
                )

            # rejected with empty / whitespace reason
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    signal_id="W8-rej-empty",
                    build_id="build_v1",
                    state="rejected",
                    actor="triage_lead",
                    reason="   ",
                )

            # Valid reject from needs_verification
            rej = decisions.record_decision(
                out,
                signal_id="W8-rej-ok",
                build_id="build_v1",
                state="rejected",
                actor="triage_lead",
                reason="Expected behavior per spec",
            )
            self.assertEqual(rej["state"], "rejected")

            # Reproduce -> assign -> fix for self-verification & missing field checks
            d = decisions.record_decision(
                out,
                signal_id="W8-v1",
                build_id="build_v1",
                state="reproduced",
                actor="qa_agent",
                scenario_signature=sig_b,
                qa_evidence_ref="evidence/orig.json",
            )
            defect_id = d["defect_id"]
            # Reject from reproduced with non-empty reason works on a fresh defect
            d_rej2 = decisions.record_decision(
                out,
                signal_id="W8-v2",
                build_id="build_v1",
                state="reproduced",
                actor="qa_agent",
                scenario_signature=_sig(code="ERR_C"),
                qa_evidence_ref="evidence/c.json",
            )
            d_rej2 = decisions.record_decision(
                out, defect_id=d_rej2["defect_id"], state="rejected", actor="qa_lead", reason="Duplicate external ticket"
            )
            self.assertEqual(d_rej2["state"], "rejected")

            # assigned missing assignee
            with self.assertRaises(ValueError):
                decisions.record_decision(out, defect_id=defect_id, state="assigned", actor="lead", assignee="")

            decisions.record_decision(out, defect_id=defect_id, state="assigned", actor="lead", assignee="dev_alice")

            # fixed missing fix_build_id and fix_commit
            with self.assertRaises(ValueError):
                decisions.record_decision(out, defect_id=defect_id, state="fixed", actor="dev_alice")

            decisions.record_decision(out, defect_id=defect_id, state="fixed", actor="dev_alice", fix_build_id="build_v2")

            # Self-verification blocked (exact and case-insensitive)
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    defect_id=defect_id,
                    state="independently_verified",
                    actor="dev_alice",
                    verified_build_id="build_v2",
                    verified_evidence_ref="evidence/v.json",
                )
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    defect_id=defect_id,
                    state="independently_verified",
                    actor="DEV_ALICE",
                    verified_build_id="build_v2",
                    verified_evidence_ref="evidence/v.json",
                )

            # Missing verified_build_id or verified_evidence_ref
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    defect_id=defect_id,
                    state="independently_verified",
                    actor="qa_bob",
                    verified_build_id="",
                    verified_evidence_ref="evidence/v.json",
                )
            with self.assertRaises(ValueError):
                decisions.record_decision(
                    out,
                    defect_id=defect_id,
                    state="independently_verified",
                    actor="qa_bob",
                    verified_build_id="build_v2",
                    verified_evidence_ref=" ",
                )

            # Recurrence on same or older build than fix_build_id must fail
            decisions.record_decision(
                out,
                defect_id=defect_id,
                state="independently_verified",
                actor="qa_bob",
                verified_build_id="build_v2",
                verified_evidence_ref="evidence/v.json",
            )
            for bad_build in ("build_v1", "build_v2"):
                with self.assertRaises(ValueError):
                    decisions.record_reproduction(
                        out,
                        signal_id=f"W8-old-{bad_build}",
                        build_id=bad_build,
                        scenario_signature=sig_b,
                        qa_evidence_ref="evidence/old.json",
                        actor="qa_agent",
                    )

    def test_no_auto_close_on_14_days_of_silence_or_positive_reports(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            day0 = date(2026, 12, 1)
            watch.publish(out, day0, monitor.analyze([example(day=day0.isoformat(), build_id="build_v1", rating="negative", reason="incorrect")]))
            sig_id = json.loads((out / "queue.json").read_text(encoding="utf-8"))[0]["id"]

            d_rep = decisions.record_reproduction(
                out, signal_id=sig_id, build_id="build_v1", scenario_signature=_sig(code="S1"),
                qa_evidence_ref="ev/1.json", actor="qa_agent",
            )
            d_asg = decisions.record_reproduction(
                out, signal_id="W8-asg", build_id="build_v1", scenario_signature=_sig(code="S2"),
                qa_evidence_ref="ev/2.json", actor="qa_agent",
            )
            decisions.record_decision(out, defect_id=d_asg["defect_id"], state="assigned", actor="lead", assignee="dev1")

            d_fix = decisions.record_reproduction(
                out, signal_id="W8-fix", build_id="build_v1", scenario_signature=_sig(code="S3"),
                qa_evidence_ref="ev/3.json", actor="qa_agent",
            )
            decisions.record_decision(out, defect_id=d_fix["defect_id"], state="assigned", actor="lead", assignee="dev1")
            decisions.record_decision(out, defect_id=d_fix["defect_id"], state="fixed", actor="dev1", fix_build_id="build_v2")

            # Publish 14 consecutive days: alternating NO_DATA and positive-only across newer builds
            for i in range(1, 15):
                d = day0 + timedelta(days=i)
                if i % 2 == 0:
                    watch.publish(out, d, monitor.analyze([]))
                else:
                    watch.publish(out, d, monitor.analyze([example(day=d.isoformat(), build_id=f"build_v{i + 1}", rating="positive")]))

            defects = decisions.load_defects(out)
            self.assertEqual(defects[d_rep["defect_id"]]["state"], "reproduced")
            self.assertEqual(defects[d_asg["defect_id"]]["state"], "assigned")
            self.assertEqual(defects[d_fix["defect_id"]]["state"], "fixed")

    def test_preview_outbound_and_deduplication(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            d = decisions.record_reproduction(
                out,
                signal_id="W8-p1",
                build_id="build_v1",
                scenario_signature=_sig(code="PREVIEW_TEST"),
                qa_evidence_ref="ev/p1.json",
                actor="qa_agent",
            )
            defect_id = d["defect_id"]

            for target in ("tracker", "notification"):
                res1 = decisions.preview_outbound(out, defect_id, target=target)
                self.assertEqual(res1["status"], "PREVIEW_CREATED")
                expected_key = hashlib.sha256(f"{defect_id}:reproduced:{target}".encode("utf-8")).hexdigest()
                self.assertEqual(res1["dedup_key"], expected_key)
                self.assertTrue(Path(res1["json_path"]).is_file())
                self.assertTrue(Path(res1["md_path"]).is_file())
                self.assertEqual(Path(res1["json_path"]).parent, out / "previews")
                self.assertEqual(Path(res1["md_path"]).parent, out / "previews")

                payload = json.loads(Path(res1["json_path"]).read_text(encoding="utf-8"))
                self.assertTrue(payload["dry_run"])
                self.assertEqual(payload["defect_id"], defect_id)
                self.assertEqual(payload["target"], target)

                # Repeat -> duplicate suppressed
                res2 = decisions.preview_outbound(out, defect_id, target=target)
                self.assertEqual(res2["status"], "DUPLICATE_SUPPRESSED")
                self.assertEqual(res2["dedup_key"], expected_key)

            ledger = json.loads((out / "export_ledger.json").read_text(encoding="utf-8"))
            self.assertEqual(len(ledger["entries"]), 2)

            # New state produces a new dedup key and preview
            decisions.record_decision(out, defect_id=defect_id, state="assigned", actor="lead", assignee="dev1")
            res3 = decisions.preview_outbound(out, defect_id, target="tracker")
            self.assertEqual(res3["status"], "PREVIEW_CREATED")
            new_key = hashlib.sha256(f"{defect_id}:assigned:tracker".encode("utf-8")).hexdigest()
            self.assertEqual(res3["dedup_key"], new_key)
            ledger_after = json.loads((out / "export_ledger.json").read_text(encoding="utf-8"))
            self.assertEqual(len(ledger_after["entries"]), 3)

            with self.assertRaises(ValueError):
                decisions.preview_outbound(out, defect_id, target="email_live")


if __name__ == "__main__":
    unittest.main()
