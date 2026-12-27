#!/usr/bin/env python3
"""Host-side TLS 1.2/HTTP fixture for CURL-5/CURL-6 QEMU acceptance.

Generates a throwaway PKI with two test CAs and four server certificates
(trusted, second-CA, hostname-mismatch, expired), then serves them on
loopback ports reachable from the QEMU guest as 10.0.2.2.  Request paths
are recorded per endpoint as host-side evidence.
"""

from __future__ import annotations

import datetime
import http.server
import shutil
import socket
import socketserver
import ssl
import subprocess
import threading
from dataclasses import dataclass
from pathlib import Path

HTTP_PAYLOAD = b"OS01 curl HTTP payload\n"
HTTPS_PAYLOAD = b"OS01 curl HTTPS payload\n"

SERVER_NAMES = ("ready", "http", "trusted", "cacert", "unknown_ca", "hostname_mismatch", "expired")


@dataclass(frozen=True)
class PkiPaths:
    ca1_pem: Path
    ca2_pem: Path
    certs: dict[str, tuple[Path, Path]]


def _openssl(args: list[str]) -> None:
    completed = subprocess.run(
        ["openssl", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    if completed.returncode != 0:
        raise RuntimeError(
            f"openssl {' '.join(args)} failed: {completed.stderr.strip()}"
        )


def _cert_date(dt: datetime.datetime) -> str:
    return dt.strftime("%y%m%d%H%M%SZ")


def _issue_leaf(
    pki_dir: Path,
    name: str,
    ca: str,
    san: str,
    *,
    not_before: datetime.datetime,
    not_after: datetime.datetime,
) -> tuple[Path, Path]:
    key = pki_dir / f"{name}.key"
    csr = pki_dir / f"{name}.csr"
    crt = pki_dir / f"{name}.crt"
    ext = pki_dir / f"{name}.ext"
    cn = san.split(",", 1)[0].split(":", 1)[-1]
    _openssl(
        [
            "req",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(key),
            "-out",
            str(csr),
            "-subj",
            f"/CN={cn}",
        ]
    )
    ext.write_text(
        "basicConstraints=CA:FALSE\n"
        "keyUsage=digitalSignature,keyEncipherment\n"
        "extendedKeyUsage=serverAuth\n"
        f"subjectAltName={san}\n",
        encoding="utf-8",
    )
    newcerts = pki_dir / f"newcerts-{ca}"
    newcerts.mkdir(exist_ok=True)
    index = pki_dir / f"index-{ca}.txt"
    index.touch(exist_ok=True)
    serial = pki_dir / f"serial-{ca}"
    if not serial.exists():
        serial.write_text("1000\n", encoding="ascii")
    config = pki_dir / f"ca-{ca}.cnf"
    config.write_text(
        "[ca]\n"
        "default_ca = CA_default\n"
        "[CA_default]\n"
        f"dir = {pki_dir}\n"
        f"database = {index}\n"
        f"serial = {serial}\n"
        f"new_certs_dir = {newcerts}\n"
        f"certificate = {pki_dir / f'{ca}.crt'}\n"
        f"private_key = {pki_dir / f'{ca}.key'}\n"
        "default_md = sha256\n"
        "default_days = 30\n"
        "policy = policy_any\n"
        "unique_subject = no\n"
        "[policy_any]\n"
        "commonName = supplied\n",
        encoding="utf-8",
    )
    _openssl(
        [
            "ca",
            "-batch",
            "-notext",
            "-config",
            str(config),
            "-in",
            str(csr),
            "-out",
            str(crt),
            "-startdate",
            _cert_date(not_before),
            "-enddate",
            _cert_date(not_after),
            "-extfile",
            str(ext),
        ]
    )
    return crt, key


def generate_pki(pki_dir: Path) -> PkiPaths:
    """Generate the CURL-5/6 test PKI inside pki_dir."""
    pki_dir.mkdir(parents=True, exist_ok=True)
    for ca, cn in (("ca1", "OS01 Test CA One"), ("ca2", "OS01 Test CA Two")):
        _openssl(
            [
                "req",
                "-x509",
                "-newkey",
                "rsa:2048",
                "-nodes",
                "-keyout",
                str(pki_dir / f"{ca}.key"),
                "-out",
                str(pki_dir / f"{ca}.crt"),
                "-days",
                "30",
                "-subj",
                f"/CN={cn}",
                "-addext",
                "basicConstraints=critical,CA:TRUE",
                "-addext",
                "keyUsage=critical,keyCertSign,cRLSign",
            ]
        )
    now = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0)
    valid_from = now - datetime.timedelta(days=1)
    valid_until = now + datetime.timedelta(days=30)
    expired_from = datetime.datetime(2025, 1, 1, tzinfo=datetime.timezone.utc)
    expired_until = datetime.datetime(2025, 1, 2, tzinfo=datetime.timezone.utc)
    certs: dict[str, tuple[Path, Path]] = {}
    specs = (
        ("trusted", "ca1", "DNS:web.os01.test,IP:10.0.2.2", valid_from, valid_until),
        ("cacert", "ca2", "DNS:web2.os01.test,IP:10.0.2.2", valid_from, valid_until),
        (
            "hostname_mismatch",
            "ca1",
            "DNS:wrong.os01.test",
            valid_from,
            valid_until,
        ),
        ("expired", "ca1", "DNS:expired.os01.test", expired_from, expired_until),
    )
    for name, ca, san, nb, na in specs:
        certs[name] = _issue_leaf(pki_dir, name, ca, san, not_before=nb, not_after=na)
    return PkiPaths(
        ca1_pem=pki_dir / "ca1.crt",
        ca2_pem=pki_dir / "ca2.crt",
        certs=certs,
    )


class _Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def handle_error(self, request, client_address):  # noqa: N802
        # Negative TLS tests abort handshakes; that is expected evidence,
        # not a fixture failure.
        pass


class _Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):  # noqa: N802
        self.server.requests.append(self.path)
        if self.path == "/health":
            body = b"ok\n"
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/payload")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path != "/payload":
            self.send_error(404)
            return
        body = self.server.payload
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):  # noqa: A002
        pass


