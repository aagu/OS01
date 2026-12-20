#!/usr/bin/env python3
"""Unit tests for tools/pkg/candidates_store.py."""

from __future__ import annotations

import datetime as dt
import gzip
import hashlib
import http.server
import io
import json
import sys
import tarfile
import tempfile
import threading
import unittest
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import candidates_store  # noqa: E402


def _make_tar_gz(files: dict[str, bytes]) -> bytes:
    tar_buf = io.BytesIO()
    with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
        for name, data in sorted(files.items()):
            info = tarfile.TarInfo(name=name)
            info.size = len(data)
            info.mode = 0o644
            tf.addfile(info, io.BytesIO(data))
    gz_buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=gz_buf, mtime=0) as gz:
        gz.write(tar_buf.getvalue())
    return gz_buf.getvalue()


class _MockCandidateServer:
    def __init__(self) -> None:
        self.public_files: dict[str, bytes] = {}
        self.gcs_objects: dict[str, dict[str, object]] = {}
        self.deleted: list[str] = []
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                parsed = urllib.parse.urlparse(self.path)
                if parsed.path == "/storage/v1/b/craton-repo/o":
                    if self.headers.get("Authorization") != "Bearer gc-token":
                        self.send_response(401)
                        self.end_headers()
                        return
                    qs = urllib.parse.parse_qs(parsed.query)
                    prefix = qs.get("prefix", [""])[0]
                    items = [
                        meta
                        for name, meta in sorted(store.gcs_objects.items())
                        if name.startswith(prefix)
                    ]
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(json.dumps({"items": items}).encode("utf-8"))
                    return

                rel = parsed.path.lstrip("/")
                if rel in store.public_files:
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(store.public_files[rel])
                    return
                self.send_response(404)
                self.end_headers()

            def do_DELETE(self) -> None:  # noqa: N802
                if self.headers.get("Authorization") != "Bearer gc-token":
                    self.send_response(401)
                    self.end_headers()
                    return
                parsed = urllib.parse.urlparse(self.path)
                prefix = "/storage/v1/b/craton-repo/o/"
                if not parsed.path.startswith(prefix):
                    self.send_response(404)
                    self.end_headers()
                    return
                name = urllib.parse.unquote(parsed.path[len(prefix):])
                store.deleted.append(name)
                store.gcs_objects.pop(name, None)
                self.send_response(204)
                self.end_headers()

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self._server.server_port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def __enter__(self) -> _MockCandidateServer:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


