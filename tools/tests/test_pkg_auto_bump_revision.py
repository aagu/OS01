#!/usr/bin/env python3
"""Unit tests for tools/pkg/auto_bump_revision.py."""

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

from tools.pkg import auto_bump_revision, plan, release, v2  # noqa: E402


class _MockIdentityStore:
    def __init__(self) -> None:
        self.objects: dict[str, bytes] = {}
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                rel = urllib.parse.urlparse(self.path).path.lstrip("/")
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

    def __enter__(self) -> _MockIdentityStore:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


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

    def test_bumps_conflicting_native_and_applies_to_lock(self) -> None:
        old_sha = "1" * 64
        new_sha = "2" * 64
        msha = "3" * 64
        sdk_sha = "a" * 64
        rec1 = self._rec("tests", 1, new_sha, msha, 100)
        rec_old1 = self._rec("tests", 1, old_sha, msha, 90)
        rec_old2 = self._rec("tests", 2, old_sha, msha, 95)

        with tempfile.TemporaryDirectory() as td, _MockIdentityStore() as srv:
            tmp = Path(td)
            repo = tmp / "repo"
            repo.mkdir()
            (repo / "INDEX.v2").write_bytes(
                v2.write_index_v2(
                    [rec1],
                    {
                        "format": "2",
                        "snapshot": "local-test",
                        "channel": "local",
                        "target": "x86_64-unknown-none",
                        "arch": "x86_64",
                        "platform": "x86_64-uefi",
                        "abi": "x86_64-sysv",
                    },
                )
            )
            # Mark rev 1 and rev 2 as occupied with old content -> should bump to rev 3
            for r in (rec_old1, rec_old2):
                rel = release.identity_record_path(Path("."), r).as_posix()
                srv.objects[rel] = json.dumps(
                    {"format": 1, "sha256": r["sha256"], "manifest_sha256": msha, "size": r["size"]}
                ).encode("utf-8")

            recipes_dir = tmp / "recipes"
            (recipes_dir / "tests").mkdir(parents=True)
            recipe_path = recipes_dir / "tests" / "recipe.json"
            recipe_path.write_text(json.dumps({"name": "tests", "version": "0.1.0", "revision": 1}), encoding="utf-8")

            policy = tmp / "policy.json"
            policy.write_text(json.dumps({"store": {"url": srv.url}}), encoding="utf-8")

            fp = plan.compute_output_fingerprint(
                {
                    "package": "tests",
                    "name": "tests",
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
                                    "tests": {
                                        "source": "native",
                                        "version": "0.1.0",
                                        "revision": 1,
                                        "recipe_path": "config/packages/tests",
                                        "recipe_digest": "b" * 64,
                                        "source_digest": "c" * 64,
                                        "outputs": {
                                            "tests": {
                                                "digest": new_sha,
                                                "size": 100,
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


if __name__ == "__main__":
    unittest.main()
