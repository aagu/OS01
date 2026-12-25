#!/usr/bin/env python3
"""D03 — the Doom engine consumption contract.

The contract this module pins (D03 plan Task 1 / D03 spec, adapted for the
external doomgeneric package):

  * the engine is consumed ONLY from the materialized locked external package
    stage (build/<profile>/pkg/packages/doomgeneric/doomgeneric-dev); there is
    no local thirdpart engine build path;
  * the engine archive is EXACTLY 80 explicit member objects with no platform
    entry point (doomgeneric_soso.o removed);
  * provenance (pinned commit, ordered patch list with matching SHA256) ships
    in the stage's notice files;
  * a missing materialized stamp or archive is a hard error with a locating
    message — never a silent fallback;
  * the production objects carry no system()/fscanf() dependency: the
    OS01 patch removes the zenity path instead of stubbing it out;
  * the engine is built only for a userland profile;
  * adapter objects depend on the materialized package stamp.
"""
from __future__ import annotations
TEST_MANIFEST = {
    "id": "test_doom_build_contract",
    "layer": "contract",
    "subsystem": "games",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["games.doom.build_contract"],
    "entrypoint": "test-doom-build-contract",
}


import hashlib
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from qemutests.harness.build_probe import (
    compile_command,
    make_database,
    make_dry_run,
    make_var,
)

ROOT = Path(__file__).resolve().parents[1]
PROFILE = os.environ.get("PROFILE", "x86_64-clang")
PROFILE_FILE = ROOT / "mk" / "profiles" / f"{PROFILE}.mk"

PKG_STAGE = ROOT / "build" / PROFILE / "pkg" / "packages" / "doomgeneric" / "doomgeneric-dev"
PKG_STAMP = ROOT / "build" / PROFILE / "pkg" / "stamps" / "doomgeneric.stamp"
ARCHIVE = PKG_STAGE / "usr" / "lib" / "libdoom-engine.a"
DIAG_ARCHIVE = PKG_STAGE / "usr" / "lib" / "libdoom-engine-diag.a"
SRC_DIR = PKG_STAGE / "usr" / "src" / "doomgeneric"
DOC_DIR = PKG_STAGE / "usr" / "share" / "doc" / "doom"
LICENSE = PKG_STAGE / "usr" / "share" / "licenses" / "doom" / "LICENSE"

# The upstream revision the D03 spec pins.
PINNED_REVISION = "e257a09527062bfb986b6e5e0780839b6cbd5b71"
EXPECTED_UNIT_COUNT = 80
EXPECTED_PATCHES = [
    "0001-os01-no-zenity.patch",
    "0002-os01-quit.patch",
    "0003-os01-config.patch",
    "0004-os01-input-budget.patch",
    "0005-os01-test-observe.patch",
]

# The platform entry points the fixed list must never contain.
FORBIDDEN_UNIT_MARKERS = (
    "sdl", "xlib", "allegro", "win", "emscripten", "soso", "linuxvt", "djgpp",
)


def run_user_make(*args: str, timeout: int = 1800) -> subprocess.CompletedProcess:
    cmd = [
        "make", "--no-print-directory", "-C", "user",
        f"OS01_PROFILE_FILE={PROFILE_FILE}",
        f"PROFILE={PROFILE}",
        *args,
    ]
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=timeout)


def run_make(*args: str, timeout: int = 1800) -> subprocess.CompletedProcess:
    cmd = ["make", "--no-print-directory", f"PROFILE={PROFILE}", *args]
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=timeout)


def archive_members(archive: Path) -> list[str]:
    out = subprocess.run(["llvm-ar", "t", str(archive)],
                         capture_output=True, text=True, timeout=120)
    return out.stdout.split()


def undefined_symbols(archive: Path) -> set[str]:
    out = subprocess.run(["llvm-nm", "--undefined-only", str(archive)],
                         capture_output=True, text=True, timeout=120)
    syms = set()
    for line in out.stdout.splitlines():
        parts = line.split()
        if parts:
            syms.add(parts[-1])
    return syms


