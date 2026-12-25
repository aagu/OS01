#!/usr/bin/env python3
"""Unit tests for the dynamic-SMP acceptance row parsers (P4 Task 12b).

Covers the spec §4.1 evidence parsers shared by the x86 dynamic-smp suite,
the AArch64 MODE=smp runner and the dynamic-smp-product user-task runner.
No QEMU is launched.
"""

from __future__ import annotations

import unittest

from qemutests.dynamic_smp_test import (
    parse_dynamic_smp_rows,
    parse_user_task_evidence,
)

TEST_MANIFEST = {
    "id": "test_dynamic_smp_runner",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}


def _kernel_rows(cpus: int) -> str:
    last = cpus - 1
    return (
        f"[dynamic-smp] handshake cpus={cpus} last={last} bit_last=1 "
        f"bit64={1 if cpus > 64 else 0}\n"
        f"[dynamic-smp] resched cpus={cpus} target={last} handler=1 "
        f"task_cpu={last}\n"
        f"[dynamic-smp] tlb cpus={cpus} target={last} selected=1 "
        f"advanced=1 returned=1\n"
        f"[dynamic-smp] procstat cpus={cpus} last={last} lines={cpus} "
        f"last_line=cpu{last}:\n"
    )


def _user_rows(cpus: int) -> str:
    last = cpus - 1
    return (
        f"[dynamic-smp] user-procstat cpus={cpus} last={last} "
        f"last_line=cpu{last}: result=PASS\n"
        f"[dynamic-smp] user-task cpus={cpus} last={last} status_cpu={last} "
        f"mem_read=1 mem_write=1 mmap=1 mprotect=1 munmap=1 result=PASS\n"
        f"[dynamic-smp] user-task-summary cpus={cpus} last={last} batch={cpus + 16} "
        f"hits=1 failed=0 result=PASS\n"
    )


class DynamicSmpRowsTests(unittest.TestCase):
    def test_requires_rows_above_8_cores(self):
        ok, errors = parse_dynamic_smp_rows(_kernel_rows(65), 65)
        self.assertTrue(ok, errors)
        ok, errors = parse_dynamic_smp_rows(_kernel_rows(16), 16)
        self.assertTrue(ok, errors)

    def test_low_core_matrix_does_not_require_rows(self):
        ok, errors = parse_dynamic_smp_rows("no rows here\n", 8)
        self.assertTrue(ok)
        self.assertEqual(errors, [])

    def test_broken_kernel_rows_rejected(self):
        """Every broken dynamic-SMP kernel row set must be rejected.

        One subTest per broken shape:

        * the resched row is missing;
        * the resched target is not the last CPU;
        * the TLB advancement counter did not advance;
        * the /proc/stat line belongs to another CPU.
        """
        cases = [
            ("missing-resched",
             "[dynamic-smp] resched cpus=65 target=64 handler=1 task_cpu=64\n",
             "", "resched"),
            ("wrong-last-cpu", "target=64", "target=63", "target"),
            ("zero-tlb-advance", "advanced=1", "advanced=0", "advancement"),
            ("truncated-procstat", "last_line=cpu64:", "last_line=cpu63:",
             "/proc/stat"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                text = _kernel_rows(65).replace(old, new)
                ok, errors = parse_dynamic_smp_rows(text, 65)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errors))

    def test_rejects_duplicate_rows(self):
        text = _kernel_rows(65) + _kernel_rows(65)
        ok, errors = parse_dynamic_smp_rows(text, 65)
        self.assertFalse(ok)
        self.assertTrue(any("exactly one" in e for e in errors))


class UserTaskEvidenceTests(unittest.TestCase):
    def test_accepts_last_cpu_user_task(self):
        ok, errors = parse_user_task_evidence(_user_rows(65), 65)
        self.assertTrue(ok, errors)
        ok, errors = parse_user_task_evidence(_user_rows(4), 4)
        self.assertTrue(ok, errors)

    def test_rejects_missing_user_task(self):
        text = "\n".join(
            line for line in _user_rows(65).splitlines()
            if not line.startswith("[dynamic-smp] user-task "))
        ok, errors = parse_user_task_evidence(text + "\n", 65)
        self.assertFalse(ok)
        self.assertTrue(any("user-task row" in e for e in errors))

    def test_broken_user_task_rows_rejected(self):
        """Every broken dynamic-SMP user-task row set must be rejected.

        One subTest per broken shape:

        * the status CPU is not the last CPU;
        * the last CPU recorded no hit;
        * a child failed.
        """
        cases = [
            ("wrong-status-cpu", "status_cpu=64", "status_cpu=0",
             "last CPU"),
            ("zero-hits", "hits=1", "hits=0", "no last-CPU hit"),
            ("failed-children", "failed=0", "failed=2", "failing child"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                text = _user_rows(65).replace(old, new)
                ok, errors = parse_user_task_evidence(text, 65)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errors))

    def test_rejects_boot_only_output(self):
        ok, errors = parse_user_task_evidence(
            "init: running as PID 1\nBusyBox v1.36.1 built-in shell (ash)\n# \n",
            65)
        self.assertFalse(ok)
        self.assertTrue(errors)


if __name__ == "__main__":
    unittest.main()
