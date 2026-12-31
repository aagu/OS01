#!/usr/bin/env python3
"""Unit tests for format-3 version-pinned config/packages.lock and by-version GCS resolution."""

from __future__ import annotations

import datetime as dt
import hashlib
import http.server
import io
import json
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import lock_sync, materialize, pkg_cache_gc, plan, version_index  # noqa: E402


def _make_tar_bytes(files: list[tuple[str, bytes, int]]) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        for name, data, mode in sorted(files, key=lambda item: item[0]):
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


class _MockVersionGcsServer:
    def __init__(self) -> None:
        self.objects: dict[str, tuple[bytes, str]] = {}  # name -> (data, created_iso)
        self.etags: dict[str, str] = {}
        self.deleted: list[str] = []
        self.get_counts: dict[str, int] = {}
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                parsed = urllib.parse.urlparse(self.path)
                if parsed.path == "/storage/v1/b/craton-repo/o":
                    if self.headers.get("Authorization") != "Bearer tok":
                        self.send_response(401)
                        self.end_headers()
                        return
                    prefix = urllib.parse.parse_qs(parsed.query).get("prefix", [""])[0]
                    items = [
                        {"name": n, "size": str(len(d)), "timeCreated": ts}
                        for n, (d, ts) in sorted(store.objects.items())
                        if n.startswith(prefix)
                    ]
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(json.dumps({"items": items}).encode("utf-8"))
                    return

                api_prefix = "/storage/v1/b/craton-repo/o/"
                if parsed.path.startswith(api_prefix):
                    if self.headers.get("Authorization") != "Bearer tok":
                        self.send_response(401)
                        self.end_headers()
                        return
                    name = urllib.parse.unquote(parsed.path[len(api_prefix):])
                    if name not in store.objects:
                        self.send_response(404)
                        self.end_headers()
                        return
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(store.objects[name][0])
                    return

                rel = parsed.path.lstrip("/")
                store.get_counts[rel] = store.get_counts.get(rel, 0) + 1
                if rel not in store.objects:
                    self.send_response(404)
                    self.end_headers()
                    return
                etag = store.etags.get(rel, "")
                if etag and self.headers.get("If-None-Match") == etag:
                    self.send_response(304)
                    self.send_header("ETag", etag)
                    self.end_headers()
                    return
                self.send_response(200)
                if etag:
                    self.send_header("ETag", etag)
                self.end_headers()
                self.wfile.write(store.objects[rel][0])

            def do_DELETE(self) -> None:  # noqa: N802
                if self.headers.get("Authorization") != "Bearer tok":
                    self.send_response(401)
                    self.end_headers()
                    return
                parsed = urllib.parse.urlparse(self.path)
                api_prefix = "/storage/v1/b/craton-repo/o/"
                name = urllib.parse.unquote(parsed.path[len(api_prefix):])
                store.objects.pop(name, None)
                store.deleted.append(name)
                self.send_response(204)
                self.end_headers()

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self._server.server_port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def put(self, name: str, data: bytes, created: str = "2026-12-22T00:00:00Z") -> None:
        self.objects[name] = (data, created)
        self.etags[name] = f'"{hashlib.sha256(data).hexdigest()[:16]}"'

    def __enter__(self) -> _MockVersionGcsServer:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


def _sample_v3_lock() -> dict:
    return {
        "format": 3,
        "packages": {
            "zlib": {
                "outputs": {
                    "zlib-dev": {"build_edges": ["libc-dev"], "domain": "target", "runtime_edges": []},
                    "zlib-host": {"build_edges": [], "domain": "host", "runtime_edges": []},
                },
                "publish": False,
                "version": "1.4",
            }
        },
        "targets": {
            "x86_64-clang": {
                "abi": "x86_64-sysv",
                "arch": "x86_64",
                "channel": "local",
                "mode": "release",
                "platform": "x86_64-uefi",
                "target": "x86_64-unknown-none",
                "variant": "normal",
            }
        },
    }


