import json
import tempfile
import unittest
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from datetime import date
from unittest.mock import Mock

from qa.quality import monitor, watch, review
from qa.quality.test_outcomes import example


class ReviewTests(unittest.TestCase):
    def test_http_review(self):
        payloads = []
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                payloads.append((self.path, json.loads(self.rfile.read(int(self.headers["content-length"])))))
                result = {"checks": [{"index": 0, "check": "files"}]}
                self.send_response(200)
                self.end_headers()
                self.wfile.write(json.dumps({"choices": [{"message": {"content": json.dumps(result)}}]}).encode())

        with HTTPServer(("127.0.0.1", 0), Handler) as http, tempfile.TemporaryDirectory() as tmp:
            http.timeout = 3
            worker = threading.Thread(target=http.handle_request, daemon=True)
            worker.start()
            folder = Path(tmp)
            source = folder / "answers"
            source.mkdir()
            from datetime import datetime, timezone
            row = example(day=datetime.now(timezone.utc).date().isoformat(), rating="negative", reason="missing_files")
            (source / (row["answer_id"] + ".json")).write_text(json.dumps(row), encoding="utf-8")
            out = folder / "dashboard"
            self.assertEqual(watch.run_once(source, None, out, 1, review.loopback(http.server_port, "stub")), 0)
            worker.join(4)
            self.assertEqual(payloads[0][0], "/v1/chat/completions")
            self.assertEqual(payloads[0][1]["max_tokens"], 400)
            self.assertIn("REVIEWED", (out / "review.md").read_text(encoding="utf8"))
            self.assertNotIn(row["answer_id"], str(payloads))

    def test_budget_and_corrections(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            day = date(2026, 12, 30)
            model = Mock(return_value={"checks": [{"index": 0, "check": "compare_result"}]})
            watch.publish(root, day, monitor.analyze([]))
            review.run(root, model)
            model.assert_not_called()
            row = example(rating="negative", reason="incorrect", build_id="sensitive_build")
            watch.publish(root, day, monitor.analyze([row]))
            for _ in range(2):
                review.run(root, model)
            model.assert_called_once()
            self.assertNotIn("sensitive_build", str(model.call_args))
            self.assertNotIn(row["answer_id"], str(model.call_args))
            self.assertIn("compare_result", (root / "review.json").read_text())
            watch.publish(root, day, monitor.analyze([example(rating="positive")]))
            review.run(root, model)
            self.assertNotIn("compare_result", (root / "review.json").read_text())

    def test_malformed_suggestion(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            watch.publish(root, date(2026, 12, 30), monitor.analyze([example(rating="negative", reason="freeze")]))
            model = Mock(return_value={"checks": [{"index": 100, "check": "run_shell"}]})
            review.run(root, model)
            review.run(root, model)
            model.assert_called_once()
            data = json.loads((root / "review.json").read_text())
            self.assertEqual(data["status"], "REJECTED")
            self.assertNotIn("run_shell", str(data))
            self.assertIn("watchdog", (root / "tasks.md").read_text(encoding="utf-8"))
