#!/usr/bin/env python3
"""Unit tests for qemutests/aarch64_systest.py."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests import aarch64_systest

TEST_MANIFEST = {
    "id": "test_aarch64_systest",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_runners.unit"],
}


def _make_passing_trace(extra_cases: tuple[str, ...] = (), *, omit: set[str] | None = None) -> str:
    omit = omit or set()
    lines = ["[TEST] START v=1 suite=systest expected=18"]
    cases = [c for c in aarch64_systest.REQUIRED_CASES if c not in omit] + list(extra_cases)
    for case in cases:
        lines.append(f"[TEST] BEGIN {case}")
        lines.append(f"[TEST] PASS {case}")
    lines.append(
        f"[TEST] END suite=systest total={len(cases)} passed={len(cases)} failed=0 skipped=0"
    )
    return "\n".join(lines) + "\n"


class AArch64SystestTests(unittest.TestCase):
    def test_parse_passing_trace_requires_poll_and_select_cases(self):
        for case in ("poll", "select_basic", "select_timeout", "select_multifd"):
            self.assertIn(case, aarch64_systest.REQUIRED_CASES)

        parsed = aarch64_systest.parse_systest_output(_make_passing_trace())
        self.assertTrue(parsed["ok"])
        self.assertEqual(parsed["failed"], 0)
        self.assertEqual(parsed["passed"], len(aarch64_systest.REQUIRED_CASES))

    def test_parse_missing_required_case_fails(self):
        parsed = aarch64_systest.parse_systest_output(_make_passing_trace(omit={"poll"}))
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("missing explicit [TEST] PASS poll" in e for e in parsed["errors"]))

    def test_parse_nonzero_failed_fails(self):
        trace = _make_passing_trace().replace("failed=0", "failed=1")
        parsed = aarch64_systest.parse_systest_output(trace)
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("nonzero failed count" in e for e in parsed["errors"]))

    def test_parse_missing_end_summary_fails(self):
        parsed = aarch64_systest.parse_systest_output("[TEST] PASS poll\n")
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("END summary" in e for e in parsed["errors"]))

    def test_main_sweeps_smp_matrix_and_writes_run_archives(self):
        seen_cpus: list[int] = []

        def fake_runner(*, qemu, cpus, memory, firmware, image, timeout):
            seen_cpus.append(cpus)
            cmd = aarch64_systest.build_qemu_cmd(
                qemu=qemu,
                cpus=cpus,
                memory=memory,
                firmware=firmware,
                image=image,
                dtb_path="/tmp/virt.dtb",
            )
            return _make_passing_trace(), cmd, 0, True

        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            img = Path(tmp) / "disk.img"
            fw = Path(tmp) / "QEMU_EFI.fd"
            img.write_bytes(b"disk-bytes")
            fw.write_bytes(b"fw-bytes")

            rc = aarch64_systest.main(
                [
                    "--image", str(img),
                    "--firmware", str(fw),
                    "--cpus", "1", "2", "4",
                    "--build-dir", str(build_dir),
                    "--profile", "aarch64-clang",
                ],
                runner_fn=fake_runner,
            )
            self.assertEqual(rc, 0)
            self.assertEqual(seen_cpus, [1, 2, 4])

            suite_dir = build_dir / "logs" / "tests" / "aarch64-systest"
            run_dirs = sorted(suite_dir.iterdir())
            self.assertEqual(len(run_dirs), 3)

            reported_cpus = []
            for run_dir in run_dirs:
                result_json = json.loads((run_dir / "result.json").read_text(encoding="utf-8"))
                self.assertEqual(result_json["suite"], "aarch64-systest")
                self.assertEqual(result_json["status"], "PASS")
                self.assertEqual(result_json["profile"], "aarch64-clang")
                reported_cpus.append(result_json["cpu_count"])
                self.assertTrue((run_dir / "stdout.log").is_file())
            self.assertEqual(sorted(reported_cpus), [1, 2, 4])

    def test_parse_reports_last_case_when_the_run_was_truncated(self):
        """A run cut off before the [TEST] END summary must name the case it stopped at.

        The budget covers the whole suite, so a truncated leg has to be
        reported as such instead of looking like a guest defect.
        """
        trace = (
            "[TEST] BEGIN exec_dyn_link\n"
            "[TEST] PASS exec_dyn_link\n"
            "[TEST] BEGIN exec_dyn_libc\n"
        )
        parsed = aarch64_systest.parse_systest_output(trace)
        self.assertFalse(parsed["ok"])
        self.assertEqual(parsed["last_case"], "exec_dyn_libc")

    def test_default_timeout_covers_the_whole_suite(self):
        """The default budget must fit the whole suite on a loaded runner.

        The 149-case suite costs ~147 s on a loaded CI runner (CI run
        48804020413), so the default ceiling has to leave real headroom
        over that.
        """
        self.assertGreaterEqual(
            aarch64_systest.DEFAULT_TIMEOUT_S, 240,
            "the aarch64 systest budget must cover the whole suite",
        )

    def test_terminal_event_recognizes_suite_end(self):
        """systest emits suite_end; the runner must stop QEMU on it."""
        self.assertTrue(aarch64_systest.is_terminal_event({"ev": "suite_end"}))
        self.assertTrue(aarch64_systest.is_terminal_event({"ev": "end"}))
        self.assertTrue(aarch64_systest.is_terminal_event({"type": "end"}))
        self.assertFalse(aarch64_systest.is_terminal_event({"ev": "case_end"}))

    def test_main_stops_on_first_failing_cpu_count(self):
        seen_cpus: list[int] = []

        def fake_runner(*, qemu, cpus, memory, firmware, image, timeout):
            seen_cpus.append(cpus)
            if cpus == 2:
                return "[TEST] FAIL poll reason=timeout\n", ["qemu"], 0, True
            return _make_passing_trace(), ["qemu"], 0, True

        rc = aarch64_systest.main(
            [
                "--image", "/tmp/disk.img",
                "--firmware", "/tmp/fw.fd",
                "--cpus", "1", "2", "4",
            ],
            runner_fn=fake_runner,
        )
        self.assertEqual(rc, 1)
        self.assertEqual(seen_cpus, [1, 2])

    def test_build_qemu_cmd_uses_build_qemu_aarch64_for_gicv3_and_pvpanic(self):
        cmd = aarch64_systest.build_qemu_cmd(
            qemu="qemu-system-aarch64",
            cpus=2,
            memory=512,
            firmware="/tmp/fw.fd",
            image="/tmp/disk.img",
            dtb_path="/tmp/virt.dtb",
            gic_version=3,
            pvpanic=True,
            qmp_socket="/tmp/qmp.sock",
            testchan_log="/tmp/tc.log",
        )
        self.assertIn("virt,gic-version=3,acpi=off", cmd)
        self.assertIn("pvpanic-pci", cmd)
        self.assertIn("-qmp", cmd)
        self.assertIn("virtio-serial-device", cmd)

    def test_execute_qemu_boot_uses_machine_session_and_handles_panic(self):
        from unittest import mock

        captured_profiles = []

        class FakeQmp:
            def poll_events(self):
                return [{"event": "GUEST_PANICKED", "data": {"action": "pause"}}]

        class FakeReader:
            def poll(self):
                return []

        class FakeSession:
            def __init__(self, profile, run_dir=None):
                captured_profiles.append(profile)
                self.qmp = FakeQmp()
                self.reader = FakeReader()
                self.proc = None
                self.returncode = 0
                self.stopped_by_runner = True
                self.testchan_log = Path(run_dir) / "testchan.log"
                self.captured_reason = None

            def build_command(self):
                return ["qemu-system-aarch64", "-device", "pvpanic-pci"]

            def start(self):
                pass

            def read_serial(self):
                return "[COW TTY READY 0]\n"

            def write_serial(self, data):
                pass

            def capture_failure(self, reason, panic_event=None):
                self.captured_reason = reason
                return {"reason": reason, "panic_event": panic_event}

            def stop(self):
                pass

        with mock.patch.object(aarch64_systest.subprocess, "run"), \
             mock.patch.object(aarch64_systest, "MachineSession", FakeSession):
            text, cmd, rc, stopped = aarch64_systest._execute_qemu_boot(
                qemu="qemu-system-aarch64",
                cpus=2,
                memory=512,
                firmware="/tmp/fw.fd",
                image="/tmp/disk.img",
                timeout=10,
                gic_version=3,
            )
        self.assertEqual(len(captured_profiles), 1)
        prof = captured_profiles[0]
        self.assertEqual(prof.arch, "aarch64")
        self.assertTrue(prof.pvpanic)
        self.assertTrue(prof.serial_stdin)
        self.assertEqual(prof.gic_version, 3)
        self.assertTrue(stopped)
        self.assertIsNotNone(aarch64_systest._LAST_PANIC_EVENT)
        self.assertEqual(aarch64_systest._LAST_FORENSICS["reason"], "guest_panicked")


if __name__ == "__main__":
    unittest.main()