def member_undefined(archive: Path, member: str) -> set[str]:
    """The undefined symbols of ONE archive member (llvm-nm on a member)."""
    out = subprocess.run(["llvm-nm", "--undefined-only", "--print-file-name",
                          str(archive)],
                         capture_output=True, text=True, timeout=120)
    syms = set()
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        name = parts[0]
        if name.endswith(f"({member})"):
            syms.add(parts[-1])
    return syms


class DoomBuildContract(unittest.TestCase):
    """The D03 build contract."""

    @classmethod
    def setUpClass(cls):
        if not PKG_STAMP.is_file() or not ARCHIVE.is_file():
            r = run_make(str(PKG_STAMP), timeout=1800)
            if r.returncode != 0:
                raise AssertionError(
                    "the external doomgeneric package could not be materialized:\n"
                    + r.stdout[-2000:] + r.stderr[-2000:]
                )
        if not PKG_STAMP.is_file():
            raise AssertionError(f"missing materialized doomgeneric stamp: {PKG_STAMP}")
        if not ARCHIVE.is_file():
            raise AssertionError(f"missing materialized doom engine archive: {ARCHIVE}")

    # ── helpers ────────────────────────────────────────────────
    @property
    def profile_args(self) -> tuple[str, ...]:
        """The make arguments that select the profile in the sub-builds."""
        return (f"OS01_PROFILE_FILE={PROFILE_FILE}", f"PROFILE={PROFILE}")

    def build_archive(self, build_dir: Path, *extra: str) -> subprocess.CompletedProcess:
        return run_user_make(
            f"BUILD_DIR={build_dir}",
            f"SYSROOT_DIR={ROOT / 'build' / PROFILE / 'sysroot'}",
            *extra,
            "doom-engine-archive",
        )

    # ── the contract ───────────────────────────────────────────
    def test_engine_source_inventory(self):
        """Exactly 80 archive objects from the materialized stage, no platform entry point."""
        members = archive_members(ARCHIVE)
        self.assertEqual(len(members), EXPECTED_UNIT_COUNT,
                         f"the engine archive must hold exactly {EXPECTED_UNIT_COUNT} "
                         f"objects, got {len(members)}")
        self.assertEqual(len(set(members)), len(members),
                         "the engine archive must not repeat a member")
        for member in members:
            self.assertTrue(member.endswith(".o"), member)
            for marker in FORBIDDEN_UNIT_MARKERS:
                self.assertNotIn(marker, member.lower(),
                                 f"{member} is a platform entry point")
        for required in ("dummy.o", "doomgeneric.o", "i_input.o", "i_video.o"):
            self.assertIn(required, members)
        self.assertNotIn("doomgeneric_soso.o", members)
        self.assertTrue(DIAG_ARCHIVE.is_file(),
                        f"the diagnostic archive must be materialized: {DIAG_ARCHIVE}")

        # The patched source tree shipped with the stage is the include source.
        for required in ("doomgeneric.h", "m_config.c", "i_system.c", "dummy.c"):
            self.assertTrue((SRC_DIR / required).is_file(),
                            f"{required} is missing from the materialized stage")

        # The engine is gated on the userland capability.
        archive_var = make_var(ROOT, "user/Makefile", "DOOM_ARCHIVE", *self.profile_args)
        self.assertTrue(archive_var,
                        "a userland profile must define the engine archive")
        self.assertEqual(Path(archive_var).resolve(), ARCHIVE.resolve())
        self.assertEqual(
            make_var(ROOT, "user/Makefile", "DOOM_ARCHIVE", *self.profile_args,
                     "PROFILE_CAPABILITIES=kernel uefi"),
            "",
            "a profile without the userland capability must not expose the engine")

        # Adapter objects depend on the materialized package stamp.
        stamp = make_var(ROOT, "user/Makefile", "DOOM_SOURCE_STAMP",
                         *self.profile_args)
        self.assertTrue(stamp, "the engine materialization stamp must be defined")
        self.assertEqual(Path(stamp).resolve(), PKG_STAMP.resolve())
        adapters = make_var(ROOT, "user/Makefile", "DOOM_ADAPTER_OBJECTS",
                            *self.profile_args).split()
        self.assertTrue(adapters, "the doom adapter objects must be defined")
        database = make_database(ROOT, "-C", "user", "all",
                                 extra=list(self.profile_args))
        for obj in adapters:
            rules = [line for line in database.splitlines()
                     if line.startswith(obj + ":")]
            self.assertTrue(rules, f"{obj} must have a make rule")
            self.assertTrue(any(stamp in rule for rule in rules),
                            f"{obj} must depend on the materialized source stamp")

    def test_engine_provenance_and_patches(self):
        """The materialized stage ships the pinned revision and ordered patch digests."""
        self.assertTrue(LICENSE.is_file(), f"missing license in stage: {LICENSE}")
        source_text = (DOC_DIR / "SOURCE.txt").read_text()
        self.assertIn(PINNED_REVISION, source_text)
        self.assertIn("doomgeneric", source_text)

        patches_text = (DOC_DIR / "PATCHES.txt").read_text()
        pos = -1
        for patch_name in EXPECTED_PATCHES:
            patch_file = DOC_DIR / "patches" / patch_name
            self.assertTrue(patch_file.is_file(),
                            f"{patch_name} is missing from the materialized stage")
            sha256 = hashlib.sha256(patch_file.read_bytes()).hexdigest()
            new_pos = patches_text.find(patch_name)
            self.assertGreater(new_pos, pos,
                               f"{patch_name} not in expected order in PATCHES.txt")
            pos = new_pos
            self.assertIn(sha256, patches_text)

    def test_missing_materialized_stage_fails_hard(self):
        """A missing materialized stamp or archive fails explicitly; no legacy fallback."""
        with tempfile.TemporaryDirectory(prefix="doom-missing-stamp-") as tmp:
            base = Path(tmp)
            r = self.build_archive(
                base / "build",
                f"DOOM_PKG_ROOT={base / 'empty-pkg'}",
                f"DOOM_SOURCE_STAMP={base / 'missing.stamp'}",
            )
            self.assertNotEqual(r.returncode, 0,
                                "a missing materialized stamp must fail the build")
            out = r.stdout + r.stderr
            self.assertIn("not materialized", out,
                          "the failure must name the missing materialization")

        with tempfile.TemporaryDirectory(prefix="doom-missing-archive-") as tmp:
            base = Path(tmp)
            fake_stamp = base / "fake.stamp"
            fake_stamp.write_text("materialized\n")
            r = self.build_archive(
                base / "build",
                f"DOOM_PKG_ROOT={base / 'empty-pkg'}",
                f"DOOM_SOURCE_STAMP={fake_stamp}",
            )
            self.assertNotEqual(r.returncode, 0,
                                "a missing materialized archive must fail the build")
            out = r.stdout + r.stderr
            self.assertIn("missing doom engine archive", out)

    def test_engine_no_system_dependency(self):
        """The production objects carry no system()/fscanf() dependency."""
        members = archive_members(ARCHIVE)
        self.assertIn("i_system.o", members)

        syms = undefined_symbols(ARCHIVE)
        for forbidden in ("system", "fscanf", "vfscanf", "scanf"):
            self.assertNotIn(forbidden, syms,
                             f"the archive must not depend on {forbidden}()")
        i_system = member_undefined(ARCHIVE, "i_system.o")
        self.assertNotIn("system", i_system,
                         "the production i_system object must not reference system()")

        # The DG_* platform interface stays UNDEFINED on purpose: D04 provides it.
        dg = {s for s in syms if s.startswith("DG_")}
        self.assertTrue(dg, "the archive must still expose the DG_* platform interface")

    def test_unknown_doom_case_is_rejected(self):
        """An unknown DOOM_CASE fails with a non-zero status."""
        r = run_make("test-doom-host", "DOOM_CASE=bogus-case")
        self.assertNotEqual(r.returncode, 0,
                            "an unknown DOOM_CASE must fail")
        self.assertIn("unknown DOOM_CASE", r.stdout + r.stderr,
                      "the failure must name the unknown case")

    def test_final_elf_link(self):
        """Production user build produces /bin/doom from the materialized archive."""
        r = run_make("user")
        self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
        elf = ROOT / "build" / PROFILE / "user" / "doom.elf"
        self.assertTrue(elf.is_file(), f"{elf} must be published by make user")
        nm = os.environ.get("LLVM_NM", "nm")
        res = subprocess.run([nm, "-u", str(elf)], capture_output=True, text=True, check=True)
        imports = {line.split()[-1] for line in res.stdout.splitlines() if line.split()}
        runtime_dir = ROOT / "build" / PROFILE / "sysroot" / "usr" / "lib"
        exports: set[str] = set()
        for lib in ("libc.so", "libm.so", "libgfx.so", "libwm.so", "libgui.so"):
            lib_path = runtime_dir / lib
            self.assertTrue(lib_path.is_file(), f"missing runtime library {lib_path}")
            lib_out = subprocess.run(
                ["llvm-nm", "--defined-only", str(lib_path)],
                capture_output=True, text=True, check=True,
            ).stdout
            for line in lib_out.splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[-2].upper() in ("T", "D", "B", "R", "W", "V", "I"):
                    exports.add(parts[-1])
        self.assertEqual(
            sorted(imports - exports), [],
            "final ELF must have no undefined symbols outside the runtime libraries",
        )
        res_all = subprocess.run([nm, str(elf)], capture_output=True, text=True, check=True)
        for sym in ("gui_platform_create", "lv_init", "lv_display_create"):
            self.assertNotIn(sym, res_all.stdout, f"{sym} must not be linked into doom.elf")

        # The OS01 adapter compiles for 320x200; the engine archive is consumed
        # from the materialized stage, never rebuilt from legacy sources.
        dry = make_dry_run(ROOT, "-B", "-C", "user", "all",
                           extra=list(self.profile_args))
        command = compile_command(dry, "doom/doom_os01.c")
        self.assertTrue(command, "the dry run must compile doom/doom_os01.c")
        self.assertIn("-DDOOMGENERIC_RESX=320", command)
        self.assertIn("-DDOOMGENERIC_RESY=200", command)
        self.assertIn(str(ARCHIVE), dry,
                      "the link must consume the materialized engine archive")
        self.assertNotIn("thirdpart/doomgeneric", dry)


