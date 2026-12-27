#!/usr/bin/env python3
"""Harness tests for the CURL-5/CURL-6 TLS fixture, validator, and injection."""

from __future__ import annotations

import ssl
import socket
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

TEST_MANIFEST = {
    "id": "test_curl_tls",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.curl_tls.unit", "net.tls.curl_https"],
}

from qemutests.curl_tls_service import (  # noqa: E402
    HTTP_PAYLOAD,
    HTTPS_PAYLOAD,
    CurlTlsFixtures,
)
from qemutests.curl_tls_e2e import (  # noqa: E402
    inject_ext2_files,
    validate_evidence,
    validate_version,
)


def _ssl_context(ca_file: Path, *, server_hostname: str | None = None):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_verify_locations(cafile=str(ca_file))
    return ctx


def _https_get(port: int, ca_file: Path, server_hostname: str) -> tuple[bool, bytes | str]:
    ctx = _ssl_context(ca_file)
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
            with ctx.wrap_socket(raw, server_hostname=server_hostname) as tls:
                tls.sendall(b"GET /payload HTTP/1.1\r\nHost: web.os01.test\r\nConnection: close\r\n\r\n")
                chunks = []
                while True:
                    data = tls.recv(4096)
                    if not data:
                        break
                    chunks.append(data)
                return True, b"".join(chunks)
    except (ssl.SSLError, OSError) as exc:
        return False, str(exc)


class FixtureTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="os01-curl-tls-")
        self.fixtures = CurlTlsFixtures(Path(self.tmp.name))
        self.ports = self.fixtures.start()

    def tearDown(self):
        self.fixtures.close()
        self.tmp.cleanup()

    def test_ca_files_exist(self):
        self.assertTrue(self.fixtures.ca1_pem.is_file())
        self.assertTrue(self.fixtures.ca2_pem.is_file())
        self.assertIn("BEGIN CERTIFICATE", self.fixtures.ca1_pem.read_text())

    def test_trusted_cert_succeeds_with_default_ca(self):
        ok, data = _https_get(
            self.ports["trusted"], self.fixtures.ca1_pem, "web.os01.test"
        )
        self.assertTrue(ok, data)
        self.assertIn(HTTPS_PAYLOAD, data)
        self.assertEqual(self.fixtures.requests["trusted"], ["/payload"])

    def test_cacert_succeeds_with_second_ca(self):
        ok, data = _https_get(
            self.ports["cacert"], self.fixtures.ca2_pem, "web2.os01.test"
        )
        self.assertTrue(ok, data)
        self.assertIn(HTTPS_PAYLOAD, data)

    def test_unknown_ca_fails(self):
        ok, data = _https_get(
            self.ports["unknown_ca"], self.fixtures.ca1_pem, "web2.os01.test"
        )
        self.assertFalse(ok, data)
        self.assertEqual(self.fixtures.requests["unknown_ca"], [])

    def test_hostname_mismatch_fails(self):
        ok, data = _https_get(
            self.ports["hostname_mismatch"], self.fixtures.ca1_pem, "other.os01.test"
        )
        self.assertFalse(ok, data)
        self.assertEqual(self.fixtures.requests["hostname_mismatch"], [])

    def test_expired_cert_fails(self):
        ok, data = _https_get(
            self.ports["expired"], self.fixtures.ca1_pem, "expired.os01.test"
        )
        self.assertFalse(ok, data)
        self.assertEqual(self.fixtures.requests["expired"], [])

    def test_http_payload_and_redirect(self):
        import urllib.request

        with urllib.request.urlopen(
            f"http://127.0.0.1:{self.ports['http']}/payload", timeout=5
        ) as resp:
            self.assertEqual(resp.read(), HTTP_PAYLOAD)
        with urllib.request.urlopen(
            f"http://127.0.0.1:{self.ports['http']}/redirect", timeout=5
        ) as resp:
            self.assertEqual(resp.read(), HTTP_PAYLOAD)
        self.assertEqual(
            self.fixtures.requests["http"], ["/payload", "/redirect", "/payload"]
        )


def _good_steps() -> dict[str, tuple[int, str]]:
    return {
        "version": (
            0,
            "curl 8.24.0 (x86_64-unknown-linux-gnu) libcurl/8.24.0 mbedTLS/3.6.2\n"
            "Protocols: http https\nFeatures: HTTPS-proxy Largefile SSL threadsafe\n",
        ),
        "http_payload": (0, HTTP_PAYLOAD.decode()),
        "http_redirect": (0, HTTP_PAYLOAD.decode()),
        "http_refused": (7, "curl: (7) Failed to connect\n"),
        "https_default": (0, HTTPS_PAYLOAD.decode()),
        "https_cacert": (0, HTTPS_PAYLOAD.decode()),
        "https_unknown_ca": (
            60,
            "curl: (60) mbedTLS: The certificate is not correctly signed by the trusted CA\n",
        ),
        "https_hostname_mismatch": (
            60,
            "curl: (60) mbedTLS: The certificate Common Name (CN) does not match with the expected CN\n",
        ),
        "https_expired": (
            60,
            "curl: (60) mbedTLS: The certificate validity has expired\n",
        ),
        "probe_trusted": (
            0,
            "PASS rtc={now} ca=1 psa=0 cipher=TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256 bytes=137\n",
        ),
        "probe_cacert": (
            0,
            "PASS rtc={now} ca=1 psa=0 cipher=TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256 bytes=137\n",
        ),
        "probe_unknown_ca": (
            1,
            "FAIL handshake=-0x2700 flags=0x00000008 rtc={now} ca=1 psa=0\n",
        ),
        "probe_hostname_mismatch": (
            1,
            "FAIL handshake=-0x2700 flags=0x00000004 rtc={now} ca=1 psa=0\n",
        ),
    }


