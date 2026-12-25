"""Unit tests for qemutests.harness.forensics."""
from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.forensics import capture_forensics

TEST_MANIFEST = {
    "id": "test_forensics",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.harness.core"],
}


class _FakeQmp:
    def __init__(self, fail_regs: bool = False) -> None:
        self.events = [{"event": "GUEST_PANICKED", "data": {"action": "pause"}}]
        self.fail_regs = fail_regs
        self.shot_path: str | None = None

    def query_status(self):
        return {"running": False, "status": "guest-panicked"}

    def info_registers(self):
        if self.fail_regs:
            raise RuntimeError("monitor busy")
        return "RIP=ffffffff80001000"

    def screendump(self, path):
        self.shot_path = str(path)
        Path(path).write_bytes(b"P6\n1 1\n255\n\x00\x00\x00")

    def poll_events(self, timeout=0.0):
        return []


class TestForensics(unittest.TestCase):
    def test_capture_full_bundle(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            qmp = _FakeQmp()
            bundle = capture_forensics(
                qmp,
                td,
                arch="x86_64",
                reason="guest_panic",
                kernel_elf="build/kernel.elf",
                has_display=True,
                panic_event={"ev": "panic", "msg": "oops"},
            )
            self.assertEqual(bundle["arch"], "x86_64")
            self.assertEqual(bundle["status"]["status"], "guest-panicked")
            self.assertIn("RIP=", bundle["registers"])
            self.assertIsNotNone(bundle["screendump"])
            self.assertTrue(Path(bundle["screendump"]).exists())
            saved = json.loads((Path(td) / "forensics.json").read_text())
            self.assertEqual(saved["reason"], "guest_panic")
            self.assertEqual(saved["panic_event"]["msg"], "oops")

    def test_capture_tolerates_qmp_errors(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            qmp = _FakeQmp(fail_regs=True)
            bundle = capture_forensics(
                qmp,
                td,
                arch="aarch64",
                reason="timeout",
                has_display=False,
            )
            self.assertIsNone(bundle["registers"])
            self.assertEqual(len(bundle["errors"]), 1)
            self.assertTrue((Path(td) / "forensics.json").exists())


if __name__ == "__main__":
    unittest.main()
