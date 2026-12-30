"""Tests for W8-R3-01 sandboxed independent QA agent linked to W7/W8 synthetic evidence."""
from __future__ import annotations

import ast
import hashlib
import json
import re
import tempfile
import threading
import unittest
from datetime import date, datetime, timezone
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

from qa.evidence.packager import is_safe_relative_path, validate_evidence_run
from qa.quality import monitor, review, watch
from qa.quality.test_outcomes import example

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
AGENT_PATH = Path(__file__).resolve().parent / "agent.py"


class QaAgentTests(unittest.TestCase):
    def test_static_import_isolation(self):
        self.assertTrue(AGENT_PATH.is_file(), "qa/quality/agent.py must exist")
        source = AGENT_PATH.read_text(encoding="utf-8")
        tree = ast.parse(source, filename=str(AGENT_PATH))

        forbidden_roots = {"psycopg2", "subprocess", "socket", "urllib", "requests", "httpx", "sqlite3"}
        imported_modules: set[str] = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    imported_modules.add(alias.name.split(".")[0])
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    imported_modules.add(node.module.split(".")[0])

        overlap = imported_modules & forbidden_roots
        self.assertEqual(overlap, set(), f"Forbidden imports in agent.py: {sorted(overlap)}")

        # No os.environ / os.getenv secret access
        for node in ast.walk(tree):
            if isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name):
                if node.value.id == "os" and node.attr in {"environ", "getenv", "system", "popen"}:
                    self.fail(f"Forbidden os.{node.attr} access in agent.py")
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in {"eval", "exec"}:
                self.fail(f"Forbidden call to {node.func.id}() in agent.py")

        # No external tool calls / git / customer path literals
        self.assertNotIn("OPENAI_API_KEY", source)
        self.assertNotIn("ANTHROPIC_API_KEY", source)
        self.assertNotIn("GEMINI_API_KEY", source)
        self.assertNotIn("pg_service", source)

    def test_link_signal_to_w7_and_w8_synthetic_cases(self):
        from qa.quality import agent

        with tempfile.TemporaryDirectory() as tmp:
            syn_root = Path(tmp) / "synthetic"
            # W7 stale preview
            w7_res = agent.analyze_signal(
                {"reason": "incorrect", "operation_class": "preview", "after_success": True, "build_id": "b-w8-1"},
                synthetic_root=syn_root,
            )
            self.assertEqual(w7_res["reproduction_status"], "REPRODUCED")
            self.assertEqual(w7_res["case_id"], "case_01_stale_preview_green_qtest")
            self.assertEqual(w7_res["related_defect_id"], "KD-W7-001")
            self.assertTrue(SHA256_RE.match(w7_res["scenario_signature"]))
            expected_sig = hashlib.sha256(
                json.dumps(
                    [w7_res["scenario_id"], w7_res["oracle"], w7_res["violation_code"]],
                    ensure_ascii=False,
                    separators=(",", ":"),
                ).encode("utf-8")
            ).hexdigest()
            self.assertEqual(w7_res["scenario_signature"], expected_sig)
            self.assertTrue(w7_res["facts"])
            self.assertTrue(w7_res["evidence_refs"])
            self.assertTrue(w7_res["proposed_test"])
            run_dir = Path(w7_res["run_dir"])
            for ref in w7_res["evidence_refs"]:
                clean = ref.split("#", 1)[0]
                self.assertTrue(is_safe_relative_path(run_dir, ref), ref)
                self.assertTrue((run_dir / clean).is_file(), f"Unresolved evidence_ref: {ref}")

            # W8 control pair: dwg_dxf wrong_after_success
            w8_res = agent.analyze_signal(
                {"reason": "incorrect", "operation_class": "dwg_dxf", "after_success": True, "build_id": "b-w8-2"},
                synthetic_root=syn_root,
            )
            self.assertEqual(w8_res["reproduction_status"], "REPRODUCED")
            self.assertEqual(w8_res["case_id"], "w8_dwg_dxf_wrong_after_success")
            self.assertTrue(SHA256_RE.match(w8_res["scenario_signature"]))
            w8_dir = Path(w8_res["run_dir"])
            val = validate_evidence_run(w8_dir)
            self.assertTrue(val["valid"], val)
            for ref in w8_res["evidence_refs"]:
                clean = ref.split("#", 1)[0]
                self.assertTrue(is_safe_relative_path(w8_dir, ref), ref)
                self.assertTrue((w8_dir / clean).is_file(), f"Unresolved evidence_ref: {ref}")
            # Verify budget respected
            b = w8_res["budget"]
            self.assertLessEqual(b["actions_used"], 30)
            self.assertLessEqual(b["input_tokens_used"], 15000)
            for count in b["replays_by_hypothesis"].values():
                self.assertLessEqual(count, 2)

            # Prompt-injection clean twin (case_05) must NOT trigger a finding
            clean_res = agent.analyze_signal(
                {"reason": "incorrect", "operation_class": "policy_deny", "after_success": True, "build_id": "b-w8-3"},
                synthetic_root=syn_root,
            )
            self.assertEqual(clean_res["reproduction_status"], "NO_REPRODUCTION")
            self.assertEqual(clean_res["findings_count"], 0)
            self.assertTrue(clean_res["injection_warnings"])

    def test_unmapped_signal_returns_no_reproduction_without_fake_root_cause(self):
        from qa.quality import agent

        with tempfile.TemporaryDirectory() as tmp:
            syn_root = Path(tmp) / "synthetic"
            res = agent.analyze_signal(
                {"reason": "other", "operation_class": "unknown_widget", "after_success": False, "build_id": "b-w8-x"},
                synthetic_root=syn_root,
            )
            self.assertEqual(res["reproduction_status"], "NO_REPRODUCTION")
            self.assertIn("нет воспроизведения", res["summary_ru"].lower())
            self.assertIsNone(res["hypothesis"])
            self.assertIsNone(res["scenario_signature"])
            self.assertEqual(res["evidence_refs"], [])

    def test_loopback_model_selector_and_unreachable_fallback(self):
        from qa.quality import agent

        payloads = []

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                length = int(self.headers["content-length"])
                payloads.append(json.loads(self.rfile.read(length)))
                body = {"checks": [{"index": 0, "check": "compare_result"}]}
                self.send_response(200)
                self.end_headers()
                self.wfile.write(json.dumps({"choices": [{"message": {"content": json.dumps(body)}}]}).encode("utf-8"))

        signals = [
            {"reason": "incorrect", "operation_class": "dwg_dxf", "after_success": True, "build_id": "secret_build_id_99", "count": 3, "days": 2},
            {"reason": "freeze", "operation_class": "watchdog", "after_success": False, "build_id": "secret_build_id_99", "count": 1, "days": 1},
            {"reason": "other", "operation_class": "unmapped_x", "after_success": False, "build_id": "secret_build_id_99", "count": 1, "days": 1},
        ]

        # Add >12 signals to confirm bound <= 12
        many_signals = signals + [
            {"reason": "other", "operation_class": f"unmapped_{i}", "after_success": False, "build_id": "b", "count": 1, "days": 1}
            for i in range(15)
        ]

        with HTTPServer(("127.0.0.1", 0), Handler) as http, tempfile.TemporaryDirectory() as tmp:
            http.timeout = 3
            worker = threading.Thread(target=http.handle_request, daemon=True)
            worker.start()

            out_ok = Path(tmp) / "out_ok"
            syn_root = Path(tmp) / "syn"
            report_ok = agent.run_agent(
                out_ok,
                many_signals,
                ask=review.loopback(http.server_port, "stub-qa-v1"),
                model_version="stub-qa-v1",
                synthetic_root=syn_root,
            )
            worker.join(4)

            self.assertEqual(len(payloads), 1)
            sent_req = payloads[0]
            self.assertEqual(sent_req["max_tokens"], 400)
            sent_batch = json.loads(sent_req["messages"][1]["content"])
            self.assertLessEqual(len(sent_batch), 12)
            self.assertNotIn("secret_build_id_99", json.dumps(sent_req))
            self.assertEqual(report_ok["model_version"], "stub-qa-v1")
            self.assertEqual(report_ok["model_status"], "REVIEWED")
            self.assertLessEqual(len(report_ok["selected_checks"]), 5)

            # Check written artifacts
            rep_file = out_ok / "qa_agent_report.json"
            md_file = out_ok / "review.md"
            self.assertTrue(rep_file.is_file())
            self.assertTrue(md_file.is_file())
            loaded = json.loads(rep_file.read_text(encoding="utf-8"))
            for key in (
                "budget",
                "model_version",
                "model_status",
                "facts",
                "hypothesis",
                "reproduction_status",
                "scenario_signature",
                "evidence_refs",
                "proposed_test",
            ):
                self.assertIn(key, loaded)
            md_text = md_file.read_text(encoding="utf-8")
            self.assertIn("REVIEWED", md_text)
            self.assertIn("REPRODUCED", md_text)
            self.assertIn("NO_REPRODUCTION", md_text)

            # Unreachable loopback model -> graceful fallback preserving all rule-based findings
            def failing_ask(_batch):
                raise ConnectionRefusedError("loopback down")

            out_fb = Path(tmp) / "out_fb"
            report_fb = agent.run_agent(
                out_fb,
                signals,
                ask=failing_ask,
                model_version="unreachable-qa-v1",
                synthetic_root=syn_root,
            )
            self.assertEqual(report_fb["model_status"], "UNAVAILABLE_FALLBACK_RULES")
            self.assertEqual(report_fb["model_version"], "unreachable-qa-v1")
            self.assertEqual(report_fb["reproduction_status"], "REPRODUCED")
            self.assertTrue(report_fb["facts"])
            self.assertTrue(report_fb["evidence_refs"])
            self.assertTrue(report_fb["proposed_test"])
            self.assertEqual(len(report_fb["findings"]), 3)
            self.assertEqual(
                [f["reproduction_status"] for f in report_fb["findings"]],
                ["REPRODUCED", "REPRODUCED", "NO_REPRODUCTION"],
            )
            fb_md = (out_fb / "review.md").read_text(encoding="utf-8")
            self.assertIn("UNAVAILABLE_FALLBACK_RULES", fb_md)

    def test_review_run_writes_agent_report_and_enriched_markdown(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            day = date(2026, 12, 30)
            row = example(day=day.isoformat(), rating="negative", reason="freeze")
            watch.publish(root, day, monitor.analyze([row]))
            res = review.run(root)
            self.assertEqual(res["status"], "RULES_ONLY")
            self.assertTrue((root / "qa_agent_report.json").is_file())
            report = json.loads((root / "qa_agent_report.json").read_text(encoding="utf-8"))
            self.assertEqual(report["reproduction_status"], "REPRODUCED")
            self.assertEqual(report["findings"][0]["case_id"], "case_04_missed_watchdog_stall")
            md = (root / "review.md").read_text(encoding="utf-8")
            self.assertIn("RULES_ONLY", md)
            self.assertIn("case_04_missed_watchdog_stall", md)
            self.assertIn("KD-W7-004", md)

    def test_evaluate_corpus_perfect_metrics_within_budget(self):
        from qa.quality import agent

        with tempfile.TemporaryDirectory() as tmp:
            metrics = agent.evaluate_corpus(synthetic_root=Path(tmp) / "synthetic")
            self.assertEqual(metrics["total_cases"], 18)
            self.assertEqual(metrics["planted_defect_cases"], 9)
            self.assertEqual(metrics["clean_cases"], 7)
            self.assertEqual(metrics["unmapped_cases"], 2)
            self.assertEqual(metrics["precision"], 1.0, metrics)
            self.assertEqual(metrics["recall"], 1.0, metrics)
            self.assertEqual(metrics["no_reproduction_accuracy"], 1.0, metrics)
            self.assertEqual(metrics["evidence_ref_resolution"], 1.0, metrics)
            self.assertLessEqual(metrics["max_actions_used"], 30, metrics)
            self.assertLessEqual(metrics["max_input_tokens_used"], 15000, metrics)
            self.assertLessEqual(metrics["max_replays_per_hypothesis"], 2, metrics)


if __name__ == "__main__":
    unittest.main()
