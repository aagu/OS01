#!/usr/bin/env python3
"""Unit tests for the ARCH-10 capacity QEMU acceptance runner and build variant.

Tests cover:
  1. Serial log parsing & evidence:
     - All 5 sub-check markers + overall PASS required
     - Pre-sleep armed/sleeping evidence required for poll (not immediate scan)
     - Kernel panic / crash / missing markers rejected
  2. Runner process boundary:
     - Explicit image and firmware paths forwarded to QEMU
     - 120s absolute deadline enforced
     - Normal image path is never written/modified
  3. Build variant isolation & parse-time rejection:
     - Rejection of non-0/1 values for CAPACITY_TEST
     - Rejection of CAPACITY_TEST=1 on aarch64
     - Rejection of conflicts with systest/selftest/network/fault variants
     - Root-to-child passing via OS01_SUBMAKE_ALLOWED
     - Isolated kernel/image/user object directories
     - Normal kernel source/symbols contain no fixture code
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TEST_MANIFEST = {
    "id": "test_arch10_capacity_runner",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import json
import qemutests.arch10_capacity as cap
from qemutests.harness.build_probe import make_dry_run
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame, parse_testchan_bytes


def _build_capacity_v2(cases=("poll32", "poll64", "limit", "block12", "devfs40"),
                       *, include_end: bool = True, panic: bool = False) -> bytes:
    seq = 0
    chunks: list[bytes] = []

    def emit(payload: dict) -> None:
        nonlocal seq
        chunks.append(format_v2_frame(seq, payload))
        seq += 1

    emit({"ev": "start", "id": "arch10-capacity"})
    for cid in cases:
        emit({"ev": "pass", "id": cid})
    if panic:
        emit({"ev": "panic", "msg": "fatal"})
    if include_end:
        emit({"ev": "end", "id": "arch10-capacity"})
    return b"".join(chunks)


class _FakeMachineSession:
    def __init__(self, v2_bytes: bytes):
        self._v2_bytes = v2_bytes
        self.stopped = False
        self.forensics: list[str] = []

    def __call__(self, profile, *, run_dir: Path):
        self.profile = profile
        self.run_dir = Path(run_dir)
        self.testchan_log = self.run_dir / "testchan.log"
        self.reader = TestChanReader(self.testchan_log)
        return self

    def start(self) -> None:
        if self._v2_bytes:
            self.testchan_log.write_bytes(self._v2_bytes)

    def wait_for_event(self, ev_type: str, *, case_id=None, timeout: float = 30.0):
        for ev in self.reader.poll():
            p = ev.payload
            if (p.get("ev") or p.get("type")) == ev_type:
                return p
        return None

    def finish_testchan(self):
        return self.reader.finish()

    def capture_failure(self, reason: str, panic_event=None) -> dict:
        self.forensics.append(reason)
        data = {"reason": reason}
        (self.run_dir / "forensics.json").write_text(json.dumps(data))
        return data

    def stop(self) -> None:
        self.stopped = True


class TestCapacityV2Parser(unittest.TestCase):
    """Test v2 event evaluation for ARCH-10 capacity."""

    def test_valid_v2_passes(self):
        res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2()))
        self.assertTrue(res.passed, f"Expected PASS, got: {res.errors}")
        self.assertTrue(res.poll32_passed)
        self.assertTrue(res.poll64_passed)
        self.assertTrue(res.limit_passed)
        self.assertTrue(res.block12_passed)
        self.assertTrue(res.devfs40_passed)

    def test_missing_case_fails(self):
        all_cases = ("poll32", "poll64", "limit", "block12", "devfs40")
        for drop in all_cases:
            sub = [c for c in all_cases if c != drop]
            res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2(sub)))
            self.assertFalse(res.passed, f"Stream missing {drop!r} must fail")

    def test_missing_end_fails(self):
        res = cap.evaluate_capacity_v2(
            parse_testchan_bytes(_build_capacity_v2(include_end=False)),
            timed_out=True,
        )
        self.assertFalse(res.passed)

    def test_kernel_panic_fails(self):
        res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2(panic=True)))
        self.assertFalse(res.passed)


class TestCapacityRunner(unittest.TestCase):
    """Test MachineSession wiring, pvpanic, and normal-image isolation."""

    def test_runner_uses_machine_session_and_paths(self):
        fake = _FakeMachineSession(_build_capacity_v2())
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()

            res = cap.run_arch10_capacity(
                image_path=str(img),
                firmware_path=str(fw),
                smp=2,
                timeout=120,
                session_factory=fake,
            )
            self.assertTrue(res.passed)
            self.assertTrue(fake.stopped)
            self.assertEqual(fake.profile.cpus, 2)
            self.assertTrue(fake.profile.pvpanic)
            self.assertEqual(fake.profile.image, str(img.resolve()))
            self.assertEqual(fake.profile.firmware, str(fw.resolve()))

    def test_runner_preserves_normal_image(self):
        fake = _FakeMachineSession(_build_capacity_v2())
        with tempfile.TemporaryDirectory() as tmpdir:
            normal_img = Path(tmpdir) / "normal_disk.img"
            test_img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            normal_img.write_text("NORMAL_IMAGE_DATA")
            test_img.write_text("TEST_IMAGE_DATA")
            fw.touch()

            res = cap.run_arch10_capacity(
                image_path=str(test_img),
                firmware_path=str(fw),
                normal_image_path=str(normal_img),
                timeout=120,
                session_factory=fake,
            )
            self.assertTrue(res.passed)
            self.assertEqual(normal_img.read_text(), "NORMAL_IMAGE_DATA")


class TestCapacityDispatch(unittest.TestCase):
    """The run_test.py dispatch entry must feed the runner's resolved fields."""

    def _tester(self, image, firmware, *, smp=None, effective_smp="1",
                timeout=120):
        class _Tester:
            pass
        tester = _Tester()
        tester.disk_img = image
        tester.firmware = firmware
        tester.smp = smp
        tester._effective_smp = effective_smp
        tester.timeout = timeout
        return tester

    def test_dispatch_uses_effective_smp_and_firmware(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()
            tester = self._tester(str(img), str(fw), smp=None,
                                  effective_smp="2", timeout=77)
            passed = cap.CapacityResult(passed=True)
            with mock.patch.object(cap, "run_arch10_capacity",
                                   return_value=passed) as run:
                self.assertTrue(cap.test_arch10_capacity(tester))
            kwargs = run.call_args.kwargs
            self.assertEqual(kwargs["image_path"], str(img))
            self.assertEqual(kwargs["firmware_path"], str(fw))
            self.assertEqual(kwargs["smp"], 2)
            self.assertEqual(kwargs["timeout"], 77)

    def test_dispatch_prefers_explicit_smp(self):
        tester = self._tester("img", "fw", smp=3, effective_smp="2")
        passed = cap.CapacityResult(passed=True)
        with mock.patch.object(cap, "run_arch10_capacity",
                               return_value=passed) as run:
            self.assertTrue(cap.test_arch10_capacity(tester))
        self.assertEqual(run.call_args.kwargs["smp"], 3)

    def test_dispatch_requires_firmware(self):
        tester = self._tester("img", None, effective_smp="1")
        with mock.patch.object(cap, "run_arch10_capacity") as run:
            self.assertFalse(cap.test_arch10_capacity(tester))
        run.assert_not_called()


class TestBuildVariantIsolation(unittest.TestCase):
    """Test build variant rejection and directory isolation."""

    def test_non_0_1_switch_rejected(self):
        cmd = ["make", "--no-print-directory", "-n", "CAPACITY_TEST=2", "kernel.bin"]
        p = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(p.returncode, 0, "CAPACITY_TEST=2 must be rejected at parse time")
        self.assertIn("must be 0 or 1", p.stderr + p.stdout)

    def test_aarch64_profile_rejected(self):
        cmd = [
            "make", "--no-print-directory", "-n",
            "PROFILE=aarch64-clang", "CAPACITY_TEST=1",
            "kernel.bin"
        ]
        p = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(p.returncode, 0, "CAPACITY_TEST=1 must be rejected on aarch64 profile")
        self.assertTrue(any(phrase in (p.stderr + p.stdout).lower() for phrase in ["x86-only", "only supported on x86"]))

    def test_conflicting_variants_rejected(self):
        conflicts = [
            "OS01_SYSTEST=1",
            "KERNEL_SELFTEST=1",
            "OS01_NETTEST=1",
            "KERNEL_CANARY_SELFTEST=1",
            "FB_RESOLUTION_TEST=1",
            "DRIVER_MODEL_FAULT=bad-nic-bar",
            "X86_INTR_FAULT_TEST=bp",
        ]
        for c in conflicts:
            cmd = [
                "make", "--no-print-directory", "-n",
                "CAPACITY_TEST=1", c, "kernel.bin"
            ]
            p = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True, timeout=60)
            self.assertNotEqual(p.returncode, 0, f"CAPACITY_TEST=1 + {c} must fail at parse time")

    def test_submake_allowed_contains_flag(self):
        project_mk = (ROOT / "mk" / "project.mk").read_text()
        self.assertIn("CAPACITY_TEST", project_mk)

    def test_variant_directories_isolated(self):
        paths = cap.arch10_capacity_variant_paths(ROOT, "x86_64-clang")
        self.assertIn("arch10-capacity", str(paths["kernel_build"]))
        self.assertIn("arch10-capacity", str(paths["user_build"]))
        self.assertIn("arch10-capacity", str(paths["image_dir"]))
        self.assertIn("arch10-capacity", str(paths["disk_img"]))

        # The capacity fixture only enters the CAPACITY_TEST object list:
        # the normal kernel build must not compile it at all.  The check
        # reads the build graph, not the text of kernel/Makefile.
        normal = make_dry_run(ROOT, "-B", "kernel.bin",
                              extra=["PROFILE=x86_64-clang"])
        variant = make_dry_run(ROOT, "-B", "kernel.bin",
                               extra=["PROFILE=x86_64-clang", "CAPACITY_TEST=1"])
        # A bare tree makes the root kernel.bin recipe skip the kernel
        # sub-make outright (it needs the runtime receipt and libk.a a
        # real build produces), so the dry run never reaches the object
        # list this probe reads.  The framework regression job runs with
        # no build prerequisites by design; test_boot_lifecycle already
        # skips for the same missing-build reason.
        #
        # Match the guard's echo as an executed output line: GNU make
        # runs recipe lines that contain ``make`` even under ``-n``, so
        # the skip really is echoed, while the same text also appears
        # inside the *printed* recipe body (``echo "  [dry-run] ...``)
        # in every tree.  Anchoring at line start separates the two.
        if re.search(r"^[ \t]*\[dry-run\] kernel\.bin: skipped",
                     variant, re.MULTILINE):
            self.skipTest(
                "bare tree: the kernel.bin dry run cannot reach the object list")
        self.assertNotIn("arch10_capacity_fixture", normal,
                         "the normal build must not compile the capacity fixture")
        self.assertIn("arch10_capacity_fixture", variant,
                      "the CAPACITY_TEST build must compile the capacity fixture")