def _make_record(tar_dev: bytes, tar_host: bytes, *, version: str = "1.4", input_key: str = "1" * 64, sdk_sha: str = "a" * 64) -> dict:
    return {
        "format": 1,
        "package": "zlib",
        "profile": "x86_64-clang",
        "target": "x86_64-unknown-none",
        "arch": "x86_64",
        "platform": "x86_64-uefi",
        "abi": "x86_64-sysv",
        "sdk_sha256": sdk_sha,
        "version": version,
        "revision": 1,
        "license": "Zlib",
        "recipe_commit": "2" * 40,
        "recipe_digest": "3" * 64,
        "source_digest": "4" * 64,
        "input_key": input_key,
        "outputs": {
            "zlib-dev": {
                "digest": hashlib.sha256(tar_dev).hexdigest(),
                "size": len(tar_dev),
                "domain": "target",
                "requires": ["libc-dev"],
            },
            "zlib-host": {
                "digest": hashlib.sha256(tar_host).hexdigest(),
                "size": len(tar_host),
                "domain": "host",
                "requires": [],
            },
        },
    }


class VersionLockTests(unittest.TestCase):
    def test_repo_packages_lock_is_valid_format_3(self) -> None:
        lock = plan.load_lock(ROOT / "config" / "packages.lock")
        self.assertEqual(lock["format"], 3)
        self.assertIn("zlib", lock["packages"])
        self.assertEqual(lock["packages"]["zlib"]["version"], "1.4")

        proc = subprocess.run(
            [
                sys.executable,
                str(ROOT / "tools" / "pkg" / "lock_query.py"),
                "--lock",
                str(ROOT / "config" / "packages.lock"),
                "--target",
                "x86_64-clang",
                "--package",
                "dte",
                "--field",
                "source",
            ],
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertEqual(proc.stdout.strip(), "external")

    def test_materialize_v3_etag_rebuild_and_offline(self) -> None:
        tar_dev_1 = _make_tar_bytes([("usr/include/zlib.h", b"/* v1 */\n", 0o644)])
        tar_host_1 = _make_tar_bytes([("usr/lib/libz.a", b"host-v1", 0o644)])
        rec1 = _make_record(tar_dev_1, tar_host_1, input_key="1" * 64)

        tar_dev_2 = _make_tar_bytes([("usr/include/zlib.h", b"/* v2 rebuilt */\n", 0o644)])
        tar_host_2 = _make_tar_bytes([("usr/lib/libz.a", b"host-v2", 0o644)])
        rec2 = _make_record(tar_dev_2, tar_host_2, input_key="9" * 64, sdk_sha="b" * 64)

        with tempfile.TemporaryDirectory() as td, _MockVersionGcsServer() as srv:
            tmp = Path(td)
            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(_sample_v3_lock()), encoding="utf-8")

            ver_obj = "pkg-cache/by-version/x86_64-clang/zlib/1.4.json"
            srv.put(ver_obj, json.dumps(rec1).encode("utf-8"))
            srv.put(f"pkg-cache/objects/sha256/{rec1['outputs']['zlib-dev']['digest']}", tar_dev_1)
            srv.put(f"pkg-cache/objects/sha256/{rec1['outputs']['zlib-host']['digest']}", tar_host_1)

            stage_dir = tmp / "stage" / "zlib"
            cache_dir = tmp / "cache"

            # 1. Cold fetch from GCS by-version + objects/sha256
            rc = materialize.main([
                "--profile", "x86_64-clang",
                "--lock", str(lock_path),
                "--package", "zlib",
                "--stage-dir", str(stage_dir),
                "--cache", str(cache_dir),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc, 0)
            self.assertEqual((stage_dir / "zlib-dev" / "usr" / "include" / "zlib.h").read_bytes(), b"/* v1 */\n")
            meta1 = json.loads((stage_dir / "materialize.json").read_text(encoding="utf-8"))
            self.assertEqual(meta1["pointer_origin"], "remote-index")
            self.assertEqual(meta1["outputs"]["zlib-dev"]["origin"], "remote-cache")

            # 2. Second run hits ETag 304 + local object cache
            rc = materialize.main([
                "--profile", "x86_64-clang",
                "--lock", str(lock_path),
                "--package", "zlib",
                "--stage-dir", str(stage_dir),
                "--cache", str(cache_dir),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc, 0)
            meta2 = json.loads((stage_dir / "materialize.json").read_text(encoding="utf-8"))
            self.assertEqual(meta2["pointer_origin"], "etag-cache")
            self.assertEqual(meta2["outputs"]["zlib-dev"]["origin"], "cache")

            # 3. Same version rebuilt on os01-packages -> zero lock changes, picks up new binary!
            srv.put(ver_obj, json.dumps(rec2).encode("utf-8"))
            srv.put(f"pkg-cache/objects/sha256/{rec2['outputs']['zlib-dev']['digest']}", tar_dev_2)
            srv.put(f"pkg-cache/objects/sha256/{rec2['outputs']['zlib-host']['digest']}", tar_host_2)
            rc = materialize.main([
                "--profile", "x86_64-clang",
                "--lock", str(lock_path),
                "--package", "zlib",
                "--stage-dir", str(stage_dir),
                "--cache", str(cache_dir),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc, 0)
            self.assertEqual((stage_dir / "zlib-dev" / "usr" / "include" / "zlib.h").read_bytes(), b"/* v2 rebuilt */\n")

            # 4. Offline mode succeeds from cached pointer + cached tar
            rc = materialize.main([
                "--profile", "x86_64-clang",
                "--lock", str(lock_path),
                "--package", "zlib",
                "--stage-dir", str(stage_dir),
                "--cache", str(cache_dir),
                "--offline",
            ])
            self.assertEqual(rc, 0)
            meta4 = json.loads((stage_dir / "materialize.json").read_text(encoding="utf-8"))
            self.assertEqual(meta4["pointer_origin"], "offline-cache")

    def test_lock_sync_v3_updates_version_only_without_hashes(self) -> None:
        with tempfile.TemporaryDirectory() as td, _MockVersionGcsServer() as srv:
            tmp = Path(td)
            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(_sample_v3_lock()), encoding="utf-8")
            policy_path = tmp / "policy.json"
            policy_path.write_text(json.dumps({"store": {"url": srv.url}}), encoding="utf-8")

            latest_doc = {
                "format": 1,
                "profile": "x86_64-clang",
                "sdk_sha256": "c" * 64,
                "packages": {
                    "zlib": {"version": "1.5", "outputs": {"zlib-dev": {"domain": "target", "requires": ["libc-dev"]}}},
                    "newpkg": {"version": "2.0", "outputs": {"newpkg": {"domain": "target", "requires": []}}},
                },
            }
            srv.put("pkg-cache/latest/x86_64-clang.json", json.dumps(latest_doc).encode("utf-8"))

            res = lock_sync.sync_lock(
                lock_path=lock_path,
                policy_path=policy_path,
                add_missing=True,
                base_url=srv.url,
            )
            self.assertEqual(res["changes"], ["zlib -> 1.5", "+newpkg@2.0"])
            updated = json.loads(lock_path.read_text(encoding="utf-8"))
            self.assertEqual(updated["format"], 3)
            self.assertEqual(updated["packages"]["zlib"]["version"], "1.5")
            self.assertEqual(updated["packages"]["newpkg"]["version"], "2.0")
            self.assertNotIn("digest", json.dumps(updated))

    def test_gc_protects_format_3_by_version_objects_and_resolve_release(self) -> None:
        tar_dev = _make_tar_bytes([("usr/include/zlib.h", b"/* gc */\n", 0o644)])
        tar_host = _make_tar_bytes([("usr/lib/libz.a", b"host-gc", 0o644)])
        rec = _make_record(tar_dev, tar_host, input_key="5" * 64)
        stale_digest = "e" * 64
        stale_rec = _make_record(tar_dev, tar_host, input_key="6" * 64)
        stale_rec["outputs"]["zlib-dev"]["digest"] = stale_digest
        stale_rec["outputs"]["zlib-host"]["digest"] = "f" * 64

        with tempfile.TemporaryDirectory() as td, _MockVersionGcsServer() as srv:
            tmp = Path(td)
            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(_sample_v3_lock()), encoding="utf-8")
            policy_path = tmp / "policy.json"
            policy_path.write_text(json.dumps({"store": {"url": "https://storage.googleapis.com/craton-repo"}}), encoding="utf-8")

            old_ts = "2026-10-01T00:00:00Z"
            srv.put("pkg-cache/by-version/x86_64-clang/zlib/1.4.json", json.dumps(rec).encode("utf-8"), created=old_ts)
            srv.put(f"pkg-cache/by-key/x86_64-clang/zlib/{'5' * 64}.json", json.dumps(rec).encode("utf-8"), created=old_ts)
            srv.put(f"pkg-cache/by-key/x86_64-clang/zlib/{'6' * 64}.json", json.dumps(stale_rec).encode("utf-8"), created=old_ts)
            srv.put(f"pkg-cache/objects/sha256/{rec['outputs']['zlib-dev']['digest']}", tar_dev, created=old_ts)
            srv.put(f"pkg-cache/objects/sha256/{rec['outputs']['zlib-host']['digest']}", tar_host, created=old_ts)
            srv.put(f"pkg-cache/objects/sha256/{stale_digest}", b"stale", created=old_ts)

            gc_res = pkg_cache_gc.gc_pkg_cache(
                lock_paths=[lock_path],
                policy_path=policy_path,
                bucket="craton-repo",
                grace_days=14,
                keep_recent=0,
                api_root=srv.url,
                token="tok",
                now=dt.datetime(2026, 12, 22, tzinfo=dt.timezone.utc),
            )
            self.assertEqual(gc_res["deleted_by_keys"], [f"pkg-cache/by-key/x86_64-clang/zlib/{'6' * 64}.json"])
            self.assertEqual(gc_res["deleted_objects"], [f"pkg-cache/objects/sha256/{stale_digest}"])
            self.assertIn(f"pkg-cache/objects/sha256/{rec['outputs']['zlib-dev']['digest']}", srv.objects)

            # Verify resolve-release produces a valid format-2 lock + candidate manifest
            out_lock = tmp / "resolved.lock"
            out_manifest = tmp / "candidate-manifest.json"
            rc = version_index.main([
                "resolve-release",
                "--lock", str(lock_path),
                "--policy", str(policy_path),
                "--profile", "x86_64-clang",
                "--base-url", srv.url,
                "--cache", str(tmp / "cache"),
                "--out-lock", str(out_lock),
                "--out-manifest", str(out_manifest),
            ])
            self.assertEqual(rc, 0)
            resolved_v2 = plan.load_lock(out_lock)
            self.assertEqual(resolved_v2["format"], 2)
            self.assertEqual(
                resolved_v2["targets"]["x86_64-clang"]["packages"]["zlib"]["outputs"]["zlib-dev"]["digest"],
                rec["outputs"]["zlib-dev"]["digest"],
            )
            manifest = json.loads(out_manifest.read_text(encoding="utf-8"))
            self.assertEqual(manifest["packages"]["zlib"]["version"], "1.4")


    def test_v3_materialize_noarch_shares_cache_across_arches_and_variants(self) -> None:
        ca_tar = _make_tar_bytes([("etc/ssl/certs/ca-certificates.crt", b"-----BEGIN CERTIFICATE-----\n", 0o644)])
        ca_digest = hashlib.sha256(ca_tar).hexdigest()
        lock = {
            "format": 3,
            "packages": {
                "ca-certificates": {
                    "version": "2026.12.3",
                    "publish": True,
                    "outputs": {
                        "ca-certificates": {
                            "domain": "noarch",
                            "build_edges": [],
                            "runtime_edges": [],
                        }
                    },
                }
            },
            "targets": {
                "aarch64-clang": {
                    "channel": "local",
                    "target": "aarch64-none-elf",
                    "abi": "aarch64-aapcs",
                    "platform": "qemu-virt",
                    "arch": "aarch64",
                    "variant": "normal",
                    "mode": "release",
                },
                "x86_64-clang": {
                    "channel": "local",
                    "target": "x86_64-unknown-none",
                    "abi": "x86_64-sysv",
                    "platform": "x86_64-uefi",
                    "arch": "x86_64",
                    "variant": "normal",
                    "mode": "release",
                },
            },
        }
        arm_rec = {
            "format": 1,
            "package": "ca-certificates",
            "version": "2026.12.3",
            "revision": 1,
            "profile": "aarch64-clang",
            "target": "aarch64-none-elf",
            "abi": "aarch64-aapcs",
            "input_key": "a" * 64,
            "recipe_digest": "b" * 64,
            "source_digest": "c" * 64,
            "outputs": {
                "ca-certificates": {
                    "domain": "noarch",
                    "digest": ca_digest,
                    "size": len(ca_tar),
                    "fingerprint": "d" * 64,
                    "requires": [],
                }
            },
        }
        x86_rec = {
            **arm_rec,
            "profile": "x86_64-clang",
            "target": "x86_64-unknown-none",
            "abi": "x86_64-sysv",
        }
        with tempfile.TemporaryDirectory() as td, _MockVersionGcsServer() as srv:
            tmp = Path(td)
            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(lock), encoding="utf-8")
            cache_root = tmp / "cache"
            srv.put("pkg-cache/by-version/aarch64-clang/ca-certificates/2026.12.3.json", json.dumps(arm_rec).encode("utf-8"))
            srv.put("pkg-cache/by-version/x86_64-clang/ca-certificates/2026.12.3.json", json.dumps(x86_rec).encode("utf-8"))
            srv.put(f"pkg-cache/objects/sha256/{ca_digest}", ca_tar)

            # 1. aarch64-clang fetches from remote cache and stores under noarch context
            arm_stage = tmp / "stage-arm"
            rc1 = materialize.main([
                "--lock", str(lock_path),
                "--profile", "aarch64-clang",
                "--package", "ca-certificates",
                "--cache", str(cache_root),
                "--stage-dir", str(arm_stage),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc1, 0)
            self.assertTrue((arm_stage / "ca-certificates/etc/ssl/certs/ca-certificates.crt").is_file())

            # 2. x86_64-clang hits local cache immediately without context mismatch
            x86_stage = tmp / "stage-x86"
            rc2 = materialize.main([
                "--lock", str(lock_path),
                "--profile", "x86_64-clang",
                "--package", "ca-certificates",
                "--cache", str(cache_root),
                "--stage-dir", str(x86_stage),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc2, 0)
            self.assertEqual(
                (x86_stage / "ca-certificates/etc/ssl/certs/ca-certificates.crt").read_bytes(),
                b"-----BEGIN CERTIFICATE-----\n",
            )

            # 3. x86_64-clang with systest variant also hits local cache cleanly
            sys_stage = tmp / "stage-x86-systest"
            rc3 = materialize.main([
                "--lock", str(lock_path),
                "--profile", "x86_64-clang",
                "--package", "ca-certificates",
                "--variant", "systest",
                "--mode", "test",
                "--cache", str(cache_root),
                "--stage-dir", str(sys_stage),
                "--remote-store", srv.url,
            ])
            self.assertEqual(rc3, 0)
            self.assertTrue((sys_stage / "ca-certificates/etc/ssl/certs/ca-certificates.crt").is_file())


    def test_build_profile_target_key_resolves_package_profile_geometry(self) -> None:
        tar_dev = _make_tar_bytes([("usr/include/zlib.h", b"/* arm */\n", 0o644)])
        tar_host = _make_tar_bytes([("usr/lib/libz.a", b"arm-host", 0o644)])
        rec = {
            "format": 1,
            "package": "zlib",
            "profile": "aarch64-clang",
            "target": "aarch64-none-elf",
            "arch": "aarch64",
            "platform": "qemu-virt",
            "abi": "aarch64-aapcs",
            "sdk_sha256": "5" * 64,
            "version": "1.4",
            "revision": 1,
            "license": "Zlib",
            "recipe_commit": "2" * 40,
            "recipe_digest": "3" * 64,
            "source_digest": "4" * 64,
            "input_key": "9" * 64,
            "outputs": {
                "zlib-dev": {
                    "digest": hashlib.sha256(tar_dev).hexdigest(),
                    "size": len(tar_dev),
                    "domain": "target",
                    "requires": ["libc-dev"],
                },
                "zlib-host": {
                    "digest": hashlib.sha256(tar_host).hexdigest(),
                    "size": len(tar_host),
                    "domain": "host",
                    "requires": [],
                },
            },
        }
        lock = _sample_v3_lock()
        lock["targets"] = {
            "aarch64-opi6plus": {
                "abi": "aarch64-aapcs",
                "arch": "aarch64",
                "build_profile": "aarch64-clang",
                "channel": "local",
                "mode": "release",
                "platform": "opi6plus",
                "target": "aarch64-none-elf",
                "variant": "normal",
            }
        }
        with tempfile.TemporaryDirectory() as td, _MockVersionGcsServer() as srv:
            tmp = Path(td)
            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(lock), encoding="utf-8")
            srv.put(
                "pkg-cache/by-version/aarch64-clang/zlib/1.4.json",
                json.dumps(rec).encode("utf-8"),
            )
            srv.put(f"pkg-cache/objects/sha256/{rec['outputs']['zlib-dev']['digest']}", tar_dev)
            out_lock = tmp / "resolved.lock"
            out_manifest = tmp / "candidate-manifest.json"
            rc = version_index.main([
                "resolve-release",
                "--lock", str(lock_path),
                "--profile", "aarch64-opi6plus",
                "--sdk-json", str(self._write_sdk(tmp, "aarch64-clang", "5" * 64)),
                "--base-url", srv.url,
                "--cache", str(tmp / "cache"),
                "--out-lock", str(out_lock),
                "--out-manifest", str(out_manifest),
            ])
            self.assertEqual(rc, 0)
            resolved = plan.load_lock(out_lock)
            target = resolved["targets"]["aarch64-opi6plus"]
            self.assertEqual(target["platform"], "opi6plus")
            self.assertEqual(target["build_profile"], "aarch64-clang")
            self.assertEqual(
                target["packages"]["zlib"]["outputs"]["zlib-dev"]["digest"],
                rec["outputs"]["zlib-dev"]["digest"],
            )
            manifest = json.loads(out_manifest.read_text(encoding="utf-8"))
            self.assertEqual(manifest["profile"], "aarch64-opi6plus")
            self.assertEqual(manifest["platform"], "opi6plus")
            self.assertEqual(manifest["sdk_sha256"], "5" * 64)

    @staticmethod
    def _write_sdk(tmp: Path, profile: str, sha: str) -> Path:
        path = tmp / f"{profile}-sdk.json"
        path.write_text(
            json.dumps({"profile": profile, "archive_sha256": sha}),
            encoding="utf-8",
        )
        return path


if __name__ == "__main__":
    unittest.main()
