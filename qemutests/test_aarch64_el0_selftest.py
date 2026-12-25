#!/usr/bin/env python3
"""Unit tests for qemutests.aarch64_el0_selftest using MachineSession + proto_v2."""

import json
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
    "scenarios": ["test_framework.aarch64_runners.unit"],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import aarch64_el0_selftest as runner  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame  # noqa: E402


def _make_v2_stream(cases: dict[str, str], include_end: bool = True) -> bytes:
    seq = 0
    chunks: list[bytes] = []

    def emit(payload: dict) -> None:
        nonlocal seq
        chunks.append(format_v2_frame(seq, payload))
        seq += 1

    emit({"ev": "start", "id": "kernel-selftest"})
    for cid in cases:
        emit({"ev": "select", "id": cid})
    for cid, status in cases.items():
        emit({"ev": "pass" if status == "PASS" else "fail", "id": cid})
    if include_end:
        emit({"ev": "end", "id": "kernel-selftest"})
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


class Aarch64El0SelftestTest(unittest.TestCase):
    def _run_with_fake(self, fake: _FakeMachineSession) -> tuple[bool, str]:
        with mock.patch.object(runner, "generate_diagnostic_dtb",
                               return_value="virt.dtb"):
            ok, msg = runner.run_el0_selftest(
                "disk.img", "fw.fd", timeout=75.0, session_factory=fake
            )
        self.assertTrue(fake.stopped)
        self.assertEqual(fake.profile.arch, "aarch64")
        self.assertEqual(fake.profile.cpus, 2)
        self.assertTrue(fake.profile.pvpanic)
        return ok, msg

    def test_full_pass(self) -> None:
        stream = _make_v2_stream({
            "aarch64_user_vm": "PASS",
            "aarch64_user_exec": "PASS",
            "aarch64_user_waitpid": "PASS",
            "exec_retire": "PASS",
        })
        fake = _FakeMachineSession(stream)
        ok, msg = self._run_with_fake(fake)
        self.assertTrue(ok, msg)
        self.assertIn("PASS:", msg)
        self.assertEqual(fake.forensics, [])

    def test_failure_modes_fail(self) -> None:
        cases = [
            ("missing_required_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
             }),
             "exec_retire"),
            ("missing_waitpid_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "exec_retire": "PASS",
             }),
             "aarch64_user_waitpid"),
            ("failed_case_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "FAIL",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
                 "exec_retire": "PASS",
             }),
             "FAIL:"),
            ("timeout_fails",
             _make_v2_stream({
                 "aarch64_user_vm": "PASS",
                 "aarch64_user_exec": "PASS",
                 "aarch64_user_waitpid": "PASS",
                 "exec_retire": "PASS",
             }, include_end=False),
             "timed out"),
        ]
        for name, stream, needle in cases:
            with self.subTest(case=name):
                fake = _FakeMachineSession(stream)
                ok, msg = self._run_with_fake(fake)
                self.assertFalse(ok)
                self.assertIn(needle, msg)
                self.assertTrue(fake.forensics)


if __name__ == "__main__":
    unittest.main()