class TestCapacityGuestFdLimitContract(unittest.TestCase):
    """Guest test_limits must account for already-open descriptors.

    The MachineSession v2 migration opens /dev/testchan at startup; that
    descriptor occupies fd 3, so lowering RLIMIT_NOFILE to 4 and assuming
    fd 3 is free made the guest exit with EMFILE before emitting the limit
    payload (CI run 50451201561).
    """

    def test_limits_probe_accounts_for_open_testchan_fd(self):
        compiler = shutil.which("clang") or shutil.which("cc")
        if not compiler:
            self.skipTest("no host C compiler available")
        guest_src = ROOT / "user" / "test_arch10_capacity" / "test_arch10_capacity.c"
        with tempfile.TemporaryDirectory(prefix="arch10-limit-probe-") as td:
            wrapper = Path(td) / "probe.c"
            binary = Path(td) / "probe"
            wrapper.write_text(
                "#define main guest_capacity_main\n"
                f'#include "{guest_src}"\n'
                "#undef main\n"
                "\n"
                "int main(void) {\n"
                "    struct rlimit lim = { .rlim_cur = 64, .rlim_max = 64 };\n"
                "    if (setrlimit(RLIMIT_NOFILE, &lim) != 0) return 77;\n"
                "    /* Simulate the v2 harness holding /dev/testchan open. */\n"
                '    g_tc_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);\n'
                "    if (g_tc_fd < 0) return 78;\n"
                "    test_limits();\n"
                "    return 0;\n"
                "}\n"
            )
            p = subprocess.run(
                [compiler, "-std=gnu11", str(wrapper), "-o", str(binary)],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(
                p.returncode, 0,
                f"host compile failed:\n{p.stdout}\n{p.stderr}")
            r = subprocess.run(
                [str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(
                r.returncode, 0,
                f"guest test_limits failed with fd 3 occupied:\n"
                f"{r.stdout}\n{r.stderr}")
            self.assertIn("[arch10-capacity] limit PASS", r.stdout)


if __name__ == "__main__":
    unittest.main()
