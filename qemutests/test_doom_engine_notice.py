#!/usr/bin/env python3
"""D06 — Doom engine notice and provenance packaging tests.

The contract:
- Whenever /bin/doom is published, engine notice files are installed:
    /usr/share/licenses/doom/LICENSE
    /usr/share/doc/doom/SOURCE.txt
    /usr/share/doc/doom/PATCHES.txt
    /usr/share/doc/doom/patches/<filename>
- This does not depend on whether an IWAD is present (engine notice without WAD).
- The notice rule copies the materialized external doomgeneric package stage
  verbatim; a missing license, source text, patch list or patches directory
  fails with non-zero exit and rejects publishing.
- Re-materializing a changed stage (stamp newer than the notice) recopies the
  updated patch and PATCHES.txt.
"""
from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_doom_engine_notice",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}

ROOT = Path(__file__).resolve().parents[1]
PINNED_REVISION = "e257a09527062bfb986b6e5e0780839b6cbd5b71"
EXPECTED_PATCHES = [
    "0001-os01-no-zenity.patch",
    "0002-os01-quit.patch",
    "0003-os01-config.patch",
    "0004-os01-input-budget.patch",
    "0005-os01-test-observe.patch",
]


class DoomEngineNoticeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.build_dir = self.base / "build"
        self.pkg_root = self.base / "pkg" / "packages"
        self.stage = self.pkg_root / "doomgeneric" / "doomgeneric-dev"
        self.stamp = self.base / "pkg" / "stamps" / "doomgeneric.stamp"
        self.stamp.parent.mkdir(parents=True)
        self.stamp.write_text("materialized\n")

    def _write_patches_txt(self, doc_dir: Path, patches: dict[str, bytes]) -> None:
        lines = [
            "OS01 Doomgeneric Applied Patches (in application order):",
            "Order Filename                            SHA256",
        ]
        for index, name in enumerate(EXPECTED_PATCHES, start=1):
            sha = hashlib.sha256(patches[name]).hexdigest()
            lines.append(f"{index:02d}    {name:<36}{sha}")
        (doc_dir / "PATCHES.txt").write_text("\n".join(lines) + "\n")

    def _create_stage(self, patches: dict[str, bytes] | None = None) -> None:
        if self.stage.exists():
            shutil.rmtree(self.stage)
        doc = self.stage / "usr" / "share" / "doc" / "doom"
        lic = self.stage / "usr" / "share" / "licenses" / "doom"
        (doc / "patches").mkdir(parents=True)
        lic.mkdir(parents=True)
        (lic / "LICENSE").write_text("GPL-2.0 fake license text\n")
        (doc / "SOURCE.txt").write_text(
            "Package: doomgeneric (OS01 port)\n"
            "Upstream Repository: https://github.com/ozkl/doomgeneric\n"
            f"Pinned Revision: {PINNED_REVISION}\n"
        )
        if patches is None:
            patches = {name: f"patch {name}\n".encode() for name in EXPECTED_PATCHES}
        self.patches = patches
        for name in EXPECTED_PATCHES:
            (doc / "patches" / name).write_bytes(patches[name])
        self._write_patches_txt(doc, patches)

    def _write_wrapper(self) -> Path:
        wrapper = self.base / "notice.mk"
        wrapper.write_text(f"""
OS01_ROOT := {ROOT}
PROFILE := x86_64-clang
PROFILE_CAPABILITIES := rootfs
BUILD_DIR := {self.build_dir}
PKG_PKG_ROOT := {self.pkg_root}
PKG_STAMP_DIR := {self.stamp.parent}
USER_ARTIFACT_DIR := {self.base}/artifacts
KERNEL_ARTIFACT := {self.base}/kernel.bin
INITTAB_FILE := {ROOT}/config/inittab
IMAGE_VARIANT := notice-test
DOOM_ASSET_COUNT := 0
include {ROOT}/mk/components/image.mk
""")
        return wrapper

    def _run_notice(self, *, check: bool = True) -> subprocess.CompletedProcess[str]:
        wrapper = self._write_wrapper()
        target = self.build_dir / "doom-notice" / ".doom_notice.stamp"
        res = subprocess.run(
            ["make", "--no-print-directory", "-f", str(wrapper), str(target)],
            cwd=ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        if check and res.returncode != 0:
            raise AssertionError(
                f"notice build failed (exit {res.returncode}):\n{res.stdout}\n{res.stderr}"
            )
        return res

    def test_notice_records_commit_and_patch_order(self):
        """The notice rule copies the materialized stage's license and provenance verbatim."""
        self._create_stage()
        self._run_notice()

        notice = self.build_dir / "doom-notice"
        license_out = notice / "LICENSE"
        source_out = notice / "SOURCE.txt"
        patches_out = notice / "PATCHES.txt"
        patches_sub = notice / "patches"
        staged = self.stage / "usr" / "share" / "doc" / "doom"

        self.assertTrue(license_out.is_file())
        self.assertTrue(source_out.is_file())
        self.assertTrue(patches_out.is_file())
        self.assertTrue(patches_sub.is_dir())
        self.assertEqual(
            license_out.read_bytes(),
            (self.stage / "usr" / "share" / "licenses" / "doom" / "LICENSE").read_bytes(),
        )
        source_text = source_out.read_text()
        self.assertIn(PINNED_REVISION, source_text)
        self.assertIn("doomgeneric", source_text)

        patches_text = patches_out.read_text()
        pos = -1
        for patch_name in EXPECTED_PATCHES:
            patch_file = staged / "patches" / patch_name
            self.assertTrue(patch_file.is_file())
            sha256 = hashlib.sha256(patch_file.read_bytes()).hexdigest()
            new_pos = patches_text.find(patch_name)
            self.assertGreater(new_pos, pos, f"{patch_name} not in expected order in PATCHES.txt")
            pos = new_pos
            self.assertIn(sha256, patches_text)
            staged_patch = patches_sub / patch_name
            self.assertTrue(staged_patch.is_file())
            self.assertEqual(staged_patch.read_bytes(), patch_file.read_bytes())

    def test_missing_engine_material_fails(self):
        """Missing LICENSE, SOURCE, PATCHES or patches fails without publishing the stamp."""
        target = self.build_dir / "doom-notice" / ".doom_notice.stamp"

        self._create_stage()
        (self.stage / "usr" / "share" / "licenses" / "doom" / "LICENSE").unlink()
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric LICENSE", res.stdout + res.stderr)
        self.assertFalse(target.exists())

        self._create_stage()
        (self.stage / "usr" / "share" / "doc" / "doom" / "PATCHES.txt").unlink()
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric PATCHES.txt", res.stdout + res.stderr)
        self.assertFalse(target.exists())

        self._create_stage()
        shutil.rmtree(self.stage / "usr" / "share" / "doc" / "doom" / "patches")
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric patches", res.stdout + res.stderr)
        self.assertFalse(target.exists())

    def test_patch_same_path_rekeys_notice(self):
        """Updating a patch in the stage and re-keying the stamp recopies the notice."""
        self._create_stage()
        self._run_notice()
        notice = self.build_dir / "doom-notice"
        orig_patches_text = (notice / "PATCHES.txt").read_text()
        orig_patch = (notice / "patches" / "0005-os01-test-observe.patch").read_bytes()

        updated = self.patches["0005-os01-test-observe.patch"] + b"\n# modified test comment\n"
        self._create_stage({**self.patches, "0005-os01-test-observe.patch": updated})
        new_sha = hashlib.sha256(updated).hexdigest()
        notice_stamp = notice / ".doom_notice.stamp"
        stamp_ns = self.stamp.stat().st_mtime_ns
        target_ns = notice_stamp.stat().st_mtime_ns
        later = max(stamp_ns, target_ns) + 2_000_000_000
        os.utime(self.stamp, ns=(later, later))

        self._run_notice()
        new_patches_text = (notice / "PATCHES.txt").read_text()
        self.assertNotEqual(orig_patches_text, new_patches_text)
        self.assertIn(new_sha, new_patches_text)
        self.assertEqual(
            (notice / "patches" / "0005-os01-test-observe.patch").read_bytes(),
            updated,
        )
        self.assertNotEqual(
            (notice / "patches" / "0005-os01-test-observe.patch").read_bytes(),
            orig_patch,
        )

    def test_engine_notice_without_wad(self):
        """Check rootfs integration: when doom is in ROOTFS_USER_PROGRAMS without WAD, license files are present."""
        wrapper = self.base / "rootfs_check.mk"
        wrapper.write_text(f"""
OS01_ROOT := {ROOT}
PROFILE := x86_64-clang
USER_PROGRAMS := doom hello
USER_ARTIFACT_DIR := {self.base}/artifacts
KERNEL_ARTIFACT := {self.base}/kernel.bin
INITTAB_FILE := {ROOT}/config/inittab
BUILD_DIR := {self.base}/build
DOOM_ASSET_COUNT := 0
include {ROOT}/config/rootfs.mk
.PHONY: check
check:
	@echo "FILES=$(ROOTFS_FILES)"
""")
        res = subprocess.run(
            ["make", "-f", str(wrapper), "check"],
            cwd=ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        stdout = res.stdout

        self.assertIn("/usr/share/licenses/doom/LICENSE=", stdout)
        self.assertIn("/usr/share/doc/doom/SOURCE.txt=", stdout)
        self.assertIn("/usr/share/doc/doom/PATCHES.txt=", stdout)
        self.assertIn("/usr/share/doc/doom/patches/0001-os01-no-zenity.patch=", stdout)
        self.assertIn("/usr/share/doc/doom/patches/0005-os01-test-observe.patch=", stdout)
        self.assertNotIn("/usr/share/games/doom/iwad.wad=", stdout)


if __name__ == "__main__":
    unittest.main()
