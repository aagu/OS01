#!/usr/bin/env python3
"""Unit tests for remote GCS pkg-cache auto-fetch in tools/pkg/materialize.py."""

from __future__ import annotations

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
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import materialize  # noqa: E402
from tools.pkg.plan import OfflineMissingError, compute_output_fingerprint  # noqa: E402


def _make_ustar(files: dict[str, tuple[bytes, int]]) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        for name, (data, mode) in sorted(files.items()):
            info = tarfile.TarInfo(name=name)
            info.size = len(data)
            info.mtime = 0
            info.mode = mode
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            tf.addfile(info, io.BytesIO(data))
    return buf.getvalue()


class _MockRemoteStore:
    def __init__(self) -> None:
        self.objects: dict[str, bytes] = {}
        self.hits: list[str] = []
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                rel = urllib.parse.urlparse(self.path).path.lstrip("/")
                store.hits.append(rel)
                if rel in store.objects:
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(store.objects[rel])
                    return
                self.send_response(404)
                self.end_headers()

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self._server.server_port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def __enter__(self) -> _MockRemoteStore:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


class MaterializeRemoteTests(unittest.TestCase):
    def _write_lock(self, tmp: Path, tar_bytes: bytes) -> tuple[Path, str]:
        digest = hashlib.sha256(tar_bytes).hexdigest()
        sdk_sha = "a" * 64
        recipe_digest = "b" * 64
        source_digest = "c" * 64
        fp = compute_output_fingerprint(
            {
                "package": "dte",
                "name": "dte",
                "version": "1.11.1",
                "revision": 1,
                "source": "external",
                "recipe_digest": recipe_digest,
                "source_digest": source_digest,
                "sdk_sha256": sdk_sha,
                "target": "x86_64-unknown-none",
                "abi": "x86_64-sysv",
                "platform": "x86_64-uefi",
                "variant": "normal",
                "mode": "release",
            },
            [],
        )
        lock = {
            "format": 2,
            "targets": {
                "x86_64-clang": {
                    "arch": "x86_64",
                    "platform": "x86_64-uefi",
                    "abi": "x86_64-sysv",
                    "target": "x86_64-unknown-none",
                    "variant": "normal",
                    "mode": "release",
                    "channel": "local",
                    "snapshot": "local-test",
                    "recipes_commit": "1" * 40,
                    "sdk_sha256": sdk_sha,
                    "packages": {
                        "dte": {
                            "source": "external",
                            "version": "1.11.1",
                            "revision": 1,
                            "recipe_path": "packages/dte",
                            "recipe_digest": recipe_digest,
                            "source_digest": source_digest,
                            "outputs": {
                                "dte": {
                                    "domain": "target",
                                    "digest": digest,
                                    "size": len(tar_bytes),
                                    "fingerprint": fp,
                                    "build_edges": [],
                                    "build_inputs": [],
                                    "runtime_edges": [],
                                }
                            },
                        }
                    },
                }
            },
        }
        lock_path = tmp / "packages.lock"
        lock_path.write_text(json.dumps(lock, indent=2), encoding="utf-8")
        return lock_path, digest

    def test_auto_fetches_from_gcs_without_packages_dir_or_sdk(self) -> None:
        tar_bytes = _make_ustar({"bin/dte": (b"\x7fELFprebuilt", 0o755)})
        with tempfile.TemporaryDirectory() as td, _MockRemoteStore() as srv:
            tmp = Path(td)
            lock_path, digest = self._write_lock(tmp, tar_bytes)
            srv.objects[f"pkg-cache/objects/sha256/{digest}"] = tar_bytes

            cache_dir = tmp / "cache"
            stage_dir = tmp / "stage"
            args = SimpleNamespace(
                profile="x86_64-clang",
                lock=lock_path,
                package="dte",
                stage_dir=stage_dir,
                sdk_json=None,
                packages_dir=None,
                sources_dir=None,
                source_dir=None,
                candidate_dir=None,
                cache=cache_dir,
                snapshot_store=None,
                variant=None,
                mode=None,
                offline=False,
                remote_store=srv.url,
            )
            meta = materialize.materialize(args)
            self.assertEqual(meta["outputs"]["dte"]["origin"], "remote-cache")
            self.assertEqual((stage_dir / "dte" / "bin" / "dte").read_bytes(), b"\x7fELFprebuilt")
            self.assertTrue((cache_dir / digest).is_file())

            # Second call hits local cache with zero network requests
            srv.hits.clear()
            meta2 = materialize.materialize(args)
            self.assertEqual(meta2["outputs"]["dte"]["origin"], "cache")
            self.assertEqual(srv.hits, [])

    def test_tampered_remote_object_fails_closed(self) -> None:
        tar_bytes = _make_ustar({"bin/dte": (b"\x7fELFprebuilt", 0o755)})
        with tempfile.TemporaryDirectory() as td, _MockRemoteStore() as srv:
            tmp = Path(td)
            lock_path, digest = self._write_lock(tmp, tar_bytes)
            srv.objects[f"pkg-cache/objects/sha256/{digest}"] = b"TAMPERED-DATA"

            args = SimpleNamespace(
                profile="x86_64-clang",
                lock=lock_path,
                package="dte",
                stage_dir=tmp / "stage",
                sdk_json=None,
                packages_dir=None,
                sources_dir=None,
                source_dir=None,
                candidate_dir=None,
                cache=tmp / "cache",
                snapshot_store=None,
                variant=None,
                mode=None,
                offline=False,
                remote_store=srv.url,
            )
            with self.assertRaises(materialize.MaterializeError):
                materialize.materialize(args)

    def test_offline_refuses_remote_fetch(self) -> None:
        tar_bytes = _make_ustar({"bin/dte": (b"\x7fELFprebuilt", 0o755)})
        with tempfile.TemporaryDirectory() as td, _MockRemoteStore() as srv:
            tmp = Path(td)
            lock_path, digest = self._write_lock(tmp, tar_bytes)
            srv.objects[f"pkg-cache/objects/sha256/{digest}"] = tar_bytes

            args = SimpleNamespace(
                profile="x86_64-clang",
                lock=lock_path,
                package="dte",
                stage_dir=tmp / "stage",
                sdk_json=None,
                packages_dir=None,
                sources_dir=None,
                source_dir=None,
                candidate_dir=None,
                cache=tmp / "cache",
                snapshot_store=None,
                variant=None,
                mode=None,
                offline=True,
                remote_store=srv.url,
            )
            with self.assertRaises(materialize.MaterializeError):
                materialize.materialize(args)
            self.assertEqual(srv.hits, [])


if __name__ == "__main__":
    unittest.main()