class CandidatesStoreTests(unittest.TestCase):
    def _write_lock_and_policy(self, tmp: Path, *, commit: str, sdk_sha: str) -> tuple[Path, Path]:
        policy = tmp / "release-policy.json"
        policy.write_text(
            json.dumps({"store": {"kind": "gcs-static", "url": "https://storage.googleapis.com/craton-repo"}}),
            encoding="utf-8",
        )
        lock = tmp / "packages.lock"
        lock.write_text(
            json.dumps(
                {
                    "format": 2,
                    "targets": {
                        "x86_64-clang": {
                            "arch": "x86_64",
                            "platform": "x86_64-uefi",
                            "abi": "x86_64-sysv",
                            "target": "x86_64-unknown-none",
                            "recipes_commit": commit,
                            "sdk_sha256": sdk_sha,
                            "packages": {},
                        }
                    },
                }
            ),
            encoding="utf-8",
        )
        return lock, policy

    def test_fetch_verifies_digests_and_extracts(self) -> None:
        commit = "1" * 40
        sdk_sha = "2" * 64
        with tempfile.TemporaryDirectory() as td, _MockCandidateServer() as srv:
            tmp = Path(td)
            lock, policy = self._write_lock_and_policy(tmp, commit=commit, sdk_sha=sdk_sha)
            archive = _make_tar_gz(
                {
                    "dte/candidate.json": json.dumps({"name": "dte"}).encode("utf-8"),
                    "dte/staging/bin/dte": b"\x7fELF",
                }
            )
            manifest = {
                "format": 1,
                "recipes_commit": commit,
                "sdk_sha256": sdk_sha,
                "target": "x86_64-unknown-none",
                "arch": "x86_64",
                "platform": "x86_64-uefi",
                "abi": "x86_64-sysv",
                "profile": "x86_64-clang",
                "packages": {"dte": {"version": "1.11.1"}},
            }
            manifest_bytes = json.dumps(manifest).encode("utf-8")
            bundle = {
                "format": 1,
                "recipes_commit": commit,
                "profile": "x86_64-clang",
                "sdk_sha256": sdk_sha,
                "target": "x86_64-unknown-none",
                "arch": "x86_64",
                "platform": "x86_64-uefi",
                "abi": "x86_64-sysv",
                "manifest": "candidate-manifest.json",
                "manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
                "archive": "candidate-packages.tar.gz",
                "archive_sha256": hashlib.sha256(archive).hexdigest(),
            }
            prefix = f"candidates/{commit}/x86_64-clang/{sdk_sha}"
            srv.public_files[f"{prefix}/candidate-bundle.json"] = json.dumps(bundle).encode("utf-8")
            srv.public_files[f"{prefix}/candidate-manifest.json"] = manifest_bytes
            srv.public_files[f"{prefix}/candidate-packages.tar.gz"] = archive

            out_dir = tmp / "p-candidates"
            manifest_out = tmp / "p-candidate-manifest" / "candidate-manifest.json"
            res = candidates_store.fetch_candidates(
                lock_path=lock,
                profile="x86_64-clang",
                policy_path=policy,
                out_dir=out_dir,
                manifest_out=manifest_out,
                base_url=srv.url,
            )
            self.assertEqual(res["packages"], ["dte"])
            self.assertTrue((out_dir / "dte" / "candidate.json").is_file())
            self.assertEqual(manifest_out.read_bytes(), manifest_bytes)

    def test_fetch_rejects_archive_tampering(self) -> None:
        commit = "1" * 40
        sdk_sha = "2" * 64
        with tempfile.TemporaryDirectory() as td, _MockCandidateServer() as srv:
            tmp = Path(td)
            lock, policy = self._write_lock_and_policy(tmp, commit=commit, sdk_sha=sdk_sha)
            manifest_bytes = json.dumps(
                {
                    "format": 1,
                    "recipes_commit": commit,
                    "sdk_sha256": sdk_sha,
                    "target": "x86_64-unknown-none",
                    "arch": "x86_64",
                    "platform": "x86_64-uefi",
                    "abi": "x86_64-sysv",
                    "profile": "x86_64-clang",
                    "packages": {"dte": {}},
                }
            ).encode("utf-8")
            bundle = {
                "format": 1,
                "recipes_commit": commit,
                "profile": "x86_64-clang",
                "sdk_sha256": sdk_sha,
                "target": "x86_64-unknown-none",
                "arch": "x86_64",
                "platform": "x86_64-uefi",
                "abi": "x86_64-sysv",
                "manifest": "candidate-manifest.json",
                "manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
                "archive": "candidate-packages.tar.gz",
                "archive_sha256": "0" * 64,
            }
            prefix = f"candidates/{commit}/x86_64-clang/{sdk_sha}"
            srv.public_files[f"{prefix}/candidate-bundle.json"] = json.dumps(bundle).encode("utf-8")
            srv.public_files[f"{prefix}/candidate-manifest.json"] = manifest_bytes
            srv.public_files[f"{prefix}/candidate-packages.tar.gz"] = b"corrupted"

            with self.assertRaises(candidates_store.CandidateStoreError):
                candidates_store.fetch_candidates(
                    lock_path=lock,
                    profile="x86_64-clang",
                    policy_path=policy,
                    out_dir=tmp / "p-candidates",
                    base_url=srv.url,
                )

    def test_gc_protects_active_lock_recent_and_grace_window(self) -> None:
        now = dt.datetime(2026, 12, 20, 12, 0, 0, tzinfo=dt.timezone.utc)
        active_commit = "a" * 40
        active_sdk = "b" * 64
        with tempfile.TemporaryDirectory() as td, _MockCandidateServer() as srv:
            tmp = Path(td)
            lock, policy = self._write_lock_and_policy(tmp, commit=active_commit, sdk_sha=active_sdk)

            def add_group(commit: str, sdk: str, age_days: int, size: int = 1000) -> None:
                ts = (now - dt.timedelta(days=age_days)).strftime("%Y-%m-%dT%H:%M:%SZ")
                for fname in ("candidate-bundle.json", "candidate-manifest.json", "candidate-packages.tar.gz"):
                    name = f"candidates/{commit}/x86_64-clang/{sdk}/{fname}"
                    srv.gcs_objects[name] = {"name": name, "timeCreated": ts, "size": str(size)}

            # 1) Very old (120d) but pinned in active lock -> MUST BE PROTECTED
            add_group(active_commit, active_sdk, age_days=120)
            # 2) Newest (5d) -> protected by grace-14d + recent-2
            add_group("c" * 40, "d" * 64, age_days=5)
            # 3) Second newest (20d) -> protected by recent-2
            add_group("e" * 40, "f" * 64, age_days=20)
            # 4) Old & unprotected (45d) -> MUST BE DELETED
            add_group("9" * 40, "8" * 64, age_days=45, size=2048)

            dry = candidates_store.gc_candidates(
                lock_paths=[lock],
                policy_path=policy,
                grace_days=14,
                keep_recent=2,
                api_root=srv.url,
                token="gc-token",
                dry_run=True,
                now=now,
            )
            self.assertEqual(len(dry["deleted"]), 1)
            self.assertEqual(dry["reclaimed_bytes"], 2048 * 3)
            self.assertEqual(srv.deleted, [])

            real = candidates_store.gc_candidates(
                lock_paths=[lock],
                policy_path=policy,
                grace_days=14,
                keep_recent=2,
                api_root=srv.url,
                token="gc-token",
                dry_run=False,
                now=now,
            )
            self.assertEqual(len(real["deleted"]), 1)
            self.assertEqual(len(srv.deleted), 3)
            # Active lock candidate still present in GCS
            self.assertIn(
                f"candidates/{active_commit}/x86_64-clang/{active_sdk}/candidate-bundle.json",
                srv.gcs_objects,
            )


if __name__ == "__main__":
    unittest.main()