def _good_requests() -> dict[str, list[str]]:
    return {
        "ready": ["/health"],
        "http": ["/payload", "/redirect", "/payload"],
        "trusted": ["/payload", "/payload"],
        "cacert": ["/payload", "/payload"],
        "unknown_ca": [],
        "hostname_mismatch": [],
        "expired": [],
    }


class ValidatorTests(unittest.TestCase):
    def test_good_evidence_passes(self):
        now = 1_800_000_000
        steps = _good_steps()
        for key, (rc, out) in list(steps.items()):
            if "{now}" in out:
                steps[key] = (rc, out.format(now=now))
        self.assertEqual(
            validate_evidence(steps, _good_requests(), host_now=now, arch="x86_64"),
            [],
        )

    def test_version_requires_https_and_mbedtls(self):
        bad = "curl 8.24.0 (x86_64-unknown-linux-gnu) libcurl/8.24.0\nProtocols: http\nFeatures: Largefile\n"
        errors = validate_version(bad, "x86_64")
        self.assertTrue(any("mbedTLS" in e or "mbedtls" in e for e in errors))
        self.assertTrue(any("https" in e for e in errors))
        self.assertTrue(any("SSL" in e for e in errors))

    def test_version_requires_target_arch(self):
        _, out = _good_steps()["version"]
        self.assertTrue(any("aarch64" in e for e in validate_version(out, "aarch64")))

    def test_bad_negative_rc_fails(self):
        steps = _good_steps()
        steps["https_expired"] = (0, HTTPS_PAYLOAD.decode())
        errors = validate_evidence(steps, _good_requests(), host_now=1_800_000_000, arch="x86_64")
        self.assertTrue(any("https_expired" in e for e in errors), errors)

    def test_bad_probe_flags_fail(self):
        steps = _good_steps()
        rc, out = steps["probe_hostname_mismatch"]
        steps["probe_hostname_mismatch"] = (rc, out.replace("0x00000004", "0x00000008"))
        errors = validate_evidence(steps, _good_requests(), host_now=1_800_000_000, arch="x86_64")
        self.assertTrue(any("probe_hostname_mismatch" in e for e in errors), errors)

    def test_bad_rtc_fails(self):
        steps = _good_steps()
        for key, (rc, out) in list(steps.items()):
            if "{now}" in out:
                steps[key] = (rc, out.replace("{now}", "1400000000"))
        errors = validate_evidence(steps, _good_requests(), host_now=1_800_000_000, arch="x86_64")
        self.assertTrue(any("rtc" in e.lower() for e in errors), errors)

    def test_forbidden_host_request_fails(self):
        requests = _good_requests()
        requests["unknown_ca"] = ["/payload"]
        steps = _good_steps()
        for key, (rc, out) in list(steps.items()):
            if "{now}" in out:
                steps[key] = (rc, out.format(now=1_800_000_000))
        errors = validate_evidence(steps, requests, host_now=1_800_000_000, arch="x86_64")
        self.assertTrue(any("unknown_ca" in e for e in errors), errors)

    def test_missing_step_fails(self):
        steps = _good_steps()
        del steps["probe_trusted"]
        errors = validate_evidence(steps, _good_requests(), host_now=1_800_000_000, arch="x86_64")
        self.assertTrue(any("probe_trusted" in e for e in errors), errors)


class InjectExt2Tests(unittest.TestCase):
    def test_inject_files_and_append(self):
        from qemutests.harness.disk_inspect import find_e2fsprogs_tool

        mke2fs = find_e2fsprogs_tool("mke2fs")
        debugfs = find_e2fsprogs_tool("debugfs")
        with tempfile.TemporaryDirectory(prefix="os01-ext2-") as td:
            td = Path(td)
            root = td / "root"
            (root / "etc" / "ssl" / "certs").mkdir(parents=True)
            (root / "etc" / "ssl" / "certs" / "ca-certificates.crt").write_bytes(b"OLD-CA\n")
            image = td / "slice.ext2"
            subprocess.run(
                [mke2fs, "-q", "-t", "ext2", "-b", "1024", "-d", str(root), str(image), "2048"],
                check=True,
            )
            inject_ext2_files(
                image,
                {
                    "/bin/test_curl_tls": (b"#!/bin/sh\necho hi\n", 0o755),
                    "/etc/curl-test/ca1.pem": (b"CA-ONE\n", 0o644),
                },
                append={"/etc/ssl/certs/ca-certificates.crt": b"NEW-CA\n"},
            )
            for guest_path, expected in (
                ("/etc/ssl/certs/ca-certificates.crt", b"OLD-CA\nNEW-CA\n"),
                ("/etc/curl-test/ca1.pem", b"CA-ONE\n"),
                ("/bin/test_curl_tls", b"#!/bin/sh\necho hi\n"),
            ):
                out = td / (guest_path.replace("/", "_") or "out")
                subprocess.run(
                    [debugfs, "-R", f"dump {guest_path} {out}", str(image)],
                    check=True,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                self.assertEqual(out.read_bytes(), expected, guest_path)
            stat = subprocess.run(
                [debugfs, "-R", "stat /bin/test_curl_tls", str(image)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout
            self.assertIn("Mode:  0755", stat)


if __name__ == "__main__":
    unittest.main()
