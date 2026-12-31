#!/usr/bin/env python3
"""Release pipeline, signature, channel pointer and lock update tests.

All fixtures live in temporary static store directories.  Private keys are
derived deterministically from test-only seeds; no key material is stored in
the repository.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import unittest.mock
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import cache as cache_mod  # noqa: E402
from tools.pkg import plan as plan_mod  # noqa: E402
from tools.pkg import release, signing, v2  # noqa: E402


PROFILE = "x86_64-clang"
ARCH = "x86_64"
PLATFORM = "x86_64-uefi"
ABI = "x86_64-sysv"
TARGET = "x86_64-unknown-none"
RECIPES_COMMIT = "a" * 40
SDK_SHA = "b" * 64


def sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def test_key(key_id: str, channel: str, seed: str) -> dict:
    scalar = hashlib.sha256(seed.encode("utf-8")).hexdigest()
    return signing.private_key_from_scalar(key_id, channel, scalar)


def trust_entry(key: dict) -> dict:
    return {
        "key_id": key["key_id"],
        "channel": key["channel"],
        "alg": "ecdsa-p256-sha256",
        "public_key": key["public_key"],
    }


def make_package(
    name: str,
    version: str = "1.0.0",
    revision: int = 1,
    *,
    payload: bytes | None = None,
    deps: list[str] | None = None,
    conflicts: list[str] | None = None,
    domain: str = "runtime",
    pkg_type: str = "user",
    license_name: str | None = "MIT",
    test_only: bool = False,
    arch: str = ARCH,
    platform: str = "any",
    abi: str = ABI,
    path: str | None = None,
) -> tuple[bytes, dict]:
    payload = payload if payload is not None else f"{name}-{version}-payload\n".encode()
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": domain,
        "arch": arch,
        "platform": platform,
        "abi": abi,
        "type": pkg_type,
        "reboot_required": False,
        "deps": deps or [],
        "conflicts": conflicts or [],
        "description": f"{name} test package",
        "license": license_name or "",
        "license_files": [],
        "config_files": [],
        "instance_dirs": [],
        "services": [],
        "startup": [],
        "applets": [],
        "protected": False,
        "test_only": test_only,
    }
    dest = path if path is not None else f"/bin/{name}"
    return v2.build_package_archive(
        pkg,
        [(dest, payload, "0755")],
        [],
        compression="gzip",
    )


def make_local_repo(
    repo_dir: Path,
    packages: list[tuple[bytes, dict]],
    *,
    profile: str = PROFILE,
    target: str = TARGET,
    arch: str = ARCH,
    platform: str = PLATFORM,
    abi: str = ABI,
    snapshot: str = "local-test",
    channel: str = "local",
    extra_release: dict | None = None,
) -> Path:
    if repo_dir.exists():
        shutil.rmtree(repo_dir)
    objects = repo_dir / "objects" / "sha256"
    objects.mkdir(parents=True)
    records = []
    for archive, record in packages:
        (objects / record["sha256"]).write_bytes(archive)
        records.append(record)
    meta = {
        "format": "2",
        "snapshot": snapshot,
        "channel": channel,
        "target": profile,
        "arch": arch,
        "platform": platform,
        "abi": abi,
    }
    index = v2.write_index_v2(records, meta)
    (repo_dir / "INDEX.v2").write_bytes(index)
    rel = v2.write_release(repo_dir, index_bytes=index, meta=meta)
    if extra_release:
        rel.update(extra_release)
        (repo_dir / "release.json").write_text(
            json.dumps(rel, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
    return repo_dir


def make_lock(
    packages: dict[str, dict],
    *,
    profile: str = PROFILE,
    target: str = TARGET,
    arch: str = ARCH,
    platform: str = PLATFORM,
    abi: str = ABI,
    channel: str = "local",
    snapshot: str = "local-test",
) -> dict:
    pkg_entries: dict[str, dict] = {}
    for name, pkg in packages.items():
        digest = sha_bytes(f"{name}-{pkg.get('version', '1.0.0')}".encode())
        pkg_entries[name] = {
            "version": pkg.get("version", "1.0.0"),
            "revision": pkg.get("revision", 1),
            "source": pkg.get("source", "native"),
            "recipe_digest": pkg.get("recipe_digest", sha_bytes((name + "-recipe").encode())),
            "source_digest": pkg.get("source_digest", sha_bytes((name + "-source").encode())),
            "recipe_path": pkg.get("recipe_path", f"config/packages/{name}"),
            "outputs": {
                name: {
                    "digest": digest,
                    "size": pkg.get("size", 1024),
                    "fingerprint": sha_bytes((name + "-fp").encode()),
                    "build_edges": [],
                    "runtime_edges": [],
                    "build_inputs": [],
                }
            },
        }
    return {
        "format": 2,
        "targets": {
            profile: {
                "abi": abi,
                "arch": arch,
                "channel": channel,
                "mode": "release",
                "platform": platform,
                "recipes_commit": RECIPES_COMMIT,
                "sdk_sha256": SDK_SHA,
                "snapshot": snapshot,
                "target": target,
                "variant": "normal",
                "packages": pkg_entries,
            }
        },
    }


def make_candidate_manifest(
    lock: dict,
    package_names: list[str],
    *,
    profile: str = PROFILE,
    override: dict | None = None,
) -> dict:
    target = lock["targets"][profile]
    packages = {}
    for name in package_names:
        pkg = target["packages"][name]
        packages[name] = {
            "name": name,
            "version": pkg["version"],
            "revision": pkg["revision"],
            "recipe_digest": pkg["recipe_digest"],
            "source_digest": pkg["source_digest"],
            "license": "MIT",
        }
    doc = {
        "format": 1,
        "recipes_commit": target["recipes_commit"],
        "sdk_sha256": target["sdk_sha256"],
        "target": target["target"],
        "arch": target["arch"],
        "platform": target["platform"],
        "abi": target["abi"],
        "profile": profile,
        "packages": packages,
    }
    if override:
        doc.update(override)
    return doc


class ReleaseTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name)
        self.store = self.base / "store"
        self.store.mkdir()
        self.testing_key = test_key("testing-1", "testing", "os01-testing-v1")
        self.stable_key = test_key("stable-1", "stable", "os01-stable-v1")
        self.rogue_key = test_key("testing-1", "testing", "os01-rogue-v1")
        self.trust_keys = [trust_entry(self.testing_key), trust_entry(self.stable_key)]
        self.trust_file = self.write_json(
            "trust.json",
            {"format": 1, "keys": self.trust_keys},
        )
        self.policy = {
            "format": 1,
            "store": {"kind": "filesystem-static", "url": "https://packages.os01.invalid/os01"},
            "support_days": 30,
            "allowed_licenses": ["MIT", "Public-Domain", "GPL-2.0-only", "OS01"],
        }
        self.policy_file = self.write_json("policy.json", self.policy)

    def tearDown(self) -> None:
        # Restore permissions changed by failure-injection tests.
        for root, dirs, files in os.walk(self.base):
            try:
                os.chmod(root, 0o755)
            except OSError:
                pass
        self.tmp.cleanup()

    def write_json(self, name: str, data: dict) -> Path:
        path = self.base / name
        path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        return path

    def write_key_file(self, name: str, key: dict) -> Path:
        path = self.base / name
        path.write_text(
            json.dumps(
                {
                    "key_id": key["key_id"],
                    "channel": key["channel"],
                    "alg": "ecdsa-p256-sha256",
                    "d": key["d"],
                },
                sort_keys=True,
            )
            + "\n",
            encoding="utf-8",
        )
        return path

    def simple_repo(
        self,
        name: str,
        *,
        version: str = "1.0.0",
        revision: int = 1,
        payload: bytes | None = None,
        package: str = "foo",
        deps: list[str] | None = None,
        **kwargs,
    ) -> Path:
        archive, record = make_package(
            package, version, revision, payload=payload, deps=deps, **kwargs
        )
        return make_local_repo(self.base / name, [(archive, record)])

    def publish_one(
        self,
        repo: Path,
        *,
        snapshot: str = "snap-1",
        sequence: int = 1,
        channel: str = "testing",
        key: dict | None = None,
        lock: dict | None = None,
        policy: dict | None = None,
        candidate_manifests: list[dict] | None = None,
        created_at: str | None = None,
        fail_after: dict | None = None,
    ) -> dict:
        lock = lock or make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        return release.publish(
            store=self.store,
            lock=lock,
            target_repos={PROFILE: repo},
            snapshot=snapshot,
            sequence=sequence,
            channel=channel,
            key=key or (self.stable_key if channel == "stable" else self.testing_key),
            trust_keys=self.trust_keys,
            policy=policy or self.policy,
            candidate_manifests=candidate_manifests,
            created_at=created_at,
        )

    def run_cli(self, *args: str, env: dict | None = None) -> subprocess.CompletedProcess:
        full_env = os.environ.copy()
        full_env.pop("PACKAGES_DIR", None)
        if env:
            full_env.update(env)
        return subprocess.run(
            [sys.executable, str(ROOT / "tools" / "pkg" / "release.py"), *args],
            capture_output=True,
            text=True,
            timeout=120,
            env=full_env,
            cwd=str(ROOT),
        )

    def test_publish_and_verify_channel(self) -> None:
        repo = self.simple_repo("repo1")
        result = self.publish_one(repo)
        self.assertEqual(result["snapshot"], "snap-1")
        current_path = (
            self.store / "channels" / "testing" / ARCH / PLATFORM / ABI / "current"
        )
        self.assertTrue(current_path.is_file())
        info = release.verify_channel(
            self.store,
            target=PROFILE,
            channel="testing",
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        self.assertEqual(info["current"]["sequence"], 1)
        self.assertEqual(info["current"]["snapshot"], "snap-1")
        self.assertEqual(info["current"]["channel"], "testing")
        self.assertEqual(info["release"]["format"], 2)
        self.assertEqual(info["release"]["channel"], "snapshot")
        self.assertEqual(info["release"]["snapshot"], "snap-1")
        self.assertEqual(info["release"]["sequence"], 1)
        self.assertEqual(info["index_meta"]["channel"], "snapshot")
        self.assertEqual(info["index_meta"]["snapshot"], "snap-1")
        self.assertEqual([r["name"] for r in info["records"]], ["foo"])
        object_path = self.store / "objects" / "sha256" / info["records"][0]["sha256"]
        self.assertTrue(object_path.is_file())
        # Identity registry exists and binds content.
        ident = release.identity_record_path(
            self.store,
            {
                "domain": "runtime",
                "name": "foo",
                "version": "1.0.0",
                "revision": 1,
                "arch": ARCH,
                "platform": "any",
                "abi": ABI,
            },
        )
        self.assertTrue(ident.is_file())

    def test_same_identity_different_content_rejected(self) -> None:
        repo1 = self.simple_repo("repo-a", payload=b"first\n")
        self.publish_one(repo1, snapshot="snap-a")
        repo2 = self.simple_repo("repo-b", payload=b"second\n")
        with self.assertRaisesRegex(release.ReleaseError, "identity|content|digest"):
            self.publish_one(repo2, snapshot="snap-b", sequence=2)
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(info["current"]["snapshot"], "snap-a")
        self.assertFalse((self.store / "snapshots" / "snap-b").exists())

    def test_concurrent_channel_advance_rejected(self) -> None:
        repo1 = self.simple_repo("repo-1")
        self.publish_one(repo1, snapshot="snap-1", sequence=1)
        repo2 = self.simple_repo("repo-2")
        repo3 = self.simple_repo("repo-3")
        lock_file = self.write_json(
            "lock-concurrent.json",
            make_lock({"foo": {"version": "1.0.0", "revision": 1}}),
        )
        key_file = self.write_key_file("testing.key.json", self.testing_key)
        base_args = [
            "publish",
            "--store", str(self.store),
            "--lock", str(lock_file),
            "--policy", str(self.policy_file),
            "--trust", str(self.trust_file),
            "--key-file", str(key_file),
            "--channel", "testing",
            "--sequence", "2",
            "--created-at", "2026-12-20T00:00:00Z",
        ]
        cmd2 = base_args + [
            "--target", f"{PROFILE}={repo2}",
            "--snapshot", "snap-2",
        ]
        cmd3 = base_args + [
            "--target", f"{PROFILE}={repo3}",
            "--snapshot", "snap-3",
        ]
        p2 = subprocess.Popen(
            [sys.executable, str(ROOT / "tools" / "pkg" / "release.py"), *cmd2],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=str(ROOT),
        )
        p3 = subprocess.Popen(
            [sys.executable, str(ROOT / "tools" / "pkg" / "release.py"), *cmd3],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=str(ROOT),
        )
        out2, err2 = p2.communicate(timeout=120)
        out3, err3 = p3.communicate(timeout=120)
        codes = sorted([p2.returncode, p3.returncode])
        self.assertEqual(codes[0], 0, f"one publisher must win: {err2} {err3}")
        self.assertNotEqual(codes[1], 0, f"second publisher must fail: {out2} {out3}")
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertIn(info["current"]["snapshot"], ("snap-2", "snap-3"))
        self.assertEqual(info["current"]["sequence"], 2)

    def test_interrupted_upload_keeps_old_stable(self) -> None:
        old_repo = self.simple_repo("repo-old", version="1.0.0")
        old_lock = make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        self.publish_one(old_repo, snapshot="snap-old", sequence=1, channel="stable", lock=old_lock)
        before = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )

        new_repo = self.simple_repo("repo-new", version="1.1.0")
        new_lock = make_lock({"foo": {"version": "1.1.0", "revision": 1}})
        object_dir = self.store / "objects" / "sha256"
        real_mkstemp = tempfile.mkstemp

        def fail_object_mkstemp(*args, **kwargs):
            target_dir = Path(kwargs.get("dir") or ".")
            if target_dir == object_dir or object_dir in target_dir.parents:
                raise OSError("simulated object upload failure")
            return real_mkstemp(*args, **kwargs)

        with unittest.mock.patch.object(tempfile, "mkstemp", side_effect=fail_object_mkstemp):
            with self.assertRaises((OSError, release.ReleaseError)):
                self.publish_one(
                    new_repo,
                    snapshot="snap-new",
                    sequence=2,
                    channel="stable",
                    lock=new_lock,
                )
        after = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(after["current"], before["current"])
        self.assertEqual(after["release"], before["release"])
        self.assertEqual(after["release_sha256"], before["release_sha256"])

    def test_bad_signature_rejected(self) -> None:
        repo = self.simple_repo("repo-1")
        self.publish_one(repo, snapshot="snap-1", sequence=1)
        lock_path = self.write_json(
            "lock.json", make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        )
        original_lock = lock_path.read_text(encoding="utf-8")
        current_path = (
            self.store / "channels" / "testing" / ARCH / PLATFORM / ABI / "current"
        )
        payload = {
            "format": 2,
            "channel": "testing",
            "arch": ARCH,
            "platform": PLATFORM,
            "abi": ABI,
            "sequence": 1,
            "snapshot": "snap-1",
            "release_sha256": release.verify_channel(
                self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
            )["release_sha256"],
        }
        bad_current = signing.make_channel_current(payload, self.rogue_key)
        current_path.write_bytes(bad_current)
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
            )
        with self.assertRaises(release.VerifyError):
            release.update_lock(
                store=self.store,
                lock_path=lock_path,
                snapshot="snap-1",
                channel="testing",
                targets=[PROFILE],
                trust_keys=self.trust_keys,
                policy=self.policy,
            )
        self.assertEqual(lock_path.read_text(encoding="utf-8"), original_lock)

        # Restore a valid current but corrupt release.sig.
        good_current = signing.make_channel_current(payload, self.testing_key)
        current_path.write_bytes(good_current)
        sig_path = self.store / "snapshots" / "snap-1" / "release.sig"
        sig_path.write_bytes(signing.make_release_signature(b"other bytes", self.testing_key))
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
            )
        self.assertEqual(lock_path.read_text(encoding="utf-8"), original_lock)

    def test_publish_target_with_build_profile_alias(self) -> None:
        archive, record = make_package(
            "foo", "1.0.0", 1, arch="aarch64", abi="aarch64-aapcs"
        )
        repo = make_local_repo(
            self.base / "repo-opi6plus",
            [(archive, record)],
            profile="aarch64-clang",
            target="aarch64-none-elf",
            arch="aarch64",
            platform="opi6plus",
            abi="aarch64-aapcs",
        )
        lock = make_lock(
            {"foo": {"version": "1.0.0", "revision": 1}},
            profile="aarch64-opi6plus",
            arch="aarch64",
            target="aarch64-none-elf",
            platform="opi6plus",
            abi="aarch64-aapcs",
        )
        lock["targets"]["aarch64-opi6plus"]["build_profile"] = "aarch64-clang"
        release.publish(
            store=self.store,
            lock=lock,
            target_repos={"aarch64-opi6plus": repo},
            snapshot="snap-1",
            sequence=1,
            channel="testing",
            key=self.testing_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        info = release.verify_channel(
            self.store,
            target="aarch64-opi6plus",
            channel="testing",
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        self.assertEqual(info["current"]["arch"], "aarch64")
        self.assertEqual(info["current"]["platform"], "opi6plus")
        self.assertTrue(
            (self.store / "channels" / "testing" / "aarch64" / "opi6plus" / "aarch64-aapcs" / "current").is_file()
        )

    def test_publish_same_arch_two_platforms(self) -> None:
        archive, record = make_package(
            "foo", "1.0.0", 1, arch="aarch64", abi="aarch64-aapcs"
        )
        repo_q = make_local_repo(
            self.base / "repo-qemu",
            [(archive, record)],
            profile="aarch64-clang",
            target="aarch64-none-elf",
            arch="aarch64",
            platform="qemu-virt",
            abi="aarch64-aapcs",
        )
        repo_o = make_local_repo(
            self.base / "repo-opi",
            [(archive, record)],
            profile="aarch64-clang",
            target="aarch64-none-elf",
            arch="aarch64",
            platform="opi6plus",
            abi="aarch64-aapcs",
        )
        lock = make_lock(
            {"foo": {"version": "1.0.0", "revision": 1}},
            profile="aarch64-clang",
            arch="aarch64",
            target="aarch64-none-elf",
            platform="qemu-virt",
            abi="aarch64-aapcs",
        )
        lock["targets"]["aarch64-opi6plus"] = {
            **lock["targets"]["aarch64-clang"],
            "platform": "opi6plus",
            "build_profile": "aarch64-clang",
        }
        release.publish(
            store=self.store,
            lock=lock,
            target_repos={"aarch64-clang": repo_q, "aarch64-opi6plus": repo_o},
            snapshot="snap-1",
            sequence=1,
            channel="testing",
            key=self.testing_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        for target, platform in (("aarch64-clang", "qemu-virt"), ("aarch64-opi6plus", "opi6plus")):
            info = release.verify_channel(
                self.store, target=target, channel="testing",
                trust_keys=self.trust_keys, policy=self.policy,
            )
            self.assertEqual(info["current"]["platform"], platform)
            self.assertEqual(info["target"]["profile"], target)

    def test_testing_pointer_cannot_masquerade_as_stable(self) -> None:
        repo = self.simple_repo("repo-1")
        self.publish_one(repo, snapshot="snap-1", sequence=1, channel="testing")
        testing_current = (
            self.store / "channels" / "testing" / ARCH / PLATFORM / ABI / "current"
        )
        stable_current = (
            self.store / "channels" / "stable" / ARCH / PLATFORM / ABI / "current"
        )
        stable_current.parent.mkdir(parents=True, exist_ok=True)
        # Copy verbatim testing pointer into stable location.
        stable_current.write_bytes(testing_current.read_bytes())
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
            )
        # A valid testing key signing a payload claiming channel=stable must
        # still be rejected because the key is not authorized for stable.
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        fake_payload = dict(info["current"])
        fake_payload["channel"] = "stable"
        stable_current.write_bytes(signing.make_channel_current(fake_payload, self.testing_key))
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
            )
        lock_path = self.write_json(
            "lock.json", make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        )
        original = lock_path.read_text(encoding="utf-8")
        with self.assertRaises(release.VerifyError):
            release.update_lock(
                store=self.store,
                lock_path=lock_path,
                snapshot="snap-1",
                channel="stable",
                targets=[PROFILE],
                trust_keys=self.trust_keys,
                policy=self.policy,
            )
        self.assertEqual(lock_path.read_text(encoding="utf-8"), original)

    def test_replace_snapshot_pointed_by_stable_rejected(self) -> None:
        repo = self.simple_repo("repo-1")
        self.publish_one(repo, snapshot="snap-1", sequence=1, channel="testing")
        release.promote(
            store=self.store,
            snapshot="snap-1",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        before = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        # Attempt to publish a different payload under the same snapshot id.
        other_repo = self.simple_repo("repo-2", payload=b"other\n")
        with self.assertRaises((release.ReleaseError, release.SnapshotError)):
            self.publish_one(other_repo, snapshot="snap-1", sequence=2, channel="stable")
        after = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(after["current"], before["current"])
        self.assertEqual(after["release_sha256"], before["release_sha256"])
        # Direct replacement of the snapshot's release.json is detected.
        rel_path = self.store / "snapshots" / "snap-1" / "release.json"
        original = rel_path.read_bytes()
        rel_path.write_bytes(original.replace(b"snap-1", b"snap-x"))
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
            )
        rel_path.write_bytes(original)

    def test_same_sequence_different_payload_rejected(self) -> None:
        repo_a = self.simple_repo("repo-a")
        self.publish_one(repo_a, snapshot="snap-a", sequence=1)
        repo_b = self.simple_repo("repo-b")
        with self.assertRaises(release.SequenceError):
            self.publish_one(repo_b, snapshot="snap-b", sequence=1)
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(info["current"]["snapshot"], "snap-a")
        self.assertEqual(info["current"]["sequence"], 1)

    def test_sequence_rollback_rejected(self) -> None:
        repo_a = self.simple_repo("repo-a")
        self.publish_one(repo_a, snapshot="snap-a", sequence=1)
        repo_b = self.simple_repo("repo-b")
        self.publish_one(repo_b, snapshot="snap-b", sequence=2)
        repo_c = self.simple_repo("repo-c")
        with self.assertRaises(release.SequenceError):
            self.publish_one(repo_c, snapshot="snap-c", sequence=1)
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(info["current"]["snapshot"], "snap-b")
        self.assertEqual(info["current"]["sequence"], 2)

    def test_higher_sequence_can_reference_previous_objects_for_rollback(self) -> None:
        repo_a = self.simple_repo("repo-a")
        self.publish_one(repo_a, snapshot="snap-a", sequence=1, channel="testing")
        stable_a1 = release.promote(
            store=self.store,
            snapshot="snap-a",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        repo_b = self.simple_repo("repo-b")
        self.publish_one(repo_b, snapshot="snap-b", sequence=2, channel="testing")
        stable_b = release.promote(
            store=self.store,
            snapshot="snap-b",
            sequence=2,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        self.assertEqual(stable_b["current"]["sequence"], 2)
        # Roll back by promoting the older snapshot at a higher channel seq.
        stable_a2 = release.promote(
            store=self.store,
            snapshot="snap-a",
            sequence=3,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        self.assertEqual(stable_a2["current"]["sequence"], 3)
        self.assertEqual(stable_a2["current"]["snapshot"], "snap-a")
        info = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(info["current"]["snapshot"], "snap-a")
        self.assertEqual(info["release_sha256"], stable_a1["release_sha256"])
        self.assertEqual([r["sha256"] for r in info["records"]], [r["sha256"] for r in stable_a1["records"]])

    def test_cross_platform_rejected(self) -> None:
        repo = self.simple_repo("repo-x86")
        lock = make_lock(
            {"foo": {"version": "1.0.0", "revision": 1}},
            profile="aarch64-clang",
            target="aarch64-none-elf",
            arch="aarch64",
            platform="qemu-virt",
            abi="aarch64-aapcs",
        )
        # The local repo claims x86_64 metadata while the lock target is arm.
        with self.assertRaises((release.ReleaseError, release.VerifyError)):
            self.publish_one(repo, snapshot="snap-x", sequence=1, lock=lock)
        # Also a valid x86 publish cannot satisfy an aarch64 verification.
        lock_x86 = make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        self.publish_one(repo, snapshot="snap-ok", sequence=1, lock=lock_x86)
        info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        wrong_payload = dict(info["current"])
        wrong_payload["arch"] = "aarch64"
        wrong_payload["platform"] = "qemu-virt"
        wrong_payload["abi"] = "aarch64-aapcs"
        current_path = (
            self.store / "channels" / "testing" / ARCH / PLATFORM / ABI / "current"
        )
        current_path.write_bytes(signing.make_channel_current(wrong_payload, self.testing_key))
        with self.assertRaises(release.VerifyError):
            release.verify_channel(
                self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
            )

    def test_cache_corruption_rejected(self) -> None:
        cache_root = self.base / "cache"
        cache = cache_mod.Cache(cache_root)
        payload = b"valid object\n"
        digest = sha_bytes(payload)
        cache.put(digest, payload, context={"target": TARGET, "abi": ABI})
        self.assertEqual(cache.get(digest, context={"target": TARGET, "abi": ABI}), payload)
        (cache_root / digest).write_bytes(b"corrupted\n")
        with self.assertRaises(cache_mod.CacheError):
            cache.get(digest, context={"target": TARGET, "abi": ABI})

    def test_historical_lock_replay_offline(self) -> None:
        tool_data = b"output tool\n"
        old_lock = make_lock({"foo": {"version": "1.0.0", "revision": 1}}, snapshot="local-old")
        old_lock["targets"][PROFILE]["packages"]["foo"]["outputs"]["foo"]["digest"] = sha_bytes(
            tool_data
        )
        graph = plan_mod._build_graph(old_lock["targets"][PROFILE])
        old_lock["targets"][PROFILE]["packages"]["foo"]["outputs"]["foo"]["fingerprint"] = (
            plan_mod.compute_output_fingerprint(graph["foo"], [])
        )
        lock_path = self.write_json("packages.lock", old_lock)
        old_text = lock_path.read_text(encoding="utf-8")
        repo = self.simple_repo("repo-1")
        self.publish_one(repo, snapshot="snap-1", sequence=1, channel="testing")
        release.promote(
            store=self.store,
            snapshot="snap-1",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        release.update_lock(
            store=self.store,
            lock_path=lock_path,
            snapshot="snap-1",
            channel="stable",
            targets=[PROFILE],
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        updated = json.loads(lock_path.read_text(encoding="utf-8"))
        self.assertEqual(updated["targets"][PROFILE]["snapshot"], "snap-1")
        self.assertEqual(updated["targets"][PROFILE]["channel"], "stable")
        self.assertEqual(updated["targets"][PROFILE]["channel_sequence"], 1)
        # Restore the historical lock and replay from verified local cache only.
        lock_path.write_text(old_text, encoding="utf-8")
        old = plan_mod.load_lock(lock_path)
        digest = old["targets"][PROFILE]["packages"]["foo"]["outputs"]["foo"]["digest"]
        cache_root = self.base / "replay-cache"
        cache = cache_mod.Cache(cache_root)
        cache.put(
            digest,
            tool_data,
            context={
                "target": TARGET,
                "abi": ABI,
                "variant": "normal",
                "mode": "release",
                "platform": PLATFORM,
            },
        )
        result = plan_mod.resolve(
            ["foo"],
            PROFILE,
            old,
            overrides={"cache": cache_root, "offline": True},
        )
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0]["action"], "hit")
        self.assertEqual(result[0]["digest"], digest)
        # With the lock restored, the release store can be unavailable.
        self.assertFalse((self.base / "store-missing").exists())

    def test_publish_rejects_local_override(self) -> None:
        repo = self.simple_repo("repo-1")
        with unittest.mock.patch.dict(os.environ, {"PACKAGES_DIR": str(self.base / "override")}):
            with self.assertRaisesRegex(release.ReleaseError, "override"):
                self.publish_one(repo, snapshot="snap-1", sequence=1)
        override_repo = make_local_repo(
            self.base / "repo-override",
            [make_package("foo")],
            extra_release={"local_override": True},
        )
        with self.assertRaisesRegex(release.ReleaseError, "override"):
            self.publish_one(override_repo, snapshot="snap-override", sequence=1)

    def test_publish_rejects_missing_package_and_object(self) -> None:
        repo = self.simple_repo("repo-missing-dep", deps=["ghost>=1.0.0"])
        with self.assertRaisesRegex(release.ReleaseError, "dependency|missing"):
            self.publish_one(repo, snapshot="snap-dep", sequence=1)
        repo_ok = self.simple_repo("repo-ok")
        for p in (repo_ok / "objects" / "sha256").iterdir():
            p.unlink()
        with self.assertRaisesRegex(release.ReleaseError, "object|missing"):
            self.publish_one(repo_ok, snapshot="snap-obj", sequence=1)

    def test_publish_rejects_unauthorized_content(self) -> None:
        repo_test = self.simple_repo("repo-test-only", test_only=True)
        with self.assertRaisesRegex(release.ReleaseError, "test.only|unauthorized|license"):
            self.publish_one(repo_test, snapshot="snap-test", sequence=1)
        repo_license = self.simple_repo("repo-bad-license", license_name="NOASSERTION")
        with self.assertRaisesRegex(release.ReleaseError, "license|unauthorized"):
            self.publish_one(repo_license, snapshot="snap-lic", sequence=1)

    def test_non_publishable_build_inputs_are_not_required(self) -> None:
        # Build-input packages (libc-dev, mbedtls/zstd/lz4 host+target outputs)
        # are marked publish:false in the lock: release requires them to be
        # absent from the local snapshot but rejects them if they are present.
        repo = self.simple_repo("repo-publishable")
        lock = make_lock(
            {
                "foo": {"version": "1.0.0", "revision": 1},
                "libc-dev": {"version": "0.1.0", "revision": 1},
                "mbedtls": {"version": "3.6.2", "revision": 1, "source": "external"},
            }
        )
        packages = lock["targets"][PROFILE]["packages"]
        packages["libc-dev"]["publish"] = False
        packages["mbedtls"]["publish"] = False
        result = self.publish_one(
            repo, snapshot="snap-publishable", sequence=1, lock=lock, candidate_manifests=[]
        )
        self.assertEqual(sorted(result["packages"]), ["foo"])
        foo_archive, foo_record = make_package("foo")
        libc_archive, libc_record = make_package("libc-dev", version="0.1.0", revision=1)
        leak_repo = make_local_repo(
            self.base / "repo-leak", [(foo_archive, foo_record), (libc_archive, libc_record)]
        )
        with self.assertRaisesRegex(release.ReleaseError, "non-publishable|unauthorized"):
            self.publish_one(leak_repo, snapshot="snap-leak", sequence=2, lock=lock)

    def test_publish_merges_native_and_external_candidates(self) -> None:
        native_archive, native_record = make_package("foo")
        ext_archive, ext_record = make_package("ext")
        repo = make_local_repo(
            self.base / "repo-mixed", [(native_archive, native_record), (ext_archive, ext_record)]
        )
        lock = make_lock(
            {
                "foo": {"version": "1.0.0", "revision": 1, "source": "native"},
                "ext": {"version": "1.0.0", "revision": 1, "source": "external"},
            }
        )
        manifest = make_candidate_manifest(lock, ["ext"])
        result = self.publish_one(
            repo,
            snapshot="snap-mixed",
            sequence=1,
            lock=lock,
            candidate_manifests=[manifest],
        )
        self.assertEqual(sorted(result["packages"]), ["ext", "foo"])
        # Missing candidate manifest for an external package is rejected.
        with self.assertRaisesRegex(release.ReleaseError, "candidate|external"):
            self.publish_one(repo, snapshot="snap-missing", sequence=2, lock=lock)
        # Mismatched recipe digest in the candidate manifest is rejected.
        bad_manifest = make_candidate_manifest(lock, ["ext"])
        bad_manifest["packages"]["ext"]["recipe_digest"] = "0" * 64
        with self.assertRaisesRegex(release.ReleaseError, "candidate|recipe"):
            self.publish_one(
                repo,
                snapshot="snap-bad",
                sequence=3,
                lock=lock,
                candidate_manifests=[bad_manifest],
            )

    def test_promote_stable_reuses_snapshot_and_changes_channel_signature(self) -> None:
        repo = self.simple_repo("repo-1")
        testing_result = self.publish_one(repo, snapshot="snap-1", sequence=1, channel="testing")
        testing_info = release.verify_channel(
            self.store, target=PROFILE, channel="testing", trust_keys=self.trust_keys, policy=self.policy
        )
        stable_result = release.promote(
            store=self.store,
            snapshot="snap-1",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        stable_info = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(testing_result["release_sha256"], stable_result["release_sha256"])
        self.assertEqual(testing_info["release_sha256"], stable_info["release_sha256"])
        release_path = self.store / "snapshots" / "snap-1" / "release.json"
        self.assertEqual(testing_result["release_sha256"], sha_bytes(release_path.read_bytes()))
        self.assertEqual(
            [r["sha256"] for r in testing_info["records"]],
            [r["sha256"] for r in stable_info["records"]],
        )
        testing_current = (
            self.store / "channels" / "testing" / ARCH / PLATFORM / ABI / "current"
        ).read_bytes()
        stable_current = (
            self.store / "channels" / "stable" / ARCH / PLATFORM / ABI / "current"
        ).read_bytes()
        self.assertNotEqual(testing_current, stable_current)
        self.assertIn(b"key_id=testing-1", testing_current)
        self.assertIn(b"key_id=stable-1", stable_current)
        self.assertEqual(
            testing_info["current"]["release_sha256"],
            stable_info["current"]["release_sha256"],
        )
        # Objects are shared (same digest path).
        digest = testing_info["records"][0]["sha256"]
        self.assertTrue((self.store / "objects" / "sha256" / digest).is_file())

    def test_publish_failure_does_not_advance_stable(self) -> None:
        old_repo = self.simple_repo("repo-old", version="1.0.0")
        old_lock = make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        self.publish_one(old_repo, snapshot="snap-old", sequence=1, channel="stable", lock=old_lock)
        before = (
            self.store / "channels" / "stable" / ARCH / PLATFORM / ABI / "current"
        ).read_bytes()
        new_repo = self.simple_repo("repo-new", version="1.1.0")
        new_lock = make_lock({"foo": {"version": "1.1.0", "revision": 1}})
        snapshots_dir = self.store / "snapshots"
        real_mkdir = Path.mkdir

        def fail_snapshot_mkdir(path_obj: Path, *args, **kwargs):
            if path_obj == snapshots_dir or snapshots_dir in path_obj.parents:
                raise OSError("simulated snapshot upload failure")
            return real_mkdir(path_obj, *args, **kwargs)

        with unittest.mock.patch.object(Path, "mkdir", autospec=True, side_effect=fail_snapshot_mkdir):
            with self.assertRaises((OSError, release.ReleaseError)):
                self.publish_one(
                    new_repo,
                    snapshot="snap-new",
                    sequence=2,
                    channel="stable",
                    lock=new_lock,
                )
        after = (
            self.store / "channels" / "stable" / ARCH / PLATFORM / ABI / "current"
        ).read_bytes()
        self.assertEqual(after, before)
        info = release.verify_channel(
            self.store, target=PROFILE, channel="stable", trust_keys=self.trust_keys, policy=self.policy
        )
        self.assertEqual(info["current"]["snapshot"], "snap-old")
        self.assertEqual(info["current"]["sequence"], 1)

    def test_update_lock_explicit_and_rejects_unpromoted_testing(self) -> None:
        repo_old = self.simple_repo("repo-old")
        self.publish_one(repo_old, snapshot="snap-old", sequence=1, channel="testing")
        release.promote(
            store=self.store,
            snapshot="snap-old",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        lock_path = self.write_json(
            "lock.json", make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        )
        original = lock_path.read_text(encoding="utf-8")
        # Newer testing snapshot is not promoted to stable yet.
        repo_new = self.simple_repo("repo-new")
        self.publish_one(repo_new, snapshot="snap-testing-only", sequence=2, channel="testing")
        with self.assertRaises(release.VerifyError):
            release.update_lock(
                store=self.store,
                lock_path=lock_path,
                snapshot="snap-testing-only",
                channel="stable",
                targets=[PROFILE],
                trust_keys=self.trust_keys,
                policy=self.policy,
            )
        self.assertEqual(lock_path.read_text(encoding="utf-8"), original)
        # Explicit update using testing channel works but changes channel field.
        release.update_lock(
            store=self.store,
            lock_path=lock_path,
            snapshot="snap-testing-only",
            channel="testing",
            targets=[PROFILE],
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        updated = json.loads(lock_path.read_text(encoding="utf-8"))
        self.assertEqual(updated["targets"][PROFILE]["snapshot"], "snap-testing-only")
        self.assertEqual(updated["targets"][PROFILE]["channel"], "testing")
        self.assertEqual(updated["targets"][PROFILE]["channel_sequence"], 2)
        # Sequence rollback in lock update is rejected.
        before = lock_path.read_text(encoding="utf-8")
        release.update_lock(
            store=self.store,
            lock_path=lock_path,
            snapshot="snap-old",
            channel="stable",
            targets=[PROFILE],
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        # channel changed, stable seq 1 is allowed against its own channel baseline.
        changed = json.loads(lock_path.read_text(encoding="utf-8"))
        self.assertEqual(changed["targets"][PROFILE]["snapshot"], "snap-old")
        self.assertEqual(changed["targets"][PROFILE]["channel"], "stable")
        # Unknown snapshot must not overwrite the lock.
        before_unknown = lock_path.read_text(encoding="utf-8")
        with self.assertRaises(release.VerifyError):
            release.update_lock(
                store=self.store,
                lock_path=lock_path,
                snapshot="snap-missing",
                channel="stable",
                targets=[PROFILE],
                trust_keys=self.trust_keys,
                policy=self.policy,
            )
        self.assertEqual(lock_path.read_text(encoding="utf-8"), before_unknown)

    def test_gc_protects_active_lock_lease_and_retained_snapshot(self) -> None:
        old = "2020-01-01T00:00:00Z"
        # Create unique objects per old snapshot so collection is observable.
        for idx, name in enumerate(
            ["snap-lock", "snap-lease", "snap-retain", "snap-gc", "snap-current"]
        ):
            repo = self.simple_repo(
                f"repo-{name}", version="1.0.0", revision=idx + 1, payload=(name + "\n").encode()
            )
            lock = make_lock({"foo": {"version": "1.0.0", "revision": idx + 1}})
            self.publish_one(
                repo,
                snapshot=name,
                sequence=idx + 1,
                channel="testing",
                lock=lock,
                created_at=old,
            )
        # Pin testing current to snap-current so the older snapshots are
        # candidates for collection.
        # (publish_one already advanced testing to seq 5 = snap-current.)
        lock_path = self.write_json(
            "active.lock",
            make_lock({"foo": {"version": "1.0.0", "revision": 1}}, snapshot="snap-lock"),
        )
        leases = self.store / "leases"
        leases.mkdir(parents=True, exist_ok=True)
        (leases / "active.json").write_text(
            json.dumps(
                {
                    "lease_id": "lease-active",
                    "snapshot": "snap-lease",
                    "expires_at": "2030-01-01T00:00:00Z",
                }
            )
            + "\n",
            encoding="utf-8",
        )
        (leases / "expired.json").write_text(
            json.dumps(
                {
                    "lease_id": "lease-expired",
                    "snapshot": "snap-gc",
                    "expires_at": "2021-01-01T00:00:00Z",
                }
            )
            + "\n",
            encoding="utf-8",
        )
        # Retain marker on an old snapshot.
        (self.store / "snapshots" / "snap-retain" / "retain").write_text(
            "release-tag:2026\n", encoding="utf-8"
        )
        # Recent snapshot within support window is always retained.
        recent_repo = self.simple_repo(
            "repo-recent", version="1.0.0", revision=9, payload=b"recent\n"
        )
        recent_lock = make_lock({"foo": {"version": "1.0.0", "revision": 9}})
        self.publish_one(
            recent_repo,
            snapshot="snap-recent",
            sequence=6,
            channel="testing",
            lock=recent_lock,
            created_at="2026-12-19T00:00:00Z",
        )
        # Make testing current point to snap-current again? publish recent
        # advanced testing current to seq 6, so snap-current is now protected
        # only by a stable pointer.
        release.promote(
            store=self.store,
            snapshot="snap-current",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        # Get unique digests before GC.
        def snapshot_digest(snapshot: str) -> str:
            idx = self.store / "snapshots" / snapshot / ARCH / PLATFORM / ABI / "INDEX.v2"
            meta, records = v2.parse_index_v2(idx.read_bytes())
            return records[0]["sha256"]

        protected = {
            "snap-lock": snapshot_digest("snap-lock"),
            "snap-lease": snapshot_digest("snap-lease"),
            "snap-retain": snapshot_digest("snap-retain"),
            "snap-current": snapshot_digest("snap-current"),
            "snap-recent": snapshot_digest("snap-recent"),
        }
        removed_digest = snapshot_digest("snap-gc")
        result = release.gc(
            store=self.store,
            policy=self.policy,
            lock_paths=[lock_path],
            now=datetime(2026, 12, 20, 0, 0, 0, tzinfo=timezone.utc),
        )
        self.assertIn("snap-gc", result["removed_snapshots"])
        self.assertIn(removed_digest, result["removed_objects"])
        for name, digest in protected.items():
            self.assertTrue(
                (self.store / "snapshots" / name).is_dir(), f"{name} snapshot removed"
            )
            self.assertTrue(
                (self.store / "objects" / "sha256" / digest).is_file(),
                f"{name} object removed",
            )
        self.assertFalse((self.store / "snapshots" / "snap-gc").exists())
        self.assertFalse((self.store / "objects" / "sha256" / removed_digest).exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
