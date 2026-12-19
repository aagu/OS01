#!/usr/bin/env python3
"""Host-side tests for the local ospkg v2 repository and image composition.

The tests exercise the deterministic v2 package format (PKGINFO/MANIFEST),
local snapshot layout (release.json / INDEX.v2 / objects/sha256), native recipe
selection, empty-tree composition into rootfs manifest + installed.db + per
package file lists, and every rejection rule required by design §5.3, §6, §7.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2  # noqa: E402
from tools.pkg.compose import (  # noqa: E402
    ComposeError,
    compose_repo,
    validate_esp_entries,
)

FIXTURE = ROOT / "tools" / "tests" / "fixtures" / "ospkg-v2"
VALID_REPO = FIXTURE / "valid"
CORRUPT_DIR = FIXTURE / "corrupt"
EXPECTED = FIXTURE / "expected"

X86_TARGET = {
    "profile": "x86_64-clang",
    "arch": "x86_64",
    "platform": "x86_64-uefi",
    "abi": "x86_64-sysv",
}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def make_release(repo: Path, *, snapshot: str, target: dict) -> None:
    index_bytes = (repo / "INDEX.v2").read_bytes()
    release = {
        "format": 2,
        "channel": "local",
        "snapshot": snapshot,
        "target": target["profile"],
        "arch": target["arch"],
        "platform": target["platform"],
        "abi": target["abi"],
        "index": "INDEX.v2",
        "index_sha256": sha256(index_bytes),
    }
    (repo / "release.json").write_text(
        json.dumps(release, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )


def write_pkg(
    repo: Path,
    *,
    name: str,
    version: str = "1.0.0",
    revision: int = 1,
    domain: str = "runtime",
    arch: str = "x86_64",
    platform: str = "any",
    abi: str = "x86_64-sysv",
    type_: str = "user",
    files: list[tuple[str, bytes, str]] | None = None,
    links: list[tuple[str, str]] | None = None,
    deps: list[str] | None = None,
    conflicts: list[str] | None = None,
    license_: str = "MIT",
    protected: bool = False,
    config_files: list[str] | None = None,
    instance_dirs: list[str] | None = None,
    services: list[str] | None = None,
    startup: list[str] | None = None,
    applets: list[str] | None = None,
    license_files: list[str] | None = None,
    description: str = "fixture package",
    test_only: bool = False,
    reboot_required: bool = False,
) -> dict:
    repo.mkdir(parents=True, exist_ok=True)
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": domain,
        "arch": arch,
        "platform": platform,
        "abi": abi,
        "type": type_,
        "reboot_required": reboot_required,
        "deps": deps or [],
        "conflicts": conflicts or [],
        "description": description,
        "license": license_,
        "protected": protected,
        "config_files": config_files or [],
        "instance_dirs": instance_dirs or [],
        "services": services or [],
        "startup": startup or [],
        "applets": applets or [],
        "license_files": license_files or [],
        "test_only": test_only,
    }
    archive, record = v2.build_package_archive(
        pkg, files or [], links or [], compression="gzip"
    )
    obj_dir = repo / "objects" / "sha256"
    obj_dir.mkdir(parents=True, exist_ok=True)
    (obj_dir / record["sha256"]).write_bytes(archive)
    # append/replace record in INDEX.v2
    index_path = repo / "INDEX.v2"
    if index_path.is_file():
        meta, records = v2.parse_index_v2(index_path.read_bytes())
    else:
        meta, records = {}, []
    records = [r for r in records if r["name"] != name]
    records.append(record)
    records.sort(key=lambda r: r["name"])
    meta.update(
        {
            "format": "2",
            "snapshot": "fixture-local",
            "channel": "local",
            "target": "x86_64-clang",
            "arch": "x86_64",
            "platform": "x86_64-uefi",
            "abi": "x86_64-sysv",
        }
    )
    index_path.write_bytes(v2.write_index_v2(records, meta))
    make_release(repo, snapshot="fixture-local", target=X86_TARGET)
    return record


def run_cli(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, *args],
        cwd=str(cwd or ROOT),
        text=True,
        capture_output=True,
    )


ELF_X86 = (
    b"\x7fELF\x02\x01\x01\x00" + b"\x00" * 8
    + (3).to_bytes(2, "little")   # e_type ET_DYN
    + (62).to_bytes(2, "little")  # e_machine x86_64
    + (1).to_bytes(4, "little")   # e_version
    + (0).to_bytes(8, "little")   # e_entry
    + (64).to_bytes(8, "little")  # e_phoff
    + (0).to_bytes(8, "little")   # e_shoff
    + (0).to_bytes(4, "little")   # e_flags
    + (64).to_bytes(2, "little")  # e_ehsize
    + (56).to_bytes(2, "little")  # e_phentsize
    + (0).to_bytes(2, "little")   # e_phnum
    + (0).to_bytes(2, "little")   # e_shentsize
    + (0).to_bytes(2, "little")   # e_shnum
    + (0).to_bytes(2, "little")   # e_shstrndx
)


class ComposeFixtureTests(unittest.TestCase):
    def test_valid_fixture_repo_composes_expected_tables(self) -> None:
        self.assertTrue((VALID_REPO / "README.md").is_file() or (FIXTURE / "README.md").is_file())
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            result = compose_repo(
                repo=VALID_REPO,
                image_set_dir=FIXTURE / "image-sets",
                image_set="valid",
                target=X86_TARGET,
                staging_dir=td_p / "staging",
                out_dir=td_p / "out",
                manifest_path=td_p / "out" / "rootfs.manifest",
            )
            self.assertEqual(
                (td_p / "out" / "installed.db").read_text(encoding="utf-8"),
                (EXPECTED / "installed.db").read_text(encoding="utf-8"),
            )
            self.assertEqual(
                (td_p / "out" / "file-table.tsv").read_text(encoding="utf-8"),
                (EXPECTED / "files.tsv").read_text(encoding="utf-8"),
            )
            for name in result["packages"]:
                self.assertEqual(
                    (td_p / "out" / "files" / f"{name}.list").read_text(encoding="utf-8"),
                    (EXPECTED / "files" / f"{name}.list").read_text(encoding="utf-8"),
                )
            self.assertTrue((td_p / "staging" / "var/lib/pkg/installed.db").is_file())
            self.assertTrue((td_p / "out" / "esp.manifest").is_file())

    def test_corrupt_fixture_samples_are_rejected(self) -> None:
        cases = sorted(p.name for p in CORRUPT_DIR.iterdir() if p.is_dir())
        self.assertIn("identity-mismatch", cases)
        self.assertIn("manifest-mismatch", cases)
        self.assertIn("cross-platform", cases)
        self.assertIn("duplicate-path", cases)
        self.assertIn("host-package", cases)
        with tempfile.TemporaryDirectory() as td:
            for case in cases:
                with self.subTest(case=case):
                    td_p = Path(td) / case
                    with self.assertRaises(ComposeError):
                        compose_repo(
                            repo=CORRUPT_DIR / case,
                            image_set_dir=CORRUPT_DIR / case / "image-sets",
                            image_set="case",
                            target=X86_TARGET,
                            staging_dir=td_p / "staging",
                            out_dir=td_p / "out",
                            manifest_path=td_p / "out" / "rootfs.manifest",
                        )

    def test_duplicate_path_lists_path_and_owners(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="alpha", files=[("/bin/shared", b"a\n", "0755")])
            write_pkg(repo, name="beta", files=[("/bin/shared", b"b\n", "0755")])
            self._write_set(td_p, "dup", ["alpha", "beta"])
            with self.assertRaises(ComposeError) as ctx:
                self._compose(td_p, repo, "dup", td_p / "out")
            msg = str(ctx.exception)
            self.assertIn("/bin/shared", msg)
            self.assertIn("alpha", msg)
            self.assertIn("beta", msg)

    def test_host_package_mixed_into_image_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="hosttool", domain="host", files=[("/usr/bin/tool", ELF_X86, "0755")])
            self._write_set(td_p, "host", ["hosttool"])
            with self.assertRaises(ComposeError) as ctx:
                self._compose(td_p, repo, "host", td_p / "out")
            self.assertIn("host", str(ctx.exception).lower())

    def test_symlink_parent_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="provider", files=[("/bin/busybox", ELF_X86, "0755")],
                      links=[("/bin/foo", "busybox")])
            write_pkg(repo, name="child", files=[("/bin/foo/child", b"x", "0644")])
            self._write_set(td_p, "linkparent", ["provider", "child"])
            with self.assertRaises(ComposeError) as ctx:
                self._compose(td_p, repo, "linkparent", td_p / "out")
            msg = str(ctx.exception)
            self.assertIn("/bin/foo", msg)
            self.assertIn("/bin/foo/child", msg)

    def test_fat_alias_conflict_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            src_a = td_p / "a"; src_a.write_bytes(b"a")
            src_b = td_p / "b"; src_b.write_bytes(b"b")
            with self.assertRaises(ComposeError) as ctx:
                validate_esp_entries(
                    [("/EFI/BOOT/BOOTX64.EFI", src_a), ("/efi/boot/bootx64.efi", src_b)],
                    ["/EFI", "/EFI/BOOT"],
                )
            self.assertIn("FAT", str(ctx.exception))

    def test_stale_staging_rejected_without_clobbering(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            staging = td_p / "staging"
            staging.mkdir()
            (staging / "leftover").write_text("keep", encoding="utf-8")
            with self.assertRaises(ComposeError) as ctx:
                compose_repo(
                    repo=VALID_REPO,
                    image_set_dir=FIXTURE / "image-sets",
                    image_set="valid",
                    target=X86_TARGET,
                    staging_dir=staging,
                    out_dir=td_p / "out",
                    manifest_path=td_p / "out" / "rootfs.manifest",
                )
            self.assertIn("staging", str(ctx.exception).lower())
            self.assertEqual((staging / "leftover").read_text(encoding="utf-8"), "keep")

    def test_bad_elf_rejected_normal_and_separate_test_set(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="badapp", files=[("/bin/badapp", b"\x7fELF\x02\x01" + b"\x00" * 8, "0755")])
            write_pkg(repo, name="init", files=[("/bin/init", ELF_X86, "0755")], protected=True,
                      startup=["tty1:respawn:/bin/sh"])
            write_pkg(repo, name="busybox", files=[("/bin/busybox", ELF_X86, "0755")], applets=["sh"])
            self._write_set(td_p, "normal", ["init", "busybox", "badapp"])
            with self.assertRaises(ComposeError):
                self._compose(td_p, repo, "normal", td_p / "out")
            self._write_set(td_p, "test-bad-elf", ["init", "busybox", "badapp"],
                            allow_test_payload=True)
            compose_repo(
                repo=repo,
                image_set_dir=td_p / "sets",
                image_set="test-bad-elf",
                target=X86_TARGET,
                staging_dir=td_p / "staging2",
                out_dir=td_p / "out2",
                manifest_path=td_p / "out2" / "rootfs.manifest",
            )

    def test_missing_init_rejected_and_no_init_test_variant_separate(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="busybox", files=[("/bin/busybox", ELF_X86, "0755")], applets=["sh"])
            self._write_set(td_p, "normal", ["busybox"])
            with self.assertRaises(ComposeError) as ctx:
                self._compose(td_p, repo, "normal", td_p / "out")
            self.assertIn("init", str(ctx.exception).lower())
            self._write_set(td_p, "test-no-init", ["busybox"], require_init=False)
            compose_repo(
                repo=repo,
                image_set_dir=td_p / "sets",
                image_set="test-no-init",
                target=X86_TARGET,
                staging_dir=td_p / "staging2",
                out_dir=td_p / "out2",
                manifest_path=td_p / "out2" / "rootfs.manifest",
            )

    def test_missing_declared_output_rejected_by_repo_builder(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            recipes = td_p / "recipes"
            pkg_dir = recipes / "demo"
            pkg_dir.mkdir(parents=True)
            recipe = {
                "format": 1,
                "name": "demo",
                "version": "1.0.0",
                "revision": 1,
                "domain": "runtime",
                "type": "user",
                "description": "missing output fixture",
                "license": "MIT",
                "depends": [],
                "conflicts": [],
                "files": [{"path": "/bin/demo", "from": "artifact/does-not-exist.elf", "mode": "0755"}],
                "links": [],
                "applets": [],
                "services": [],
                "startup": [],
                "config_files": [],
                "instance_dirs": [],
                "license_files": [],
                "protected": False,
            }
            (pkg_dir / "recipe.json").write_text(json.dumps(recipe), encoding="utf-8")
            sets = td_p / "sets"
            sets.mkdir()
            (sets / "demo.json").write_text(json.dumps({
                "format": 1, "goal": "image", "name": "demo", "roots": ["demo"]
            }), encoding="utf-8")
            build = td_p / "build"
            (build / "artifacts" / "user").mkdir(parents=True)
            (build / "sysroot").mkdir(parents=True)
            res = run_cli(
                "scripts/mk_pkg_repo.py",
                "--format", "2",
                "--arch", "x86_64", "--platform", "x86_64-uefi", "--abi", "x86_64-sysv",
                "--profile", "x86_64-clang",
                "--build-dir", str(build),
                "--artifact-dir", str(build / "artifacts" / "user"),
                "--sysroot", str(build / "sysroot"),
                "--recipes-dir", str(recipes),
                "--external-config", str(td_p / "no-external.json"),
                "--set-dir", str(sets), "--set", "demo",
                "--compression", "gzip",
                "--output", str(td_p / "repo"),
            )
            self.assertNotEqual(res.returncode, 0, res.stdout + res.stderr)
            combined = res.stdout + res.stderr
            self.assertIn("demo", combined)
            self.assertIn("does-not-exist.elf", combined)

    def test_missing_license_file_and_service_command_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="app", files=[("/bin/app", ELF_X86, "0755")],
                      license_files=["/usr/share/licenses/app/LICENSE"])
            self._write_set(td_p, "lic", ["app"], require_init=False)
            with self.assertRaises(ComposeError):
                self._compose(td_p, repo, "lic", td_p / "out")
            repo2 = td_p / "repo2"
            write_pkg(repo2, name="svc", files=[("/bin/app", ELF_X86, "0755")],
                      services=["daemon=/bin/missing"])
            self._write_set(td_p, "svc", ["svc"], require_init=False)
            with self.assertRaises(ComposeError):
                self._compose(td_p, repo2, "svc", td_p / "out2")

    def test_real_base_set_plan_resolves(self) -> None:
        res = run_cli(
            "tools/pkg/plan.py", "--explain",
            "--profile", "x86_64-clang",
            "--lock", "config/packages.lock",
            "--set-dir", "config/image-sets",
            "--set", "base",
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("image_set=base", res.stdout)
        self.assertIn("roots:", res.stdout)
        self.assertNotIn("dropbear", res.stdout)
        self.assertNotIn("tcc", res.stdout)

    def _write_set(
        self,
        td_p: Path,
        name: str,
        roots: list[str],
        **extra,
    ) -> None:
        sets = td_p / "sets"
        sets.mkdir(parents=True, exist_ok=True)
        data = {"format": 1, "goal": "image", "name": name, "roots": roots}
        data.update(extra)
        (sets / f"{name}.json").write_text(json.dumps(data), encoding="utf-8")

    def _compose(self, td_p: Path, repo: Path, set_name: str, out: Path) -> dict:
        return compose_repo(
            repo=repo,
            image_set_dir=td_p / "sets",
            image_set=set_name,
            target=X86_TARGET,
            staging_dir=td_p / f"staging-{set_name}-{out.name}",
            out_dir=out,
            manifest_path=out / "rootfs.manifest",
        )


if __name__ == "__main__":
    unittest.main()
