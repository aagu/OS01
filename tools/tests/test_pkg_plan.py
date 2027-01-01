#!/usr/bin/env python3
"""Tests for ospkg v2 lock resolution, cache isolation and local overrides."""

from __future__ import annotations

import copy
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2, version_index  # noqa: E402
from tools.pkg.cache import Cache, CacheError  # noqa: E402
from tools.pkg.plan import (  # noqa: E402
    DigestError,
    _build_graph,
    LockError,
    OfflineMissingError,
    PlanError,
    compute_output_fingerprint,
    load_image_set,
    load_lock,
    package_workspace_state,
    resolve,
    validate_lock,
)

FIXTURE = ROOT / "tools" / "tests" / "fixtures" / "pkg-plan"
FIXTURE_LOCK = FIXTURE / "config" / "packages.lock"
SET_DIR = FIXTURE / "config" / "image-sets"
FIXTURE_CACHE = FIXTURE / "cache"
FIXTURE_WORKSPACE = FIXTURE / "workspace"
X86_CONTEXT = {
    "target": "x86_64-unknown-none",
    "abi": "x86_64-sysv",
    "variant": "normal",
    "mode": "release",
    "platform": "x86_64-uefi",
}
ARM_CONTEXT = {
    "target": "aarch64-none-elf",
    "abi": "aarch64-aapcs",
    "variant": "normal",
    "mode": "release",
    "platform": "qemu-virt",
}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def copy_cache(tmp: Path) -> Path:
    idx = 0
    while (tmp / f"cache-copy-{idx}").exists():
        idx += 1
    dst = tmp / f"cache-copy-{idx}"
    shutil.copytree(FIXTURE_CACHE, dst)
    return dst


def by_name(plan: list[dict]) -> dict[str, dict]:
    return {item["name"]: item for item in plan}


class PkgPlanTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.lock = load_lock(FIXTURE_LOCK)
        cls.image_set = load_image_set("base", SET_DIR)
        cls.roots = list(cls.image_set["roots"])

    def _resolve(self, lock: dict | None = None, *, cache: Path | None = None, **overrides):
        opts = {
            "cache": cache if cache is not None else FIXTURE_CACHE,
            "offline": True,
        }
        opts.update(overrides)
        return resolve(self.roots, "x86_64-clang", lock or copy.deepcopy(self.lock), opts)


    def test_native_versioned_dependency_edges(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            recipes = Path(td) / "recipes"
            for name, doc in (
                ("gui-libs", {"name": "gui-libs", "version": "0.2.0", "revision": 1,
                              "depends": [], "test_only": False}),
                ("desktop", {"name": "desktop", "version": "0.1.0", "revision": 6,
                             "depends": ["gui-libs>=0.2.0"], "test_only": False}),
            ):
                pkg_dir = recipes / name
                pkg_dir.mkdir(parents=True)
                (pkg_dir / "recipe.json").write_text(json.dumps(doc), encoding="utf-8")

            pkgs = version_index._load_native_packages_v2(
                recipes_dir=recipes, profile="x86_64-clang"
            )
            desktop = pkgs["desktop"]["outputs"]["desktop"]
            self.assertEqual(desktop["build_edges"], ["gui-libs"])
            self.assertEqual(desktop["runtime_edges"], ["gui-libs"])

            lock_v3 = {
                "format": 3,
                "packages": {},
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
            lock_v2 = version_index.expand_v3_lock_offline(lock_v3, recipes_dir=recipes)
            out = lock_v2["targets"]["x86_64-clang"]["packages"]["desktop"]["outputs"]["desktop"]
            graph = _build_graph(lock_v2["targets"]["x86_64-clang"])
            self.assertEqual(out["build_edges"], ["gui-libs"])
            self.assertEqual(out["runtime_edges"], ["gui-libs"])
            self.assertEqual([item["name"] for item in out["build_inputs"]], ["gui-libs"])
            self.assertEqual(graph["desktop"]["build_edges"], ["gui-libs"])
            self.assertEqual(graph["desktop"]["runtime_edges"], ["gui-libs"])

            name, op, wanted = v2.parse_dep_token("gui-libs>=0.2.0")
            self.assertEqual(name, "gui-libs")
            self.assertFalse(v2.dep_satisfied("0.1.0", op, wanted))
            self.assertTrue(v2.dep_satisfied("0.2.0", op, wanted))

    def test_no_p_checkout_hits_binaries(self) -> None:
        plan = self._resolve()
        named = by_name(plan)
        self.assertEqual(set(named), {"libc", "busybox", "sqlite3", "dte"})
        for entry in plan:
            self.assertEqual(entry["action"], "hit", entry)
            self.assertIn("cache hit", entry["reason"])
            self.assertIn("context target=x86_64-unknown-none", entry["reason"])
        # Build-only inputs are not expanded for cache hits.
        self.assertNotIn("sqlite3-dev", named)
        self.assertNotIn("libc-dev", named)
        order = [e["name"] for e in plan]
        self.assertLess(order.index("libc"), order.index("busybox"))
        self.assertEqual(named["libc"]["chain"], ["busybox", "libc"])
        lock_output = self.lock["targets"]["x86_64-clang"]["packages"]["sqlite3"]["outputs"]["sqlite3"]
        self.assertEqual(named["sqlite3"]["digest"], lock_output["digest"])
        self.assertEqual(named["sqlite3"]["size"], lock_output["size"])

    def test_static_library_change_invalidates_consumer(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cache_root = copy_cache(tmp)
            new_data = b"rebuilt libsqlite3.a payload\n"
            new_digest = sha256(new_data)
            Cache(cache_root).put(new_digest, new_data, context=X86_CONTEXT)
            lock = copy.deepcopy(self.lock)
            target = lock["targets"]["x86_64-clang"]
            sqlite_dev = target["packages"]["sqlite3"]["outputs"]["sqlite3-dev"]
            sqlite_dev["digest"] = new_digest
            sqlite_dev["size"] = len(new_data)
            # Leave sqlite3's stored fingerprint stale: it consumed the old
            # static library digest and must be invalidated even though its
            # version and recipe did not change.
            plan = self._resolve(lock, cache=cache_root)
            named = by_name(plan)
            self.assertEqual(named["sqlite3-dev"]["action"], "hit")
            self.assertEqual(named["sqlite3-dev"]["digest"], new_digest)
            self.assertEqual(named["sqlite3"]["action"], "build")
            self.assertIn("sqlite3-dev", named["sqlite3"]["reason"])
            self.assertEqual(named["busybox"]["action"], "hit")
            self.assertEqual(named["dte"]["action"], "hit")
            order = [e["name"] for e in plan]
            self.assertLess(order.index("sqlite3-dev"), order.index("sqlite3"))
            self.assertLess(order.index("libc-dev"), order.index("sqlite3"))

    def test_unrelated_recipes_commit_does_not_invalidate(self) -> None:
        lock = copy.deepcopy(self.lock)
        lock["targets"]["x86_64-clang"]["recipes_commit"] = "b" * 40
        plan = self._resolve(lock)
        for entry in plan:
            self.assertEqual(entry["action"], "hit", entry)

    def test_wrong_digest_stops(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            # Corrupt a cached object used by the selected closure.
            cache_root = copy_cache(tmp)
            sqlite_digest = self.lock["targets"]["x86_64-clang"]["packages"]["sqlite3"]["outputs"]["sqlite3"]["digest"]
            (cache_root / sqlite_digest).write_bytes(b"corrupt cache object")
            with self.assertRaises(CacheError):
                self._resolve(cache=cache_root)

            # Corrupt the local snapshot object; online resolution must stop
            # with a digest error rather than scheduling a bad fetch.
            store = tmp / "store"
            shutil.copytree(FIXTURE / "objects", store / "objects")
            busybox_digest = self.lock["targets"]["x86_64-clang"]["packages"]["busybox"]["outputs"]["busybox"]["digest"]
            (store / "objects" / "sha256" / busybox_digest).write_bytes(b"corrupt snapshot object")
            empty_cache = tmp / "empty-cache"
            empty_cache.mkdir()
            with self.assertRaises(DigestError):
                self._resolve(
                    cache=empty_cache,
                    offline=False,
                    snapshot_store=store,
                )

            # Malformed lock digest is rejected before any cache access.
            bad = copy.deepcopy(self.lock)
            bad["targets"]["x86_64-clang"]["packages"]["sqlite3"]["outputs"]["sqlite3"]["digest"] = "not-a-digest"
            with self.assertRaises(DigestError):
                validate_lock(bad)

    def test_offline_missing_aggregates_all_items(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            empty = Path(td) / "cache"
            empty.mkdir()
            with self.assertRaises(OfflineMissingError) as ctx:
                self._resolve(cache=empty)
            missing = {item["name"]: item for item in ctx.exception.missing}
            self.assertEqual(set(missing), {"libc", "busybox", "sqlite3", "dte"})
            for item in missing.values():
                self.assertTrue(item["chain"])
                self.assertIn("version", item)
                self.assertIn("prepare", item)
                self.assertIn(item["name"], str(ctx.exception))
            self.assertIn("chain:", str(ctx.exception))
            self.assertIn("prepare:", str(ctx.exception))
            self.assertEqual(len(ctx.exception.plan), 4)

            # A partial cache reports only the missing artifact while keeping
            # the rest of the resolved plan visible.
            partial = copy_cache(Path(td))
            sqlite_digest = self.lock["targets"]["x86_64-clang"]["packages"]["sqlite3"]["outputs"]["sqlite3"]["digest"]
            (partial / sqlite_digest).unlink()
            with self.assertRaises(OfflineMissingError) as ctx2:
                self._resolve(cache=partial)
            self.assertEqual([item["name"] for item in ctx2.exception.missing], ["sqlite3"])
            plan_named = by_name(ctx2.exception.plan)
            self.assertEqual(plan_named["sqlite3"]["action"], "missing")
            self.assertEqual(plan_named["busybox"]["action"], "hit")
            self.assertEqual(plan_named["libc"]["action"], "hit")

    def test_concurrent_cache_fill_has_no_partial_objects(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cache_root = tmp / "cache"
            gate = tmp / "gate"
            data_len = 1024 * 1024
            payload = b"os01-concurrent-cache-fill\n"
            worker = (
                "import sys, time, pathlib\n"
                f"sys.path.insert(0, {str(ROOT)!r})\n"
                "from tools.pkg.cache import Cache\n"
                "cache_root, gate, digest, count = sys.argv[1:5]\n"
                "data = b'os01-concurrent-cache-fill\\n' * int(count)\n"
                "cache = Cache(cache_root)\n"
                "gate_path = pathlib.Path(gate)\n"
                "while not gate_path.exists():\n"
                "    time.sleep(0.001)\n"
                "cache.put(digest, data, {'target':'x86_64-unknown-none','abi':'x86_64-sysv',"
                "'variant':'normal','mode':'release','platform':'x86_64-uefi'})\n"
            )
            count = data_len // len(payload)
            data = payload * count
            digest = sha256(data)
            procs = [
                subprocess.Popen(
                    [sys.executable, "-c", worker, str(cache_root), str(gate), digest, str(count)],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                for _ in range(2)
            ]
            time.sleep(0.1)
            gate.write_text("go\n")
            for proc in procs:
                out, err = proc.communicate(timeout=60)
                self.assertEqual(proc.returncode, 0, f"worker failed: {out}\n{err}")
            cache = Cache(cache_root)
            self.assertEqual(cache.get(digest, X86_CONTEXT), data)
            self.assertEqual((cache_root / digest).read_bytes(), data)
            meta = json.loads((cache_root / ".meta" / f"{digest}.json").read_text())
            self.assertEqual(meta["sha256"], digest)
            self.assertEqual(meta["abi"], "x86_64-sysv")
            leftovers = [
                p.name
                for p in cache_root.rglob("*")
                if p.is_file() and ".tmp" in p.name
            ]
            self.assertEqual(leftovers, [])
            root_entries = {p.name for p in cache_root.iterdir()}
            self.assertEqual(root_entries, {digest, ".meta", ".locks"})

    def test_cache_does_not_cross_abi_or_variant(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cache = Cache(tmp / "cache")
            data = b"abi-sensitive-object"
            digest = sha256(data)
            cache.put(digest, data, context=X86_CONTEXT)
            self.assertEqual(cache.get(digest, X86_CONTEXT), data)
            self.assertIsNone(cache.get(digest, ARM_CONTEXT))
            self.assertIsNone(cache.get(digest, {**X86_CONTEXT, "variant": "systest"}))
            self.assertIsNone(cache.get(digest, {**X86_CONTEXT, "mode": "test"}))
            with self.assertRaises(CacheError):
                cache.put(digest, data, context=ARM_CONTEXT)

            # Same bytes/digest already cached for x86_64 must not satisfy an
            # aarch64 lock entry offline (context mismatch = miss).
            lock = copy.deepcopy(self.lock)
            x86_pkg = lock["targets"]["x86_64-clang"]["packages"]["busybox"]["outputs"]["busybox"]
            arm_pkg = lock["targets"]["aarch64-clang"]["packages"]["busybox"]["outputs"]["busybox"]
            arm_pkg["digest"] = x86_pkg["digest"]
            arm_pkg["size"] = x86_pkg["size"]
            with self.assertRaises(OfflineMissingError) as ctx:
                resolve(
                    ["busybox"],
                    "aarch64-clang",
                    lock,
                    {"cache": FIXTURE_CACHE, "offline": True},
                )
            missing_names = {item["name"] for item in ctx.exception.missing}
            self.assertIn("busybox", missing_names)

            # Metadata variant mismatch is also a miss, not a hit.
            variant_cache = copy_cache(tmp)
            for meta_path in (variant_cache / ".meta").glob("*.json"):
                meta = json.loads(meta_path.read_text())
                meta["variant"] = "systest"
                meta_path.write_text(json.dumps(meta, sort_keys=True) + "\n")
            with self.assertRaises(OfflineMissingError) as ctx2:
                self._resolve(cache=variant_cache)
            self.assertEqual(
                {item["name"] for item in ctx2.exception.missing},
                {"libc", "busybox", "sqlite3", "dte"},
            )

    def test_noarch_domain_shares_cache_across_profiles_and_variants(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            cache = Cache(Path(td) / "cache")
            payload = b"ca-certificates-tar-bytes\n"
            digest = sha256(payload)
            lock = copy.deepcopy(self.lock)
            from tools.pkg.plan import compute_output_fingerprint

            for profile in ("x86_64-clang", "aarch64-clang"):
                t = lock["targets"][profile]
                fp = compute_output_fingerprint(
                    {
                        "name": "ca-certificates",
                        "package": "ca-certificates",
                        "version": "2026.12.3",
                        "revision": 1,
                        "source": "external",
                        "recipe_digest": "1" * 64,
                        "source_digest": "2" * 64,
                        "sdk_sha256": t["sdk_sha256"],
                        "target": t["target"],
                        "abi": t["abi"],
                        "platform": t["platform"],
                        "arch": t["arch"],
                        "variant": t.get("variant", "normal"),
                        "mode": t.get("mode", "release"),
                        "domain": "noarch",
                    },
                    [],
                )
                t["packages"]["ca-certificates"] = {
                    "version": "2026.12.3",
                    "revision": 1,
                    "source": "external",
                    "recipe_digest": "1" * 64,
                    "source_digest": "2" * 64,
                    "outputs": {
                        "ca-certificates": {
                            "domain": "noarch",
                            "digest": digest,
                            "size": len(payload),
                            "fingerprint": fp,
                            "build_edges": [],
                            "runtime_edges": [],
                        }
                    },
                }
            noarch_ctx = {
                "target": "noarch",
                "abi": "noarch",
                "variant": "noarch",
                "mode": "noarch",
                "platform": "noarch",
            }
            cache.put(digest, payload, context=noarch_ctx)
            from tools.pkg.plan import output_cache_context

            for profile in ("aarch64-clang", "x86_64-clang"):
                entries = resolve(
                    ["ca-certificates"],
                    profile,
                    lock,
                    {"cache": cache.root, "offline": True, "variant": "normal", "mode": "release"},
                )
                self.assertEqual(len(entries), 1)
                self.assertEqual(entries[0]["action"], "hit")
                self.assertEqual(entries[0]["context"], noarch_ctx)
                # Variant/mode changes also map to the same neutral context for noarch outputs.
                self.assertEqual(
                    output_cache_context(lock["targets"][profile], "systest", "test", "noarch"),
                    noarch_ctx,
                )

    def test_lock_switch_and_offline_replay(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            cache_root = copy_cache(Path(td))
            first = self._resolve(cache=cache_root)
            self.assertTrue(all(e["action"] == "hit" for e in first))

            switched = copy.deepcopy(self.lock)
            busybox = switched["targets"]["x86_64-clang"]["packages"]["busybox"]["outputs"]["busybox"]
            new_data = b"different snapshot busybox payload\n"
            busybox["digest"] = sha256(new_data)
            busybox["size"] = len(new_data)
            with self.assertRaises(OfflineMissingError) as ctx:
                self._resolve(switched, cache=cache_root)
            self.assertEqual([item["name"] for item in ctx.exception.missing], ["busybox"])
            self.assertEqual(by_name(ctx.exception.plan)["sqlite3"]["action"], "hit")

            # Replaying the old lock offline still hits the original cache.
            replayed = self._resolve(cache=cache_root)
            self.assertTrue(all(e["action"] == "hit" for e in replayed))

            # A local snapshot may not be committed under an official channel.
            official = copy.deepcopy(self.lock)
            official["targets"]["x86_64-clang"]["channel"] = "stable"
            with self.assertRaises(LockError):
                validate_lock(official)
            wrong_local = copy.deepcopy(self.lock)
            wrong_local["targets"]["x86_64-clang"]["snapshot"] = "2026-12-19-official"
            with self.assertRaises(LockError):
                validate_lock(wrong_local)

    def test_packages_dir_override_only_affects_related_closure(self) -> None:
        # An unchanged local workspace is a full cache hit.
        unchanged = self._resolve(packages_dir=FIXTURE_WORKSPACE)
        self.assertTrue(all(e["action"] == "hit" for e in unchanged))
        state_before = package_workspace_state(FIXTURE_WORKSPACE)
        self.assertEqual(len(state_before["worktree_digest"]), 64)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            ws = tmp / "workspace"
            shutil.copytree(FIXTURE_WORKSPACE, ws)
            version_h = ws / "packages" / "dte" / "config" / "version.h"
            version_h.write_text(version_h.read_text() + "\n/* local override */\n")

            changed = self._resolve(packages_dir=ws)
            named = {e["name"]: e for e in changed}
            self.assertEqual(named["dte"]["action"], "build")
            self.assertIn("local recipe override changed: dte", named["dte"]["reason"])
            self.assertIn("workspace=", named["dte"]["reason"])
            self.assertEqual(named["busybox"]["action"], "hit")
            self.assertEqual(named["libc"]["action"], "hit")
            self.assertEqual(named["sqlite3"]["action"], "hit")
            self.assertNotIn("sqlite3", [e["name"] for e in changed if e["action"] == "build"])
            self.assertEqual(named["libc-dev"]["action"], "hit")
            order = [e["name"] for e in changed]
            self.assertLess(order.index("libc-dev"), order.index("dte"))

            state_after = package_workspace_state(ws)
            self.assertNotEqual(state_after["worktree_digest"], state_before["worktree_digest"])

            # An explicit PACKAGES_DIR missing an external package must fail
            # rather than silently falling back to a legacy directory.
            missing_ws = tmp / "missing-ws"
            shutil.copytree(FIXTURE_WORKSPACE, missing_ws)
            shutil.rmtree(missing_ws / "packages" / "dte")
            with self.assertRaises(PlanError):
                self._resolve(packages_dir=missing_ws)

            # Invalid local recipe content is rejected explicitly.
            bad_ws = tmp / "bad-ws"
            shutil.copytree(FIXTURE_WORKSPACE, bad_ws)
            (bad_ws / "packages" / "sqlite3" / "undeclared.txt").write_text("nope\n")
            with self.assertRaises(PlanError):
                self._resolve(packages_dir=bad_ws)

    def test_materialize_hit_ignores_missing_runtime_dependency(self) -> None:
        """A cached external output must not require cached runtime edges."""
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cache_root = tmp / "cache"
            payload = b"runtime-independent external tool\n"
            tar_buffer = io.BytesIO()
            with tarfile.open(fileobj=tar_buffer, mode="w", format=tarfile.USTAR_FORMAT) as tar:
                info = tarfile.TarInfo(name="bin/tool")
                info.size = len(payload)
                info.mtime = 0
                info.mode = 0o755
                info.uid = 0
                info.gid = 0
                tar.addfile(info, io.BytesIO(payload))
            tar_bytes = tar_buffer.getvalue()
            digest = sha256(tar_bytes)
            Cache(cache_root).put(digest, tar_bytes, context=X86_CONTEXT)

            target = "x86_64-unknown-none"
            abi = "x86_64-sysv"
            platform = "x86_64-uefi"
            sdk_sha = sha256(b"fixture-sdk-materialize")
            runtime_digest = sha256(b"missing native libc object")

            def output_entry(
                pkg_name: str,
                out_name: str,
                version: str,
                source: str,
                recipe_digest: str,
                source_digest: str,
                out_digest: str,
                size: int,
                runtime_edges: list[str],
            ) -> dict:
                node = {
                    "package": pkg_name,
                    "name": out_name,
                    "version": version,
                    "revision": 1,
                    "source": source,
                    "recipe_digest": recipe_digest,
                    "source_digest": source_digest,
                    "sdk_sha256": sdk_sha,
                    "target": target,
                    "abi": abi,
                    "platform": platform,
                    "arch": "x86_64",
                    "variant": "normal",
                    "mode": "release",
                    "digest": out_digest,
                    "size": size,
                    "build_edges": [],
                    "runtime_edges": runtime_edges,
                }
                return {
                    "digest": out_digest,
                    "size": size,
                    "fingerprint": compute_output_fingerprint(node, []),
                    "build_edges": [],
                    "runtime_edges": runtime_edges,
                    "build_inputs": [],
                }

            libc_recipe = sha256(b"native:libc:recipe")
            libc_source = sha256(b"native:libc:source")
            tool_recipe = sha256(b"external:tool:recipe")
            tool_source = sha256(b"external:tool:source")
            lock = {
                "format": 2,
                "targets": {
                    "x86_64-clang": {
                        "snapshot": "local-fixture-materialize",
                        "channel": "local",
                        "recipes_commit": "a" * 40,
                        "sdk_sha256": sdk_sha,
                        "target": target,
                        "abi": abi,
                        "platform": platform,
                        "arch": "x86_64",
                        "variant": "normal",
                        "mode": "release",
                        "packages": {
                            "libc": {
                                "version": "0.1.0",
                                "revision": 1,
                                "source": "native",
                                "recipe_digest": libc_recipe,
                                "source_digest": libc_source,
                                "outputs": {
                                    "libc": output_entry(
                                        "libc",
                                        "libc",
                                        "0.1.0",
                                        "native",
                                        libc_recipe,
                                        libc_source,
                                        runtime_digest,
                                        len(b"missing native libc object"),
                                        [],
                                    )
                                },
                            },
                            "tool": {
                                "version": "1.0.0",
                                "revision": 1,
                                "source": "external",
                                "recipe_digest": tool_recipe,
                                "source_digest": tool_source,
                                "outputs": {
                                    "tool": output_entry(
                                        "tool",
                                        "tool",
                                        "1.0.0",
                                        "external",
                                        tool_recipe,
                                        tool_source,
                                        digest,
                                        len(tar_bytes),
                                        ["libc"],
                                    )
                                },
                            },
                        },
                    }
                },
            }
            validate_lock(lock)
            # Default resolution follows runtime edges and notices the missing
            # native libc object; materialize must scope to the package output.
            with self.assertRaises(OfflineMissingError):
                resolve(
                    ["tool"],
                    "x86_64-clang",
                    lock,
                    {"cache": cache_root, "offline": True},
                )
            scoped = resolve(
                ["tool"],
                "x86_64-clang",
                lock,
                {"cache": cache_root, "offline": True, "follow_runtime": False},
            )
            self.assertEqual([entry["name"] for entry in scoped], ["tool"])
            self.assertEqual(scoped[0]["action"], "hit")

            lock_path = tmp / "packages.lock"
            lock_path.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8")
            stage = tmp / "stage" / "tool"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tools" / "pkg" / "materialize.py"),
                    "--profile",
                    "x86_64-clang",
                    "--lock",
                    str(lock_path),
                    "--package",
                    "tool",
                    "--stage-dir",
                    str(stage),
                    "--cache",
                    str(cache_root),
                    "--offline",
                ],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertEqual((stage / "tool" / "bin" / "tool").read_bytes(), payload)
            metadata = json.loads((stage / "materialize.json").read_text(encoding="utf-8"))
            self.assertEqual(metadata["outputs"]["tool"]["origin"], "cache")
            self.assertEqual(metadata["outputs"]["tool"]["digest"], digest)
            self.assertFalse((cache_root / runtime_digest).exists())

    def test_explain_cli_is_plan_only_and_never_downloads(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            empty_cache = tmp / "cache"
            empty_cache.mkdir()
            cmd = [
                sys.executable,
                str(ROOT / "tools" / "pkg" / "plan.py"),
                "--explain",
                "--profile",
                "x86_64-clang",
                "--lock",
                str(FIXTURE_LOCK),
                "--set-dir",
                str(SET_DIR),
                "--set",
                "base",
                "--goal",
                "image",
                "--snapshot-store",
                str(FIXTURE),
                "--cache",
                str(empty_cache),
                "--offline",
            ]
            proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 3, proc.stdout + proc.stderr)
            self.assertIn("offline:", proc.stderr)
            self.assertIn("prepare:", proc.stderr)
            self.assertIn("chain:", proc.stderr)
            self.assertEqual(list(empty_cache.iterdir()), [])

            # Online explain reports fetch without materializing the cache.
            cmd.remove("--offline")
            proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertEqual(len(proc.stdout.split("[fetch]")) - 1, 4)
            self.assertIn("no downloads or builds were performed", proc.stdout)
            self.assertEqual(list(empty_cache.iterdir()), [])

            # Binary hits print source, chain, reason and estimated bytes.
            cmd.remove("--cache")
            cmd.remove(str(empty_cache))
            fixture_cache_args = [
                sys.executable,
                str(ROOT / "tools" / "pkg" / "plan.py"),
                "--explain",
                "--profile",
                "x86_64-clang",
                "--lock",
                str(FIXTURE_LOCK),
                "--set-dir",
                str(SET_DIR),
                "--set",
                "base",
                "--goal",
                "image",
                "--snapshot-store",
                str(FIXTURE),
                "--cache",
                str(FIXTURE_CACHE),
                "--json",
            ]
            proc = subprocess.run(
                fixture_cache_args, cwd=ROOT, capture_output=True, text=True, timeout=60
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            data = json.loads(proc.stdout)
            self.assertTrue(all(item["action"] == "hit" for item in data["plan"]))
            self.assertFalse((FIXTURE_CACHE / ".locks").exists())

    def test_make_pkg_explain_fixture(self) -> None:
        proc = subprocess.run(
            [
                "make",
                "pkg-explain",
                "GOAL=image",
                "IMAGE_SET=base",
                "PKG_FIXTURES=tools/tests/fixtures/pkg-plan",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("plan (dependency-first):", proc.stdout)
        self.assertIn("[hit] sqlite3", proc.stdout)
        self.assertIn("estimated payload bytes:", proc.stdout)
        self.assertIn("no downloads or builds were performed", proc.stdout)
        self.assertFalse((FIXTURE_CACHE / ".locks").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
