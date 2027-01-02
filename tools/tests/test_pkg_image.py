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

from tools.pkg import image_budget, native, v2  # noqa: E402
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


class ImageSetContractTests(unittest.TestCase):
    """IMAGE_SET selection, optional payload boundaries, path isolation and
    staging invalidation for the production image sets (design §6)."""

    REQUIRED_BASE = {"base-files", "init", "libc", "busybox", "ospkg", "fand"}
    OPTIONAL_PAYLOADS = {
        "dropbear", "desktop", "gui-libs", "tinycc", "games",
        "apps", "tests", "sqlite3", "dte", "doomgeneric",
        "ospkg-v2-sentinel",
    }

    def _closure(self, set_name: str, arch: str = "x86_64") -> list[str]:
        recipes = native.load_native_recipes(ROOT / "config" / "packages")
        external = native.load_external_config(
            ROOT / "config" / "packages" / "external.json"
        )
        roots = native.load_set_roots(set_name, ROOT / "config" / "image-sets")
        available = native.available_packages(recipes, external, arch)
        return native.select_closure(roots, available)

    def _write_set(self, td_p: Path, name: str, roots: list[str], **extra) -> None:
        sets = td_p / "sets"
        sets.mkdir(parents=True, exist_ok=True)
        data = {"format": 1, "goal": "image", "name": name, "roots": roots}
        data.update(extra)
        (sets / f"{name}.json").write_text(json.dumps(data), encoding="utf-8")

    def _make_output(self, *args: str) -> dict[str, str]:
        proc = subprocess.run(
            ["make", "--no-print-directory", *args],
            cwd=str(ROOT), text=True, capture_output=True,
        )
        self.assertEqual(
            proc.returncode, 0,
            f"make {' '.join(args)} failed:\n{proc.stdout}\n{proc.stderr}",
        )
        out: dict[str, str] = {}
        for line in proc.stdout.splitlines():
            if "=" in line:
                key, value = line.split("=", 1)
                out[key.strip()] = value.strip()
        return out

    def test_base_set_excludes_optional_payloads_and_keeps_platform_services(self) -> None:
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch):
                closure = set(self._closure("base", arch))
                self.assertTrue(self.REQUIRED_BASE <= closure, sorted(closure))
                self.assertFalse(
                    closure & self.OPTIONAL_PAYLOADS,
                    f"base set includes optional payloads for {arch}: "
                    f"{sorted(closure & self.OPTIONAL_PAYLOADS)}",
                )
        # base-files ships the repository config file with its baseline.
        base_files = json.loads(
            (ROOT / "config" / "packages" / "base-files" / "recipe.json").read_text(
                encoding="utf-8"
            )
        )
        self.assertIn("/etc/ospkg/repo.conf", base_files["config_files"])
        self.assertIn(
            {"from": "source/config/ospkg/repo.conf",
             "mode": "0644", "path": "/etc/ospkg/repo.conf"},
            base_files["files"],
        )
        # BusyBox provides the shell and network/archive applets used by base.
        external = json.loads(
            (ROOT / "config" / "packages" / "external.json").read_text(encoding="utf-8")
        )
        applets = set(external["packages"]["busybox"]["applets"])
        self.assertTrue({"sh", "ash", "wget", "gunzip"} <= applets)
        # init and the aarch64 thermal daemon remain platform-required services.
        init_recipe = json.loads(
            (ROOT / "config" / "packages" / "init" / "recipe.json").read_text(
                encoding="utf-8"
            )
        )
        self.assertIn("/bin/init", [f["path"] for f in init_recipe["files"]])
        fand = json.loads(
            (ROOT / "config" / "packages" / "fand" / "recipe.json").read_text(
                encoding="utf-8"
            )
        )
        self.assertEqual(fand.get("startup", []), [])
        self.assertTrue(
            any(
                entry.get("path") == "/etc/inittab.d/20-fand.conf"
                and "aarch64" in entry.get("arches", [])
                for entry in fand.get("files", [])
            ),
            fand.get("files"),
        )
        fand_dropin = (ROOT / "config" / "inittab.d" / "20-fand.conf").read_text(encoding="utf-8")
        self.assertIn("fand:once:/bin/fand --wait-sec 5", fand_dropin)

    def test_default_image_set_is_base_without_optional_payloads(self) -> None:
        """The default selection must resolve to base and exclude optional
        payloads (SSH, desktop, SDK, games, tests)."""
        for arch, profile in (("x86_64", "x86_64-clang"), ("aarch64", "aarch64-clang")):
            with self.subTest(arch=arch):
                info = self._make_output(f"PROFILE={profile}", "print-image-set")
                self.assertEqual(info["image_set_default"], "base")
                self.assertEqual(info["image_set"], "base")
                default_root = ROOT / "build" / profile / "image"
                self.assertEqual(Path(info["image_set_root"]), default_root)
                self.assertEqual(Path(info["disk_img"]), default_root / "disk.img")
                closure = set(self._closure(info["image_set"], arch))
                self.assertTrue(self.REQUIRED_BASE <= closure, sorted(closure))
                self.assertFalse(
                    closure & self.OPTIONAL_PAYLOADS,
                    f"default set includes optional payloads for {arch}: "
                    f"{sorted(closure & self.OPTIONAL_PAYLOADS)}",
                )

    def test_interactive_run_defaults_to_full_compat_set(self) -> None:
        """`run` boots the full compat set; plain image goals keep base."""
        for arch, profile in (("x86_64", "x86_64-clang"), ("aarch64", "aarch64-clang")):
            with self.subTest(arch=arch):
                proc = subprocess.run(
                    ["make", "-n", f"PROFILE={profile}", "run"],
                    cwd=str(ROOT), text=True, capture_output=True,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
                compat_img = (
                    ROOT / "build" / profile / "image" / "sets" / "compat" / "disk.img"
                )
                self.assertIn(str(compat_img), proc.stdout)
                closure = set(self._closure("compat", arch))
                self.assertTrue(
                    {"dropbear", "desktop", "tinycc", "games", "apps", "tests"} <= closure,
                    sorted(closure),
                )
        # Explicit IMAGE_SET always wins over the interactive run default.
        proc = subprocess.run(
            ["make", "-n", "PROFILE=x86_64-clang", "IMAGE_SET=base", "run"],
            cwd=str(ROOT), text=True, capture_output=True,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        base_img = ROOT / "build" / "x86_64-clang" / "image" / "disk.img"
        self.assertIn(str(base_img), proc.stdout)
        self.assertNotIn("image/sets/compat/disk.img", proc.stdout)
        # Plain image/disk goals keep the minimal base default.
        proc = subprocess.run(
            ["make", "-n", "PROFILE=x86_64-clang", "image"],
            cwd=str(ROOT), text=True, capture_output=True,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(str(base_img), proc.stdout)
        self.assertNotIn("image/sets/compat/disk.img", proc.stdout)

    def test_explicit_sets_select_their_payloads(self) -> None:
        expectations = {
            "ssh": ({"dropbear", "fand"}, {"desktop", "tinycc", "games", "tests", "apps"}),
            "desktop": ({"desktop", "gui-libs", "fand"}, {"dropbear", "tinycc", "games", "tests"}),
            "dev": ({"tinycc", "fand"}, {"dropbear", "desktop", "games", "tests"}),
            "games": ({"games", "gui-libs", "fand"}, {"dropbear", "desktop", "tinycc", "tests"}),
            "test-suite": ({"tests", "gui-libs", "fand"}, {"dropbear", "desktop", "tinycc", "games"}),
            "test-gui": ({"desktop", "games", "tests", "fand"}, {"dropbear", "tinycc"}),
            "test-monitor": ({"desktop", "apps", "tests", "fand"}, {"dropbear", "tinycc", "games"}),
            "test-driver": ({"apps", "gui-libs", "fand"}, {"dropbear", "desktop", "tinycc", "games", "tests"}),
        }
        for set_name, (required, forbidden) in expectations.items():
            for arch in ("x86_64", "aarch64"):
                with self.subTest(set=set_name, arch=arch):
                    closure = set(self._closure(set_name, arch))
                    self.assertTrue(required <= closure, f"{set_name}: {sorted(closure)}")
                    self.assertFalse(
                        closure & forbidden,
                        f"{set_name} includes unexpected payloads: "
                        f"{sorted(closure & forbidden)}",
                    )

    def test_image_set_paths_are_isolated_and_variants_stay_in_set_root(self) -> None:
        default = self._make_output("PROFILE=x86_64-clang", "print-image-set")
        default_set = default["image_set"]
        default_root = ROOT / "build" / "x86_64-clang" / "image"
        self.assertEqual(Path(default["image_set_root"]), default_root)
        seen_paths = {Path(default["disk_img"])}
        for set_name in ("base", "desktop", "ssh", "dev", "games", "test-suite"):
            if set_name == default_set:
                continue
            info = self._make_output(
                "PROFILE=x86_64-clang", f"IMAGE_SET={set_name}", "print-image-set"
            )
            root = ROOT / "build" / "x86_64-clang" / "image" / "sets" / set_name
            self.assertEqual(info["image_set"], set_name)
            self.assertEqual(Path(info["image_set_root"]), root)
            self.assertEqual(Path(info["normal_image"]), root / "disk.img")
            self.assertEqual(Path(info["image_dir"]), root)
            self.assertEqual(Path(info["disk_img"]), root / "disk.img")
            self.assertNotIn(Path(info["disk_img"]), seen_paths)
            seen_paths.add(Path(info["disk_img"]))
        # A variant image keeps its writable disk under the selected set root
        # while the set's normal image remains at root/disk.img.
        variant = self._make_output(
            "PROFILE=x86_64-clang", "IMAGE_SET=base",
            "DRIVER_MODEL_FAULT=bad-nic-bar", "print-image-set",
        )
        # base is the default set, so its image root is the default image root.
        base_root = ROOT / "build" / "x86_64-clang" / "image"
        self.assertEqual(Path(variant["normal_image"]), base_root / "disk.img")
        self.assertEqual(Path(variant["image_dir"]), base_root / "driver-model-bad-nic-bar")
        self.assertEqual(
            Path(variant["disk_img"]),
            base_root / "driver-model-bad-nic-bar" / "disk.img",
        )

    def test_manifest_change_invalidates_previous_staging(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(repo, name="alpha", files=[("/bin/alpha", ELF_X86, "0755")])
            write_pkg(
                repo, name="init",
                files=[("/bin/init", ELF_X86, "0755")],
                protected=True, startup=["tty1:respawn:/bin/sh"],
            )
            write_pkg(
                repo, name="busybox",
                files=[("/bin/busybox", ELF_X86, "0755")], applets=["sh"],
            )
            self._write_set(td_p, "alpha-set", ["init", "busybox", "alpha"])
            staging = td_p / "staging"
            out1 = td_p / "out1"
            compose_repo(
                repo=repo,
                image_set_dir=td_p / "sets",
                image_set="alpha-set",
                target=X86_TARGET,
                staging_dir=staging,
                out_dir=out1,
                manifest_path=out1 / "rootfs.manifest",
            )
            manifest1 = (out1 / "rootfs.manifest").read_text(encoding="utf-8")
            # Change the package file list (new file path) and try to reuse the
            # old staging tree: it must be refused without altering it.
            write_pkg(repo, name="alpha", files=[("/bin/alpha2", ELF_X86, "0755")])
            with self.assertRaises(ComposeError) as ctx:
                compose_repo(
                    repo=repo,
                    image_set_dir=td_p / "sets",
                    image_set="alpha-set",
                    target=X86_TARGET,
                    staging_dir=staging,
                    out_dir=td_p / "out2",
                    manifest_path=td_p / "out2" / "rootfs.manifest",
                )
            self.assertIn("stale", str(ctx.exception).lower())
            self.assertTrue((staging / "bin" / "alpha").is_file())
            # Fresh staging for the changed manifest succeeds with the new set.
            out3 = td_p / "out3"
            compose_repo(
                repo=repo,
                image_set_dir=td_p / "sets",
                image_set="alpha-set",
                target=X86_TARGET,
                staging_dir=td_p / "staging-fresh",
                out_dir=out3,
                manifest_path=out3 / "rootfs.manifest",
            )
            manifest2 = (out3 / "rootfs.manifest").read_text(encoding="utf-8")
            self.assertIn("/bin/alpha2", manifest2)
            self.assertNotIn("/bin/alpha\t", manifest2)
            self.assertNotEqual(manifest1, manifest2)

    def test_inittab_d_dropin_validation_and_override(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            repo = td_p / "repo"
            write_pkg(
                repo, name="init",
                files=[("/bin/init", ELF_X86, "0755")],
                protected=True,
            )
            write_pkg(
                repo, name="busybox",
                files=[
                    ("/bin/busybox", ELF_X86, "0755"),
                    ("/etc/inittab.d/10-tty1.conf", b"tty1:respawn:/bin/busybox ash\n", "0644"),
                ],
                applets=["sh"],
            )
            write_pkg(
                repo, name="desktop",
                files=[
                    ("/bin/console", ELF_X86, "0755"),
                    ("/etc/inittab.d/50-console.conf", b"tty1:respawn:/bin/console\n", "0644"),
                ],
            )
            self._write_set(td_p, "dropin-set", ["init", "busybox", "desktop"])
            staging = td_p / "staging"
            out_dir = td_p / "out"
            compose_repo(
                repo=repo,
                image_set_dir=td_p / "sets",
                image_set="dropin-set",
                target=X86_TARGET,
                staging_dir=staging,
                out_dir=out_dir,
                manifest_path=out_dir / "rootfs.manifest",
            )
            self.assertFalse((staging / "etc" / "inittab").exists())
            manifest = (out_dir / "rootfs.manifest").read_text(encoding="utf-8")
            self.assertNotIn("/etc/inittab\t", manifest)
            self.assertIn("/etc/inittab.d/10-tty1.conf", manifest)
            self.assertIn("/etc/inittab.d/50-console.conf", manifest)
            startup_tsv = (out_dir / "meta" / "startup.tsv").read_text(encoding="utf-8")
            self.assertIn("tty1\trespawn\t/bin/console\tdesktop", startup_tsv)
            self.assertNotIn("/bin/busybox ash", startup_tsv)

            # Drop-in referencing a missing executable must be rejected.
            write_pkg(
                repo, name="broken",
                files=[
                    ("/etc/inittab.d/90-broken.conf", b"bad:once:/bin/does-not-exist\n", "0644"),
                ],
            )
            self._write_set(td_p, "broken-set", ["init", "busybox", "broken"])
            with self.assertRaises(ComposeError) as ctx:
                compose_repo(
                    repo=repo,
                    image_set_dir=td_p / "sets",
                    image_set="broken-set",
                    target=X86_TARGET,
                    staging_dir=td_p / "staging-broken",
                    out_dir=td_p / "out-broken",
                    manifest_path=td_p / "out-broken" / "rootfs.manifest",
                )
            self.assertIn("/bin/does-not-exist", str(ctx.exception))


class ImageBudgetCheckTests(unittest.TestCase):
    """Budget checker rejects regressions without needing a built image."""

    def _config(self) -> dict:
        return {
            "format": 1,
            "measurements": {
                "x86_64-clang": {
                    "compat": {
                        "used_blocks": 100, "used_bytes": 409600,
                        "files": 50, "inodes_used": 60,
                        "max_txn_reserve_bytes": 200000,
                    },
                    "base": {
                        "used_blocks": 60, "used_bytes": 245760,
                        "files": 20, "inodes_used": 30,
                        "max_txn_reserve_bytes": 120000,
                    },
                }
            },
            "budgets": {
                "x86_64-clang": {
                    "image_set": "base",
                    "max_used_blocks": 60,
                    "max_used_bytes": 245760,
                    "max_files": 20,
                    "max_inodes_used": 30,
                    "max_txn_reserve_bytes": 120000,
                    "require_reduction_vs": "compat",
                    "min_free_bytes_for_txn": 120000,
                }
            },
        }

    def _measurement(self) -> dict:
        return {
            "format": 1,
            "profile": "x86_64-clang",
            "image_set": "base",
            "block_size": 4096,
            "used_blocks": 60,
            "used_bytes": 245760,
            "files": 20,
            "inodes_used": 30,
            "max_txn_reserve_bytes": 120000,
            "free_bytes": 4096 * 1000,
        }

    def test_accepts_base_within_budget_and_below_compat(self) -> None:
        self.assertEqual(
            image_budget.check_budget(self._measurement(), self._config()), []
        )

    def test_rejects_metric_over_budget(self) -> None:
        m = self._measurement()
        m["used_blocks"] = 61
        errs = image_budget.check_budget(m, self._config())
        self.assertTrue(any("used_blocks" in e for e in errs), errs)

    def test_rejects_non_reduction_vs_compat(self) -> None:
        cfg = self._config()
        cfg["measurements"]["x86_64-clang"]["compat"]["files"] = 20
        errs = image_budget.check_budget(self._measurement(), cfg)
        self.assertTrue(any("files" in e and "compat" in e for e in errs), errs)

    def test_rejects_insufficient_free_space_for_transaction(self) -> None:
        m = self._measurement()
        m["free_bytes"] = 1000
        errs = image_budget.check_budget(m, self._config())
        self.assertTrue(any("free_bytes" in e for e in errs), errs)


class VersionValidationTests(unittest.TestCase):
    def test_rejects_calendar_versions_and_validates_semver(self) -> None:
        self.assertEqual("2026.12.3", v2.validate_version("2026.12.3"))
        self.assertEqual((2026, 12, 3, 1, 0), v2.parse_version_tuple("2026.12.3"))
        self.assertGreater(v2.compare_versions("2026.12.3", "2026.12.2"), 0)
        self.assertLess(v2.compare_versions("2025.12.31", "2026.1.1"), 0)
        self.assertGreater(v2.compare_versions("1.0.0", "1.0.0-rc1"), 0)
        for bad in ("2026-12-03", "2026.12.03", "2026-12-3", "1.2", "", None):
            with self.assertRaises(v2.FormatError):
                v2.validate_version(bad)


if __name__ == "__main__":
    unittest.main()
