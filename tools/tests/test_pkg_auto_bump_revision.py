#!/usr/bin/env python3
"""Unit tests for O(1) channel INDEX.v2 auto-bump in tools/pkg/auto_bump_revision.py."""

from __future__ import annotations

import http.server
import json
import sys
import tempfile
import threading
import unittest
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import auto_bump_revision, plan, v2  # noqa: E402


class _MockChannelStore:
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

    def __enter__(self) -> _MockChannelStore:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


def _pointer(channel: str, snapshot: str) -> bytes:
    return (
        "ospkg-current-v2\n"
        "format=2\n"
        f"channel={channel}\n"
        "arch=x86_64\n"
        "platform=x86_64-uefi\n"
        "abi=x86_64-sysv\n"
        "sequence=5\n"
        f"snapshot={snapshot}\n"
        f"release_sha256={'a' * 64}\n"
        "alg=ecdsa-p256-sha256\n"
        "key_id=test\n"
        f"r={'b' * 64}\n"
        f"s={'c' * 64}\n"
    ).encode("utf-8")


class AutoBumpRevisionTests(unittest.TestCase):
    def _rec(self, name: str, rev: int, sha: str, msha: str, size: int) -> dict:
        return {
            "name": name,
            "version": "0.1.0",
            "revision": rev,
            "domain": "runtime",
            "arch": "x86_64",
            "platform": "any",
            "abi": "x86_64-sysv",
            "type": "user",
            "size": size,
            "sha256": sha,
            "url": f"objects/sha256/{sha}",
            "depends": [],
            "conflicts": [],
            "manifest_sha256": msha,
        }

    def _run_bump_case(self, local_rev: int, remote_rev: int) -> tuple[dict, dict]:
        old_sha = "1" * 64
        new_sha = "2" * 64
        msha = "3" * 64
        meta = {
            "format": "2",
            "snapshot": "local-test",
            "channel": "local",
            "target": "x86_64-unknown-none",
            "arch": "x86_64",
            "platform": "x86_64-uefi",
            "abi": "x86_64-sysv",
        }
        local_rec = self._rec("tests", local_rev, new_sha, msha, 100)
        remote_rec = self._rec("tests", remote_rev, old_sha, msha, 90)
        with tempfile.TemporaryDirectory() as td, _MockChannelStore() as srv:
            tmp = Path(td)
            repo = tmp / "repo"
            repo.mkdir()
            (repo / "INDEX.v2").write_bytes(v2.write_index_v2([local_rec], meta))
            srv.objects["channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"] = _pointer("testing", "snap-t")
            srv.objects["snapshots/snap-t/x86_64/x86_64-uefi/x86_64-sysv/INDEX.v2"] = v2.write_index_v2(
                [remote_rec], dict(meta, snapshot="snap-t", channel="testing")
            )
            srv.objects["channels/stable/x86_64/x86_64-uefi/x86_64-sysv/current"] = _pointer("stable", "snap-s")
            srv.objects["snapshots/snap-s/x86_64/x86_64-uefi/x86_64-sysv/INDEX.v2"] = v2.write_index_v2(
                [remote_rec], dict(meta, snapshot="snap-s", channel="stable")
            )
            recipes_dir = tmp / "recipes"
            (recipes_dir / "tests").mkdir(parents=True)
            recipe_path = recipes_dir / "tests" / "recipe.json"
            recipe_path.write_text(
                json.dumps({"name": "tests", "version": "0.1.0", "revision": local_rev}), encoding="utf-8"
            )
            policy = tmp / "policy.json"
            policy.write_text(json.dumps({"store": {"url": srv.url}}), encoding="utf-8")
            lock_path = tmp / "packages.lock"
            lock_path.write_text(
                json.dumps(
                    {
                        "format": 2,
                        "targets": {
                            "x86_64-clang": {
                                "arch": "x86_64",
                                "platform": "x86_64-uefi",
                                "abi": "x86_64-sysv",
                                "packages": {"tests": {"source": "native", "revision": local_rev}},
                            }
                        },
                    }
                ),
                encoding="utf-8",
            )
            res = auto_bump_revision.check_and_bump(
                repo_dir=repo,
                lock_path=lock_path,
                profile="x86_64-clang",
                policy_path=policy,
                recipes_dir=recipes_dir,
                base_url=srv.url,
            )
            recipe_after = json.loads(recipe_path.read_text(encoding="utf-8"))
            return res, recipe_after

    def test_stale_local_revision_bumps_past_published_revision(self) -> None:
        res, recipe = self._run_bump_case(local_rev=1, remote_rev=3)
        self.assertEqual(res["bumped"], {"tests": {"old_revision": 1, "new_revision": 4}})
        self.assertEqual(recipe["revision"], 4)

    def test_manual_revision_ahead_of_published_is_preserved(self) -> None:
        res, recipe = self._run_bump_case(local_rev=5, remote_rev=3)
        self.assertEqual(res["bumped"], {})
        self.assertEqual(recipe["revision"], 5)

    def test_build_profile_platform_falls_back_to_default_channel(self) -> None:
        old_sha = "1" * 64
        new_sha = "2" * 64
        msha = "3" * 64
        meta = {
            "format": "2",
            "snapshot": "local-test",
            "channel": "local",
            "target": "aarch64-none-elf",
            "arch": "aarch64",
            "platform": "opi6plus",
            "abi": "aarch64-aapcs",
        }
        def rec(rev, sha, size):
            return {
                "name": "init",
                "version": "0.1.0",
                "revision": rev,
                "domain": "runtime",
                "arch": "aarch64",
                "platform": "any",
                "abi": "aarch64-aapcs",
                "type": "user",
                "size": size,
                "sha256": sha,
                "url": f"objects/sha256/{sha}",
                "depends": [],
                "conflicts": [],
                "manifest_sha256": msha,
            }
        def ptr(ch, plat, snap):
            return (
                "ospkg-current-v2\n"
                "format=2\n"
                f"channel={ch}\n"
                "arch=aarch64\n"
                f"platform={plat}\n"
                "abi=aarch64-aapcs\n"
                "sequence=5\n"
                f"snapshot={snap}\n"
                f"release_sha256={'a' * 64}\n"
                "alg=ecdsa-p256-sha256\n"
                "key_id=test\n"
                f"r={'b' * 64}\n"
                f"s={'c' * 64}\n"
            ).encode("utf-8")
        with tempfile.TemporaryDirectory() as td, _MockChannelStore() as srv:
            tmp = Path(td)
            repo = tmp / "repo"
            repo.mkdir()
            (repo / "INDEX.v2").write_bytes(v2.write_index_v2([rec(1, new_sha, 100)], meta))
            srv.objects["channels/testing/aarch64/qemu-virt/aarch64-aapcs/current"] = ptr("testing", "qemu-virt", "snap-t")
            srv.objects["snapshots/snap-t/aarch64/qemu-virt/aarch64-aapcs/INDEX.v2"] = v2.write_index_v2(
                [rec(3, old_sha, 90)],
                {"format": "2", "snapshot": "snap-t", "channel": "testing",
                 "target": "aarch64-none-elf", "arch": "aarch64",
                 "platform": "qemu-virt", "abi": "aarch64-aapcs"},
            )
            recipes_dir = tmp / "recipes"
            (recipes_dir / "init").mkdir(parents=True)
            recipe_path = recipes_dir / "init" / "recipe.json"
            recipe_path.write_text(
                json.dumps({"name": "init", "version": "0.1.0", "revision": 1}), encoding="utf-8"
            )
            policy = tmp / "policy.json"
            policy.write_text(json.dumps({"store": {"url": srv.url}}), encoding="utf-8")
            lock_path = tmp / "packages.lock"
            lock_path.write_text(
                json.dumps({
                    "format": 2,
                    "targets": {
                        "aarch64-opi6plus": {
                            "arch": "aarch64",
                            "platform": "opi6plus",
                            "abi": "aarch64-aapcs",
                            "build_profile": "aarch64-clang",
                            "packages": {"init": {"source": "native", "revision": 1}},
                        }
                    },
                }),
                encoding="utf-8",
            )
            res = auto_bump_revision.check_and_bump(
                repo_dir=repo,
                lock_path=lock_path,
                profile="aarch64-opi6plus",
                policy_path=policy,
                recipes_dir=recipes_dir,
                base_url=srv.url,
            )
            self.assertEqual(res["bumped"], {"init": {"old_revision": 1, "new_revision": 4}})
            self.assertEqual(json.loads(recipe_path.read_text(encoding="utf-8"))["revision"], 4)

    def test_o1_channel_index_bump_and_apply_lock(self) -> None:
        old_sha = "1" * 64
        new_sha = "2" * 64
        msha = "3" * 64
        sdk_sha = "a" * 64
        meta = {
            "format": "2",
            "snapshot": "local-test",
            "channel": "local",
            "target": "x86_64-unknown-none",
            "arch": "x86_64",
            "platform": "x86_64-uefi",
            "abi": "x86_64-sysv",
        }
        local_rec = self._rec("tests", 1, new_sha, msha, 100)
        unchanged_rec = self._rec("fand", 1, old_sha, msha, 50)
        testing_rec = self._rec("tests", 1, old_sha, msha, 90)
        stable_rec = self._rec("tests", 2, old_sha, msha, 95)

        with tempfile.TemporaryDirectory() as td, _MockChannelStore() as srv:
            tmp = Path(td)
            repo = tmp / "repo"
            repo.mkdir()
            (repo / "INDEX.v2").write_bytes(v2.write_index_v2([local_rec, unchanged_rec], meta))

            # testing has rev 1 (old), stable has rev 2 (old) -> must bump directly to rev 3 in 4 GETs
            srv.objects["channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"] = _pointer("testing", "snap-t")
            srv.objects["snapshots/snap-t/x86_64/x86_64-uefi/x86_64-sysv/INDEX.v2"] = v2.write_index_v2(
                [testing_rec, unchanged_rec], dict(meta, snapshot="snap-t", channel="testing")
            )
            srv.objects["channels/stable/x86_64/x86_64-uefi/x86_64-sysv/current"] = _pointer("stable", "snap-s")
            srv.objects["snapshots/snap-s/x86_64/x86_64-uefi/x86_64-sysv/INDEX.v2"] = v2.write_index_v2(
                [stable_rec, unchanged_rec], dict(meta, snapshot="snap-s", channel="stable")
            )

            recipes_dir = tmp / "recipes"
            (recipes_dir / "tests").mkdir(parents=True)
            recipe_path = recipes_dir / "tests" / "recipe.json"
            recipe_path.write_text(json.dumps({"name": "tests", "version": "0.1.0", "revision": 1}), encoding="utf-8")
            policy = tmp / "policy.json"
            policy.write_text(json.dumps({"store": {"url": srv.url}}), encoding="utf-8")

            def make_pkg(name: str, sha: str, size: int) -> dict:
                fp = plan.compute_output_fingerprint(
                    {
                        "package": name,
                        "name": name,
                        "version": "0.1.0",
                        "revision": 1,
                        "source": "native",
                        "recipe_digest": "b" * 64,
                        "source_digest": "c" * 64,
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
                    "source": "native",
                    "version": "0.1.0",
                    "revision": 1,
                    "recipe_path": f"config/packages/{name}",
                    "recipe_digest": "b" * 64,
                    "source_digest": "c" * 64,
                    "outputs": {
                        name: {
                            "digest": sha,
                            "size": size,
                            "fingerprint": fp,
                            "build_edges": [],
                            "build_inputs": [],
                            "runtime_edges": [],
                        }
                    },
                }

            lock_path = tmp / "packages.lock"
            lock_path.write_text(
                json.dumps(
                    {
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
                                    "tests": make_pkg("tests", new_sha, 100),
                                    "fand": make_pkg("fand", old_sha, 50),
                                },
                            }
                        },
                    }
                ),
                encoding="utf-8",
            )

            bumps_out = tmp / "bumped.json"
            res = auto_bump_revision.check_and_bump(
                repo_dir=repo,
                lock_path=lock_path,
                profile="x86_64-clang",
                policy_path=policy,
                recipes_dir=recipes_dir,
                out_path=bumps_out,
                base_url=srv.url,
            )
            # Strictly O(1): 2 GETs per channel (current + INDEX.v2) = 4 total
            self.assertEqual(len(srv.hits), 4)
            self.assertEqual(res["bumped"], {"tests": {"old_revision": 1, "new_revision": 3}})
            self.assertEqual(json.loads(recipe_path.read_text())["revision"], 3)

            eff_lock = tmp / "packages.lock.effective"
            auto_bump_revision.apply_bumps_to_lock(
                lock_path=lock_path,
                bump_files=[bumps_out],
                recipes_dir=recipes_dir,
                out_path=eff_lock,
            )
            doc = json.loads(eff_lock.read_text())
            self.assertEqual(doc["targets"]["x86_64-clang"]["packages"]["tests"]["revision"], 3)
            self.assertEqual(doc["targets"]["x86_64-clang"]["packages"]["fand"]["revision"], 1)


if __name__ == "__main__":
    unittest.main()
