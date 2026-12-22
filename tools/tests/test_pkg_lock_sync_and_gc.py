#!/usr/bin/env python3
"""Unit tests for lock_sync.py, sdk_publish.py, and pkg_cache_gc.py."""

from __future__ import annotations

import datetime as dt
import hashlib
import http.server
import json
import sys
import tempfile
import threading
import unittest
import urllib.parse
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import lock_sync, pkg_cache_gc, sdk_publish  # noqa: E402
from tools.pkg.plan import compute_output_fingerprint  # noqa: E402


class _MockGCS:
    def __init__(self) -> None:
        self.objects: dict[str, bytes] = {}
        self.meta: dict[str, dict[str, Any]] = {}
        self.generations: dict[str, int] = {}
        self.deleted: list[str] = []
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                parsed = urllib.parse.urlparse(self.path)
                if parsed.path == "/storage/v1/b/craton-repo/o":
                    qs = urllib.parse.parse_qs(parsed.query)
                    pref = qs.get("prefix", [""])[0]
                    items = [m for k, m in sorted(store.meta.items()) if k.startswith(pref)]
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(json.dumps({"items": items}).encode("utf-8"))
                    return
                api_pref = "/storage/v1/b/craton-repo/o/"
                if parsed.path.startswith(api_pref):
                    name = urllib.parse.unquote(parsed.path[len(api_pref):])
                    if name not in store.objects:
                        self.send_response(404)
                        self.end_headers()
                        return
                    qs = urllib.parse.parse_qs(parsed.query)
                    if qs.get("alt") == ["media"]:
                        self.send_response(200)
                        self.end_headers()
                        self.wfile.write(store.objects[name])
                    else:
                        self.send_response(200)
                        self.end_headers()
                        self.wfile.write(
                            json.dumps({"name": name, "generation": str(store.generations.get(name, 1))}).encode("utf-8")
                        )
                    return
                rel = parsed.path.lstrip("/")
                if rel in store.objects:
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(store.objects[rel])
                    return
                self.send_response(404)
                self.end_headers()

            def do_POST(self) -> None:  # noqa: N802
                parsed = urllib.parse.urlparse(self.path)
                qs = urllib.parse.parse_qs(parsed.query)
                name = qs["name"][0]
                if_gen = qs.get("ifGenerationMatch", [None])[0]
                cur = store.generations.get(name, 0)
                if if_gen is not None and int(if_gen) != cur:
                    self.send_response(412)
                    self.end_headers()
                    return
                body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
                store.objects[name] = body
                store.generations[name] = cur + 1
                store.meta[name] = {
                    "name": name,
                    "size": str(len(body)),
                    "timeCreated": "2026-12-20T00:00:00Z",
                }
                self.send_response(200)
                self.end_headers()
                self.wfile.write(json.dumps({"name": name}).encode("utf-8"))

            def do_DELETE(self) -> None:  # noqa: N802
                parsed = urllib.parse.urlparse(self.path)
                api_pref = "/storage/v1/b/craton-repo/o/"
                name = urllib.parse.unquote(parsed.path[len(api_pref):])
                store.deleted.append(name)
                store.objects.pop(name, None)
                store.meta.pop(name, None)
                self.send_response(204)
                self.end_headers()

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self._server.server_port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def put_obj(self, name: str, data: bytes, created_iso: str) -> None:
        self.objects[name] = data
        self.generations[name] = 1
        self.meta[name] = {"name": name, "size": str(len(data)), "timeCreated": created_iso}

    def __enter__(self) -> _MockGCS:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


