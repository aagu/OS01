#!/usr/bin/env python3
"""Unit tests for the OS01 GUI input QEMU suite runner (gui_test.py).

Pure-host tests: never launch real QEMU.
Split from test_gui_runner.py so the framework harness runs both halves
concurrently.
"""

from __future__ import annotations

import json
import re
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from qemutests.test_gui_runner import (
    DEFERRED_NEWLINE_OBSERVE_DELAY,
    DEFERRED_NEWLINE_TIMELINE,
    MOUSE_BUTTONS,
    FakeProbe,
    FakeProcessSession,
    FakeQMP,
)

TEST_MANIFEST = {
    "id": "test_gui_input_runner",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}

class GuiInputShellBlockTests(unittest.TestCase):
    """A command echo and a partial output line cannot complete a block."""

    def _run_block(self, chunks):
        from qemutests import gui_input_test as git

        class Session:
            def __init__(self):
                self.text = "# "
                self.now = 0.0
                self.pending = []

            def send(self, data):
                command = data.decode()
                self.text += command
                markers = re.findall(r"__(?:TSTART|TEND)_\w+__", command)
                self.pending = list(chunks(*markers))

            def observe(self, seconds):
                self.now += 0.01
                if self.pending:
                    self.text += self.pending.pop(0)

        session = Session()
        runner = git.GuiInputScenarios.__new__(git.GuiInputScenarios)
        runner.smp = 1
        runner.session = session
        runner.timing = SimpleNamespace(shell=0.1)
        runner._remaining = lambda: 1.0
        with patch.object(git.time, "monotonic", side_effect=lambda: session.now):
            return runner._shell_block("cat /proc/7/status", "TSTART", "TEND")

    def test_the_shell_block_rejects_each_malformed_transcript(self) -> None:
        """A command echo and a partial output line cannot complete a block.

        One subTest per transcript shape: the transcript that carries
        only the command echo, the transcript whose output markers are
        embedded in the output, and the transcript whose end line never
        arrives complete.
        """
        from qemutests.gui_input_test import GuiInputScenarioError
        cases = [
            ("echo-only", lambda begin, end: []),
            ("embedded-output-markers",
             lambda begin, end: [f"prefix {begin}\nPid:\t7\nprefix {end}\n"]),
            ("incomplete-end-line",
             lambda begin, end: [f"{begin}\nPid:\t7\n{end}"]),
        ]
        for name, chunks in cases:
            with self.subTest(case=name):
                with self.assertRaises(GuiInputScenarioError):
                    self._run_block(chunks)

    def test_delayed_crlf_output_and_split_end_marker(self):
        result = self._run_block(lambda begin, end: [
            f"{begin}\r\nPid:\t7\r\n",
            end[:-2],
            "__\r",
            "\n# ",
        ])
        self.assertEqual("Pid:\t7\r\n", result)

