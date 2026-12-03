#!/usr/bin/env python3
"""Unit tests for qemutests.aarch64_el0_selftest using ProcessSession doubles."""

import sys
import unittest
from pathlib import Path
from unittest import mock

TEST_MANIFEST = {
    "id": "qemutests.test_aarch64_el0_selftest",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import aarch64_el0_selftest as runner  # noqa: E402


def _make_trace(cases: dict[str, str], include_end: bool = True) -> str:
    lines = [f"[TEST] START v=1 suite=kernel-selftest expected={len(cases)}"]
    for cid in cases:
        lines.append(f"[TEST] SELECT {cid} required=1")
    passed = 0
    failed = 0
    for cid, status in cases.items():
        lines.append(f"[TEST] BEGIN {cid}")
        if status == "PASS":
            lines.append(f"[TEST] PASS {cid}")
            passed += 1
        else:
            lines.append(f"[TEST] FAIL {cid} reason=test_failure")
            failed += 1
    if include_end:
        lines.append(
            f"[TEST] END suite=kernel-selftest total={len(cases)} "
            f"passed={passed} failed={failed} skipped=0"
        )
    return "\n".join(lines) + "\n"


class _FakeSession:
    def __init__(self, trace: str, timed_out: bool = False):
        self._trace = trace
        self.timed_out = timed_out
        self.text = ""
        self.stopped = False
        self.closed = False

    def __call__(self, argv, run_dir, timeout_s):
        self.argv = argv
        self.run_dir = run_dir
        self.timeout_s = timeout_s
        return self

    def start(self):
        pass

    def wait_for(self, predicate):
        self.text = self._trace
        predicate(self.text)
        return self.text

    def stop(self):
        self.stopped = True
        return 0

    def close(self):
        self.closed = True


class Aarch64El0SelftestTest(unittest.TestCase):
    def _run_with_fake(self, fake: _FakeSession) -> tuple[bool, str]:
        with mock.patch.object(runner, "generate_diagnostic_dtb",
                               return_value="virt.dtb"):
            ok, msg = runner.run_el0_selftest(
                "disk.img", "fw.fd", timeout=75.0, session_cls=fake
            )
        self.assertTrue(fake.stopped)
        self.assertTrue(fake.closed)
        self.assertIn("-smp", fake.argv)
        self.assertEqual(fake.argv[fake.argv.index("-smp") + 1], "2")
        return ok, msg

    def test_full_pass(self) -> None:
        trace = _make_trace({
            "aarch64_user_vm": "PASS",
            "aarch64_user_exec": "PASS",
            "aarch64_user_waitpid": "PASS",
            "exec_retire": "PASS",
        })
        ok, msg = self._run_with_fake(_FakeSession(trace))
        self.assertTrue(ok, msg)
        self.assertIn("PASS:", msg)

    def test_failure_modes_fail(self) -> None:
        """Every failing EL0 self-test transcript must be rejected.

        One subTest per failure mode; the verdict must be a failure and
        the message must name the offending case:

        * ``missing_required_case_fails`` — the trace never selects
          ``exec_retire``, so the message must name that missing case;
        * ``missing_waitpid_case_fails`` — the trace never selects
          ``aarch64_user_waitpid``, so the message must name it;
        * ``failed_case_fails`` — a selected case reports FAIL, so the
          message must carry the "FAIL:" summary;
        * ``failed_waitpid_case_fails`` — the waitpid case reports
          FAIL, so the message must name it as
          ``aarch64_user_waitpid=FAIL``;
        * ``timeout_fails`` — the suite never printed its END record
          and the session timed out, so the message must say so.
        """
        cases = [
            ("missing_required_case_fails",
             {"aarch64_user_vm": "PASS",
              "aarch64_user_exec": "PASS",
              "aarch64_user_waitpid": "PASS"},
             True, False, "exec_retire"),
            ("missing_waitpid_case_fails",
             {"aarch64_user_vm": "PASS",
              "aarch64_user_exec": "PASS",
              "exec_retire": "PASS"},
             True, False, "aarch64_user_waitpid"),
            ("failed_case_fails",
             {"aarch64_user_vm": "PASS",
              "aarch64_user_exec": "PASS",
              "aarch64_user_waitpid": "PASS",
              "exec_retire": "FAIL"},
             True, False, "FAIL:"),
            ("failed_waitpid_case_fails",
             {"aarch64_user_vm": "PASS",
              "aarch64_user_exec": "PASS",
              "aarch64_user_waitpid": "FAIL",
              "exec_retire": "PASS"},
             True, False, "aarch64_user_waitpid=FAIL"),
            ("timeout_fails",
             {"aarch64_user_vm": "PASS",
              "aarch64_user_exec": "PASS",
              "aarch64_user_waitpid": "PASS",
              "exec_retire": "PASS"},
             False, True, "timed out"),
        ]
        for name, selected, include_end, timed_out, needle in cases:
            with self.subTest(case=name):
                trace = _make_trace(selected, include_end=include_end)
                ok, msg = self._run_with_fake(
                    _FakeSession(trace, timed_out=timed_out))
                self.assertFalse(ok)
                self.assertIn(needle, msg)


if __name__ == "__main__":
    unittest.main()
