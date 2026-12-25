#!/usr/bin/env python3
"""Unit tests for the ARCH-6 fsstress parser and SMP resolution.

Fail-closed contract (plan Task 9 Step 1): missing/duplicate worker
results, any FAIL marker, a missing final PASS, a final PASS without
worker evidence, kernel panics, a non-four-CPU boot, or an SMP /
QEMU_SMP conflict must all fail.  A complete four-CPU log passes.
These tests never launch QEMU.
"""

import unittest
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import textwrap
from types import SimpleNamespace

from qemutests.arch6_fsstress import (
    STEP_ID,
    parse_fsstress_log,
    resolve_smp,
    run_arch6_fsstress,
    test_arch6_fsstress,
)
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame

TEST_MANIFEST = {
    "id": "test_arch6_fsstress",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}


def _worker_markers(workers=(1, 2, 3, 4),
                    fs=("ext2", "tmpfs", "vfat")) -> str:
    return "".join(
        f"[arch6-fsstress] {f} worker{w} PASS\n"
        for f in fs for w in workers)


def _full_log(smp=4):
    return (
        f"percpu: BSP  (cpu=0, apic_id=0) online\n"
        f"percpu: {smp} CPU(s) registered ({smp} in MADT)\n"
        + _worker_markers()
        + "[arch6-fsstress] PASS\n")


class ParseFsStressLogTests(unittest.TestCase):
    def test_full_four_cpu_log_passes(self):
        res = parse_fsstress_log(_full_log(), expected_smp=4)
        self.assertTrue(res.passed, res.errors)
        self.assertEqual(len(res.workers), 12)

    def test_missing_worker_result_fails(self):
        log = _full_log().replace(
            "[arch6-fsstress] tmpfs worker3 PASS\n", "")
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)

    def test_rejected_logs_fail(self):
        """Every log shape the ARCH-6 parser must refuse must fail.

        One subTest per rejected shape:

        * ``duplicate_worker_result_fails`` — a worker result printed
          twice is not a single result;
        * ``any_fail_marker_fails`` — any FAIL marker fails the run;
        * ``kernel_panic_fails`` — a kernel panic fails the run;
        * ``non_four_cpu_boot_fails`` — the boot must have brought up
          the expected four CPUs.
        """
        cases = [
            ("duplicate_worker_result_fails",
             _full_log() + "[arch6-fsstress] ext2 worker2 PASS\n"),
            ("any_fail_marker_fails",
             _full_log() + "[arch6-fsstress] vfat worker4 FAIL(checksum)\n"),
            ("kernel_panic_fails",
             _full_log() + "Kernel Panic: something\n"),
            ("non_four_cpu_boot_fails",
             _full_log(smp=2)),
        ]
        for name, log in cases:
            with self.subTest(case=name):
                res = parse_fsstress_log(log, expected_smp=4)
                self.assertFalse(res.passed)

    def test_missing_final_pass_fails(self):
        log = _full_log().replace("[arch6-fsstress] PASS\n", "")
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)

    def test_only_final_pass_fails(self):
        res = parse_fsstress_log(
            "percpu: 4 CPU(s) registered (4 in MADT)\n"
            "[arch6-fsstress] PASS\n", expected_smp=4)
        self.assertFalse(res.passed)

    def test_missing_cpu_evidence_fails(self):
        log = _worker_markers() + "[arch6-fsstress] PASS\n"
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)


class StrictResultTests(unittest.TestCase):
    def test_parent_fail_after_worker_passes_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log() + "[arch6-fsstress] FAIL\n").passed)

    def test_out_of_range_worker_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log().replace("worker4", "worker5")).passed)

    def test_bracketed_kernel_panic_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log() + "[kernel panic] fatal\n").passed)

    def test_final_pass_before_workers_fails(self):
        log = "percpu: 4 CPU(s) registered (4 in MADT)\n[arch6-fsstress] PASS\n" + _worker_markers()
        self.assertFalse(parse_fsstress_log(log).passed)


