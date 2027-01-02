#!/usr/bin/env python3
"""End-to-end integration test for OSPKG-9 packaging_revision pipeline.

Exercises:
  1. external.json with packaging_revision > 0
  2. auto_bump_revision.apply_bumps_to_lock() folding packaging_revision into effective lock
  3. release.publish() validating upstream candidate-manifest.json against effective lock
     via _common.upstream_revision_from_effective()
"""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import _common, auto_bump_revision, release, signing, v2  # noqa: E402


class RevisionPipelineIntegrationTests(unittest.TestCase):
    def _write_v2_repo(
        self,
        repo_dir: Path,
        *,
        pkg_name: str,
        version: str,
        effective_rev: int,
        payload: bytes,
    ) -> dict:
        pkg = {
            "name": pkg_name,
            "version": version,
            "revision": effective_rev,
            "domain": "runtime",
            "arch": "x86_64",
            "platform": "any",
            "abi": "x86_64-sysv",
            "type": "user",
            "reboot_required": False,
            "deps": [],
            "conflicts": [],
            "description": f"external test {pkg_name}",
            "license": "MIT",
            "protected": False,
            "test_only": False,
            "license_files": [],
            "config_files": [],
            "instance_dirs": [],
            "services": [],
            "startup": [],
            "applets": [],
        }
        files = [{"path": f"/bin/{pkg_name}", "data": payload, "mode": 0o755}]
        blob, rec = v2.build_package_archive(pkg, files, [], compression="gzip")
        obj_path = repo_dir / "objects" / "sha256" / rec["sha256"]
        obj_path.parent.mkdir(parents=True, exist_ok=True)
        obj_path.write_bytes(blob)
        meta = {
            "format": "2",
            "snapshot": "local-build",
            "channel": "local",
            "target": "x86_64-clang",
            "arch": "x86_64",
            "platform": "x86_64-uefi",
            "abi": "x86_64-sysv",
        }
        idx_bytes = v2.write_index_v2([rec], meta)
        (repo_dir / "INDEX.v2").write_bytes(idx_bytes)
        v2.write_release(repo_dir, index_bytes=idx_bytes, meta=meta)
        return rec

    def test_packaging_revision_full_pipeline_apply_lock_and_publish(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ext_path = root / "external.json"
            lock_path = root / "packages.lock.json"
            eff_lock_path = root / "packages.lock.effective.json"
            repo_dir = root / "repo-x86_64"
            store_dir = root / "store"
            repo_dir.mkdir(parents=True)
            store_dir.mkdir(parents=True)

            # Upstream busybox is version 1.36.1 rev 3; OS01 adds packaging_revision = 2 -> effective rev 5
            upstream_rev = 3
            pkg_rev = 2
            eff_rev = _common.effective_revision(upstream_rev, pkg_rev)
            self.assertEqual(eff_rev, 5)

            ext_doc = {
                "format": 1,
                "packages": {
                    "busybox": {
                        "package": "busybox",
                        "version": "1.36.1",
                        "packaging_revision": pkg_rev,
                        "type": "user",
                        "license": "MIT",
                    }
                },
            }
            ext_path.write_text(json.dumps(ext_doc, indent=2) + "\n", encoding="utf-8")

            rec = self._write_v2_repo(
                repo_dir,
                pkg_name="busybox",
                version="1.36.1",
                effective_rev=eff_rev,
                payload=b"busybox-elf-v1",
            )

            recipes_commit = "a" * 40
            sdk_sha = "b" * 64
            recipe_digest = "c" * 64
            source_digest = "d" * 64
            lock_doc = {
                "format": 2,
                "targets": {
                    "x86_64-clang": {
                        "abi": "x86_64-sysv",
                        "arch": "x86_64",
                        "channel": "testing",
                        "mode": "release",
                        "platform": "x86_64-uefi",
                        "recipes_commit": recipes_commit,
                        "sdk_sha256": sdk_sha,
                        "snapshot": "snap-ospkg9-0",
                        "target": "x86_64-clang",
                        "variant": "normal",
                        "packages": {
                            "busybox": {
                                "source": "external",
                                "version": "1.36.1",
                                "revision": upstream_rev,
                                "recipe_digest": recipe_digest,
                                "source_digest": source_digest,
                                "recipe_path": "packages/busybox",
                                "outputs": {
                                    "busybox": {
                                        "digest": rec["sha256"],
                                        "size": rec["size"],
                                        "fingerprint": "e" * 64,
                                        "build_edges": [],
                                        "runtime_edges": [],
                                        "build_inputs": [],
                                    }
                                },
                            }
                        },
                    }
                },
            }
            lock_path.write_text(json.dumps(lock_doc, indent=2) + "\n", encoding="utf-8")

            # Step 1: apply_bumps_to_lock folds packaging_revision=2 into effective lock (3 -> 5)
            auto_bump_revision.apply_bumps_to_lock(
                lock_path=lock_path,
                bump_files=[],
                recipes_dir=root / "recipes",
                out_path=eff_lock_path,
                external_config=ext_path,
            )
            eff_lock = json.loads(eff_lock_path.read_text(encoding="utf-8"))
            self.assertEqual(
                eff_lock["targets"]["x86_64-clang"]["packages"]["busybox"]["revision"],
                5,
            )

            # Step 2: Candidate manifest from os01-packages reports upstream revision=3
            cand_manifest = {
                "format": 1,
                "recipes_commit": recipes_commit,
                "sdk_sha256": sdk_sha,
                "target": "x86_64-clang",
                "arch": "x86_64",
                "platform": "x86_64-uefi",
                "abi": "x86_64-sysv",
                "profile": "x86_64-clang",
                "packages": {
                    "busybox": {
                        "name": "busybox",
                        "version": "1.36.1",
                        "revision": upstream_rev,
                        "recipe_digest": recipe_digest,
                        "source_digest": source_digest,
                        "license": "MIT",
                    }
                },
            }

            priv = signing.generate_private_key("testing-test-1", "testing")
            trust_keys = [
                {
                    "key_id": priv["key_id"],
                    "channel": "testing",
                    "alg": signing.ALG,
                    "public_key": priv["public_key"],
                }
            ]
            policy = {
                "format": 1,
                "store": {
                    "kind": "filesystem-static",
                    "url": "https://packages.os01.invalid/os01",
                },
                "support_days": 30,
                "allowed_licenses": ["MIT"],
            }

            # Step 3: release.publish() validates candidate manifest (rev 3) against effective lock (rev 5)
            res = release.publish(
                store=store_dir,
                lock=eff_lock,
                target_repos={"x86_64-clang": repo_dir},
                snapshot="snap-ospkg9-1",
                sequence=1,
                channel="testing",
                key=priv,
                trust_keys=trust_keys,
                policy=policy,
                candidate_manifests=[cand_manifest],
                external_config=ext_path,
            )
            self.assertEqual(res["snapshot"], "snap-ospkg9-1")
            self.assertEqual(rec["revision"], 5)

            # Negative check: candidate manifest with wrong upstream revision (4 instead of 3) MUST fail
            bad_cand = json.loads(json.dumps(cand_manifest))
            bad_cand["packages"]["busybox"]["revision"] = upstream_rev + 1
            with self.assertRaises(release.ReleaseError):
                release.publish(
                    store=store_dir,
                    lock=eff_lock,
                    target_repos={"x86_64-clang": repo_dir},
                    snapshot="snap-ospkg9-2",
                    sequence=2,
                    channel="testing",
                    key=priv,
                    trust_keys=trust_keys,
                    policy=policy,
                    candidate_manifests=[bad_cand],
                    external_config=ext_path,
                )


if __name__ == "__main__":
    unittest.main()
