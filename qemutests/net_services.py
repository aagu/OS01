"""Deterministic host-side network services for OS01 QEMU E2E tests.

Shared by both x86_64 (`qemutests/run_test.py`) and aarch64
(`qemutests/aarch64_network_e2e.py`) runners. Endpoints bind on
127.0.0.1 and are reachable from QEMU SLIRP guests as 10.0.2.2:

  * UDP 10001 — echo server (`test_udp`)
  * TCP 10002 — echo server with optional `OS01_TCP_ECHO_DELAY_MS` (`test_tcp`)
  * TCP 10003 — half-close confirmation (`test_shutdown`)
  * TCP 10004 — coordination server (`test_sock_eintr`, `test_sock_masked`)
  * TCP 18080 — HTTP `/payload` (`test_wget`)
  * TCP 18081 — stalled HTTP server (`test_wget_stalled`)
  * TCP 18443 — HTTPS `/payload` (`test_wget_https`, x86_64 only; opt-in
    through ``NetworkServices(enable_https=True)``)
"""

import http.server
import os
import shutil
import socket
import socketserver
import ssl
import subprocess
import tempfile
import threading
import time

HTTPS_PORT = 18443
HTTPS_PAYLOAD = b"OS01 HTTPS test\n"


class _EchoTCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        while True:
            data = self.request.recv(4096)
            if not data:
                return
            delay_ms = self.server.echo_delay_ms
            if delay_ms:
                time.sleep(delay_ms / 1000.0)
            self.request.sendall(data)


class _HalfCloseTCPHandler(socketserver.BaseRequestHandler):
    """Answers only AFTER the client half-closed its write side.

    The guest's shutdown case sends a request, calls shutdown(fd,
    SHUT_WR) and then waits for the answer.  This server therefore
    reads until the EOF that the half-close produces and only then
    sends the fixed confirmation: a response that arrives after the
    client's own SHUT_WR is exactly what proves the half-close worked
    and that the read side stayed open.

    The read deadline keeps a client that never half-closes from
    holding the handler (and its thread) forever.
    """

    CONFIRMATION = b"OS01-SHUTDOWN-OK\n"
    READ_DEADLINE_S = 10

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        try:
            while True:
                data = self.request.recv(4096)
                if not data:
                    break            # EOF: the client half-closed
        except (socket.timeout, OSError):
            # No EOF within the deadline: the client never half-closed.
            # Answer nothing, so the guest's read times out and the
            # case FAILs.
            return
        try:
            self.request.sendall(self.CONFIRMATION)
        except OSError:
            pass


class _PayloadHTTPHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        payload = b"OS01 network test\n"
        if self.path != "/payload":
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, format, *args):
        pass


class _HTTPSPayloadHandler(http.server.BaseHTTPRequestHandler):
    """`/payload` over TLS; records that this run's request arrived."""

    def do_GET(self):
        if self.path != "/payload":
            self.send_error(404)
            return
        self.server.requested_event.set()
        self.send_response(200)
        self.send_header("Content-Length", str(len(HTTPS_PAYLOAD)))
        self.end_headers()
        self.wfile.write(HTTPS_PAYLOAD)

    def log_message(self, format, *args):
        pass


class _CoordTCPHandler(socketserver.BaseRequestHandler):
    """Coordination endpoint for sock_eintr and sock_masked.

    Starts silent so a blocking read() can be interrupted by SIGALRM.
    Replies with COORD_REPLY only after receiving COORD_REQ_TOKEN or
    (after a short delay) COORD_DELAY_TOKEN.
    """

    REQ_TOKEN = b"OS01-COORD-REQ\n"
    DELAY_TOKEN = b"OS01-COORD-DELAY\n"
    REPLY = b"OS01-COORD-OK\n"
    READ_DEADLINE_S = 15

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        buf = b""
        try:
            while b"\n" not in buf:
                data = self.request.recv(1024)
                if not data:
                    return
                buf += data
        except (socket.timeout, OSError):
            return
        line = buf.split(b"\n", 1)[0] + b"\n"
        if line == self.DELAY_TOKEN:
            self.server.stop_event.wait(0.25)
        elif line != self.REQ_TOKEN:
            return
        try:
            self.request.sendall(self.REPLY)
        except OSError:
            pass