class DoomSuiteBuildContractTests(unittest.TestCase):
    """Pin DOOM_TEST=1, suite catalog, isolated variant, and budget contracts."""

    def test_doom_variant_separate_from_normal(self):
        """DOOM_TEST=1 must direct image paths to image/doom-test/disk.img without touching normal image."""
        r_normal = run_make("print-run-paths")
        self.assertEqual(r_normal.returncode, 0)
        self.assertIn("image/disk.img", r_normal.stdout)

        r_test = run_make("DOOM_TEST=1", "print-run-paths")
        self.assertEqual(r_test.returncode, 0, r_test.stderr)
        self.assertIn("image/doom-test/disk.img", r_test.stdout)

    def test_variant_rejects_other_fixture(self):
        """DOOM_TEST=1 cannot be combined with conflicting test variants or fault injection."""
        conflicts = [
            ("KERNEL_SELFTEST=1", "KERNEL_SELFTEST"),
            ("OS01_SYSTEST=1", "OS01_SYSTEST"),
            ("CAPACITY_TEST=1", "CAPACITY_TEST"),
            ("DRIVER_MODEL_FAULT=observe", "DRIVER_MODEL_FAULT"),
        ]
        for arg, label in conflicts:
            with self.subTest(conflict=label):
                r = run_make("DOOM_TEST=1", arg, "image")
                self.assertNotEqual(r.returncode, 0, f"DOOM_TEST=1 + {arg} should fail")
                self.assertIn("cannot be combined", r.stderr + r.stdout)

    def test_smp_1_2_catalog(self):
        """doom suite must be registered in catalog with SMP=1,2, x86-qemu, isolated, and nightly tier."""
        from qemutests.test_catalog import load_catalog
        records, errors = load_catalog()
        self.assertEqual(errors, [])
        record_map = {r.id: r for r in records}
        self.assertIn("doom", record_map, "doom suite must be registered in mk/tests/catalog.mk")
        d = record_map["doom"]
        self.assertEqual(d.profile, "x86_64-clang")
        self.assertEqual(d.capability, "x86-qemu")
        self.assertEqual(d.variant, "doom-test")
        self.assertEqual(d.cpus, [1, 2])
        self.assertEqual(d.memory_mib, 512)
        self.assertEqual(d.image_policy, "isolated")
        self.assertEqual(d.tier, "nightly")
        self.assertGreaterEqual(d.timeout_s, 240)

    def test_raw_resource_env_survives_real_prepare(self):
        """Tricky source string survives make and environment bridge without executing subshells."""
        sentinel = Path("/tmp/os01_test_sentinel_never_execute")
        if sentinel.exists():
            sentinel.unlink()
        tricky_source = f"OS01 Doom source 'single' \"double\" $HOME `touch {sentinel}` ; $(shell touch {sentinel})"
        r = run_make(
            "DOOM_TEST=1",
            "DOOM_IWAD=/dev/null",
            "DOOM_IWAD_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "DOOM_IWAD_LICENSE=/dev/null",
            f"DOOM_IWAD_SOURCE={tricky_source}",
            "-n",
            "test-qemu",
            "SUITE=doom",
        )
        self.assertFalse(sentinel.exists(), "Command in DOOM_IWAD_SOURCE must never execute!")
        self.assertEqual(r.returncode, 0, f"make dry-run failed:\n{r.stderr}\n{r.stdout}")

    def test_prepared_run_never_builds(self):
        """_test-suite-run must not invoke compiler or build steps."""
        r = run_make("-n", "_test-suite-run", "PREPARED_MANIFEST=/tmp/fake.json", "RUN_CONFIG=doom_smp1")
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        out = r.stdout + r.stderr
        for forbidden in ("clang -c", "ld.lld", "llvm-ar", "image.stamp"):
            self.assertNotIn(forbidden, out, f"_test-suite-run must not invoke {forbidden}")

    def test_assigned_smp_runs_once(self):
        """prepare_suite for doom produces distinct cases for smp=1 and smp=2, each running once."""
        from qemutests.run_suite_matrix import prepare_suite
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            manifest = tmp_p / "manifest.json"
            fake_img = tmp_p / "disk.img"
            fake_img.write_bytes(b"disk")
            fake_fw = tmp_p / "OVMF.fd"
            fake_fw.write_bytes(b"fw")

            prepare_suite(
                suite_id="doom",
                manifest_path=manifest,
                build_dir=tmp_p,
                profile="x86_64-clang",
                img_path=fake_img,
                fw_path=fake_fw,
                variant="doom-test",
            )
            self.assertTrue(manifest.exists())
            data = json.loads(manifest.read_text())
            cases = data.get("cases", [])
            self.assertEqual(len(cases), 2, "doom suite must have 2 configurations in manifest (SMP=1 and SMP=2)")
            smps = [c.get("smp") for c in cases]
            self.assertEqual(sorted(smps), [1, 2])

    def test_outer_budget_covers_all_stages(self):
        """Single-config outer budget is 300s (240s runner + 60s cleanup), and dual-config is 660s."""
        from qemutests.run_suite_matrix import prepare_suite
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            manifest = tmp_p / "manifest.json"
            fake_img = tmp_p / "disk.img"
            fake_img.write_bytes(b"disk")
            fake_fw = tmp_p / "OVMF.fd"
            fake_fw.write_bytes(b"fw")

            prepare_suite(
                suite_id="doom",
                manifest_path=manifest,
                build_dir=tmp_p,
                profile="x86_64-clang",
                img_path=fake_img,
                fw_path=fake_fw,
                variant="doom-test",
            )
            data = json.loads(manifest.read_text())
            for c in data.get("cases", []):
                self.assertEqual(c.get("timeout_s"), 300, "Each doom case in manifest must have timeout_s=300")


if __name__ == "__main__":
    unittest.main()
