#!/usr/bin/env python3
"""Unit tests for tools/bugreport_server/server.py."""

from __future__ import annotations

import gzip
import http.client
import json
import socket
import tempfile
import threading
import time
import unittest
from pathlib import Path

from tools.bugreport_server.server import BugreportHTTPServer, sanitize_filename


class BugreportServerTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmpdir = tempfile.TemporaryDirectory()
        self.out_dir = Path(self.tmpdir.name)
        self.server = BugreportHTTPServer(
            ("127.0.0.1", 0),
            out_dir=self.out_dir,
            token="secret-lan-token",
            max_bytes=64 * 1024,
            socket_timeout=2.0,
            quiet=True,
        )
        self.port = self.server.server_port
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)
        self.tmpdir.cleanup()

    def _conn(self) -> http.client.HTTPConnection:
        return http.client.HTTPConnection("127.0.0.1", self.port, timeout=3.0)

    def test_healthz(self) -> None:
        conn = self._conn()
        conn.request("GET", "/healthz")
        resp = conn.getresponse()
        body = json.loads(resp.read().decode("utf-8"))
        conn.close()
        self.assertEqual(resp.status, 200)
        self.assertEqual(body, {"ok": True})

    def test_valid_gzip_upload_and_atomic_save(self) -> None:
        payload = gzip.compress(b"hello os01 bugreport archive")
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=payload,
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": str(len(payload)),
                "X-Bugreport-Token": "secret-lan-token",
                "X-Bugreport-Filename": "bugreport-qemu-1234.tar.gz",
            },
        )
        resp = conn.getresponse()
        body = json.loads(resp.read().decode("utf-8"))
        conn.close()

        self.assertEqual(resp.status, 201)
        self.assertTrue(body["ok"])
        self.assertEqual(body["bytes"], len(payload))
        saved = self.out_dir / body["saved_as"]
        self.assertTrue(saved.is_file())
        self.assertEqual(saved.read_bytes(), payload)
        # Ensure zero leftover .part files
        self.assertEqual([p.name for p in self.out_dir.iterdir()], [saved.name])

    def test_invalid_token_returns_401(self) -> None:
        payload = gzip.compress(b"abc")
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=payload,
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": str(len(payload)),
                "X-Bugreport-Token": "wrong",
            },
        )
        resp = conn.getresponse()
        resp.read()
        conn.close()
        self.assertEqual(resp.status, 401)
        self.assertEqual(list(self.out_dir.iterdir()), [])

    def test_missing_content_length_returns_411(self) -> None:
        with socket.create_connection(("127.0.0.1", self.port), timeout=2.0) as s:
            req = (
                b"POST /api/v1/reports HTTP/1.1\r\n"
                b"Host: 127.0.0.1\r\n"
                b"X-Bugreport-Token: secret-lan-token\r\n"
                b"\r\n"
            )
            s.sendall(req)
            raw = s.recv(4096)
        self.assertTrue(raw.startswith(b"HTTP/1.1 411"))

    def test_oversized_payload_returns_413(self) -> None:
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=b"",
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": str(128 * 1024),
                "X-Bugreport-Token": "secret-lan-token",
            },
        )
        resp = conn.getresponse()
        resp.read()
        conn.close()
        self.assertEqual(resp.status, 413)

    def test_zero_and_bad_gzip_and_truncated_return_400(self) -> None:
        # Zero Content-Length
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=b"",
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": "0",
                "X-Bugreport-Token": "secret-lan-token",
            },
        )
        resp = conn.getresponse()
        resp.read()
        conn.close()
        self.assertEqual(resp.status, 400)

        # Invalid gzip magic
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=b"not-a-gzip-file",
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": "15",
                "X-Bugreport-Token": "secret-lan-token",
            },
        )
        resp = conn.getresponse()
        resp.read()
        conn.close()
        self.assertEqual(resp.status, 400)
        self.assertEqual(list(self.out_dir.iterdir()), [])

        # Truncated upload
        with socket.create_connection(("127.0.0.1", self.port), timeout=2.0) as s:
            req = (
                b"POST /api/v1/reports HTTP/1.1\r\n"
                b"Host: 127.0.0.1\r\n"
                b"Content-Type: application/gzip\r\n"
                b"Content-Length: 100\r\n"
                b"X-Bugreport-Token: secret-lan-token\r\n"
                b"\r\n"
                b"\x1f\x8bpartial"
            )
            s.sendall(req)
            s.shutdown(socket.SHUT_WR)
            raw = s.recv(4096)
        self.assertTrue(raw.startswith(b"HTTP/1.1 400"))
        self.assertEqual(list(self.out_dir.iterdir()), [])

    def test_path_traversal_sanitized(self) -> None:
        self.assertEqual(sanitize_filename("../../etc/passwd"), "passwd")
        self.assertEqual(sanitize_filename("..\\..\\evil.tar.gz"), "evil.tar.gz")
        self.assertEqual(sanitize_filename("..."), "bugreport.tar.gz")

        payload = gzip.compress(b"safe")
        conn = self._conn()
        conn.request(
            "POST",
            "/api/v1/reports",
            body=payload,
            headers={
                "Content-Type": "application/gzip",
                "Content-Length": str(len(payload)),
                "X-Bugreport-Token": "secret-lan-token",
                "X-Bugreport-Filename": "../../etc/passwd",
            },
        )
        resp = conn.getresponse()
        body = json.loads(resp.read().decode("utf-8"))
        conn.close()
        self.assertEqual(resp.status, 201)
        saved = (self.out_dir / body["saved_as"]).resolve()
        self.assertEqual(saved.parent, self.out_dir.resolve())
        self.assertNotIn("..", body["saved_as"])

    def test_concurrent_slow_upload_does_not_block_healthz(self) -> None:
        slow = socket.create_connection(("127.0.0.1", self.port), timeout=3.0)
        try:
            slow.sendall(
                b"POST /api/v1/reports HTTP/1.1\r\n"
                b"Host: 127.0.0.1\r\n"
                b"Content-Type: application/gzip\r\n"
                b"Content-Length: 1024\r\n"
                b"X-Bugreport-Token: secret-lan-token\r\n"
                b"\r\n"
                b"\x1f\x8b"
            )
            t0 = time.monotonic()
            conn = self._conn()
            conn.request("GET", "/healthz")
            resp = conn.getresponse()
            resp.read()
            conn.close()
            elapsed = time.monotonic() - t0
            self.assertEqual(resp.status, 200)
            self.assertLess(elapsed, 0.5)
        finally:
            slow.close()


if __name__ == "__main__":
    unittest.main()