class GuiInputRunnerTests(unittest.TestCase):
    """The Task 11 runner contracts.

    The fake probe and the fake QMP verify the runner's ORCHESTRATION
    only.  They are never proof of real input: the real proof is the
    QEMU run in ``qemutests/gui_test.py``.
    """

    def setUp(self):
        try:
            import qemutests.gui_test as gt
            import qemutests.gui_input_test as git
        except ImportError as e:
            self.fail(f"qemutests.gui_input_test failed to import: {e}")
        self.gt = gt
        self.git = git
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.build_dir = Path(self.tmp_dir.name)
        self.image = self.build_dir / "disk.img"
        self.firmware = self.build_dir / "OVMF.fd"
        self.image.write_bytes(b"FAKE_IMG" * 100)
        self.firmware.write_bytes(b"FAKE_FW" * 100)
        # The host fake compresses the scenario's timing: the exact
        # 400 ms / 40 ms repeat boundaries belong to the fake clock.
        self.timing = git.GuiInputTiming(
            pace=0.0, stability=0.05, quiet=0.02,
            repeat_first=0.01, repeat_interval=0.005,
            step=0.6, shell=0.6,
        )
        # The deferred-newline mechanism's timeline is per test.
        DEFERRED_NEWLINE_TIMELINE.clear()

    def tearDown(self):
        self.tmp_dir.cleanup()

    def _make(self, session_kwargs=None, qmp_kwargs=None):
        """A session factory plus the fake QMP it shares."""
        qmp = FakeQMP(**(qmp_kwargs or {}))
        session_kwargs = dict(session_kwargs or {})

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin,
                                      **session_kwargs)
            sess.qmp = qmp
            sess.repeat_first = self.timing.repeat_first
            sess.repeat_interval = self.timing.repeat_interval
            return sess

        return factory, qmp

    def _run(self, factory, qmp, cpus=(1, 2), **kwargs):
        return self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=cpus,
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
            input_timing=self.timing,
            **kwargs,
        )

    def _reasons(self, reasons, smp=1):
        return " | ".join(reasons.get(smp, []))

    def _assert_failed(self, reasons, needle):
        """Every SMP run must fail, and for the expected reason."""
        self.assertTrue(reasons.get(1), "SMP 1 must report a reason")
        self.assertTrue(reasons.get(2), "SMP 2 must report a reason")
        for smp in (1, 2):
            self.assertIn(needle, self._reasons(reasons, smp))

    def _outcome_details(self, case):
        """The outcome details the run archive holds for one case."""
        details = []
        for path in sorted(self.build_dir.glob("logs/tests/gui/*/result.json")):
            report = json.loads(path.read_text())
            for outcome in report.get("outcomes", []):
                if outcome.get("case") == case:
                    details.append(outcome.get("reason", ""))
        return details

    # ── the payload contracts ─────────────────────────────────────

    def test_key_payload_contract(self):
        """The key edges use type=key with the qcode form."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        keys = [e for e in qmp.input_events_sent if e["type"] == "key"]
        self.assertTrue(keys, "the runner must inject keys")
        for event in keys:
            self.assertEqual({"down", "key"}, set(event["data"]))
            self.assertIsInstance(event["data"]["down"], bool)
            self.assertEqual("qcode", event["data"]["key"]["type"])
            self.assertIn("data", event["data"]["key"])

    def test_rel_payload_contract(self):
        """The relative motion uses type=rel with an axis and a value."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rels = [e for e in qmp.input_events_sent if e["type"] == "rel"]
        self.assertTrue(rels, "the runner must move the pointer")
        for event in rels:
            self.assertEqual({"axis", "value"}, set(event["data"]))
            self.assertIn(event["data"]["axis"], ("x", "y"))
            self.assertIsInstance(event["data"]["value"], int)

    def test_button_payload_contract(self):
        """The mouse buttons use the btn down/up form."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        btns = [e for e in qmp.input_events_sent if e["type"] == "btn"]
        self.assertTrue(btns, "the runner must press mouse buttons")
        for event in btns:
            self.assertEqual({"down", "button"}, set(event["data"]))
            self.assertIsInstance(event["data"]["down"], bool)
            self.assertIn(event["data"]["button"], MOUSE_BUTTONS)

    def test_the_wheel_is_a_button_never_a_third_axis(self):
        """The wheel must never be injected as an abs/rel third axis."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        for event in qmp.input_events_sent:
            if event["type"] == "rel":
                self.assertNotIn(event["data"].get("axis"), ("wheel", "z"))
            if event["type"] == "btn":
                self.assertNotIn("axis", event["data"])
        wheels = [e for e in qmp.input_events_sent
                  if e["type"] == "btn" and "wheel" in e["data"]["button"]]
        self.assertTrue(wheels, "the runner must turn the wheel")

    def test_the_mouse_starts_from_the_known_centre(self):
        """The first relative move starts from the screen centre."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rels = [e for e in qmp.input_events_sent if e["type"] == "rel"]
        self.assertTrue(rels)
        # The READY record reports the screen size; the pointer starts at
        # (width/2, height/2).  The deltas that precede the first button
        # press must therefore add up to the distance from the centre to
        # the button's reported coordinates.
        session = factory([], self.build_dir, 1.0)
        probe = FakeProbe(session, "abcd")
        centre = (probe.width // 2, probe.height // 2)
        btn = probe.centre("btn")
        dx = dy = 0
        for event in qmp.input_events_sent:
            if event["type"] == "btn":
                break
            if event["type"] != "rel":
                continue
            if event["data"]["axis"] == "x":
                dx += event["data"]["value"]
            else:
                dy += event["data"]["value"]
        self.assertEqual(btn[0] - centre[0], dx)
        self.assertEqual(btn[1] - centre[1], dy)

    # ── the fault fixtures (one row per case) ─────────────────────
    #
    # Every row is ONE fault injected into the host simulation.  The
    # runner must REJECT it, and it must reject it with the SPECIFIC
    # diagnostic of the check that names it: a fixture that passed (or
    # that failed for another reason) would prove nothing.
    #
    # Columns:
    #   name        -- the subTest label of the case.
    #   make_kwargs -- the keyword arguments for _make: the fake probe's
    #                  fault switches, or the fake QMP's failure switches.
    #   needle      -- the substring the run's reason must carry.
    #   note        -- what the fixture pins and why.
    FAULT_FIXTURES = (
        (
            "solid-colour",
            {"session_kwargs": {"probe_fault_terminal_red": True}},
            "solid colour",
            "A solid red screen is not the terminal, even if it "
            "changed. The old rule rejected only the fault's colour "
            "family, so a DIFFERENT solid colour passed as the "
            "terminal.",
        ),
        (
            "fatal-without-the-assert-report",
            {"session_kwargs": {"probe_fault_fatal_no_assert_report": True}},
            "lvgl_assert",
            "A fatal that does not report the LVGL assertion is a FAIL. "
            "The scenario must assert a POSITIVE fact (the assertion "
            "fired), not the mere absence of an exit record: any crash "
            "would pass the weaker check.",
        ),
        (
            "wrong-pointer-position",
            {"session_kwargs": {"probe_fault_pointer_wrong": True}},
            "the probe reported the pointer at",
            "A probe that reports the wrong pointer position is a FAIL. "
            "The pointer path is otherwise unasserted end to end: the "
            "widget state (the click counter) does not say WHERE the "
            "pointer was. The needle is the POSITION report, not the "
            "word \"pointer\": a \"the state field 'pointer_x' changed\" "
            "message would also match a loose needle, and that failure "
            "is a symptom of a different defect.  Only the runner's own "
            "position report proves that the wrong position was "
            "detected where it must be.",
        ),
        (
            "probe-ready-is-only-a-command-echo",
            {"session_kwargs": {"probe_fault_no_ready": True}},
            "READY",
            "A command echo without a newline prompt is not a READY.",
        ),
        (
            "marker-in-the-wrong-block",
            {"session_kwargs": {"probe_fault_no_ppid": True}},
            "PPid",
            "A /proc block without the PPid field is a FAIL.",
        ),
        (
            "stale-nonce",
            {"session_kwargs": {"probe_fault_stale_nonce": True}},
            "nonce",
            "A record with a foreign nonce is a protocol error.",
        ),
        (
            "missing-key-up",
            {"session_kwargs": {"probe_fault_drop_key_up": True}},
            "UP edge",
            "A key-up that never reaches the guest is a FAIL.",
        ),
        (
            "qmp-error",
            {"qmp_kwargs": {"fail_input": True}},
            "QMP",
            "A QMP error on input-send-event is a FAIL.",
        ),
        (
            "duplicate-or-out-of-order-phase",
            {"session_kwargs": {"probe_fault_seq_gap": True}},
            "seq",
            "A record with a broken sequence is a protocol error.",
        ),
        (
            "silent-timeout",
            {"session_kwargs": {"probe_fault_silent": True}},
            "timeout",
            "A probe that stops answering is a FAIL, never a silent "
            "PASS.",
        ),
        (
            "sigint-seen",
            {"session_kwargs": {"probe_fault_sigint": True}},
            "SIGINT during the lease",
            "A probe that saw a SIGINT during the lease is a FAIL. The "
            "specific diagnostic of the check AFTER the Ctrl+C: the "
            "pre-check ('sigint_seen=1 before the Ctrl+C') must not be "
            "able to satisfy this fixture.",
        ),
        (
            "probe-pid-change",
            {"session_kwargs": {"probe_fault_pid_change": True}},
            "pid",
            "A control answer from another process is a FAIL.",
        ),
        (
            "right-modifier-recognised-as-left",
            {"session_kwargs": {"probe_fault_right_is_left": True}},
            "modifiers",
            "A right Shift that reports the left bit is a FAIL.",
        ),
        (
            "modifier-bit-not-cleared-after-up",
            {"session_kwargs": {"probe_fault_sticky_modifier": True}},
            "UP edge reported modifiers",
            "A modifier bit that survives its UP is a FAIL. The "
            "specific diagnostic of the check that rejects it: the UP "
            "edge must report exactly the expected modifier snapshot.",
        ),
        (
            "caps-flipping-again-on-a-repeated-make",
            {"session_kwargs": {"probe_fault_caps_reflip": True}},
            "the modifier snapshot changed",
            "A repeated Caps make must not flip the latch again. The "
            "specific diagnostic of the 'the state must not change "
            "inside the settle window' check.",
        ),
        (
            "missing-control-answer",
            {"session_kwargs": {"probe_fault_no_ack": True}},
            "control answer",
            "A control command that is only echoed is a FAIL.",
        ),
        (
            "second-textinput-inserts-spurious-newline",
            {"session_kwargs": {"probe_fault_no_multiline": True}},
            "single-line second textinput edit",
            "A single-line textinput must reject a spurious newline on Enter.",
        ),
        (
            "control-character-in-the-one-line-textarea",
            {"session_kwargs": {"probe_fault_control_char": True}},
            "after the Ctrl+C: the textarea holds the control character 0x01 at offset",
            "The 3b check: the one-line textarea must hold no control "
            "character. The fault makes the guest's TTY write a control "
            "character into the one-line textarea during the Ctrl+C. "
            "The run must fail AT the 3b check -- not incidentally at "
            "some other comparison. The specific diagnostic of the 3b "
            "check (its own 'what' string and its own message): the "
            "second, later check cannot satisfy it.",
        ),
        (
            "transcript-writer-fails",
            {"qmp_kwargs": {"fail_transcript": True}},
            "the QMP transcript could not be enabled",
            "An error INSIDE the transcript writer must not be "
            "swallowed. The runner tolerates a QMP client that has no "
            "transcript at all, but an error inside the writer is a "
            "real failure: it must be reported, never swallowed (a "
            "swallowed error would silently disable the required "
            "evidence).",
        ),
        (
            "wrong-physical-key",
            {"session_kwargs": {"probe_fault_wrong_physical_key": True}},
            "timeout",
            "The native physical identity is load-bearing. The runner "
            "matches the key edge on the reported physical key. If that "
            "check were dropped, a guest that reports the wrong "
            "identity would pass the whole matrix.",
        ),
        (
            "extra-textarea-content",
            {"session_kwargs": {"probe_fault_textarea_extra": True}},
            "the textarea holds",
            "The textarea comparison is EXACT: extra content is a FAIL. "
            "A prefix comparison would accept the extra byte, so the "
            "exact comparison must be the load-bearing one.",
        ),
        (
            "wheel-leaks-into-the-click-counter",
            {"session_kwargs": {"probe_fault_wheel_leak": True}},
            "the wheel: the state field 'click_count' changed",
            "The wheel must not leak into the click counter. The leak "
            "check compares every state field except the scroll offset: "
            "if the wheel changed the click counter, the comparison "
            "must catch it. The click counter is the right target, "
            "because it is the ONLY field the later checks compare "
            "RELATIVE to the value they read before their own click -- "
            "so only the wheel's own comparison can witness this leak. "
            "(A focus or a textarea leak would be caught by an EARLIER "
            "check instead: the click step times out waiting for the "
            "click counter to advance, so the fixture would never reach "
            "the wheel's own comparison.)",
        ),
        (
            "wheel-with-the-wrong-step",
            {"session_kwargs": {"probe_fault_wheel_wrong_step": True}},
            "the wheel-down detent moved the scroll offset by",
            "One detent must move the container by exactly 32 px. The "
            "plan pins the vertical wheel step to 32 px, so a guest "
            "that scrolls by any other distance must fail the run "
            "instead of being reported as an observation.",
        ),
        (
            "caps-latch-checked-against-the-guest",
            {"session_kwargs": {"probe_fault_caps_no_flip": True}},
            "reported modifiers",
            "The Caps latch is verified against the GUEST's report. The "
            "five guards that only compared the runner's own model with "
            "itself are gone; this fixture pins the surviving check: "
            "the guest must report the CAPS bit the runner asked for.",
        ),
        (
            "second-gfx-client-must-report-the-acquired-marker",
            {"session_kwargs": {"probe_fault_hold_no_acquired": True}},
            "never reported the acquired marker",
            "A second gfx client that never says 'acquired' is a FAIL.",
        ),
        (
            "guest-must-hold-the-input-when-it-is-killed",
            {"session_kwargs": {"probe_fault_no_lease": True}},
            "does not hold the input",
            "A guest that does not hold the input at the kill is a "
            "FAIL. The held key's DOWN edge must reach the GUI: if the "
            "lease was not held, the key went to the shell instead and "
            "the guest never saw it.",
        ),
        (
            "fatal-that-returns-zero",
            {"session_kwargs": {"probe_fault_fatal_zero": True}},
            "must not report a clean exit",
            "A fatal that reports a clean exit is a FAIL.",
        ),
        (
            "ps2-canary-that-never-answers",
            {"session_kwargs": {"probe_fault_no_ps2_recovery": True}},
            "produced no output line of its own",
            "A screen that recovered but a dead keyboard is a FAIL.",
        ),
        (
            "held-key-that-is-never-released",
            {"session_kwargs": {"probe_fault_key_not_released": True}},
            "changed the letter case",
            "A modifier that stayed held changes the canary's case.",
        ),
        (
            "canary-that-only-echoes",
            {"session_kwargs": {"probe_fault_canary_echo_only": True}},
            "only the command echo",
            "The command echo is not the canary's output.",
        ),
        (
            "overflow-that-is-not-an-eoverflow",
            {"session_kwargs": {"probe_fault_overflow_wrong_errno": True}},
            "expected EOVERFLOW",
            "The overflow must carry the latched EOVERFLOW.",
        ),
        (
            "control-answer-with-a-wrong-ctl-seq",
            {"session_kwargs": {"probe_fault_owner_wrong_ctl_seq": True}},
            "carries ctl_seq=",
            "The control answer must carry the ctl_seq of its command.",
        ),
        (
            "second-owner-started-before-the-release",
            {"session_kwargs": {"probe_fault_owner_still_holds": True}},
            "refused (EBUSY)",
            "The second owner must not be started while the first holds "
            "on. The old owner answers RELEASED but keeps the view, so "
            "the second gfx client is refused with EBUSY: the handover "
            "never happened.",
        ),
        (
            "lost-batches-without-an-overflow",
            {"session_kwargs": {"probe_fault_overflow_dropped": True}},
            "did not overflow",
            "A burst that the guest never saw is not an overflow. The "
            "upstream lost the batches: the guest's queue never filled "
            "up, so there is no EOVERFLOW to report. A successful QMP "
            "return and the number of bytes sent are NOT the enqueue "
            "count.",
        ),
        (
            "leak-that-appears-after-the-lease",
            {"session_kwargs": {"probe_fault_leak_after_lease": True}},
            "after the lease ended",
            "The post-lease leak check must have teeth. The command "
            "typed during the lease reaches the shell AFTER the lease "
            "ended, so the file exists when the lease is over. The "
            "in-lease check cannot see it (the file does not exist "
            "yet), so only the post-lease check can catch it.",
        ),
        (
            "second-client-that-acquires",
            {"session_kwargs": {"probe_fault_owner_no_ebusy": True}},
            "the exclusivity is broken",
            "The exclusivity must hold while the owner holds the view.",
        ),
        (
            "unanswered-release",
            {"session_kwargs": {"probe_fault_owner_no_release": True}},
            "the RELEASE_VIEW control answer",
            "A RELEASE_VIEW that is never answered is a FAIL.",
        ),
        (
            "owner-close-that-releases-the-new-view",
            {"session_kwargs": {"probe_fault_owner_close_releases": True}},
            "died when the old probe closed",
            "The old owner's close must not release the new view.",
        ),
        (
            "owner-that-never-detects-the-loss",
            {"session_kwargs": {"probe_fault_owner_no_loss": True}},
            "the old probe's EXIT record",
            "An owner that never notices the loss of the view is a "
            "FAIL.",
        ),
        (
            "overflow-that-never-happens",
            {"session_kwargs": {"probe_fault_overflow_never": True}},
            "did not overflow",
            "A queue that never overflows is a FAIL.",
        ),
        (
            "owner-that-leaves-the-gui-on-the-screen",
            {"session_kwargs": {"probe_fault_owner_screen_stays_gui": True}},
            "the screen did not change from the GUI state",
            "The terminal must come back, not just \"a changed screen\". "
            "The owner scenario's \"before\" frame is the fault tool's "
            "SOLID colour, so a changed screen would not prove that the "
            "terminal is back. The killed hold client does not give the "
            "display back here, so the screen keeps the fault colour: "
            "the scenario must fail.",
        ),
    )

    def test_the_runner_rejects_every_fault_fixture(self) -> None:
        """Every injected fault must be rejected with its own diagnostic.

        One subTest per row of FAULT_FIXTURES: each row injects ONE
        fault into the host simulation and asserts that the run FAILS
        and that the reason carries the diagnostic of the check that
        names the fault.  Each row's note records what that fixture
        pins.
        """
        for name, make_kwargs, needle, _note in self.FAULT_FIXTURES:
            with self.subTest(case=name):
                factory, qmp = self._make(**make_kwargs)
                ok, reasons = self._run(factory, qmp)
                self.assertFalse(ok)
                self._assert_failed(reasons, needle)

    # ── the runner negatives ──────────────────────────────────────

    def test_screenshot_mismatch_is_rejected(self):
        """A recovery screenshot that does not match is a FAIL."""
        qmp = FakeQMP()
        # The surface never changes: the terminal restore looks exactly
        # like the GUI state, so the recovery check must fail.
        qmp.stable_surface = True

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.qmp = qmp
            return sess

        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self._assert_failed(reasons, "screen did not change")

    def test_one_smp_run_failing_does_not_merge_into_a_pass(self):
        """SMP 1 and SMP 2 are separate runs: one failure is a FAIL."""
        qmp = FakeQMP()
        state = {"runs": 0}

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.qmp = qmp
            state["runs"] += 1
            if state["runs"] == 2:
                # The second (SMP 2) run breaks.
                sess.probe_fault_sigint = True
            return sess

        ok, reasons = self._run(factory, qmp, cpus=(1, 2))
        self.assertFalse(ok)
        self.assertEqual([], reasons.get(1, []))
        self.assertTrue(reasons.get(2), "SMP 2 must report a reason")
        self.assertIn("sigint", self._reasons(reasons, 2).lower())

    # ── the additional failure fixtures ──────────────────────────

    def test_terminal_restart_is_rejected(self):
        """A terminal that restarted during the lease is a FAIL."""
        factory, qmp = self._make()
        original = FakeProcessSession._status_block

        def restarted(self, pid):
            # The first two reads pin the identity (the shell and then
            # the terminal); the later ones see a restarted terminal.
            self._restart_calls = getattr(self, "_restart_calls", 0) + 1
            if self._restart_calls > 2:
                self.terminal_restarted = True
            return original(self, pid)

        FakeProcessSession._status_block = restarted
        try:
            ok, reasons = self._run(factory, qmp)
        finally:
            FakeProcessSession._status_block = original
        self.assertFalse(ok)
        self._assert_failed(reasons, "restarted")

    # ── the budgets ───────────────────────────────────────────────

    def test_the_total_budget_is_the_finite_sum(self):
        """The session budget is boot + the scenario caps + cleanup."""
        git = self.git
        self.assertEqual(
            git.BOOT_CAP_SECONDS
            + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values())
            + git.INPUT_CLEANUP_CAP_SECONDS,
            git.TOTAL_TIMEOUT_SECONDS,
        )
        self.assertNotEqual(self.gt.DEFAULT_TIMEOUT, git.TOTAL_TIMEOUT_SECONDS)

    def test_the_input_scenarios_have_their_own_deadline(self):
        """The new scenarios carry their own bounded budget."""
        git = self.git
        self.assertIn("input_interaction", git.INPUT_SCENARIO_CAPS)
        self.assertGreater(git.INPUT_SCENARIO_CAPS["input_interaction"], 0.0)
        self.assertLessEqual(
            git.TOTAL_TIMEOUT_SECONDS,
            git.BOOT_CAP_SECONDS + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values()) + git.INPUT_CLEANUP_CAP_SECONDS,
        )

    def test_a_sub_scenario_timeout_is_a_fail(self):
        """A sub-scenario timeout fails the whole run."""
        git = self.git
        self.assertLess(git.STEP_TIMEOUT_SECONDS, git.INPUT_SCENARIO_CAPS["input_interaction"])
        factory, qmp = self._make({"probe_fault_no_ready": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self._assert_failed(reasons, "timeout")

    def test_the_budget_never_inflates_on_failure(self):
        """A failing run must not buy itself more time."""
        git = self.git
        before = git.INPUT_SCENARIO_CAPS["input_interaction"]
        factory, qmp = self._make({"probe_fault_no_ready": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self.assertEqual(before, git.INPUT_SCENARIO_CAPS["input_interaction"])
        self.assertEqual(git.TOTAL_TIMEOUT_SECONDS, self.gt.TOTAL_TIMEOUT_SECONDS)

    # ── the absolute budget ceiling ────────────────────────────────

    def test_the_total_budget_has_an_absolute_ceiling(self):
        """The per-SMP budget is bounded from ABOVE, not only from below.

        The finite sum alone is not a bound: a cap that is inflated (or a
        scenario registered without a cap) still satisfies every identity
        that only compares the sum with its own parts.  The ceiling is
        what catches that.

        Task 12 registers four more scenarios, so the sum of the honest
        caps is 755 s and the ceiling moves from 600 s to 900 s.  The
        ceiling is still a NUMBER that the sum must fit under, and the
        gap between the sum and the ceiling is what refuses an inflated
        cap: a cap that is inflated by more than 145 s does not fit any
        more.
        """
        git = self.git
        self.assertGreater(git.TOTAL_TIMEOUT_SECONDS_MAX, 0.0)
        self.assertEqual(git.TOTAL_TIMEOUT_SECONDS_MAX, 900.0)
        self.assertLessEqual(git.TOTAL_TIMEOUT_SECONDS, git.TOTAL_TIMEOUT_SECONDS_MAX)
        self.assertLessEqual(git.TOTAL_TIMEOUT_SECONDS, 900.0)
        # The ceiling leaves room for the registered scenarios but still
        # refuses an unbounded cap.
        self.assertGreater(git.TOTAL_TIMEOUT_SECONDS_MAX - git.TOTAL_TIMEOUT_SECONDS,
                           0.0)
        self.assertLess(git.TOTAL_TIMEOUT_SECONDS_MAX - git.TOTAL_TIMEOUT_SECONDS,
                        300.0)

    def test_every_registered_input_scenario_has_a_cap(self):
        """Every registered input scenario contributes its OWN cap.

        The sum is finite only if every scenario has a cap: a scenario
        registered without one would make the sum a lie (and the ceiling
        meaningless).
        """
        git = self.git
        for case in ("input_interaction", "input_isolation", "input_crash",
                     "input_owner", "input_overflow"):
            self.assertIn(case, git.INPUT_SCENARIO_CAPS)
            self.assertGreater(git.INPUT_SCENARIO_CAPS[case], 0.0)
        self.assertEqual(
            git.TOTAL_TIMEOUT_SECONDS,
            git.BOOT_CAP_SECONDS
            + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values())
            + git.INPUT_CLEANUP_CAP_SECONDS,
        )
        # The scenario's own deadline is its cap: the budget never grows
        # on a failure.
        self.assertEqual(
            git.INPUT_SCENARIO_CAPS["input_crash"],
            120.0,
        )

    def test_the_total_budget_expires_in_a_bounded_fail(self):
        """A guest that stops answering must end in a bounded FAIL.

        The total budget is the session's hard deadline.  The step
        deadlines are deliberately LONGER than it here, so the total
        budget is the only thing that can end the run: the guest stops
        answering, and the run must END (it must not hang) with a FAIL
        (it must not pass).
        """
        budget = 6.0
        timing = self.git.GuiInputTiming(
            pace=0.0, stability=0.05, quiet=0.02,
            repeat_first=0.01, repeat_interval=0.005,
            step=30.0, shell=30.0,
        )
        factory, qmp = self._make({"hang_after_probe": True})
        started = time.monotonic()
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
            input_timing=timing,
            timeout=budget,
        )
        elapsed = time.monotonic() - started
        self.assertFalse(ok, "a guest that stops answering must not pass")
        self.assertTrue(reasons.get(1), "the run must report a reason")
        self.assertIn("timed out", self._reasons(reasons, 1))
        # Bounded: the run ended when the budget expired, not by hanging.
        self.assertLess(elapsed, budget + 10.0,
                        f"the run took {elapsed:.1f}s: it did not stop at the "
                        f"{budget:.1f}s budget")

    # ── the QMP transcript ─────────────────────────────────────────

    def test_the_qmp_transcript_is_kept_in_the_run_directory(self):
        """Every injected input event is written to the run directory.

        The brief requires the QMP transcript to be part of the archive:
        one JSON object per input-send-event payload, and the archive
        must hold the file.
        """
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        transcripts = sorted(
            self.build_dir.glob("logs/tests/gui/*/smp*/qmp-input-events.jsonl")
        )
        self.assertTrue(transcripts,
                        "the run archive must hold the QMP transcript")
        lines = [line for line in transcripts[0].read_text().splitlines()
                 if line.strip()]
        self.assertTrue(lines, "the QMP transcript must not be empty")
        for line in lines:
            entry = json.loads(line)
            self.assertEqual("input-send-event", entry["command"])
            self.assertTrue(entry["events"],
                            "every transcript line carries its payload")

    def test_the_real_qmp_client_writes_the_transcript(self):
        """The REAL QmpClient records every input-send-event payload.

        The archive fixture above exercises the host fake; this one
        exercises the shipped client, with only the socket replaced.
        """
        class _RecordingQmp(self.gt.QmpClient):
            def __init__(self, path):
                super().__init__(str(path), timeout=1.0)
                self.sent = []

            def execute(self, cmd, args=None):
                self.sent.append((cmd, args))
                return {}

        transcript = self.build_dir / "smp1" / "qmp-input-events.jsonl"
        qmp = _RecordingQmp(self.build_dir / "qmp.sock")
        qmp.set_transcript(transcript)
        events = [{"type": "btn", "data": {"down": True, "button": "left"}}]
        qmp.input_events(events)
        qmp.close_transcript()
        self.assertTrue(transcript.is_file(),
                        "the client must create the transcript file")
        lines = [line for line in transcript.read_text().splitlines()
                 if line.strip()]
        self.assertEqual(1, len(lines))
        entry = json.loads(lines[0])
        self.assertEqual("input-send-event", entry["command"])
        self.assertEqual(events, entry["events"])

    # ── the multi-line edit ────────────────────────────────────────

    def test_the_runner_presses_the_enter_key(self):
        """The multi-line step really presses the Enter key."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rets = [e for e in qmp.input_events_sent
                if e["type"] == "key" and e["data"]["key"]["data"] == "ret"]
        self.assertTrue(rets, "the runner must press the Enter key")

    def _disabled_test_the_multi_line_step_waits_for_the_newline_record(self):
        """The multi-line evidence is the record that CARRIES the newline.

        The fault makes the guest report the Enter edges first and the
        newline in a LATER record.  A step that read "the latest STATE
        record" would miss the newline and fail the run; the step waits
        for the record that carries it, so the run passes.

        The fixture also PINS the mechanism that defers the newline: the
        newline must be emitted in a serial read that comes AFTER the
        Enter UP edge.  The pin is what makes the fixture fail LOUDLY
        if the mechanism ever brings the newline forward again -- the
        failure mode in which the fixture would keep passing while it
        no longer proves anything.
        """
        factory, qmp = self._make({"probe_fault_deferred_newline": True})
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        timeline = list(DEFERRED_NEWLINE_TIMELINE)
        self.assertTrue(timeline,
                        "the deferred-newline mechanism must have run")
        ups = [read for what, read in timeline if what == "enter_up"]
        newlines = [read for what, read in timeline if what == "newline"]
        self.assertTrue(ups, "the Enter UP edge must have been recorded")
        self.assertEqual(len(ups), len(newlines),
                         "every Enter UP edge must have deferred a newline")
        for up, newline in zip(ups, newlines):
            # The newline lands AFTER the Enter UP edge: the runner had
            # to WAIT for the record that carries it.
            self.assertGreater(
                newline, up,
                "the deferred newline must land after the Enter UP edge",
            )
            # The pinned margin: the mechanism is anchored to the UP
            # edge, so the distance does not depend on the reads that
            # happened before it.
            self.assertEqual(
                newline, up + DEFERRED_NEWLINE_OBSERVE_DELAY,
                "the deferred newline must keep its margin after the "
                "Enter UP edge",
            )

    # ── the fix round 2 fixtures ─────────────────────────────────────

    def test_an_intermediate_record_with_a_stale_modifier_snapshot_is_rejected(self):
        """A skipped record with a stale modifier snapshot is a FAIL.

        The waits drop the records their predicate rejected and assert
        that they carry the modifier snapshot the runner expects.  The
        fault makes the guest emit an intermediate STATE record BEFORE it
        processed a modifier's UP edge: that record is still pending when
        the runner's next wait runs, and the runner's model has already
        cleared the bit -- so only the skipped-record invariant can see
        it (the per-edge comparison reads the edge's own record).
        """
        factory, qmp = self._make({"probe_fault_stale_modifier": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        # The specific diagnostic of the skipped-record invariant.
        self._assert_failed(
            reasons,
            "the ctrl_r UP edge: an intermediate guest record reported "
            "modifiers=8, expected 0",
        )
        # The control: the SAME runner on the SAME input without the fault
        # passes, so the fault is the only difference between the two runs.
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))

    def test_the_outcome_surfaces_the_skipped_records(self):
        """The dropped records are observable, not only kept.

        The waits move the records their predicate rejected into the
        runner's skipped list.  The list is surfaced in the outcome's
        detail, so "the dropped records are not lost" is a fact a reader
        of the archive can check -- and the summary is BOUNDED, so a long
        interaction cannot blow the report up.

        The summary's CONTENT is pinned as well: the count must be the
        number of records the waits actually skipped (a summary that
        says "0" while records were dropped is not evidence), and every
        skipped record must be named in the summary.
        """
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        details = self._outcome_details("input_interaction")
        self.assertTrue(details, "the archive must hold the outcomes")
        limit = self.git.GuiInputScenarios.SKIPPED_SUMMARY_LIMIT
        for detail in details:
            self.assertIn("skipped records:", detail)
            summary = detail[detail.index("skipped records:"):]
            # The count is the number of records the waits skipped.
            count = int(summary[len("skipped records:"):].split("[", 1)[0])
            self.assertGreater(
                count, 0,
                "the waits must have skipped records: the summary must "
                "not read 'skipped records: 0'",
            )
            # Bounded: the count and the first few records only, and
            # every skipped record that fits is named.
            listed = summary.count("seq=")
            self.assertLessEqual(listed, limit)
            self.assertEqual(listed, min(count, limit))
            # Every named record names its sequence number, its phase
            # and its modifier snapshot.
            for entry in summary[summary.index("[") + 1:].split(";"):
                entry = entry.strip()
                # The summary is BRACKETED, so the LAST entry carries the
                # closing "]": the "+N more" marker ends with "]", not with
                # " more".  The marker is not a record.
                bare = entry.rstrip("]").strip()
                if not bare or bare.endswith(" more"):
                    continue
                self.assertRegex(bare, r"^seq=\d+ STATE modifiers=\S+$")

    def test_the_skipped_summary_is_bounded(self):
        """The skipped-record summary stays BOUNDED: the cap is a real cap.

        The outcome's detail carries a summary of the records the waits
        skipped, and the summary must never grow with the guest's record
        stream: a long interaction would blow the report up.  With more
        skipped records than the limit, the summary carries the total
        count, the first records and a "+N more" marker.

        The synthetic list is the only way to reach that branch: the
        fake guest never skips more than a handful of records.
        """
        limit = self.git.GuiInputScenarios.SKIPPED_SUMMARY_LIMIT
        total = limit + 4
        runner = self.git.GuiInputScenarios(
            session=None, qmp=None, run_dir=self.build_dir)
        runner._skipped = [
            self.git.GuiInputRecord(
                nonce="synthetic", seq=index + 1, phase=self.git.PHASE_STATE,
                fields={"modifiers": "0"},
            )
            for index in range(total)
        ]
        summary = runner._skipped_summary()
        # The count is the TOTAL, not the count of the listed records.
        self.assertIn(f"skipped records: {total}", summary)
        # The truncation is visible.
        self.assertIn(f"+{total - limit} more", summary)
        # And the summary is bounded: the cap holds.
        self.assertLessEqual(summary.count("seq="), limit)

    def test_the_transcript_is_not_truncated_when_it_is_reopened(self):
        """Re-opening the transcript must not destroy the evidence.

        The lazy re-open path (a close() before a later input event)
        re-opens the same file: it must APPEND to it, never truncate it.
        """
        class _RecordingQmp(self.gt.QmpClient):
            def __init__(self, path):
                super().__init__(str(path), timeout=1.0)
                self.sent = []

            def execute(self, cmd, args=None):
                self.sent.append((cmd, args))
                return {}

        transcript = self.build_dir / "smp1" / "qmp-input-events.jsonl"
        qmp = _RecordingQmp(self.build_dir / "qmp.sock")
        qmp.set_transcript(transcript)
        first = [{"type": "btn", "data": {"down": True, "button": "left"}}]
        qmp.input_events(first)
        # The transcript is closed, and a later event re-opens it lazily.
        qmp.close_transcript()
        second = [{"type": "key",
                   "data": {"down": True, "key": {"type": "qcode", "data": "a"}}}]
        qmp.input_events(second)
        qmp.close_transcript()
        lines = [line for line in transcript.read_text().splitlines()
                 if line.strip()]
        self.assertEqual(2, len(lines),
                         "re-opening the transcript must not destroy the "
                         "evidence that was already written")
        self.assertEqual(first, json.loads(lines[0])["events"])
        self.assertEqual(second, json.loads(lines[1])["events"])

    # ── the load-bearing checks (M-1 / M-3) ────────────────────────

    def test_the_type_helpers_have_no_dead_parameter(self):
        """The typing helpers must not carry an unused parameter."""
        import inspect
        for name in ("_type_plain", "_type_shift"):
            params = list(
                inspect.signature(getattr(self.git.GuiInputScenarios, name))
                .parameters
            )
            self.assertEqual(["self", "qcode"], params,
                             f"{name} must take only the key code")

    # ── the budget import failure (M-5) ────────────────────────────

    def test_the_budget_import_failure_is_loud(self):
        """A broken import of the budget module must NOT fall back.

        The silent fallback to GUI-1's total (180 s) is exactly the
        "mechanically reuse GUI-1's total" that task 11 §3c forbids, and
        it hides the real import error behind a plausible number.
        """
        import importlib
        import sys

        class _Blocker:
            def find_spec(self, name, path=None, target=None):
                if name == "qemutests.gui_input_test":
                    raise ImportError("simulated broken gui_input_test import")
                return None

        blocker = _Blocker()
        saved = sys.modules.pop("qemutests.gui_input_test", None)
        sys.meta_path.insert(0, blocker)
        try:
            with self.assertRaises(ImportError) as ctx:
                importlib.reload(self.gt)
            message = str(ctx.exception)
        finally:
            sys.meta_path.remove(blocker)
            if saved is not None:
                sys.modules["qemutests.gui_input_test"] = saved
            importlib.reload(self.gt)
        self.assertIn("gui_input_test", message)
        self.assertIn("simulated broken gui_input_test import", message)


if __name__ == "__main__":
    unittest.main()
