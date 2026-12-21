#!/usr/bin/env python3
"""Minimal LAN-only HTTP receiver for OS01 bugreport diagnostic archives.

Phase 1 scope:
- Zero third-party dependencies (Python 3 standard library only).
- No Web UI and no database/indexing layer.
- Accepts POST /api/v1/reports and atomically stores uploaded archives in --out-dir.
- Exposes GET /healthz for readiness checks.
"""

from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

CHUNK_SIZE = 64 * 1024
DEFAULT_MAX_MB = 16
DEFAULT_TIMEOUT = 30.0
SAFE_NAME_RE = re.compile(r"[^A-Za-z0-9._-]+")
SAFE_IP_RE = re.compile(r"[^A-Za-z0-9._-]+")


def sanitize_filename(raw_name: str | None, default_name: str = "bugreport.tar.gz") -> str:
    if not raw_name:
        return default_name
    base = os.path.basename(raw_name.strip().replace("\\", "/"))
    cleaned = SAFE_NAME_RE.sub("_", base).lstrip(".")
    if not cleaned:
        return default_name
    return cleaned[:96]


def sanitize_ip(raw_ip: str | None) -> str:
    if not raw_ip:
        return "unknown"
    cleaned = SAFE_IP_RE.sub("_", raw_ip.strip()).strip("_")
    return cleaned[:48] or "unknown"


class BugreportHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(
        self,
        server_address: tuple[str, int],
        out_dir: Path,
        token: str | None = None,
        max_bytes: int = DEFAULT_MAX_MB * 1024 * 1024,
        socket_timeout: float = DEFAULT_TIMEOUT,
        quiet: bool = False,
    ) -> None:
        self.out_dir = out_dir
        self.token = token if token else None
        self.max_bytes = max_bytes
        self.socket_timeout = socket_timeout
        self.quiet = quiet
        self.name_lock = threading.Lock()
        super().__init__(server_address, BugreportRequestHandler)

    def reserve_final_path(self, client_ip: str, raw_filename: str | None) -> Path:
        ts = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
        ip_part = sanitize_ip(client_ip)
        safe_name = sanitize_filename(raw_filename)
        base = f"{ts}_{ip_part}_{safe_name}"
        with self.name_lock:
            self.out_dir.mkdir(parents=True, exist_ok=True)
            candidate = self.out_dir / base
            idx = 1
            while True:
                try:
                    fd = os.open(candidate, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
                except FileExistsError:
                    candidate = self.out_dir / f"{ts}_{ip_part}_{idx}_{safe_name}"
                    idx += 1
                    continue
                os.close(fd)
                return candidate


class BugreportRequestHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: BugreportHTTPServer  # type: ignore[assignment]

    def setup(self) -> None:
        super().setup()
        self.connection.settimeout(self.server.socket_timeout)

    def log_message(self, fmt: str, *args: object) -> None:
        if not self.server.quiet:
            sys.stdout.write(
                f"[{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}] "
                f"{self.client_address[0]} {fmt % args}\n"
            )
            sys.stdout.flush()

    def _send_json(self, status: int, payload: dict[str, object]) -> None:
        body = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self) -> None:
        path = self.path.split("?", 1)[0]
        if path == "/healthz":
            self._send_json(200, {"ok": True})
            return
        self._send_json(404, {"ok": False, "error": "not found"})

    def do_POST(self) -> None:
        path = self.path.split("?", 1)[0]
        if path != "/api/v1/reports":
            self._send_json(404, {"ok": False, "error": "not found"})
            return

        if self.server.token is not None:
            got = self.headers.get("X-Bugreport-Token", "")
            if not hmac.compare_digest(got, self.server.token):
                self._send_json(401, {"ok": False, "error": "unauthorized"})
                return

        raw_len = self.headers.get("Content-Length")
        if raw_len is None:
            self._send_json(411, {"ok": False, "error": "missing Content-Length"})
            return
        try:
            content_length = int(raw_len.strip())
        except ValueError:
            self._send_json(400, {"ok": False, "error": "invalid Content-Length"})
            return
        if content_length <= 0:
            self._send_json(400, {"ok": False, "error": "empty payload"})
            return
        if content_length > self.server.max_bytes:
            self._send_json(
                413,
                {"ok": False, "error": f"payload exceeds {self.server.max_bytes} bytes"},
            )
            return

        content_type = (self.headers.get("Content-Type") or "").split(";", 1)[0].strip().lower()
        raw_filename = self.headers.get("X-Bugreport-Filename")
        client_ip = self.client_address[0]
        final_path = self.server.reserve_final_path(client_ip, raw_filename)
        part_name = f".{final_path.name}.part.{os.getpid()}.{threading.get_ident()}"
        part_path = self.server.out_dir / part_name

        received = 0
        magic = bytearray()
        try:
            self.server.out_dir.mkdir(parents=True, exist_ok=True)
            with open(part_path, "wb") as fp:
                remaining = content_length
                while remaining > 0:
                    chunk = self.rfile.read(min(CHUNK_SIZE, remaining))
                    if not chunk:
                        raise EOFError("truncated upload body")
                    if len(magic) < 4:
                        magic.extend(chunk[: 4 - len(magic)])
                    fp.write(chunk)
                    received += len(chunk)
                    remaining -= len(chunk)

                if content_type == "application/gzip" and bytes(magic[:2]) != b"\x1f\x8b":
                    raise ValueError("invalid gzip magic")

                fp.flush()
                os.fsync(fp.fileno())

            os.replace(part_path, final_path)
        except socket.timeout:
            self._unlink_quietly(part_path)
            self._unlink_quietly(final_path)
            self._send_json(408, {"ok": False, "error": "upload timeout"})
            return
        except (EOFError, ValueError) as exc:
            self._unlink_quietly(part_path)
            self._unlink_quietly(final_path)
            self._send_json(400, {"ok": False, "error": str(exc)})
            return
        except OSError as exc:
            self._unlink_quietly(part_path)
            self._unlink_quietly(final_path)
            self._send_json(500, {"ok": False, "error": f"storage error: {exc}"})
            return

        if not self.server.quiet:
            sys.stdout.write(
                f"[{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}] "
                f"saved {final_path.name} ({received} bytes) from {client_ip}\n"
            )
            sys.stdout.flush()

        self._send_json(201, {"ok": True, "saved_as": final_path.name, "bytes": received})

    def do_PUT(self) -> None:
        self._send_json(405, {"ok": False, "error": "method not allowed"})

    def do_DELETE(self) -> None:
        self._send_json(405, {"ok": False, "error": "method not allowed"})

    @staticmethod
    def _unlink_quietly(path: Path) -> None:
        try:
            path.unlink()
        except OSError:
            pass


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Minimal LAN-only HTTP receiver for OS01 bugreport archives."
    )
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=8088, help="Listen port (default: 8088)")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("./bugreports"),
        help="Directory to store received archives (default: ./bugreports)",
    )
    parser.add_argument("--token", default=None, help="Optional shared X-Bugreport-Token")
    parser.add_argument(
        "--max-mb",
        type=int,
        default=DEFAULT_MAX_MB,
        help=f"Maximum upload size in MiB (default: {DEFAULT_MAX_MB})",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=DEFAULT_TIMEOUT,
        help=f"Per-connection socket timeout in seconds (default: {DEFAULT_TIMEOUT})",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.max_mb <= 0:
        sys.stderr.write("error: --max-mb must be > 0\n")
        return 2
    if args.timeout <= 0:
        sys.stderr.write("error: --timeout must be > 0\n")
        return 2

    args.out_dir.mkdir(parents=True, exist_ok=True)
    server = BugreportHTTPServer(
        (args.host, args.port),
        out_dir=args.out_dir,
        token=args.token,
        max_bytes=args.max_mb * 1024 * 1024,
        socket_timeout=args.timeout,
    )
    sys.stdout.write(
        f"OS01 bugreport LAN receiver listening on http://{args.host}:{server.server_port} "
        f"(out-dir={args.out_dir.resolve()}, max={args.max_mb} MiB, unencrypted HTTP — LAN use only)\n"
    )
    sys.stdout.flush()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