class _StalledHTTPHandler(socketserver.BaseRequestHandler):
    """Stalled HTTP server on 18081: records request, never sends headers or closes."""

    READ_DEADLINE_S = 15

    def handle(self):
        self.request.settimeout(self.READ_DEADLINE_S)
        buf = b""
        try:
            while b"\r\n\r\n" not in buf:
                data = self.request.recv(4096)
                if not data:
                    return
                buf += data
                if len(buf) > 16384:
                    break
        except (socket.timeout, OSError):
            return
        if b"\r\n\r\n" in buf:
            self.server.requested_event.set()
            self.server.stop_event.wait()


class _ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True


class NetworkServices:
    """Deterministic host endpoints reachable from QEMU as 10.0.2.2."""

    def __init__(self, enable_https=False):
        self.stop_event = threading.Event()
        self.stalled_http_requested = threading.Event()
        self.https_requested = threading.Event()
        self.enable_https = enable_https
        self.servers = []
        self.threads = []
        self.udp_socket = None
        self._tls_tmpdir = None
        self.tcp_echo_delay_ms = int(os.environ.get("OS01_TCP_ECHO_DELAY_MS", "0"))
        if self.tcp_echo_delay_ms < 0:
            raise ValueError("OS01_TCP_ECHO_DELAY_MS must be non-negative")

    def start(self):
        endpoints = [
            (10002, _EchoTCPHandler),
            (10003, _HalfCloseTCPHandler),
            (10004, _CoordTCPHandler),
            (18080, _PayloadHTTPHandler),
            (18081, _StalledHTTPHandler),
        ]
        for port, handler in endpoints:
            server = _ReusableTCPServer(("127.0.0.1", port), handler)
            server.stop_event = self.stop_event
            server.requested_event = self.stalled_http_requested
            if port == 10002:
                server.echo_delay_ms = self.tcp_echo_delay_ms
            else:
                server.echo_delay_ms = 0
            self.servers.append(server)
            server.daemon_threads = True
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            self.threads.append(thread)

        if self.enable_https:
            server = _ReusableTCPServer(("127.0.0.1", HTTPS_PORT),
                                        _HTTPSPayloadHandler)
            server.stop_event = self.stop_event
            server.requested_event = self.https_requested
            server.daemon_threads = True
            # BusyBox wget negotiates TLS 1.2 with this exact suite; the
            # certificate is self-signed and the guest passes
            # --no-check-certificate.
            server.socket = self._tls_context().wrap_socket(
                server.socket, server_side=True)
            self.servers.append(server)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            self.threads.append(thread)

        self.udp_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.udp_socket.bind(("127.0.0.1", 10001))
        self.udp_socket.settimeout(0.25)

        def udp_echo():
            while not self.stop_event.is_set():
                try:
                    data, peer = self.udp_socket.recvfrom(4096)
                    self.udp_socket.sendto(data, peer)
                except socket.timeout:
                    continue
                except OSError:
                    break

        thread = threading.Thread(target=udp_echo, daemon=True)
        thread.start()
        self.threads.append(thread)

    def _tls_context(self):
        """Temporary RSA-2048 self-signed cert, TLS 1.2 + AES128-GCM only."""
        tmpdir = tempfile.mkdtemp(prefix="os01-tls-")
        self._tls_tmpdir = tmpdir
        cert = os.path.join(tmpdir, "cert.pem")
        key = os.path.join(tmpdir, "key.pem")
        try:
            subprocess.run(
                ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                 "-days", "1", "-subj", "/CN=10.0.2.2",
                 "-keyout", key, "-out", cert],
                check=True, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        except (OSError, subprocess.CalledProcessError) as exc:
            raise RuntimeError(
                "HTTPS fixture needs the openssl CLI to mint a test cert"
            ) from exc
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("ECDHE-RSA-AES128-GCM-SHA256")
        ctx.load_cert_chain(cert, key)
        return ctx

    def connect_accept(self, port, timeout=5.0):
        return socket.create_connection(("127.0.0.1", port), timeout=timeout)

    def close(self):
        self.stop_event.set()
        if self.udp_socket:
            self.udp_socket.close()
        for server in self.servers:
            server.shutdown()
            server.server_close()
        for thread in self.threads:
            thread.join(timeout=2)
        if self._tls_tmpdir:
            shutil.rmtree(self._tls_tmpdir, ignore_errors=True)
            self._tls_tmpdir = None
