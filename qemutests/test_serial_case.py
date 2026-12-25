"""Tests of the shared completion and evidence contract for serial cases."""

import time
import unittest
from types import SimpleNamespace
from unittest.mock import Mock

TEST_MANIFEST = {
    "id": "qemutests.test_serial_case",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": ["test_framework.harness.core"],
    "tier": "pr",
}

from qemutests.harness.serial_case import judge_serial


class SerialCaseTests(unittest.TestCase):
    def session(self, chunks, exit_after=None, budget=10):
        session = Mock(text="", returncode=None, deadline=time.monotonic() + budget)
        chunks = iter(chunks)

        def observe(seconds):
            chunk = next(chunks, "")
            session.text += chunk
            if exit_after is not None and exit_after in session.text:
                session.returncode = 0
            return chunk

        session.observe.side_effect = observe
        return session

    def judge(self, session):
        case = SimpleNamespace(COMPLETION="READY",
                               check_evidence=lambda text: [] if "EVIDENCE" in text
                               else ["missing EVIDENCE"])
        return judge_serial(session, case, observation_s=0)

    def test_completion_and_evidence_can_span_reads(self):
        session = self.session(["EVIDENCE RE", "ADY"])
        self.assertEqual(self.judge(session), [])

    def test_missing_evidence_is_a_failure(self):
        self.assertEqual(self.judge(self.session(["READY"])), ["missing EVIDENCE"])

    def test_expired_deadline_is_a_failure(self):
        self.assertIn("timeout", self.judge(self.session([], budget=0))[0])

    def test_self_exit_is_a_failure_even_with_completion(self):
        session = self.session(["EVIDENCE READY"], exit_after="READY")
        self.assertIn("exited", self.judge(session)[0])

    def test_panic_after_completion_is_a_failure(self):
        session = self.session(["EVIDENCE READY", "Kernel panic - not syncing: oops"])
        case = SimpleNamespace(COMPLETION="READY", check_evidence=lambda text: [])
        self.assertIn("panic", judge_serial(session, case)[0])