class RunnerTests(unittest.TestCase):
    """MachineSession wiring: plan injection, evidence gates, late panic."""

    class _FakeMachineSession:
        def __init__(self, v2_bytes, step_output="", serial_text="", stop_tail=""):
            self._v2_bytes = v2_bytes
            self._step_output = step_output
            self._serial_text = serial_text
            self._stop_tail = stop_tail
            self.stopped = False
            self.forensics: list[str] = []

        def __call__(self, profile, *, run_dir: Path):
            self.profile = profile
            self.run_dir = Path(run_dir)
            self.serial_log = self.run_dir / "serial.log"
            self.testchan_log = self.run_dir / "testchan.log"
            self.reader = TestChanReader(self.testchan_log)
            return self

        def start(self) -> None:
            self.testchan_log.write_bytes(self._v2_bytes)
            self.serial_log.write_text(self._serial_text)

        def wait_for_event(self, ev_type, *, case_id=None, timeout=30.0, from_index=0):
            found = None
            for ev in self.reader.poll():
                p = ev.payload
                if (p.get("ev") or p.get("type")) == ev_type and found is None:
                    found = p
            if self._stop_tail:
                # Late evidence only becomes visible after the END event,
                # mirroring the serial settle window in the real runner.
                with self.serial_log.open("a") as fh:
                    fh.write(self._stop_tail)
                self._stop_tail = ""
            return found

        def get_step_output(self, step_id):
            return self._step_output if step_id == STEP_ID else ""

        def finish_testchan(self):
            return self.reader.finish()

        def capture_failure(self, reason, panic_event=None):
            self.forensics.append(reason)
            return {"reason": reason}

        def stop(self) -> None:
            self.stopped = True

    @staticmethod
    def _build_v2(*, include_end: bool = True, fail_step: bool = False) -> bytes:
        seq = 0
        chunks: list[bytes] = []

        def emit(payload: dict) -> None:
            nonlocal seq
            chunks.append(format_v2_frame(seq, payload))
            seq += 1

        emit({"ev": "start", "id": STEP_ID})
        if fail_step:
            emit({"ev": "fail", "id": STEP_ID, "rc": 1})
        else:
            emit({"ev": "pass", "id": STEP_ID})
        if include_end:
            emit({"ev": "end", "id": STEP_ID})
        return b"".join(chunks)

    def _run(self, fake, **kwargs):
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()
            return run_arch6_fsstress(
                image_path=str(img),
                firmware_path=str(fw),
                session_factory=fake,
                **kwargs,
            ), fake

    def test_runner_uses_machine_session_and_plan(self):
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, fake = self._run(fake)
        self.assertTrue(res.passed, res.errors)
        self.assertTrue(fake.stopped)
        self.assertEqual(fake.profile.cpus, 4)
        self.assertTrue(fake.profile.pvpanic)
        self.assertIn("cmd=/bin/test_arch6_fsstress", fake.profile.plan_text)

    def test_missing_step_pass_fails(self):
        fake = self._FakeMachineSession(
            self._build_v2(fail_step=True),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_missing_end_fails(self):
        fake = self._FakeMachineSession(
            self._build_v2(include_end=False),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_worker_evidence_required(self):
        # Step passes on v2 but the captured stdout lacks worker markers.
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output="[arch6-fsstress] PASS\n",
            serial_text="percpu: 4 CPU(s) registered (4 in MADT)\n",
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_observation_window_rejects_late_panic(self):
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
            stop_tail="[kernel panic] late failure\n",
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_non_four_smp_rejected_before_boot(self):
        res = run_arch6_fsstress(
            image_path="/nonexistent.img", firmware_path="/nonexistent.fd", smp=2)
        self.assertFalse(res.passed)
        self.assertTrue(any("SMP=4" in e for e in res.errors))

    def test_missing_image_fails(self):
        res = run_arch6_fsstress(
            image_path="/nonexistent.img", firmware_path="/nonexistent.fd")
        self.assertFalse(res.passed)
        self.assertTrue(any("Image not found" in e for e in res.errors))


class NativeWorkerProtocolTests(unittest.TestCase):
    """Run the real user program with native fork/pipes/files in a temp dir.

    Only filesystem placement and a delayed/failing syscall are substituted;
    the event protocol, barrier releases and child lifecycle are production.
    No QEMU and no kernel FS is involved in these coordination regressions.
    """
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="arch6-native-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.base = Path(cls.tmp.name)
        source = Path(__file__).resolve().parents[1] / "user/test_arch6_fsstress/test_arch6_fsstress.c"
        wrapper = cls.base / "native.c"
        wrapper.write_text(textwrap.dedent(r"""
            #define _GNU_SOURCE
            #include <stdio.h>
            #include <stdlib.h>
            #include <fcntl.h>
            #include <stdarg.h>
            #include <unistd.h>
            #include <errno.h>
            #include <string.h>
            static int native_delay, native_fail;
            static int native_rename(const char *, const char *);
            static int native_open(const char *, int, ...);
            #define rename native_rename
            #define open native_open
            #define main fsstress_main
            #include "SOURCE_FILE"
            #undef main
            #undef open
            #undef rename
            static int native_rename(const char *old, const char *new) {
                if (g_worker_id == 4 && native_delay) usleep(native_delay);
                return renameat(AT_FDCWD, old, AT_FDCWD, new);
            }
            static int native_open(const char *path, int flags, ...) {
                int mode = 0;
                if (flags & O_CREAT) {
                    va_list args; va_start(args, flags); mode = va_arg(args, int); va_end(args);
                    if (strstr(path, "/shared/"))
                        dprintf(2, "SHARED_CREATE %s\n", path);
                    if (g_worker_id == native_fail && strstr(path, "/files/")) {
                        errno = EIO; return -1;
                    }
                }
                return openat(AT_FDCWD, path, flags, mode);
            }
            int main(int argc, char **argv) {
                static char roots[3][512];
                native_delay = atoi(argv[2]); native_fail = atoi(argv[3]);
                for (int i = 0; i < 3; ++i) {
                    snprintf(roots[i], sizeof(roots[i]), "%s/%s", argv[1], FS_NAME[i]);
                    FS_ROOT[i] = roots[i];
                }
                return fsstress_main();
            }
        """).replace("SOURCE_FILE", str(source)))
        cls.binary = cls.base / "native"
        subprocess.run(["cc", "-std=gnu11", "-O0", str(wrapper), "-o", str(cls.binary)], check=True, capture_output=True)

    def run_native(self, delay=0, fail=0):
        with tempfile.TemporaryDirectory(dir=self.base) as root:
            proc = subprocess.Popen([str(self.binary), root, str(delay), str(fail)],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True, start_new_session=True)
            try:
                stdout, stderr = proc.communicate(timeout=8)
            finally:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait()
            return proc.returncode, stdout, stderr

    def test_success_records_allow_final_pass(self):
        rc, out, err = self.run_native()
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(out.count("[arch6-fsstress] PASS\n"), 1)

    def test_cross_read_waits_for_slow_peer_rename(self):
        rc, out, err = self.run_native(delay=250000)
        self.assertEqual(rc, 0, out + err)
        self.assertNotIn("FAIL", out)

    def test_shared_create_delete_runs_on_all_three_filesystems(self):
        _, _, err = self.run_native()
        for fs in ("ext2", "tmpfs", "vfat"):
            self.assertEqual(err.count(f"/{fs}/shared/"), 4, err)

    def test_worker_failure_stops_subsequent_filesystems(self):
        rc, out, err = self.run_native(fail=2)
        self.assertNotEqual(rc, 0, out + err)
        self.assertIn("FAIL", out)
        self.assertNotIn("tmpfs worker", out)
        self.assertNotIn("vfat worker", out)
        self.assertNotIn("[arch6-fsstress] PASS\n", out)


class MakeVariantTests(unittest.TestCase):
    def test_suite_catalog_declares_four_cpu_variant(self):
        from qemutests.test_catalog import load_catalog
        records, errors = load_catalog()
        self.assertEqual(errors, [])
        suites = {item.id: item for item in records}
        self.assertIn("arch6-fsstress", suites)
        entry = suites["arch6-fsstress"]
        self.assertEqual(entry.cpus, [4])
        self.assertEqual(entry.variant, "arch6-fsstress")
        self.assertEqual(entry.timeout_s, 180)

    def test_ci_runs_four_cpu_variant(self):
        import sys
        root = Path(__file__).resolve().parents[1]
        tools_tests = str(root / "tools" / "tests")
        if tools_tests not in sys.path:
            sys.path.insert(0, tools_tests)
        import check_ci_schedule
        workflow = (root / ".github/workflows/ci.yml").read_text()
        commands = [line for step in check_ci_schedule._parse_ci_steps(workflow)
                    for line in step["lines"]
                    if "SUITE=arch6-fsstress" in line]
        self.assertTrue(commands, "ARCH-6 must run in a real CI step")
        for command in commands:
            tokens = command.split()
            self.assertIn("SMP=4", tokens)

    def test_rootfs_filters_are_variant_specific(self):
        root = Path(__file__).resolve().parents[1]
        probe = 'arch6-filter-check:;@printf "%s\\n" "$(ROOTFS_USER_PROGRAMS)"'
        for flag, wanted, absent in (
            (None, (), ("sh", "test_arch6_fsstress", "test_arch10_capacity")),
            ("OS01_USERSPACE_TEST=1", ("test_arch6_fsstress",),
             ("sh", "test_arch10_capacity")),
            ("CAPACITY_TEST=1", ("test_arch10_capacity",),
             ("sh", "test_arch6_fsstress")),
        ):
            with self.subTest(flag=flag):
                args = ["make", "-s", "--eval", probe, "arch6-filter-check"]
                if flag: args.append(flag)
                proc = subprocess.run(args, cwd=root, text=True, capture_output=True, timeout=10, check=True)
                programs = set(proc.stdout.split())
                for name in wanted:
                    self.assertIn(name, programs)
                for name in absent:
                    self.assertNotIn(name, programs)

    def test_retired_switch_is_denylisted(self):
        retired = (Path(__file__).resolve().parents[1] /
                   "qemutests/test_retired_build_flags.py").read_text()
        self.assertIn("ARCH6_FSSTRESS_TEST", retired)


class ResolveSmpTests(unittest.TestCase):
    def test_plain_smp_ok(self):
        self.assertEqual(resolve_smp("4", None), "4")

    def test_matching_qemu_smp_ok(self):
        self.assertEqual(resolve_smp("4", "4"), "4")

    def test_conflicting_qemu_smp_rejected(self):
        with self.assertRaises(ValueError):
            resolve_smp("4", "2")

    def test_non_four_rejected(self):
        with self.assertRaises(ValueError):
            resolve_smp("2", None)


if __name__ == "__main__":
    unittest.main()
