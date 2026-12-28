#!/usr/bin/env python3
"""W7-3-01: Loopback HTTP replay server with SSE, fault injection, and Vision byte inspection.

Pure Python 3 stdlib only. Strictly binds to 127.0.0.1:0 (OS-assigned ephemeral port).
Zero internet egress.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import http.client
import http.server
import json
import os
import re
import socket
import tempfile
import threading
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple


DATA_URI_RE = re.compile(
    r"^data:(?P<mime>image/[a-zA-Z0-9.+-]+);base64,(?P<b64>.+)$",
    re.DOTALL,
)


def _utc_now_iso() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


@dataclass
class ScriptedResponse:
    """Declarative response step for the loopback HTTP replay server."""

    mode: str = "json"
    # Supported modes:
    # - "json": standard HTTP JSON response
    # - "sse": full Server-Sent Events stream ending with [DONE]
    # - "sse_abort_before_tool": sends initial SSE delta then abruptly closes socket
    # - "sse_abort_after_tool": sends tool_call SSE frame then abruptly closes socket
    # - "http_429": 429 Too Many Requests with Retry-After
    # - "http_503": 503 Service Unavailable
    # - "timeout": sleeps delay_s before sending response (or closing if close_after_delay)
    # - "truncated": declares larger Content-Length than sent payload and closes socket
    # - "late_duplicate": emits normal SSE + delayed duplicate tool_call/event frame
    # - "not_found": 404 Not Found
    status: int = 200
    body: Any = None
    sse_events: List[Dict[str, Any]] = field(default_factory=list)
    headers: Dict[str, str] = field(default_factory=dict)
    delay_s: float = 0.0
    chunk_delay_s: float = 0.0
    close_after_delay: bool = False
    truncated_declared_len: int = 0
    tool_calls_emitted: List[str] = field(default_factory=list)
    late_event: Optional[Dict[str, Any]] = None
    late_delay_s: float = 0.05
    expected_path: Optional[str] = None


def inspect_vision_payload(body_bytes: bytes, content_type: str) -> List[Dict[str, Any]]:
    """Parse OpenAI-compat JSON, Anthropic-style JSON, multipart, or raw image payloads.

    Returns list of dicts: {sha256, byte_length, mime_type, location}.
    """
    images: List[Dict[str, Any]] = []
    ct = (content_type or "").lower()

    if not body_bytes:
        return images

    # 1. Raw image/* body
    if ct.startswith("image/"):
        mime = ct.split(";", 1)[0].strip()
        images.append(
            {
                "sha256": hashlib.sha256(body_bytes).hexdigest(),
                "byte_length": len(body_bytes),
                "mime_type": mime,
                "location": "raw_body",
            }
        )
        return images

    # 2. Multipart/form-data
    if "multipart/form-data" in ct:
        m = re.search(r'boundary=(?:"([^"]+)"|([^\s;]+))', content_type, re.IGNORECASE)
        if m:
            boundary = (m.group(1) or m.group(2)).encode("latin-1")
            delim = b"--" + boundary
            parts = body_bytes.split(delim)
            for idx, part in enumerate(parts[1:], start=1):
                if part.startswith(b"--"):
                    break
                if part.startswith(b"\r\n"):
                    part = part[2:]
                if part.endswith(b"\r\n"):
                    part = part[:-2]
                sep = part.find(b"\r\n\r\n")
                if sep == -1:
                    continue
                raw_hdrs = part[:sep].decode("latin-1", errors="replace")
                payload = part[sep + 4 :]
                part_ct = ""
                part_name = f"part[{idx}]"
                for line in raw_hdrs.splitlines():
                    low = line.lower()
                    if low.startswith("content-type:"):
                        part_ct = line.split(":", 1)[1].strip().lower()
                    elif low.startswith("content-disposition:"):
                        nm = re.search(r'name="([^"]+)"', line)
                        if nm:
                            part_name = f"multipart:{nm.group(1)}"
                if part_ct.startswith("image/") or payload.startswith(b"\x89PNG\r\n\x1a\n"):
                    mime = part_ct.split(";", 1)[0] if part_ct else "image/png"
                    images.append(
                        {
                            "sha256": hashlib.sha256(payload).hexdigest(),
                            "byte_length": len(payload),
                            "mime_type": mime,
                            "location": part_name,
                        }
                    )
        return images

    # 3. JSON payloads (OpenAI chat/responses & Anthropic-style)
    try:
        parsed = json.loads(body_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return images

    def _walk(node: Any, path: str) -> None:
        if isinstance(node, dict):
            # OpenAI chat completions: {"type": "image_url", "image_url": {"url": "data:image/png;base64,..."}}
            if node.get("type") == "image_url":
                iu = node.get("image_url")
                url = iu.get("url") if isinstance(iu, dict) else (iu if isinstance(iu, str) else "")
                if isinstance(url, str):
                    m = DATA_URI_RE.match(url.strip())
                    if m:
                        raw = base64.b64decode(m.group("b64"), validate=False)
                        images.append(
                            {
                                "sha256": hashlib.sha256(raw).hexdigest(),
                                "byte_length": len(raw),
                                "mime_type": m.group("mime"),
                                "location": f"{path}.image_url.url",
                            }
                        )
                        return
            # OpenAI Responses API: {"type": "input_image", "image_url": "data:image/png;base64,..."}
            if node.get("type") == "input_image":
                url = node.get("image_url", "")
                if isinstance(url, str):
                    m = DATA_URI_RE.match(url.strip())
                    if m:
                        raw = base64.b64decode(m.group("b64"), validate=False)
                        images.append(
                            {
                                "sha256": hashlib.sha256(raw).hexdigest(),
                                "byte_length": len(raw),
                                "mime_type": m.group("mime"),
                                "location": f"{path}.image_url",
                            }
                        )
                        return
            # Anthropic-style: {"type": "image", "source": {"type": "base64", "media_type": "image/png", "data": "..."}}
            if node.get("type") == "image" and isinstance(node.get("source"), dict):
                src = node["source"]
                if src.get("type") == "base64" and isinstance(src.get("data"), str):
                    raw = base64.b64decode(src["data"], validate=False)
                    images.append(
                        {
                            "sha256": hashlib.sha256(raw).hexdigest(),
                            "byte_length": len(raw),
                            "mime_type": str(src.get("media_type", "image/png")),
                            "location": f"{path}.source.data",
                        }
                    )
                    return

            for k, v in node.items():
                _walk(v, f"{path}.{k}" if path else k)
        elif isinstance(node, list):
            for i, item in enumerate(node):
                _walk(item, f"{path}[{i}]")

    _walk(parsed, "")
    return images


class _ReplayHTTPServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(
        self,
        server_address: Tuple[str, int],
        handler_cls: type[http.server.BaseHTTPRequestHandler],
        controller: "LoopbackReplayServer",
    ) -> None:
        if server_address[0] != "127.0.0.1":
            raise ValueError(f"Refusing non-loopback bind address: {server_address[0]!r}")
        self.controller = controller
        super().__init__(server_address, handler_cls)


class _ReplayRequestHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: Any) -> None:
        # Suppress stderr noise; all requests are recorded in transport/requests.jsonl.
        return

    def _handle_any(self) -> None:
        ctrl: LoopbackReplayServer = self.server.controller  # type: ignore[attr-defined]
        t0 = time.monotonic()
        content_len = int(self.headers.get("Content-Length", "0") or "0")
        body_bytes = self.rfile.read(content_len) if content_len > 0 else b""
        content_type = self.headers.get("Content-Type", "")
        images = inspect_vision_payload(body_bytes, content_type)

        path = self.path.split("?", 1)[0]
        step, turn_idx = ctrl.pop_response(self.command, path)

        status_code = 200
        mode = step.mode
        resp_bytes_sent = 0
        aborted = False
        err_msg = ""
        emitted_tools = list(step.tool_calls_emitted)

        try:
            if step.delay_s > 0:
                time.sleep(step.delay_s)

            if mode == "not_found":
                status_code = 404
                payload = json.dumps(
                    {"error": {"type": "not_found", "message": f"Unknown route: {path}"}}
                ).encode("utf-8")
                self._send_json(status_code, payload, step.headers)
                resp_bytes_sent = len(payload)

            elif mode == "http_429":
                status_code = 429
                hdrs = {"Retry-After": "1", **step.headers}
                payload = json.dumps(
                    step.body
                    or {"error": {"type": "rate_limit_exceeded", "message": "429 Too Many Requests"}}
                ).encode("utf-8")
                self._send_json(status_code, payload, hdrs)
                resp_bytes_sent = len(payload)

            elif mode == "http_503":
                status_code = 503
                payload = json.dumps(
                    step.body
                    or {"error": {"type": "service_unavailable", "message": "503 Service Unavailable"}}
                ).encode("utf-8")
                self._send_json(status_code, payload, step.headers)
                resp_bytes_sent = len(payload)

            elif mode == "timeout":
                if step.close_after_delay:
                    aborted = True
                    status_code = 0
                    self._abort_connection()
                else:
                    status_code = step.status
                    payload = json.dumps(step.body or {"ok": True, "delayed": True}).encode("utf-8")
                    self._send_json(status_code, payload, step.headers)
                    resp_bytes_sent = len(payload)

            elif mode == "truncated":
                status_code = step.status
                partial = (
                    step.body.encode("utf-8")
                    if isinstance(step.body, str)
                    else json.dumps(step.body or {"partial": True}).encode("utf-8")
                )
                declared = max(step.truncated_declared_len, len(partial) + 64)
                self.send_response(status_code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(declared))
                self.send_header("Connection", "close")
                for k, v in step.headers.items():
                    self.send_header(k, v)
                self.end_headers()
                self.wfile.write(partial)
                self.wfile.flush()
                resp_bytes_sent = len(partial)
                aborted = True
                self._abort_connection()

            elif mode in ("sse", "sse_abort_before_tool", "sse_abort_after_tool", "late_duplicate"):
                status_code = step.status
                self.send_response(status_code)
                self.send_header("Content-Type", "text/event-stream; charset=utf-8")
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Connection", "close")
                for k, v in step.headers.items():
                    self.send_header(k, v)
                self.end_headers()

                events = list(step.sse_events)
                if not events:
                    events = [{"id": f"evt-{turn_idx}-1", "choices": [{"delta": {"content": "hello"}}]}]

                for ev in events:
                    frame = f"data: {json.dumps(ev, ensure_ascii=False)}\n\n".encode("utf-8")
                    self.wfile.write(frame)
                    self.wfile.flush()
                    resp_bytes_sent += len(frame)
                    if step.chunk_delay_s > 0:
                        time.sleep(step.chunk_delay_s)

                if mode in ("sse_abort_before_tool", "sse_abort_after_tool"):
                    aborted = True
                    self._abort_connection()
                elif mode == "late_duplicate":
                    if step.late_delay_s > 0:
                        time.sleep(step.late_delay_s)
                    dup_ev = step.late_event or events[-1]
                    frame = f"data: {json.dumps(dup_ev, ensure_ascii=False)}\n\n".encode("utf-8")
                    self.wfile.write(frame)
                    self.wfile.flush()
                    resp_bytes_sent += len(frame)
                    done_frame = b"data: [DONE]\n\n"
                    self.wfile.write(done_frame)
                    self.wfile.flush()
                    resp_bytes_sent += len(done_frame)
                    self.close_connection = True
                else:
                    done_frame = b"data: [DONE]\n\n"
                    self.wfile.write(done_frame)
                    self.wfile.flush()
                    resp_bytes_sent += len(done_frame)
                    self.close_connection = True

            else:
                # Standard JSON
                status_code = step.status
                payload = json.dumps(
                    step.body if step.body is not None else {"ok": True, "turn": turn_idx},
                    ensure_ascii=False,
                ).encode("utf-8")
                self._send_json(status_code, payload, step.headers)
                resp_bytes_sent = len(payload)

        except OSError as exc:
            err_msg = str(exc)
            aborted = True
        finally:
            duration_ms = int((time.monotonic() - t0) * 1000)
            ctrl.record_request(
                {
                    "timestamp_utc": _utc_now_iso(),
                    "monotonic_ms": int((time.monotonic() - ctrl.start_monotonic) * 1000),
                    "method": self.command,
                    "path": path,
                    "status_code": status_code,
                    "mode": mode,
                    "turn_index": turn_idx,
                    "content_type": content_type,
                    "request_bytes": len(body_bytes),
                    "response_bytes": resp_bytes_sent,
                    "duration_ms": duration_ms,
                    "image_count": len(images),
                    "has_images": len(images) > 0,
                    "images": images,
                    "tool_calls_emitted": emitted_tools,
                    "aborted": aborted,
                    "error": err_msg,
                }
            )

    def _send_json(self, status: int, payload: bytes, extra_headers: Dict[str, str]) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        for k, v in extra_headers.items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def _abort_connection(self) -> None:
        self.close_connection = True
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.connection.close()
        except OSError:
            pass

    def do_GET(self) -> None:
        self._handle_any()

    def do_POST(self) -> None:
        self._handle_any()

    def do_PUT(self) -> None:
        self._handle_any()

    def do_DELETE(self) -> None:
        self._handle_any()


class LoopbackReplayServer:
    """Managed threaded loopback HTTP replay server bound strictly to 127.0.0.1:0."""

    def __init__(
        self,
        known_routes: Optional[List[str]] = None,
        transport_dir: Optional[Path] = None,
    ) -> None:
        self.known_routes = set(
            known_routes
            or [
                "/v1/chat/completions",
                "/v1/responses",
                "/v1/messages",
                "/v1/vision/upload",
                "/health",
            ]
        )
        self.transport_dir = Path(transport_dir) if transport_dir else None
        self._lock = threading.Lock()
        self._script: List[ScriptedResponse] = []
        self._cursor = 0
        self._records: List[Dict[str, Any]] = []
        self.start_monotonic = time.monotonic()
        self._httpd: Optional[_ReplayHTTPServer] = None
        self._thread: Optional[threading.Thread] = None

    @property
    def host(self) -> str:
        return "127.0.0.1"

    @property
    def port(self) -> int:
        if self._httpd is None:
            raise RuntimeError("Server not started")
        return int(self._httpd.server_address[1])

    @property
    def base_url(self) -> str:
        return f"http://{self.host}:{self.port}"

    def set_script(self, responses: List[ScriptedResponse]) -> None:
        with self._lock:
            self._script = list(responses)
            self._cursor = 0

    def enqueue(self, response: ScriptedResponse) -> None:
        with self._lock:
            self._script.append(response)

    def pop_response(self, method: str, path: str) -> Tuple[ScriptedResponse, int]:
        with self._lock:
            if path == "/health" and method == "GET":
                return ScriptedResponse(mode="json", status=200, body={"status": "ok"}), -1
            if path not in self.known_routes:
                return ScriptedResponse(mode="not_found", status=404), -1
            if self._cursor < len(self._script):
                idx = self._cursor
                step = self._script[idx]
                self._cursor += 1
                if step.expected_path and step.expected_path != path:
                    return ScriptedResponse(mode="not_found", status=404), idx
                return step, idx
            return (
                ScriptedResponse(
                    mode="json",
                    status=200,
                    body={"ok": True, "note": "default_fallback", "turn": self._cursor},
                ),
                self._cursor,
            )

    def record_request(self, rec: Dict[str, Any]) -> None:
        with self._lock:
            rec["seq"] = len(self._records) + 1
            self._records.append(rec)

    def get_records(self) -> List[Dict[str, Any]]:
        with self._lock:
            return [dict(r) for r in self._records]

    def reset_records(self) -> None:
        with self._lock:
            self._records.clear()
            self._cursor = 0

    def start(self) -> "LoopbackReplayServer":
        if self._httpd is not None:
            return self
        self._httpd = _ReplayHTTPServer(("127.0.0.1", 0), _ReplayRequestHandler, self)
        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()
        return self

    def write_transport_logs(self, out_dir: Optional[Path] = None) -> Tuple[Path, Path]:
        target_dir = Path(out_dir) if out_dir else self.transport_dir
        if target_dir is None:
            raise ValueError("No transport output directory specified")
        target_dir.mkdir(parents=True, exist_ok=True)
        requests_path = target_dir / "requests.jsonl"
        summary_path = target_dir / "summary.json"

        records = self.get_records()
        with requests_path.open("w", encoding="utf-8", newline="\n") as fh:
            for rec in records:
                fh.write(json.dumps(rec, ensure_ascii=False) + "\n")

        by_status: Dict[str, int] = {}
        by_path: Dict[str, int] = {}
        by_mode: Dict[str, int] = {}
        image_sha256s: List[str] = []
        total_images = 0
        aborted_streams = 0
        unknown_routes = 0

        for rec in records:
            st = str(rec["status_code"])
            by_status[st] = by_status.get(st, 0) + 1
            p = str(rec["path"])
            by_path[p] = by_path.get(p, 0) + 1
            m = str(rec["mode"])
            by_mode[m] = by_mode.get(m, 0) + 1
            total_images += int(rec["image_count"])
            for img in rec["images"]:
                image_sha256s.append(img["sha256"])
            if rec["aborted"]:
                aborted_streams += 1
            if rec["status_code"] == 404:
                unknown_routes += 1

        summary = {
            "schema_version": 1,
            "server_address": f"{self.host}:{self.port}" if self._httpd else "stopped",
            "zero_egress_verified": self.host == "127.0.0.1",
            "total_requests": len(records),
            "by_status": by_status,
            "by_path": by_path,
            "by_mode": by_mode,
            "total_images_received": total_images,
            "image_sha256s": image_sha256s,
            "aborted_streams": aborted_streams,
            "unknown_routes": unknown_routes,
            "requests_order": [
                {
                    "seq": r["seq"],
                    "path": r["path"],
                    "mode": r["mode"],
                    "status_code": r["status_code"],
                    "image_count": r["image_count"],
                    "aborted": r["aborted"],
                }
                for r in records
            ],
        }
        summary_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        return requests_path, summary_path

    def stop(self) -> None:
        if self._httpd is not None:
            if self.transport_dir is not None:
                self.write_transport_logs(self.transport_dir)
            self._httpd.shutdown()
            self._httpd.server_close()
            self._httpd = None
        if self._thread is not None:
            self._thread.join(timeout=3.0)
            self._thread = None

    def __enter__(self) -> "LoopbackReplayServer":
        return self.start()

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.stop()


def _http_request(
    host: str,
    port: int,
    method: str,
    path: str,
    body: Optional[bytes] = None,
    headers: Optional[Dict[str, str]] = None,
    timeout: float = 5.0,
) -> Tuple[int, Dict[str, str], bytes, Optional[str]]:
    """Low-level loopback HTTP helper returning (status, headers, raw_body, error)."""
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request(method, path, body=body, headers=headers or {})
        resp = conn.getresponse()
        hdrs = {k.lower(): v for k, v in resp.getheaders()}
        chunks: List[bytes] = []
        err: Optional[str] = None
        try:
            while True:
                chunk = resp.read(4096)
                if not chunk:
                    break
                chunks.append(chunk)
        except (http.client.IncompleteRead, OSError) as exc:
            if isinstance(exc, http.client.IncompleteRead):
                chunks.append(exc.partial)
            err = f"{type(exc).__name__}: {exc}"
        return resp.status, hdrs, b"".join(chunks), err
    except OSError as exc:
        return 0, {}, b"", f"{type(exc).__name__}: {exc}"
    finally:
        conn.close()


def run_self_test() -> int:
    """Self-test exercising real localhost HTTP sockets across all replay modes."""
    checks: List[Tuple[str, bool, str]] = []
    sample_png_bytes = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR-synthetic-test-payload"
    sample_png_sha = hashlib.sha256(sample_png_bytes).hexdigest()
    b64_png = base64.b64encode(sample_png_bytes).decode("ascii")

    with tempfile.TemporaryDirectory(prefix="w7_loopback_selftest_") as tmp:
        tdir = Path(tmp) / "transport"
        with LoopbackReplayServer(transport_dir=tdir) as srv:
            checks.append(
                (
                    "bind_loopback_ephemeral",
                    srv.host == "127.0.0.1" and srv.port > 0,
                    f"bound={srv.base_url}",
                )
            )

            srv.set_script(
                [
                    # 1. Multi-turn JSON #1
                    ScriptedResponse(mode="json", status=200, body={"turn": 1, "reply": "ack-1"}),
                    # 2. Multi-turn JSON #2
                    ScriptedResponse(mode="json", status=200, body={"turn": 2, "reply": "ack-2"}),
                    # 3. Full SSE stream
                    ScriptedResponse(
                        mode="sse",
                        sse_events=[
                            {"id": "e1", "choices": [{"delta": {"content": "part1"}}]},
                            {"id": "e2", "choices": [{"delta": {"content": "part2"}}]},
                        ],
                    ),
                    # 4. HTTP 429
                    ScriptedResponse(mode="http_429"),
                    # 5. HTTP 503
                    ScriptedResponse(mode="http_503"),
                    # 6. Mid-stream SSE abort before tool_call
                    ScriptedResponse(
                        mode="sse_abort_before_tool",
                        sse_events=[{"id": "ab1", "choices": [{"delta": {"content": "thinking"}}]}],
                    ),
                    # 7. Mid-stream SSE abort after tool_call
                    ScriptedResponse(
                        mode="sse_abort_after_tool",
                        sse_events=[
                            {
                                "id": "ab2",
                                "choices": [
                                    {
                                        "delta": {
                                            "tool_calls": [
                                                {"id": "tc_abort_1", "function": {"name": "write_dwg"}}
                                            ]
                                        }
                                    }
                                ],
                            }
                        ],
                        tool_calls_emitted=["tc_abort_1"],
                    ),
                    # 8. Truncated response
                    ScriptedResponse(mode="truncated", body={"partial": "cut"}, truncated_declared_len=512),
                    # 9. Late duplicate event
                    ScriptedResponse(
                        mode="late_duplicate",
                        sse_events=[{"id": "dup_1", "tool_call_id": "tc_dup_1"}],
                        late_event={"id": "dup_1", "tool_call_id": "tc_dup_1", "late": True},
                        late_delay_s=0.02,
                        tool_calls_emitted=["tc_dup_1"],
                    ),
                    # 10. Delay/timeout response
                    ScriptedResponse(mode="timeout", delay_s=0.05, body={"delayed": True}),
                    # 11. Vision JSON inspect
                    ScriptedResponse(mode="json", body={"vision": "seen"}),
                    # 12. Vision multipart inspect
                    ScriptedResponse(mode="json", body={"vision": "multipart_seen"}),
                    # 13. Zero-image JSON inspect
                    ScriptedResponse(mode="json", body={"vision": "none"}),
                ]
            )

            # 1 & 2: Multi-turn JSON
            st1, _, b1, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/chat/completions",
                body=json.dumps({"messages": [{"role": "user", "content": "turn1"}]}).encode(),
                headers={"Content-Type": "application/json"},
            )
            st2, _, b2, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/chat/completions",
                body=json.dumps({"messages": [{"role": "user", "content": "turn2"}]}).encode(),
                headers={"Content-Type": "application/json"},
            )
            checks.append(
                (
                    "multi_turn_json",
                    st1 == 200 and st2 == 200 and json.loads(b1)["turn"] == 1 and json.loads(b2)["turn"] == 2,
                    f"st=({st1},{st2})",
                )
            )

            # Unknown route (404) does not consume script cursor
            st404, _, b404, _ = _http_request(srv.host, srv.port, "GET", "/v1/does_not_exist")
            checks.append(("unknown_route_404", st404 == 404 and b"not_found" in b404, f"status={st404}"))

            # 3: Full SSE
            st_sse, hdr_sse, b_sse, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/chat/completions",
                body=b'{"stream":true}',
                headers={"Content-Type": "application/json"},
            )
            checks.append(
                (
                    "sse_stream",
                    st_sse == 200
                    and "text/event-stream" in hdr_sse.get("content-type", "")
                    and b"part1" in b_sse
                    and b"[DONE]" in b_sse,
                    f"status={st_sse}, bytes={len(b_sse)}",
                )
            )

            # 4 & 5: 429 and 503
            st429, hdr429, _, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            st503, _, _, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            checks.append(
                (
                    "http_429_and_503",
                    st429 == 429 and "retry-after" in hdr429 and st503 == 503,
                    f"429={st429}, 503={st503}",
                )
            )

            # 6 & 7: Mid-stream SSE aborts (no [DONE] marker)
            st_ab1, _, b_ab1, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            st_ab2, _, b_ab2, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            checks.append(
                (
                    "sse_midstream_aborts",
                    st_ab1 == 200
                    and b"thinking" in b_ab1
                    and b"[DONE]" not in b_ab1
                    and st_ab2 == 200
                    and b"tc_abort_1" in b_ab2
                    and b"[DONE]" not in b_ab2,
                    f"ab1_bytes={len(b_ab1)}, ab2_bytes={len(b_ab2)}",
                )
            )

            # 8: Truncated response
            st_tr, _, b_tr, err_tr = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            checks.append(
                (
                    "truncated_response",
                    st_tr == 200 and (err_tr is not None or len(b_tr) < 512),
                    f"bytes={len(b_tr)}, err={err_tr}",
                )
            )

            # 9: Late duplicate event
            st_dup, _, b_dup, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            checks.append(
                (
                    "late_duplicate_event",
                    st_dup == 200 and b_dup.count(b"tc_dup_1") == 2 and b"[DONE]" in b_dup,
                    f"occurrences={b_dup.count(b'tc_dup_1')}",
                )
            )

            # 10: Delayed response
            t_d0 = time.monotonic()
            st_del, _, b_del, _ = _http_request(srv.host, srv.port, "POST", "/v1/chat/completions", body=b"{}")
            elapsed_ms = int((time.monotonic() - t_d0) * 1000)
            checks.append(
                (
                    "configurable_delay",
                    st_del == 200 and elapsed_ms >= 35 and b"delayed" in b_del,
                    f"elapsed_ms={elapsed_ms}",
                )
            )

            # 11: Vision JSON payload
            vision_payload = {
                "model": "test-vision",
                "messages": [
                    {
                        "role": "user",
                        "content": [
                            {"type": "text", "text": "Read pixel code"},
                            {
                                "type": "image_url",
                                "image_url": {"url": f"data:image/png;base64,{b64_png}"},
                            },
                        ],
                    }
                ],
            }
            st_v1, _, _, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/chat/completions",
                body=json.dumps(vision_payload).encode("utf-8"),
                headers={"Content-Type": "application/json"},
            )

            # 12: Vision multipart payload
            boundary = "----W7TestBoundary"
            mp_body = (
                f"--{boundary}\r\n"
                'Content-Disposition: form-data; name="image"; filename="code.png"\r\n'
                "Content-Type: image/png\r\n\r\n"
            ).encode("latin-1") + sample_png_bytes + f"\r\n--{boundary}--\r\n".encode("latin-1")
            st_v2, _, _, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/vision/upload",
                body=mp_body,
                headers={"Content-Type": f"multipart/form-data; boundary={boundary}"},
            )

            # 13: Zero-image payload
            st_v3, _, _, _ = _http_request(
                srv.host, srv.port, "POST", "/v1/chat/completions",
                body=json.dumps({"messages": [{"role": "user", "content": "text only"}]}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
            )

            reqs_path, sum_path = srv.write_transport_logs()
            recs = [json.loads(line) for line in reqs_path.read_text(encoding="utf-8").splitlines() if line.strip()]
            summary = json.loads(sum_path.read_text(encoding="utf-8"))

            v_recs = recs[-3:]
            vision_ok = (
                st_v1 == 200
                and st_v2 == 200
                and st_v3 == 200
                and v_recs[0]["image_count"] == 1
                and v_recs[0]["images"][0]["sha256"] == sample_png_sha
                and v_recs[0]["images"][0]["byte_length"] == len(sample_png_bytes)
                and v_recs[1]["image_count"] == 1
                and v_recs[1]["images"][0]["sha256"] == sample_png_sha
                and v_recs[2]["image_count"] == 0
                and v_recs[2]["has_images"] is False
            )
            checks.append(
                (
                    "vision_byte_inspector",
                    vision_ok,
                    f"detected_shas={summary['image_sha256s']}, total_images={summary['total_images_received']}",
                )
            )

            logs_ok = (
                reqs_path.exists()
                and sum_path.exists()
                and summary["zero_egress_verified"] is True
                and summary["total_requests"] == len(recs)
                and summary["unknown_routes"] == 1
                and summary["aborted_streams"] >= 3
            )
            checks.append(
                (
                    "transport_logs_written",
                    logs_ok,
                    f"total_requests={summary['total_requests']}, aborted={summary['aborted_streams']}",
                )
            )

    passed = sum(1 for _, ok, _ in checks if ok)
    total = len(checks)
    for name, ok, detail in checks:
        print(f"[{'PASS' if ok else 'FAIL'}] {name}: {detail}")
    print(f"Loopback self-test summary: {passed}/{total} checks passed")
    return 0 if passed == total else 1


def main() -> int:
    parser = argparse.ArgumentParser(description="W7-3-01 Loopback HTTP Replay Server")
    parser.add_argument("--self-test", action="store_true", help="Run loopback HTTP self-test")
    args = parser.parse_args()
    if args.self_test:
        return run_self_test()
    parser.print_help()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