class CurlTlsFixtures:
    """Owns the throwaway PKI and the loopback HTTP/TLS servers."""

    def __init__(self, work_dir: Path) -> None:
        self.work_dir = Path(work_dir)
        self.pki: PkiPaths | None = None
        self.ports: dict[str, int] = {}
        self.requests: dict[str, list[str]] = {name: [] for name in SERVER_NAMES}
        self.errors: list[str] = []
        self.refused_port: int = 0
        self._servers: dict[str, _Server] = {}
        self._threads: list[threading.Thread] = []

    @property
    def ca1_pem(self) -> Path:
        if self.pki is None:
            raise RuntimeError("fixtures not started")
        return self.pki.ca1_pem

    @property
    def ca2_pem(self) -> Path:
        if self.pki is None:
            raise RuntimeError("fixtures not started")
        return self.pki.ca2_pem

    def _tls_context(self, cert: Path, key: Path) -> ssl.SSLContext:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("ECDHE-RSA-AES128-GCM-SHA256")
        ctx.load_cert_chain(str(cert), str(key))
        return ctx

    def _start_server(
        self, name: str, *, payload: bytes, cert_key: tuple[Path, Path] | None = None
    ) -> int:
        server = _Server(("127.0.0.1", 0), _Handler)
        server.requests = self.requests[name]
        server.payload = payload
        if cert_key is not None:
            cert, key = cert_key
            server.socket = self._tls_context(cert, key).wrap_socket(
                server.socket, server_side=True
            )
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self._servers[name] = server
        self._threads.append(thread)
        return int(server.server_address[1])

    def start(self) -> dict[str, int]:
        self.work_dir.mkdir(parents=True, exist_ok=True)
        pki_dir = self.work_dir / "pki"
        if pki_dir.exists():
            shutil.rmtree(pki_dir)
        self.pki = generate_pki(pki_dir)
        self.ports = {}
        self.ports["ready"] = self._start_server(
            "ready", payload=HTTP_PAYLOAD
        )
        self.ports["http"] = self._start_server("http", payload=HTTP_PAYLOAD)
        names = {
            "trusted": "trusted",
            "cacert": "cacert",
            "unknown_ca": "cacert",
            "hostname_mismatch": "hostname_mismatch",
            "expired": "expired",
        }
        for server_name, cert_name in names.items():
            self.ports[server_name] = self._start_server(
                server_name,
                payload=HTTPS_PAYLOAD,
                cert_key=self.pki.certs[cert_name],
            )
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        probe.bind(("127.0.0.1", 0))
        self.refused_port = int(probe.getsockname()[1])
        probe.close()
        return dict(self.ports)

    def expect_shutdown(self) -> None:
        pass

    def join(self, timeout: float = 10.0) -> None:
        for thread in self._threads:
            thread.join(timeout=timeout)

    def close(self) -> None:
        for server in self._servers.values():
            try:
                server.shutdown()
                server.server_close()
            except OSError:
                pass
        self._servers.clear()
        for thread in self._threads:
            thread.join(timeout=2)
        self._threads.clear()