class Phase2Tests(unittest.TestCase):
    def test_sdk_publish_creates_immutable_bundle_and_latest_pointer(self) -> None:
        with tempfile.TemporaryDirectory() as td, _MockGCS() as gcs:
            sdk_dir = Path(td) / "sdk"
            sdk_dir.mkdir()
            tar_bytes = b"fake-sdk-tar-content"
            tar_sha = hashlib.sha256(tar_bytes).hexdigest()
            (sdk_dir / "sdk.tar").write_bytes(tar_bytes)
            (sdk_dir / "sdk.json").write_text(
                json.dumps(
                    {
                        "profile": "x86_64-clang",
                        "target": "x86_64-unknown-none",
                        "abi": "x86_64-sysv",
                        "toolchain": "clang 18",
                        "archive": "sdk.tar",
                        "archive_sha256": tar_sha,
                    }
                ),
                encoding="utf-8",
            )
            res = sdk_publish.publish_sdk(
                sdk_dir=sdk_dir,
                bucket="craton-repo",
                api_root=gcs.url,
                public_base_url=gcs.url,
                token="tok",
            )
            self.assertEqual(res["meta"]["archive_sha256"], tar_sha)
            self.assertIn("sdk/x86_64-clang/latest.json", gcs.objects)
            self.assertIn(f"sdk/x86_64-clang/{tar_sha}/sdk-bundle.zip", gcs.objects)

    def test_lock_sync_updates_only_changed_package(self) -> None:
        sdk_sha = "1" * 64
        old_dte_digest = "2" * 64
        new_dte_digest = "3" * 64
        zstd_digest = "4" * 64

        def make_pkg(name: str, digest: str, size: int, rdig: str, sdig: str) -> dict:
            fp = compute_output_fingerprint(
                {
                    "package": name,
                    "name": name,
                    "version": "1.0.0",
                    "revision": 1,
                    "source": "external",
                    "recipe_digest": rdig,
                    "source_digest": sdig,
                    "sdk_sha256": sdk_sha,
                    "target": "x86_64-unknown-none",
                    "abi": "x86_64-sysv",
                    "platform": "x86_64-uefi",
                    "variant": "normal",
                    "mode": "release",
                },
                [],
            )
            return {
                "source": "external",
                "version": "1.0.0",
                "revision": 1,
                "recipe_path": f"packages/{name}",
                "recipe_digest": rdig,
                "source_digest": sdig,
                "outputs": {
                    name: {
                        "domain": "target",
                        "digest": digest,
                        "size": size,
                        "fingerprint": fp,
                        "build_edges": [],
                        "build_inputs": [],
                        "runtime_edges": [],
                    }
                },
            }

        with tempfile.TemporaryDirectory() as td, _MockGCS() as gcs:
            tmp = Path(td)
            policy = tmp / "release-policy.json"
            policy.write_text(json.dumps({"store": {"url": gcs.url}}), encoding="utf-8")
            lock_path = tmp / "packages.lock"
            lock_doc = {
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
                        "recipes_commit": "a" * 40,
                        "sdk_sha256": sdk_sha,
                        "packages": {
                            "dte": make_pkg("dte", old_dte_digest, 100, "a" * 64, "b" * 64),
                            "zstd": make_pkg("zstd", zstd_digest, 200, "c" * 64, "d" * 64),
                        },
                    }
                },
            }
            lock_path.write_text(json.dumps(lock_doc), encoding="utf-8")

            latest = {
                "format": 1,
                "profile": "x86_64-clang",
                "sdk_sha256": sdk_sha,
                "packages": {
                    "dte": {
                        "version": "1.0.1",
                        "revision": 2,
                        "recipe_commit": "b" * 40,
                        "recipe_digest": "e" * 64,
                        "source_digest": "f" * 64,
                        "outputs": {"dte": {"digest": new_dte_digest, "size": 150}},
                    },
                    "zstd": {
                        "version": "1.0.0",
                        "revision": 1,
                        "recipe_commit": "a" * 40,
                        "recipe_digest": "c" * 64,
                        "source_digest": "d" * 64,
                        "outputs": {"zstd": {"digest": zstd_digest, "size": 200}},
                    },
                },
            }
            gcs.put_obj("pkg-cache/latest/x86_64-clang.json", json.dumps(latest).encode("utf-8"), "2026-12-20T00:00:00Z")

            res = lock_sync.sync_lock(
                lock_path=lock_path,
                policy_path=policy,
                base_url=gcs.url,
            )
            self.assertEqual(res["changes"], {"x86_64-clang": ["dte"]})
            updated = json.loads(lock_path.read_text(encoding="utf-8"))
            self.assertEqual(updated["targets"]["x86_64-clang"]["packages"]["dte"]["outputs"]["dte"]["digest"], new_dte_digest)
            self.assertEqual(updated["targets"]["x86_64-clang"]["packages"]["zstd"]["outputs"]["zstd"]["digest"], zstd_digest)

    def test_lock_sync_adds_new_external_package_when_requested(self) -> None:
        sdk_sha = "1" * 64
        libc_digest = "2" * 64
        zlib_dev_digest = "5" * 64
        zlib_host_digest = "6" * 64
        libc_fp = compute_output_fingerprint(
            {
                "package": "libc",
                "name": "libc-dev",
                "version": "0.1.0",
                "revision": 1,
                "source": "native",
                "recipe_digest": "a" * 64,
                "source_digest": "b" * 64,
                "sdk_sha256": sdk_sha,
                "target": "x86_64-unknown-none",
                "abi": "x86_64-sysv",
                "platform": "x86_64-uefi",
                "variant": "normal",
                "mode": "release",
            },
            [],
        )
        with tempfile.TemporaryDirectory() as td, _MockGCS() as gcs:
            tmp = Path(td)
            policy = tmp / "release-policy.json"
            policy.write_text(json.dumps({"store": {"url": gcs.url}}), encoding="utf-8")
            lock_path = tmp / "packages.lock"
            lock_doc = {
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
                        "recipes_commit": "a" * 40,
                        "sdk_sha256": sdk_sha,
                        "packages": {
                            "libc": {
                                "source": "native",
                                "version": "0.1.0",
                                "revision": 1,
                                "recipe_path": "packages/libc",
                                "recipe_digest": "a" * 64,
                                "source_digest": "b" * 64,
                                "outputs": {
                                    "libc-dev": {
                                        "domain": "target",
                                        "digest": libc_digest,
                                        "size": 100,
                                        "fingerprint": libc_fp,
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
            lock_path.write_text(json.dumps(lock_doc), encoding="utf-8")
            latest = {
                "format": 1,
                "profile": "x86_64-clang",
                "sdk_sha256": sdk_sha,
                "packages": {
                    "zlib": {
                        "version": "1.4",
                        "revision": 1,
                        "recipe_commit": "c" * 40,
                        "recipe_digest": "d" * 64,
                        "source_digest": "e" * 64,
                        "outputs": {
                            "zlib-dev": {
                                "domain": "target",
                                "requires": ["libc-dev"],
                                "digest": zlib_dev_digest,
                                "size": 250000,
                            },
                            "zlib-host": {
                                "domain": "host",
                                "requires": [],
                                "digest": zlib_host_digest,
                                "size": 255000,
                            },
                        },
                    }
                },
            }
            gcs.put_obj("pkg-cache/latest/x86_64-clang.json", json.dumps(latest).encode("utf-8"), "2026-12-21T00:00:00Z")

            res = lock_sync.sync_lock(
                lock_path=lock_path,
                policy_path=policy,
                packages=["zlib"],
                base_url=gcs.url,
            )
            self.assertEqual(res["changes"], {"x86_64-clang": ["zlib"]})
            updated = json.loads(lock_path.read_text(encoding="utf-8"))
            zlib_pkg = updated["targets"]["x86_64-clang"]["packages"]["zlib"]
            self.assertEqual(zlib_pkg["source"], "external")
            self.assertEqual(zlib_pkg["version"], "1.4")
            self.assertEqual(zlib_pkg["outputs"]["zlib-dev"]["digest"], zlib_dev_digest)
            self.assertEqual(zlib_pkg["outputs"]["zlib-dev"]["build_edges"], ["libc-dev"])
            self.assertEqual(zlib_pkg["outputs"]["zlib-dev"]["build_inputs"][0]["name"], "libc-dev")
            self.assertEqual(zlib_pkg["outputs"]["zlib-host"]["domain"], "host")

    def test_pkg_cache_gc_never_retires_referenced_or_unchanged_objects(self) -> None:
        now = dt.datetime(2026, 12, 21, 12, 0, 0, tzinfo=dt.timezone.utc)
        old_ts = (now - dt.timedelta(days=60)).strftime("%Y-%m-%dT%H:%M:%SZ")
        recent_ts = (now - dt.timedelta(days=3)).strftime("%Y-%m-%dT%H:%M:%SZ")

        active_dig = "1" * 64
        orphan_dig = "9" * 64

        with tempfile.TemporaryDirectory() as td, _MockGCS() as gcs:
            tmp = Path(td)
            policy = tmp / "release-policy.json"
            policy.write_text(
                json.dumps({"store": {"url": "https://storage.googleapis.com/craton-repo"}}),
                encoding="utf-8",
            )
            lock_path = tmp / "packages.lock"
            lock_path.write_text(
                json.dumps(
                    {
                        "format": 2,
                        "targets": {
                            "x86_64-clang": {
                                "packages": {
                                    "zstd": {
                                        "source": "external",
                                        "outputs": {"zstd": {"digest": active_dig}},
                                    }
                                }
                            }
                        },
                    }
                ),
                encoding="utf-8",
            )

            # Unchanged zstd object from 60 days ago (still in active lock!) -> MUST STAY
            gcs.put_obj(f"pkg-cache/objects/sha256/{active_dig}", b"zstd-bytes", old_ts)
            # Orphaned object from 60 days ago -> MUST BE DELETED
            gcs.put_obj(f"pkg-cache/objects/sha256/{orphan_dig}", b"orphan-bytes", old_ts)
            # 3 by-key entries for dte: keep_recent=1 + grace=14d protects only recent, old orphan deleted
            gcs.put_obj(
                "pkg-cache/by-key/x86_64-clang/dte/key-new.json",
                json.dumps({"outputs": {"dte": {"digest": active_dig}}}).encode("utf-8"),
                recent_ts,
            )
            gcs.put_obj(
                "pkg-cache/by-key/x86_64-clang/dte/key-old.json",
                json.dumps({"outputs": {"dte": {"digest": orphan_dig}}}).encode("utf-8"),
                old_ts,
            )

            res = pkg_cache_gc.gc_pkg_cache(
                lock_paths=[lock_path],
                policy_path=policy,
                grace_days=14,
                keep_recent=1,
                api_root=gcs.url,
                token="tok",
                dry_run=False,
                now=now,
            )
            self.assertEqual(res["deleted_by_keys"], ["pkg-cache/by-key/x86_64-clang/dte/key-old.json"])
            self.assertEqual(res["deleted_objects"], [f"pkg-cache/objects/sha256/{orphan_dig}"])
            self.assertIn(f"pkg-cache/objects/sha256/{active_dig}", gcs.objects)


if __name__ == "__main__":
    unittest.main()
