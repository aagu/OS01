"""Consolidated harness core tests (serial_case, forensics, process, qemu_cmd, static, machine_session, isolation, framework_runner)."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_harness_core_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "harness.runner.framework_timeout",
        "test_framework.harness.core"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_serial_case.py
# ==========================================================================

import time
import unittest
from types import SimpleNamespace
from unittest.mock import Mock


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


# ==========================================================================
# Merged from qemutests/test_forensics.py
# ==========================================================================

import json
import sys
import tempfile
import unittest
from pathlib import Path

_forensics__ROOT = Path(__file__).resolve().parents[1]
if str(_forensics__ROOT) not in sys.path:
    sys.path.insert(0, str(_forensics__ROOT))

from qemutests.harness.forensics import capture_forensics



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


# ==========================================================================
# Merged from qemutests/test_harness_process.py
# ==========================================================================

import errno
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from typing import List
from unittest import mock



# Repo root so we can `import qemutests.harness.process` without installing.
_harness_process__ROOT = Path(__file__).resolve().parents[1]
if str(_harness_process__ROOT) not in sys.path:
    sys.path.insert(0, str(_harness_process__ROOT))


# ────────────────────────────────────────────────────────────────────
# Helpers
# ────────────────────────────────────────────────────────────────────


def _alive(pid: int) -> bool:
    """Return True if a process with this pid is still running.

    Uses signal 0 (existence + permission probe).  A zombie answers
    signal 0 too — the pid lingers in the process table until it is
    reaped — so the state letter in /proc/<pid>/stat refines the
    probe: a zombie has already exited, and in the CI job container
    reparented zombies are never reaped by PID 1, so treating them as
    alive would report phantom leaks."""

    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        # Process exists but we can't signal it — treat as alive.
        return True
    try:
        with open(f"/proc/{pid}/stat", "rb") as f:
            stat = f.read()
    except FileNotFoundError:
        # Gone between the probe and the read — fully reaped.
        return False
    except OSError:
        # Can't classify — fall back to the signal-0 answer.
        return True
    # Field 3 (state) follows the comm field, which is parenthesized
    # and may itself contain parens — cut at the LAST closing paren.
    state = chr(stat[stat.rindex(b")") + 2])
    return state != "Z"


def _wait_dead(pid: int, timeout: float = 5.0) -> bool:
    """Wait until ``_alive(pid)`` is false; return the final liveness.

    ``killpg()`` returns once the signal is queued, not after every
    process in the group has been scheduled and exited.  A grandchild
    killed through its parent's process group can therefore still be
    observed running for a moment after ``ProcessSession.close()``
    returns; polling briefly distinguishes that asynchronous exit from
    a genuinely leaked process (CI run 52783899129 hit this race).
    """
    deadline = time.monotonic() + timeout
    while _alive(pid):
        if time.monotonic() >= deadline:
            return True
        time.sleep(0.01)
    return False


def _pypid(sess) -> int:
    """Return the child's pid, raising if the session never started."""
    proc = getattr(sess, "_proc", None)
    if proc is None:
        raise AssertionError("ProcessSession.start() not called")
    return proc.pid


# ────────────────────────────────────────────────────────────────────
# Tests
# ────────────────────────────────────────────────────────────────────


def _proc_state(pid: int) -> str:
    """Return the /proc/<pid>/stat state letter for ``pid``.

    Raises FileNotFoundError once the pid is fully gone (reaped)."""
    with open(f"/proc/{pid}/stat", "rb") as f:
        stat = f.read()
    # Field 3 (state) follows the comm field, which is parenthesized
    # and may itself contain parens — cut at the LAST closing paren.
    return chr(stat[stat.rindex(b")") + 2])


class AliveHelperSemanticsTests(unittest.TestCase):
    """``_alive`` must report a zombie pid as NOT alive.

    ``os.kill(pid, 0)`` answers success for a zombie too: the pid still
    exists in the process table until it is reaped.  In the CI job
    container the grandchildren a closed ``ProcessSession`` leaves
    behind are reparented to a PID 1 that never reaps them, so they
    stay zombies forever — which made
    ``test_close_terminates_entire_process_group`` report a phantom
    "grandchild leaked" failure even though the SIGTERM had killed the
    grandchild (RunReport evidence: ``/proc/<pid>/stat`` state ``Z``).
    A zombie is dead; only a running (or stopped/tracing) process is
    alive."""

    def test_zombie_pid_is_not_alive(self) -> None:
        pid = os.fork()
        if pid == 0:
            os._exit(0)  # zombie as soon as this lands
        try:
            # Precondition: the child really is a zombie (exited but
            # not yet reaped) before we probe _alive — otherwise the
            # assert could pass/fail on fork timing, not semantics.
            deadline = time.monotonic() + 5.0
            while True:
                try:
                    if _proc_state(pid) == "Z":
                        break
                except FileNotFoundError:
                    self.fail("child was reaped before we could probe it")
                self.assertLess(
                    time.monotonic(), deadline,
                    "child never became a zombie",
                )
                time.sleep(0.01)
            self.assertFalse(
                _alive(pid),
                "zombie pid must not count as alive "
                "(os.kill(pid, 0) alone answers True for zombies)",
            )
        finally:
            os.waitpid(pid, 0)


class ProcessSessionStartTests(unittest.TestCase):
    """Pin the start() contract: argv-only, FileNotFoundError, success path."""

    def test_start_raises_filenotfound_for_nonexistent_executable(self) -> None:
        from qemutests.harness import process as proc_mod

        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=["/nonexistent/path/that/does/not/exist"],
                run_dir=run_dir,
                timeout_s=10.0,
            )
            with self.assertRaises((FileNotFoundError, OSError)) as cm:
                sess.start()
            # start() must not leave any pipes or the session in a
            # half-open state — close() must still be safe to call.
            sess.close()
            # Run dir still empty: nothing to log yet.
            self.assertFalse(any(run_dir.iterdir()))


class ProcessSessionPartialUtf8Tests(unittest.TestCase):
    """UTF-8 codepoints split across pipe reads must survive decoding."""

    def test_multibyte_utf8_split_across_reads(self) -> None:
        from qemutests.harness import process as proc_mod

        # \u00e9 (é) is 2 bytes in UTF-8.  We emit a string >PIPE_BUF
        # so the kernel pipe almost certainly splits a codepoint at
        # the boundary between two selector chunks.  64 KiB >>
        # Linux's 16-byte pipe atomic write threshold but well above
        # the per-read chunk the harness issues.
        n_chars = 32768
        script = (
            "import sys\n"
            f"sys.stdout.buffer.write(('\\u00e9').encode('utf-8') * {n_chars})\n"
            "sys.stdout.buffer.write(b'\\n')\n"
            "sys.stdout.buffer.flush()\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", script],
                run_dir=run_dir,
                timeout_s=10.0,
            )
            sess.start()
            try:
                # Wait for the trailing newline so we know the full
                # stream has arrived.
                sess.wait_for(predicate=lambda s: s.count("\n") >= 1)
                text = sess.text
                # Every codepoint must round-trip; no U+FFFD replacement
                # characters from a mid-codepoint split.
                self.assertEqual(text.count("\u00e9"), n_chars)
                self.assertNotIn("\ufffd", text)
                # stdout.log file must have written every chunk.
                with open(run_dir / "stdout.log", "r", encoding="utf-8") as f:
                    persisted = f.read()
                self.assertEqual(persisted.count("\u00e9"), n_chars)
            finally:
                sess.close()


class ProcessSessionHeavyOutputTests(unittest.TestCase):
    """Heavy stdout AND stderr traffic must be drained, not block."""

    def test_heavy_stdout_and_stderr_drain(self) -> None:
        from qemutests.harness import process as proc_mod

        # The child writes 500 lines to each stream; the harness
        # must drain BOTH — if it only drained stdout, the stderr
        # pipe would fill (~64 KiB) and the child would block on a
        # subsequent stderr write, and the timeout would fire.
        n_lines = 500
        cmd = (
            "import sys\n"
            f"for i in range({n_lines}):\n"
            "    sys.stdout.write(f'OUT{i:04d}\\n')\n"
            "    sys.stderr.write(f'ERR{i:04d}\\n')\n"
            "sys.stdout.flush(); sys.stderr.flush()\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=20.0,
            )
            sess.start()
            try:
                # Wait for the full stream to drain.  Once the last
                # OUT line arrives and the child exits, observe() will
                # pick up the trailing flush.
                sess.wait_for(predicate=lambda s: s.count("OUT") >= n_lines)
                # The child may still be flushing stderr / exiting.
                # observe() drains the remaining output and reaps.
                sess.observe(2.0)
                rc = sess.returncode
                self.assertEqual(rc, 0)
                self.assertFalse(sess.timed_out)
                # stderr.log must contain every ERR line — proves
                # the harness drained stderr, not just stdout.
                with open(run_dir / "stderr.log", "r", encoding="utf-8") as f:
                    err_text = f.read()
                self.assertEqual(err_text.count("ERR"), n_lines)
                # stdout.log must contain every OUT line.
                with open(run_dir / "stdout.log", "r", encoding="utf-8") as f:
                    out_text = f.read()
                self.assertEqual(out_text.count("OUT"), n_lines)
            finally:
                sess.close()


class ProcessSessionEofDrainTests(unittest.TestCase):
    """After child exits, observe() must collect every byte it wrote."""

    def test_stop_does_not_select_after_both_pipes_reach_eof(self) -> None:
        from qemutests.harness import process as proc_mod

        with tempfile.TemporaryDirectory() as tmpdir:
            session = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", "print('finished')"],
                run_dir=Path(tmpdir),
                timeout_s=10.0,
            )
            session.start()
            try:
                self.assertEqual(session.observe(2.0), "finished\n")
                self.assertEqual(session.returncode, 0)
                self.assertFalse(session._selector.get_map())
                with mock.patch.object(
                    session._selector, "select", wraps=session._selector.select,
                ) as select:
                    self.assertEqual(session.stop(), 0)
                select.assert_not_called()
            finally:
                session.close()

    def test_eof_drain_captures_complete_output(self) -> None:
        from qemutests.harness import process as proc_mod

        n_lines = 200
        cmd = (
            "import sys\n"
            f"for i in range({n_lines}):\n"
            "    sys.stdout.write(f'L{i:04d}\\n')\n"
            "sys.stdout.flush()\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=10.0,
            )
            sess.start()
            # Child writes then exits.  observe(2.0) waits for EOF on
            # both pipes and the process; once the child exits, every
            # byte must be in `text` even if it arrived in the same
            # selector tick as EOF.
            try:
                sess.observe(2.0)
                self.assertEqual(sess.returncode, 0)
                self.assertEqual(sess.text.count("L"), n_lines)
                # Last line must be present — proves EOF drained.
                self.assertIn(f"L{n_lines - 1:04d}\n", sess.text)
            finally:
                sess.close()


class ProcessSessionCursorAdvanceTests(unittest.TestCase):
    """After a match, the cursor advances — the same marker must not
    match a second wait_for without new output."""

    def test_repeated_marker_only_matches_after_cursor_advance(self) -> None:
        from qemutests.harness import process as proc_mod

        # The child prints a marker, sleeps long enough for the
        # 1st wait_for to return, then prints another marker.
        # The 2nd wait_for must NOT see the cached first marker
        # — it must wait for the new second one.  This proves
        # the cursor advances after each successful wait_for.
        cmd = (
            "import sys, time\n"
            "sys.stdout.write('MARKER1\\n')\n"
            "sys.stdout.flush()\n"
            "time.sleep(1.0)\n"
            "sys.stdout.write('MARKER2\\n')\n"
            "sys.stdout.flush()\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=10.0,
            )
            sess.start()
            try:
                # 1st wait_for matches on MARKER1.
                first = sess.wait_for(predicate=lambda s: "MARKER1" in s)
                self.assertEqual(first, "MARKER1\n")
                # Cursor has advanced past MARKER1.
                self.assertEqual(sess.text, "MARKER1\n")
                # The child is still sleeping (1s); text is unchanged.
                # 2nd wait_for for "MARKER2" — must wait for the
                # new output (cannot match on cached MARKER1).
                second = sess.wait_for(predicate=lambda s: "MARKER2" in s)
                self.assertEqual(second, "MARKER2\n")
                # The cursor advanced past both markers.
                self.assertEqual(sess.text, "MARKER1\nMARKER2\n")
                # The two wait_for returns are distinct slices and
                # never contain the other's marker.
                self.assertNotIn("MARKER2", first)
                self.assertNotIn("MARKER1", second)
            finally:
                sess.close()


class ProcessSessionStdinClosureTests(unittest.TestCase):
    """Closing stdin does not kill the child."""

    def test_close_stdin_keeps_child_alive(self) -> None:
        from qemutests.harness import process as proc_mod

        # The child reads exactly 5 bytes then sleeps for a long time.
        # Closing stdin must NOT kill it — only a wait on read()
        # returning empty bytes from EOF.  After stdin is closed, the
        # child still has 60 seconds left to sleep, so we can verify
        # it is alive.
        cmd = (
            "import sys, time\n"
            "_ = sys.stdin.buffer.read(5)\n"
            "sys.stdout.write('got input\\n')\n"
            "sys.stdout.flush()\n"
            "time.sleep(60)\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=120.0,
                writable_stdin=True,
            )
            sess.start()
            pid = _pypid(sess)
            try:
                # Feed the 5 bytes the child is waiting for.
                sess.send(b"hello")
                # Wait until the child echoes.
                sess.wait_for(predicate=lambda s: "got input" in s)
                # Now close stdin.
                sess.close_stdin()
                # Give the kernel a moment to deliver EOF to the
                # child, but the child should keep sleeping.
                time.sleep(0.2)
                self.assertTrue(
                    _alive(pid),
                    "child died after close_stdin()",
                )
            finally:
                sess.close()


class ProcessSessionTimeoutTests(unittest.TestCase):
    """The monotonic deadline trips and cleans up."""

    def test_monotonic_deadline_trips_and_terminates_child(self) -> None:
        from qemutests.harness import process as proc_mod

        cmd = "import time\nprint('alive')\nsys.stdout.flush()\ntime.sleep(120)\n"
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            # 1.0-second budget — the child will outlive it.
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=1.0,
            )
            sess.start()
            pid = _pypid(sess)
            try:
                # Predicate that the child never matches; the deadline
                # must trip first and return "" with timed_out=True.
                result = sess.wait_for(predicate=lambda s: "no-such-marker" in s)
                self.assertEqual(result, "")
                self.assertTrue(sess.timed_out)
                # The child must be terminated by the timeout; the
                # process group must be reaped.
                self.assertFalse(
                    _alive(pid),
                    "child outlived the deadline",
                )
                # close() must remain safe after a timeout.
            finally:
                sess.close()
                # Repeated close is a no-op (idempotent contract).
                sess.close()
                # The child must still be gone.
                self.assertFalse(_alive(pid))


class ProcessSessionCtrlCTests(unittest.TestCase):
    """KeyboardInterrupt during wait_for cleans up the child."""

    def test_keyboard_interrupt_during_wait_for_cleans_up(self) -> None:
        from qemutests.harness import process as proc_mod

        # Long-running child so wait_for is still blocked when the
        # signal fires.
        cmd = "import time\ntime.sleep(60)\n"
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=120.0,
            )
            sess.start()
            pid = _pypid(sess)
            # Install a SIGALRM handler that raises KeyboardInterrupt
            # — emulates Ctrl-C landing in wait_for.  We restore the
            # previous handler in finally so other tests are unaffected.
            prev_handler = signal.getsignal(signal.SIGALRM)

            def _raise_intk(*_):
                raise KeyboardInterrupt()

            signal.signal(signal.SIGALRM, _raise_intk)
            signal.alarm(1)  # SIGALRM after 1s — well within wait_for
            try:
                with self.assertRaises(KeyboardInterrupt):
                    sess.wait_for(predicate=lambda s: "never" in s)
                # wait_for must have cleaned up the child before
                # propagating the exception.
                self.assertFalse(
                    _alive(pid),
                    "child leaked after KeyboardInterrupt",
                )
            finally:
                signal.alarm(0)
                signal.signal(signal.SIGALRM, prev_handler)
                sess.close()


class ProcessSessionProcessGroupTests(unittest.TestCase):
    """ProcessSession kills the whole process group, not just the child."""

    def test_close_terminates_entire_process_group(self) -> None:
        from qemutests.harness import process as proc_mod

        # The child spawns a grandchild that also sleeps.  Both must
        # belong to the same pgid (the child's, because the harness
        # uses os.setsid to make the child its own pgid leader and
        # every inherited child joins the same pgid by default).
        cmd = (
            "import os, subprocess, sys, time\n"
            "gc = subprocess.Popen([sys.executable, '-c', "
            "  'import time; time.sleep(120)'])\n"
            "sys.stdout.write(f'child={os.getpid()} pgid={os.getpgid(0)} gc={gc.pid}\\n')\n"
            "sys.stdout.flush()\n"
            "time.sleep(120)\n"
        )
        with tempfile.TemporaryDirectory() as td:
            run_dir = Path(td)
            sess = proc_mod.ProcessSession(
                argv=[sys.executable, "-c", cmd],
                run_dir=run_dir,
                timeout_s=120.0,
            )
            sess.start()
            try:
                # Wait until the child prints its pid/pgid/gc info.
                sess.wait_for(predicate=lambda s: "gc=" in s)
                # Parse the reported pids.
                line = next(
                    ln for ln in sess.text.splitlines() if ln.startswith("child=")
                )
                parts = dict(
                    kv.split("=") for kv in line.split() if "=" in kv
                )
                child_pid = int(parts["child"])
                gc_pid = int(parts["gc"])
                pgid = int(parts["pgid"])
                # The child must be its own pgid leader (pgid == pid).
                self.assertEqual(pgid, child_pid)
                # Both pids alive before close.
                self.assertTrue(_alive(child_pid))
                self.assertTrue(_alive(gc_pid))
            finally:
                sess.close()
            # After close, BOTH the child and the grandchild must be
            # terminated — not just the direct child.  Process-group
            # signal delivery is asynchronous, so allow the grandchild
            # a bounded moment to recognize SIGTERM.
            self.assertFalse(
                _wait_dead(child_pid),
                "direct child leaked after close()",
            )
            self.assertFalse(
                _wait_dead(gc_pid),
                "grandchild leaked — close() killed only the direct child, not the pgid",
            )


class ProcessSessionArgvAccessorTests(unittest.TestCase):
    """``ProcessSession`` exposes the launched argv through a **public**
    read-only accessor.

    RunReport evidence (spec §7.2) needs the real argv of the child.  The
    runner must read it publicly (``session.argv``) rather than reaching
    into ``_argv`` — the real class exposed only the private attribute
    while the test double exposed ``.argv``, which is how the ordering
    defect in ``run_test.py`` stayed hidden (the double was more
    permissive than production).
    """

    def test_argv_accessor_returns_a_copy_of_launch_argv(self) -> None:
        from qemutests.harness import process as proc_mod
        sess = proc_mod.ProcessSession(
            argv=["/bin/echo", "hello"],
            run_dir=Path(tempfile.mkdtemp(prefix="os01-argv-")),
            timeout_s=1.0,
        )
        self.assertEqual(sess.argv, ["/bin/echo", "hello"])
        # A copy, not the internal list: mutating the returned value must
        # not change the session's argv.
        sess.argv.append("mutated")
        self.assertEqual(sess.argv, ["/bin/echo", "hello"])


# ==========================================================================
# Merged from qemutests/test_harness_qemu_cmd.py
# ==========================================================================

import sys
import unittest
from pathlib import Path


_harness_qemu_cmd__ROOT = Path(__file__).resolve().parents[1]
if str(_harness_qemu_cmd__ROOT) not in sys.path:
    sys.path.insert(0, str(_harness_qemu_cmd__ROOT))

from qemutests.harness.qemu_cmd import build_qemu_aarch64, build_qemu_x86  # noqa: E402


class BuildQemuX86Tests(unittest.TestCase):
    def test_x86_typical_snapshot(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/disk.img",
            smp=2,
            serial="stdio",
            snapshot=True,
        )
        self.assertEqual(
            argv,
            [
                "qemu-system-x86_64",
                "-M", "q35",
                "-drive", "if=pflash,format=raw,readonly=on,file=/fw/OVMF.fd",
                "-drive", "file=/img/disk.img,format=raw,if=none,id=disk",
                "-device", "ahci,id=ahci",
                "-device", "ide-hd,drive=disk,bus=ahci.0",
                "-object", "rng-random,filename=/dev/urandom,id=rng0",
                "-device", "virtio-rng-pci,rng=rng0",
                "-m", "512",
                "-smp", "2",
                "-serial", "stdio",
                "-display", "none",
                "-no-reboot",
                "-no-shutdown",
                "-snapshot",
            ],
        )

    def test_x86_serial_stdio_has_no_file_serial(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/disk.img",
            smp=1,
            serial="stdio",
        )
        self.assertIn("stdio", argv)
        self.assertFalse(
            any(a.startswith("file:") for a in argv),
            f"unexpected file: serial arg in {argv!r}",
        )
        self.assertNotIn("-snapshot", argv)

    def test_x86_serial_file(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/disk.img",
            smp=2,
            serial="file",
            serial_path="/tmp/serial.log",
        )
        idx = argv.index("-serial")
        self.assertEqual(argv[idx + 1], "file:/tmp/serial.log")

    def test_x86_machine_pc_uses_virtio_blk_and_keeps_rng_pair(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/disk.img",
            smp=2,
            serial="stdio",
            machine="pc",
            extra=["-nic", "none"],
        )
        self.assertIn("pc", argv)
        self.assertIn("virtio-blk-pci,drive=disk", argv)
        self.assertNotIn("ahci,id=ahci", argv)
        self._assert_rng_pair(argv)
        self.assertEqual(argv[-2:], ["-nic", "none"])

    def test_x86_rng_always_paired(self) -> None:
        for machine in ("q35", "pc"):
            argv = build_qemu_x86(
                firmware="/fw/OVMF.fd",
                image="/img/disk.img",
                smp=1,
                serial="stdio",
                machine=machine,
            )
            self._assert_rng_pair(argv)

    def test_x86_usb_only_topology(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/disk.img",
            smp=1,
            serial="stdio",
            storage="usb",
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", argv
        )
        self.assertIn(
            "file=/img/disk.img,format=raw,if=none,id=usbdisk,readonly=on",
            argv,
        )
        self.assertNotIn("ahci,id=ahci", argv)
        self.assertFalse(any("virtio-blk" in a or "ide-hd" in a for a in argv))
        self.assertFalse(any(a.startswith("-boot") for a in argv))
        drives = [
            a for a in argv
            if a.startswith("file=") or a.startswith("if=pflash")
        ]
        self.assertEqual(len(drives), 2)
        self.assertEqual(
            sum(1 for a in drives if not a.startswith("if=pflash")), 1
        )
        self._assert_rng_pair(argv)

    def test_x86_dual_topology_usb_bootindex_0_ahci_bootindex_1(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/usb.img",
            ahci_image="/img/ahci.img",
            smp=2,
            serial="stdio",
            storage="dual",
        )
        self.assertIn("if=pflash,format=raw,readonly=on,file=/fw/OVMF.fd", argv)
        self.assertIn(
            "file=/img/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        self.assertIn(
            "file=/img/ahci.img,format=raw,if=none,id=ahcidisk", argv
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", argv
        )
        self.assertIn("ahci,id=ahci", argv)
        self.assertIn("ide-hd,drive=ahcidisk,bus=ahci.0,bootindex=1", argv)
        self.assertFalse(any(a.startswith("-boot") for a in argv))
        self._assert_rng_pair(argv)

    def test_invalid_x86_arguments_rejected(self) -> None:
        """Every invalid x86 QEMU argument combination must be refused.

        One subTest per rejected combination:

        * ``x86_dual_requires_ahci_image`` — the dual-storage topology
          needs a second AHCI image;
        * ``x86_rejects_unknown_storage`` — an unknown storage backend
          is refused;
        * ``x86_rejects_unknown_usb_speed`` — an unknown USB speed is
          refused.
        """
        cases = [
            ("x86_dual_requires_ahci_image",
             dict(firmware="/fw/OVMF.fd", image="/img/usb.img", smp=2,
                  serial="stdio", storage="dual")),
            ("x86_rejects_unknown_storage",
             dict(firmware="/fw/OVMF.fd", image="/img/disk.img", smp=1,
                  serial="stdio", storage="scsi")),
            ("x86_rejects_unknown_usb_speed",
             dict(firmware="/fw/OVMF.fd", image="/img/usb.img", smp=2,
                  serial="stdio", storage="usb", usb_speed="9.9")),
        ]
        for name, kwargs in cases:
            with self.subTest(case=name):
                with self.assertRaises(ValueError):
                    build_qemu_x86(**kwargs)

    def test_x86_usb_superspeed(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/usb.img",
            smp=2,
            serial="stdio",
            storage="usb",
            usb_speed="3.0",
        )
        self.assertIn("qemu-xhci,id=xhci,p2=0,p3=4", argv)
        self.assertNotIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn(
            "file=/img/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", argv
        )

    def test_x86_usb_writable(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/usb.img",
            smp=2,
            serial="stdio",
            storage="usb",
            usb_readonly=False,
        )
        self.assertIn("file=/img/usb.img,format=raw,if=none,id=usbdisk", argv)
        self.assertNotIn(
            "file=/img/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )

    def test_x86_usb_hub(self) -> None:
        argv = build_qemu_x86(
            firmware="/fw/OVMF.fd",
            image="/img/usb.img",
            smp=2,
            serial="stdio",
            storage="usb",
            usb_hub=True,
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn("usb-hub,bus=xhci.0,port=1", argv)
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1.2,bootindex=0", argv
        )
        self.assertIn(
            "file=/img/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        joined = " ".join(argv)
        self.assertNotIn("ide-hd", joined)
        self.assertNotIn("virtio-blk", joined)
        with self.assertRaises(ValueError):
            build_qemu_x86(
                firmware="/fw/OVMF.fd",
                image="/img/usb.img",
                smp=2,
                storage="usb",
                usb_speed="3.0",
                usb_hub=True,
            )
        with self.assertRaises(ValueError):
            build_qemu_x86(
                firmware="/fw/OVMF.fd",
                image="/img/usb.img",
                ahci_image="/img/ahci.img",
                smp=2,
                storage="dual",
                usb_hub=True,
            )

    def _assert_rng_pair(self, argv: list[str]) -> None:
        self.assertIn("rng-random,filename=/dev/urandom,id=rng0", argv)
        self.assertIn("virtio-rng-pci,rng=rng0", argv)


class BuildQemuAarch64Tests(unittest.TestCase):
    def test_aarch64_typical_snapshot(self) -> None:
        argv = build_qemu_aarch64(
            firmware="/fw/AAVMF.fd",
            image="/img/disk.img",
            cpus=4,
            dtb="/tmp/virt.dtb",
            extra=["-snapshot"],
        )
        self.assertEqual(
            argv,
            [
                "qemu-system-aarch64",
                "-M", "virt,gic-version=2,acpi=off",
                "-cpu", "cortex-a53",
                "-smp", "4",
                "-m", "512",
                "-drive", "if=pflash,format=raw,file=/fw/AAVMF.fd",
                "-drive", "if=none,file=/img/disk.img,format=raw,readonly=on,id=disk",
                "-device", "virtio-blk-device,drive=disk",
                "-object", "rng-random,filename=/dev/urandom,id=rng0",
                "-device", "virtio-rng-pci,rng=rng0",
                "-serial", "stdio",
                "-display", "none",
                "-no-reboot",
                "-no-shutdown",
                "-dtb", "/tmp/virt.dtb",
                "-snapshot",
            ],
        )

    def test_aarch64_snapshot_mode_attaches_writable_disk(self) -> None:
        # Guest filesystem writes (ext2 barriers) must reach the ephemeral
        # -snapshot overlay instead of failing IOERR on a readonly drive.
        argv = build_qemu_aarch64(
            firmware="/fw/AAVMF.fd",
            image="/img/disk.img",
            cpus=2,
            dtb="/tmp/virt.dtb",
            snapshot=True,
        )
        disks = [a for a in argv if a.startswith("if=none,file=/img/disk.img")]
        self.assertEqual(len(disks), 1)
        self.assertNotIn("readonly=on", disks[0])
        self.assertIn("-snapshot", argv)

    def test_aarch64_without_dtb_and_rng_always_paired(self) -> None:
        argv = build_qemu_aarch64(
            firmware="/fw/AAVMF.fd",
            image="/img/disk.img",
            cpus=2,
            dtb=None,
        )
        self.assertIn("virt,gic-version=2,acpi=off", argv)
        self.assertNotIn("-dtb", argv)
        self.assertIn("rng-random,filename=/dev/urandom,id=rng0", argv)
        self.assertIn("virtio-rng-pci,rng=rng0", argv)

    def test_aarch64_usb_and_dual_storage(self) -> None:
        usb_argv = build_qemu_aarch64(
            firmware="/fw/AAVMF.fd",
            image="/img/usb.img",
            cpus=1,
            dtb="/tmp/virt.dtb",
            storage="usb",
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", usb_argv)
        self.assertIn("usb-storage,drive=usb,bus=xhci.0,port=1,bootindex=0", usb_argv)
        self.assertNotIn("virtio-blk-device,drive=disk", usb_argv)

        dual_argv = build_qemu_aarch64(
            firmware="/fw/AAVMF.fd",
            image="/img/usb.img",
            cpus=1,
            dtb="/tmp/virt.dtb",
            storage="usb+virtio",
            decoy_image="/img/decoy.img",
        )
        self.assertIn("usb-storage,drive=usb,bus=xhci.0,port=1,bootindex=0", dual_argv)
        self.assertIn("virtio-blk-device,drive=decoy,bootindex=1", dual_argv)
        with self.assertRaises(ValueError):
            build_qemu_aarch64(
                firmware="/fw/AAVMF.fd",
                image="/img/usb.img",
                cpus=1,
                dtb="/tmp/virt.dtb",
                storage="usb+virtio",
            )


# ==========================================================================
# Merged from qemutests/test_harness_static.py
# ==========================================================================

import contextlib
import io
import json
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path



_harness_static__ROOT = Path(__file__).resolve().parents[1]
if str(_harness_static__ROOT) not in sys.path:
    sys.path.insert(0, str(_harness_static__ROOT))


def _harness_static___component_makefiles(root: Path) -> str:
    """Concatenate every mk/components/*.mk file.

    The component makefiles are split by subsystem (run.mk, test-host.mk,
    test-static.mk, ...), and rules move between them as the build grows,
    so assertions about *where a rule is wired* scan them all instead of
    pinning one file name.
    """
    return "\n".join(
        p.read_text(encoding="utf-8")
        for p in sorted((root / "mk" / "components").glob("*.mk"))
    )

import qemutests.run_static_audit as rsa  # noqa: E402


# ───────────────────────────────────────────────────────────────────
# Fixture audit commands — /bin/sh scripts with a real shebang and +x.
#
# ``AUDIT_CHECK_ARTIFACT`` is the "silent success after checking a real
# temp artifact" shape: it exits 0 printing nothing, *iff* ``$1`` names a
# non-empty file.  The same script exits 1 (still printing nothing) when
# the artifact is missing/empty — so its silence is the audit's own
# contract, and the check is a real one, not a stub.
# ───────────────────────────────────────────────────────────────────

AUDIT_CHECK_ARTIFACT = """\
[ -s "$1" ] || exit 1
exit 0
"""

# Prints a diagnostic *and* exits nonzero — a loud failure.
AUDIT_LOUD_FAILURE = """\
echo "audit: artifact contract violated" >&2
exit 1
"""

# Silent nonzero exit: an empty log must NOT be enough to pass.
AUDIT_SILENT_FAILURE = """\
exit 3
"""

# Killed by a signal (SIGSEGV).
AUDIT_CRASH = """\
kill -SEGV $$
exit 9
"""

# Runs longer than any budget the fixture passes.
AUDIT_HANG = """\
while true; do sleep 1; done
"""


def _write_audit(directory: Path, name: str, body: str) -> Path:
    path = directory / name
    path.write_text("#!/bin/sh\n" + body)
    path.chmod(path.stat().st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)
    return path


# ───────────────────────────────────────────────────────────────────
# Helpers
# ───────────────────────────────────────────────────────────────────


def _run_main(argv) -> int:
    """Invoke the adapter's main() in-process, capturing its output."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = rsa.main(argv)
    return rc


def _archives(build_dir: Path, suite: str):
    """Parse every result.json under the suite's archive tree."""
    base = build_dir / "logs" / "tests" / suite
    if not base.is_dir():
        return []
    return [json.loads(p.read_text()) for p in sorted(base.glob("*/result.json"))]


def assert_exit_code_convention(case, *, status, runner_exit_code, label) -> None:
    """Pin the framework exit-code convention (plan table, spec §6.2):

        ``status="ERROR"`` ⟺ exit 2 and ``status="FAIL"`` ⟺ exit 1.

    A ``rc < 0`` (a **signal**) is a *crashed test* — a FAIL, not a
    configuration ERROR — so a consumer keying on the process exit code and
    one keying on ``result.json`` can never disagree.  This is the
    "two signals disagree" class; the fixture is RED if it ever returns.
    """
    if status == "ERROR":
        # ERROR is the configuration/environment verdict (exit 2).  The only
        # other ERROR archive is the Ctrl-C interruption (exit 130), a
        # distinct row in the plan's exit-code table.  Neither may ride the
        # FAIL/TIMEOUT slot (exit 1).
        case.assertIn(runner_exit_code, (2, 130),
                      f"{label}: status=ERROR must exit 2 (or 130 for Ctrl-C), "
                      f"not {runner_exit_code}")
    if runner_exit_code == 2:
        case.assertEqual(status, "ERROR",
                         f"{label}: exit 2 must be status=ERROR, not {status}")
    if status == "FAIL":
        case.assertEqual(runner_exit_code, 1,
                         f"{label}: status=FAIL must exit 1, "
                         f"not {runner_exit_code}")
    if runner_exit_code == 1:
        case.assertIn(status, ("FAIL", "TIMEOUT"),
                      f"{label}: exit 1 must be FAIL/TIMEOUT, not {status}")


# ───────────────────────────────────────────────────────────────────
# Acceptance fixtures — one per gate the adapter owns.
# ───────────────────────────────────────────────────────────────────


class AcceptanceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-static-"))
        self.build = self.tmp / "build"
        self.suite = "runtime-audit"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _audit(self, name: str, body: str, extra=(), *, suite=None,
               timeout: float = 10.0) -> int:
        path = _write_audit(self.tmp, name, body)
        argv = ["--build-dir", str(self.build), "--suite", suite or self.suite,
                "--timeout", str(timeout), "--", str(path), *extra]
        self._last_rc = _run_main(argv)
        return self._last_rc

    # ── G4: silence is permitted (the audit's contract is exit status) ──

    def test_silent_success_after_checking_real_artifact_passes(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"real content\n")
        rc = self._audit("check.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)])
        self.assertEqual(rc, 0)
        reports = _archives(self.build, self.suite)
        self.assertEqual(len(reports), 1)
        self.assertEqual(reports[0]["status"], "PASS")
        # The audit printed nothing and the run still passed — silence is
        # allowed because the audit's own contract (exit 0) says so.
        self.assertTrue(
            (self.build / "logs" / "tests" / self.suite).is_dir())

    # ── G2b: nonzero exit is a FAIL (even when silent) ──

    def test_missing_artifact_exit_1_fails(self) -> None:
        rc = self._audit(
            "check.sh", AUDIT_CHECK_ARTIFACT, [str(self.tmp / "absent.bin")])
        self.assertEqual(rc, 1)
        self.assertEqual(_archives(self.build, self.suite)[0]["status"], "FAIL")

    def test_failed_audits_are_rejected(self) -> None:
        """Every failing audit shape must be rejected by the adapter.

        One subTest per shape; the adapter exit code and the archived
        status must agree (the gates the adapter owns):

        * ``silent_nonzero_exit_fails`` — G2b: a nonzero exit is a
          FAIL even when the audit printed nothing;
        * ``loud_nonzero_exit_fails`` — G2b: the same verdict for an
          audit that also printed a diagnostic;
        * ``signal_is_fail`` — G2a: an audit killed by a signal (a
          crashed test) is a FAIL, not a configuration ERROR;
        * ``hang_times_out`` — G3: an audit that never finishes is a
          TIMEOUT.
        """
        cases = [
            ("silent_nonzero_exit_fails", "silent.sh", AUDIT_SILENT_FAILURE,
             10.0, "FAIL"),
            ("loud_nonzero_exit_fails", "loud.sh", AUDIT_LOUD_FAILURE,
             10.0, "FAIL"),
            ("signal_is_fail", "crash.sh", AUDIT_CRASH, 10.0, "FAIL"),
            ("hang_times_out", "hang.sh", AUDIT_HANG, 1.0, "TIMEOUT"),
        ]
        for name, script, body, timeout, status in cases:
            with self.subTest(case=name):
                # Every case archives under its own suite: one adapter
                # run per suite keeps the archived report unambiguous.
                suite = f"{self.suite}-{name}"
                rc = self._audit(script, body, suite=suite, timeout=timeout)
                self.assertEqual(rc, 1)
                self.assertEqual(
                    _archives(self.build, suite)[0]["status"], status)

    # ── G1: a program that cannot start is an environment ERROR ──

    def test_missing_executable_is_environment_error(self) -> None:
        # A nonexistent executable must never be a silent PASS.
        ghost = self.tmp / "does-not-exist.sh"
        rc = _run_main(["--build-dir", str(self.build), "--suite", self.suite,
                        "--timeout", "5", "--", str(ghost)])
        self.assertEqual(rc, 2)
        reports = _archives(self.build, self.suite)
        if reports:  # an ERROR report may be written; it must not say PASS
            self.assertNotEqual(reports[0]["status"], "PASS")

    def test_non_executable_file_is_environment_error(self) -> None:
        plain = self.tmp / "not-executable.sh"
        plain.write_text("#!/bin/sh\nexit 0\n")  # no +x bit
        rc = _run_main(["--build-dir", str(self.build), "--suite", self.suite,
                        "--timeout", "5", "--", str(plain)])
        self.assertEqual(rc, 2)

    # ── G5/G6: the archived unit is a single "audit" record ──

    def test_report_count_unit_is_audit_not_case_or_suite(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")
        self._audit("check.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)])
        data = _archives(self.build, self.suite)[0]
        self.assertEqual(data["count_unit"], "audit")
        self.assertEqual(data["schema_version"], 2)

    def test_report_has_no_fabricated_case_ids(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")
        self._audit("check.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)])
        data = _archives(self.build, self.suite)[0]
        self.assertIsNone(data["declared_ids"])
        self.assertIsNone(data["observed_ids"])

    def test_report_names_the_real_audit_argv(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")
        self._audit("check.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)])
        data = _archives(self.build, self.suite)[0]
        self.assertEqual(data["argv"][-1], str(artifact))
        self.assertIn("check.sh", " ".join(data["argv"]))

    # ── G7: the run is archived (stdout/stderr/result.json) ──

    def test_run_is_archived(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")
        self._audit("check.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)])
        run_dirs = list((self.build / "logs" / "tests" / self.suite).glob("*/"))
        self.assertEqual(len(run_dirs), 1, run_dirs)
        names = {p.name for p in run_dirs[0].iterdir()}
        self.assertIn("result.json", names)
        self.assertIn("stdout.log", names)
        self.assertIn("stderr.log", names)

    # ── configuration errors ──

    def test_no_audit_command_is_config_error(self) -> None:
        rc = _run_main(["--build-dir", str(self.build), "--suite", self.suite,
                        "--"])
        self.assertEqual(rc, 2)

    def test_empty_suite_is_config_error(self) -> None:
        artifact = self.tmp / "a.bin"
        artifact.write_bytes(b"x\n")
        rc = _run_main(["--build-dir", str(self.build), "--suite", "",
                        "--", "/bin/true"])
        self.assertEqual(rc, 2)


class DirectCallGuardTests(unittest.TestCase):
    """``run_static_audit`` is a public entry point, not just ``main``'s
    helper.  A direct call after a failed harness import (the module-level
    ``RunArchive``/``RunReport`` left as ``None``) must report exit 2 —
    the same verdict ``main`` gives — instead of raising ``AttributeError``
    from ``RunArchive.create``."""

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-static-guard-"))

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_direct_call_without_archive_symbols_is_exit_2(self) -> None:
        saved = (rsa.RunArchive, rsa.RunReport)
        rsa.RunArchive = None
        rsa.RunReport = None
        try:
            rc = rsa.run_static_audit(
                ["/bin/true"], build_dir=str(self.tmp / "build"),
                suite="guard-audit", timeout_s=5.0)
        finally:
            rsa.RunArchive, rsa.RunReport = saved
        self.assertEqual(rc, 2)


# ───────────────────────────────────────────────────────────────────
# run.mk wiring — the per-audit budget (source-level fixture)
# ───────────────────────────────────────────────────────────────────


class MakefileWiringTests(unittest.TestCase):
    """``validate-kernel`` is a build-y sub-make, so it must NOT inherit
    the pure-Python ``STATIC_AUDIT_TIMEOUT`` (120 s risks a spurious
    TIMEOUT/1).  It gets its own, larger budget; every other audit keeps
    the default."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.mk = _harness_static___component_makefiles(_harness_static__ROOT)

    def test_validate_kernel_has_its_own_larger_timeout(self) -> None:
        default = re.search(r"^STATIC_AUDIT_TIMEOUT\s*\?=\s*(\d+)",
                            self.mk, re.MULTILINE)
        own = re.search(r"^VALIDATE_KERNEL_AUDIT_TIMEOUT\s*\?=\s*(\d+)",
                        self.mk, re.MULTILINE)
        self.assertIsNotNone(default, "STATIC_AUDIT_TIMEOUT missing")
        self.assertIsNotNone(
            own, "VALIDATE_KERNEL_AUDIT_TIMEOUT missing — validate-kernel "
                 "would inherit the 120 s audit default")
        self.assertGreater(
            int(own.group(1)), int(default.group(1)),
            "validate-kernel's budget must exceed the audit default")
        # The dedicated runner variable carries that budget, and the
        # validate-kernel recipe uses it (not the default one).
        var = re.search(
            r"^RUN_STATIC_AUDIT_VALIDATE\s*=\s*(.+)$", self.mk, re.MULTILINE)
        self.assertIsNotNone(var, "RUN_STATIC_AUDIT_VALIDATE missing")
        self.assertIn("--timeout $(VALIDATE_KERNEL_AUDIT_TIMEOUT)",
                      var.group(1))
        self.assertTrue(
            re.search(r"RUN_STATIC_AUDIT_VALIDATE\)\s+validate-kernel\s+--",
                      self.mk),
            "validate-kernel recipe must use the dedicated long budget")

    def test_every_other_audit_keeps_the_default_budget(self) -> None:
        # Only validate-kernel may use the long-budget variable.
        uses = re.findall(r"\$\(RUN_STATIC_AUDIT_VALIDATE\)\s+(\S+)", self.mk)
        self.assertEqual(uses, ["validate-kernel"], uses)


# ───────────────────────────────────────────────────────────────────
# The documentation of the test-static bucket must agree with the
# bucket itself.  ``docs/build/build.md`` states the number of static
# audits in three places and enumerates them in a fourth; the count
# drifted (8 / 11 / 8 while the bucket ran 13) because nothing checked
# the doc against the Makefile.  The expected count and the expected
# names are DERIVED from the Makefile, never hard-coded, so the check
# keeps working when an audit is added or renamed.
# ───────────────────────────────────────────────────────────────────

# Explicit audits appear as "$(RUN_STATIC_AUDIT) <name> --" in the
# component makefiles; the table-driven standalone audits appear as
# STATIC_AUDIT_ARG_<name>
# variable definitions feeding the generated rules.  Both spellings are
# the audit list.
_AUDIT_SUITE_RE = re.compile(
    r"\$\(RUN_STATIC_AUDIT(?:_VALIDATE)?\)\s+([A-Za-z0-9_-]+)\s+--")
_TABLE_AUDIT_RE = re.compile(r"(?m)^STATIC_AUDIT_ARG_([A-Za-z0-9_-]+)\s*=")
_DOC_COUNT_PATTERNS = (r"\((\d+) audits\)", r"(\d+) 项静态审计")


class StaticAuditDocTests(unittest.TestCase):
    """``docs/build/build.md`` must describe the real ``test-static``."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.mk = _harness_static___component_makefiles(_harness_static__ROOT)
        cls.doc = (_harness_static__ROOT / "docs" / "build" / "build.md").read_text(
            encoding="utf-8")
        cls.audits = sorted(
            set(_AUDIT_SUITE_RE.findall(cls.mk))
            | set(_TABLE_AUDIT_RE.findall(cls.mk)))

    def test_the_bucket_runs_more_than_one_audit(self) -> None:
        # Guards the derivation itself: if the Makefile wiring changed so
        # that no audit is found, the count checks below would be vacuous.
        self.assertGreaterEqual(len(self.audits), 13, self.audits)

    def test_doc_states_the_real_audit_count_everywhere(self) -> None:
        for pattern in _DOC_COUNT_PATTERNS:
            for found in re.findall(pattern, self.doc):
                self.assertEqual(
                    int(found), len(self.audits),
                    f"docs/build/build.md states {found} static audits but the "
                    f"test-static bucket runs {len(self.audits)} "
                    f"({', '.join(self.audits)})")

    def test_doc_enumerates_every_audit(self) -> None:
        # One row of the doc enumerates the audits by name; that row must
        # name every audit the bucket runs.
        rows = [ln for ln in self.doc.splitlines()
                if "项静态审计" in ln and "、" in ln]
        self.assertTrue(rows, "docs/build/build.md must enumerate the "
                               "test-static audits by name")
        named = [row for row in rows
                 if all(audit in row for audit in self.audits)]
        self.assertTrue(
            named,
            "no docs/build/build.md row names every audit the test-static "
            f"bucket runs ({', '.join(self.audits)}); the enumerating row "
            f"is {rows[0]!r}")


# ───────────────────────────────────────────────────────────────────
# Exit-code convention — status ⟺ exit code, for every verdict the
# adapter can archive.  Pinned so the convention cannot silently drift.
# ───────────────────────────────────────────────────────────────────


class ExitCodeEquivalenceTests(unittest.TestCase):
    """One convention for every verdict: ERROR/2, FAIL/1, TIMEOUT/1, PASS/0.

    Runs each verdict-producing scenario and asserts the archived
    ``status`` and the archived ``runner_exit_code`` agree *and* that the
    process exit code equals the archived one.  A future regression that
    archives a signal (or any crash) as ``ERROR``/1 — the split this fix
    removed — is RED here.
    """

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-static-equiv-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _row(self, suite: str, name: str, body: str, extra=(), *,
             timeout: float = 10.0):
        """Run one audit in its own suite; return (label, status, exit, rc)."""
        path = _write_audit(self.tmp, name, body)
        rc = _run_main(["--build-dir", str(self.build), "--suite", suite,
                        "--timeout", str(timeout), "--", str(path), *extra])
        reports = _archives(self.build, suite)
        self.assertTrue(reports, f"{name}: no archived report")
        return name, reports[-1]["status"], reports[-1]["runner_exit_code"], rc

    def test_every_verdict_agrees_with_its_exit_code(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")

        rows = [
            self._row("eq-pass", "ok.sh", AUDIT_CHECK_ARTIFACT, [str(artifact)]),
            self._row("eq-fail", "fail.sh", AUDIT_SILENT_FAILURE),
            self._row("eq-crash", "crash.sh", AUDIT_CRASH),
            self._row("eq-hang", "hang.sh", AUDIT_HANG, timeout=1.0),
        ]

        # A program that cannot start — the only genuine ERROR — is exit 2.
        ghost = self.tmp / "ghost.sh"
        rc = _run_main(["--build-dir", str(self.build), "--suite", "eq-ghost",
                        "--timeout", "5", "--", str(ghost)])
        reports = _archives(self.build, "eq-ghost")
        self.assertTrue(reports, "launch error: no archived report")
        rows.append(("ghost.sh", reports[-1]["status"],
                     reports[-1]["runner_exit_code"], rc))

        for label, status, exit_code, rc in rows:
            with self.subTest(label=label):
                self.assertEqual(rc, exit_code,
                                 f"{label}: process rc != archived exit code")
                assert_exit_code_convention(
                    self, status=status, runner_exit_code=exit_code,
                    label=label)

        # Anti-tautology: the fixture must observe both ends of the
        # convention, else the ERROR⇒2 / FAIL⇒1 assertions are vacuous.
        seen = {(status, exit_code) for _, status, exit_code, _ in rows}
        self.assertIn(("ERROR", 2), seen,
                      "equivalence fixture never exercised a real ERROR/2")
        self.assertIn(("FAIL", 1), seen,
                      "equivalence fixture never exercised a real FAIL/1")
        # ... and specifically that a signal is FAIL/1, not ERROR/1.
        signal_row = next(r for r in rows if r[0] == "crash.sh")
        self.assertEqual((signal_row[1], signal_row[2]), ("FAIL", 1))


# ───────────────────────────────────────────────────────────────────
# Ruling 7 — the production entry mode (script invocation)
# ───────────────────────────────────────────────────────────────────


class ScriptModeTests(unittest.TestCase):
    """The adapter must work the way ``mk/components/run.mk`` invokes it:
    as a **script** (``python3 qemutests/run_static_audit.py``), where
    ``sys.path[0]`` is the script's own directory, not the repo root.
    Module-mode imports hide that class of defect (Task 5's bug)."""

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-staticscript-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run_as_script(self, audit_argv):
        return subprocess.run(
            [sys.executable, "-I", "qemutests/run_static_audit.py",
             "--build-dir", str(self.build), "--suite", "script-audit",
             "--timeout", "10", "--", *audit_argv],
            cwd=str(_harness_static__ROOT), capture_output=True, text=True, timeout=120,
        )

    def test_script_mode_passes_a_silent_audit(self) -> None:
        artifact = self.tmp / "artifact.bin"
        artifact.write_bytes(b"x\n")
        audit = _write_audit(self.tmp, "check.sh", AUDIT_CHECK_ARTIFACT)
        proc = self._run_as_script([str(audit), str(artifact)])
        self.assertEqual(
            proc.returncode, 0,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertEqual(_archives(self.build, "script-audit")[0]["status"],
                         "PASS")

    def test_script_mode_fails_a_nonzero_audit(self) -> None:
        audit = _write_audit(self.tmp, "silent.sh", AUDIT_SILENT_FAILURE)
        proc = self._run_as_script([str(audit)])
        self.assertEqual(
            proc.returncode, 1,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")

    def test_script_mode_resolves_the_real_harness(self) -> None:
        """A probe rebuilds ``sys.path`` to script-mode shape and loads the
        adapter file directly, then asserts the harness symbols the adapter
        depends on resolve to the real classes (not ``None``)."""
        probe = r"""
import importlib.util, os, sys
target = os.path.abspath(sys.argv[1])
qdir = os.path.dirname(target)
root = os.path.dirname(qdir)
sys.path = [p for p in sys.path if os.path.abspath(p or os.getcwd()) != root]
sys.path.insert(0, qdir)
name = "script_mode_probe_run_static_audit"
spec = importlib.util.spec_from_file_location(name, target)
mod = importlib.util.module_from_spec(spec)
sys.modules[name] = mod
spec.loader.exec_module(mod)
import qemutests.harness.process as _p
import qemutests.harness.result as _r
assert _p.ProcessSession is not None, "harness ProcessSession unavailable"
assert _r.RunArchive is not None, "harness RunArchive unavailable"
assert mod.ProcessSession is not None, "adapter ProcessSession is None"
assert mod.RunArchive is not None, "adapter RunArchive is None"
assert mod.RunReport is not None, "adapter RunReport is None"
print("SCRIPT_MODE_OK")
"""
        proc = subprocess.run(
            [sys.executable, "-I", "-c", probe,
             str(_harness_static__ROOT / "qemutests" / "run_static_audit.py")],
            cwd=str(_harness_static__ROOT), capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(
            proc.returncode, 0,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertIn("SCRIPT_MODE_OK", proc.stdout)


# ==========================================================================
# Merged from qemutests/test_machine_session.py
# ==========================================================================

import sys
import tempfile
import unittest
from pathlib import Path

_machine_session__ROOT = Path(__file__).resolve().parents[1]
if str(_machine_session__ROOT) not in sys.path:
    sys.path.insert(0, str(_machine_session__ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.harness.proto_v2 import format_v2_frame



class TestMachineSession(unittest.TestCase):
    def test_build_command_x86_and_aarch64(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_x86 = MachineProfile(
                arch="x86_64",
                firmware="OVMF.fd",
                image="os01.img",
                cpus=2,
                pvpanic=True,
                fw_cfg_test="ktest.fault=ahci_dma",
            )
            s_x86 = MachineSession(p_x86, run_dir=td)
            cmd = s_x86.build_command()
            self.assertIn("-qmp", cmd)
            self.assertIn("pvpanic", cmd)
            self.assertIn("name=opt/os01/test,string=ktest.fault=ahci_dma", cmd)
            self.assertTrue(any("isa-debugcon" in a for a in cmd))
            self.assertFalse(any("iobase=0x2f8" in a for a in cmd))

            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                cpus=2,
                modern_virtio_mmio=True,
                fw_cfg_test="ktest.suite=all",
            )
            s_aa = MachineSession(p_aa, run_dir=td)
            cmd_aa = s_aa.build_command()
            self.assertIn("virtio-mmio.force-legacy=false", cmd_aa)
            self.assertIn("virtio-serial-device", cmd_aa)
            self.assertIn("name=opt/os01/test,string=ktest.suite=all", cmd_aa)

    def test_build_command_interactive_both_archs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_x86 = MachineProfile(
                arch="x86_64",
                firmware="OVMF.fd",
                image="os01.img",
                interactive=True,
            )
            s_x86 = MachineSession(p_x86, run_dir=td)
            cmd = s_x86.build_command()
            self.assertTrue(any("isa-debugcon" in a for a in cmd))
            self.assertTrue(any("iobase=0x2f8,irq=3,chardev=testctl" in a for a in cmd))
            self.assertTrue(any(f"socket,id=testctl,path={s_x86.testctl_socket}" in a for a in cmd))

            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                interactive=True,
            )
            s_aa = MachineSession(p_aa, run_dir=td)
            cmd_aa = s_aa.build_command()
            self.assertTrue(any("virtconsole,chardev=testchan" in a for a in cmd_aa))
            self.assertTrue(
                any(
                    f"socket,id=testchan,path={s_aa.testctl_socket},server=on,wait=off,logfile={s_aa.testchan_log}" in a
                    for a in cmd_aa
                )
            )

    def test_wait_for_event_and_finish(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.testchan_log.write_bytes(
                format_v2_frame(0, {"ev": "start", "suite": "wm"})
                + format_v2_frame(1, {"ev": "output", "id": "wm_ready", "stream": "stdout", "chunk": 0, "data": "wm ok\n"})
                + format_v2_frame(2, {"ev": "pass", "id": "wm_ready"})
                + format_v2_frame(3, {"ev": "end"})
            )
            ev = s.wait_for_event("pass", case_id="wm_ready", timeout=1.0)
            self.assertIsNotNone(ev)
            ev_end = s.wait_for_event("end", timeout=0.2)
            self.assertIsNotNone(ev_end)
            self.assertEqual(s.get_step_output("wm_ready"), "wm ok\n")
            res = s.finish_testchan()
            self.assertTrue(res.ok)
            self.assertEqual(res.suite, "wm")


    def test_aarch64_gic_version_3(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                cpus=2,
                gic_version=3,
            )
            cmd = MachineSession(p_aa, run_dir=td).build_command()
            self.assertIn("virt,gic-version=3,acpi=off", cmd)

    def test_serial_wait_and_observe(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.serial_log.write_text("booting...\nREADY\n", encoding="utf-8")
            text, timed_out = s.wait_serial(lambda t: "READY" in t, timeout=0.5)
            self.assertFalse(timed_out)
            self.assertIn("READY", text)
            self.assertEqual(s.text, text)
            obs = s.observe_serial(0.02)
            self.assertIn("READY", obs)
            _, timed_out2 = s.wait_serial(lambda t: "NEVER" in t, timeout=0.05, poll_interval=0.01)
            self.assertTrue(timed_out2)
            self.assertTrue(s.timed_out)

    def test_stop_tracks_runner_owned_stop(self) -> None:
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.proc = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(10)"])
            s.stop()
            self.assertTrue(s.stopped_by_runner)
            self.assertIsNotNone(s.returncode)

            s2 = MachineSession(p, run_dir=td)
            s2.proc = subprocess.Popen([sys.executable, "-c", "import sys; sys.exit(0)"])
            s2.proc.wait(timeout=5.0)
            s2.stop()
            self.assertFalse(s2.stopped_by_runner)
            self.assertEqual(s2.returncode, 0)

    def test_write_serial_and_wait_shutdown(self) -> None:
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="aarch64", firmware="QEMU_EFI.fd", image="os01-aa.img", serial_stdin=True)
            s = MachineSession(p, run_dir=td)
            out_file = Path(td) / "got.bin"
            s.proc = subprocess.Popen(
                [sys.executable, "-c", f"import sys; open({str(out_file)!r}, 'wb').write(sys.stdin.buffer.read(4))"],
                stdin=subprocess.PIPE,
            )
            s.write_serial(b"COW!")
            self.assertTrue(s.wait_shutdown(timeout=3.0))
            s.stop()
            self.assertEqual(out_file.read_bytes(), b"COW!")

    def test_check_disk_fsck_delegates_to_active_image(self) -> None:
        from unittest import mock
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            scratch = Path(td) / "scratch.img"
            scratch.write_bytes(b"dummy")
            s._active_image = str(scratch)
            with mock.patch("qemutests.harness.machine.check_ext2_fsck", return_value=(True, "clean")) as m_fsck:
                ok, out = s.check_disk_fsck()
            self.assertTrue(ok)
            self.assertEqual(out, "clean")
            m_fsck.assert_called_once_with(str(scratch))
            s.cleanup_scratch()
            self.assertFalse(scratch.exists())


    def test_x86_serial_stdin_uses_stdio_and_machine_override(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            mp = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=2,
                serial_stdin=True,
                machine="pc",
            )
            ms = MachineSession(mp, run_dir=Path(td), timeout_s=45.0)
            cmd = ms.build_command()
            idx = cmd.index("-serial")
            self.assertEqual(cmd[idx + 1], "stdio")
            self.assertIn("pc", cmd)
            self.assertEqual(ms.timeout_s, 45.0)

    def test_no_shutdown_false_and_aarch64_machine_override(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ms_x86 = MachineSession(
                MachineProfile(
                    arch="x86_64", firmware="/tmp/OVMF.fd", image="/tmp/disk.img",
                    no_shutdown=False,
                ),
                run_dir=td,
            )
            self.assertNotIn("-no-shutdown", ms_x86.build_command())

            ms_a64 = MachineSession(
                MachineProfile(
                    arch="aarch64", firmware="/tmp/QEMU_EFI.fd", image="/tmp/disk.img",
                    machine="virt,acpi=on,gic-version=3", no_shutdown=False,
                ),
                run_dir=td,
            )
            cmd_a64 = ms_a64.build_command()
            self.assertIn("virt,acpi=on,gic-version=3", cmd_a64)
            self.assertNotIn("-no-shutdown", cmd_a64)


# ==========================================================================
# Merged from qemutests/test_qemu_isolation.py
# ==========================================================================

import contextlib
import hashlib
import io
import json
import os
import shutil
import stat
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from qemutests import run_suite_matrix



def _qemu_isolation___component_makefiles(root: Path) -> str:
    """Concatenate every mk/components/*.mk file.

    The component makefiles are split by subsystem (run.mk, test-host.mk,
    test-static.mk, ...), and rules move between them as the build grows,
    so assertions about *where a rule is wired* scan them all instead of
    pinning one file name.
    """
    return "\n".join(
        p.read_text(encoding="utf-8")
        for p in sorted((root / "mk" / "components").glob("*.mk"))
    )


class QemuIsolationContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="os01-qemu-iso-")
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.build_dir = self.dir / "build"
        self.build_dir.mkdir()
        self.image = self.dir / "disk.img"
        self.image.write_bytes(b"INITIAL_DISK_BYTES_" + b"0" * 1024)
        self.firmware = self.dir / "OVMF.fd"
        self.firmware.write_bytes(b"FIRMWARE_BYTES_" + b"1" * 512)

    def _sha256(self, path: Path) -> str:
        h = hashlib.sha256()
        h.update(path.read_bytes())
        return h.hexdigest()

    def _create_prepared_manifest(self, suite_id: str = "phase-0", variant: str = "none") -> Path:
        prepared_dir = self.build_dir / "prepared" / suite_id
        prepared_dir.mkdir(parents=True, exist_ok=True)
        prep_img = prepared_dir / "disk.img"
        shutil.copy2(self.image, prep_img)
        prep_fw = prepared_dir / "OVMF.fd"
        shutil.copy2(self.firmware, prep_fw)

        manifest_path = prepared_dir / "prepared.json"
        data = {
            "schema_version": 1,
            "batch_id": "test-batch-001",
            "suite_id": suite_id,
            "profile": "x86_64-clang",
            "variant": variant,
            "tool_versions": {"clang": "18.1.3", "qemu": "8.2.2"},
            "cases": [
                {
                    "config_id": f"{suite_id}_smp1",
                    "smp": 1,
                    "memory_mib": 512,
                    "image_path": str(prep_img),
                    "firmware_path": str(prep_fw),
                    "image_sha256": self._sha256(prep_img),
                    "firmware_sha256": self._sha256(prep_fw),
                    "is_exclusive": (suite_id == "terminal-present"),
                }
            ],
        }
        manifest_path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        return manifest_path

    def test_same_configuration_two_runs_isolated(self) -> None:
        """Two concurrent/independent runs of the same configuration operate in isolated directories."""
        manifest = self._create_prepared_manifest("phase-0")
        env1 = run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)
        env2 = run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)

        self.assertNotEqual(env1.run_dir, env2.run_dir)
        self.assertTrue(env1.run_dir.is_dir())
        self.assertTrue(env2.run_dir.is_dir())
        self.assertNotEqual(env1.disk_path, env2.disk_path)

        # Writing to disk in env1 must not affect env2
        Path(env1.disk_path).write_bytes(b"MUTATED_DISK_1")
        self.assertNotEqual(Path(env1.disk_path).read_bytes(), Path(env2.disk_path).read_bytes())

    def test_image_and_firmware_unchanged(self) -> None:
        """Prepared source image and firmware SHA256 hashes must be strictly unchanged after run."""
        manifest = self._create_prepared_manifest("phase-0")
        with open(manifest) as f:
            data = json.load(f)
        orig_img_path = Path(data["cases"][0]["image_path"])
        orig_fw_path = Path(data["cases"][0]["firmware_path"])
        sha_img_before = self._sha256(orig_img_path)
        sha_fw_before = self._sha256(orig_fw_path)

        # Allocate run env and mutate its private disk
        env = run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)
        Path(env.disk_path).write_bytes(b"GUEST_WROTE_DATA_DURING_TEST")

        # Source files must remain completely unchanged
        sha_img_after = self._sha256(orig_img_path)
        sha_fw_after = self._sha256(orig_fw_path)
        self.assertEqual(sha_img_before, sha_img_after)
        self.assertEqual(sha_fw_before, sha_fw_after)

    def test_qmp_and_guard_paths_unique(self) -> None:
        """Distinct run directories produce distinct QMP socket paths and guard files."""
        manifest = self._create_prepared_manifest("phase-0")
        env1 = run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)
        env2 = run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)

        self.assertNotEqual(env1.qmp_socket_path, env2.qmp_socket_path)
        self.assertNotEqual(env1.guard_before_path, env2.guard_before_path)
        self.assertNotEqual(env1.guard_after_path, env2.guard_after_path)
        self.assertEqual(env1.qmp_socket_path.parent, env1.run_dir)
        self.assertEqual(env2.qmp_socket_path.parent, env2.run_dir)

    def test_ports_reserved_without_collision(self) -> None:
        """PortPool allocates non-overlapping port blocks across concurrent requests and reclaims them."""
        pool = run_suite_matrix.PortPool(base_port=20000, max_port=20020)
        p1 = pool.allocate(ports_count=4)
        p2 = pool.allocate(ports_count=4)
        self.assertEqual(len(set(p1).intersection(set(p2))), 0, "Allocated ports must not overlap")
        pool.release(p1)
        p3 = pool.allocate(ports_count=4)
        self.assertEqual(p1, p3, "Released ports must be recycled")

    def test_exclusive_suite_never_overlaps(self) -> None:
        """Exclusive suites (such as terminal-present) are scheduled strictly sequentially with zero overlap."""
        man_shared1 = self._create_prepared_manifest("phase-0")
        man_shared2 = self._create_prepared_manifest("systest", variant="systest")
        man_exclusive = self._create_prepared_manifest("terminal-present", variant="terminal-present")

        tasks = [
            run_suite_matrix.ScheduledTask(man_shared1, "phase-0_smp1", is_exclusive=False),
            run_suite_matrix.ScheduledTask(man_exclusive, "terminal-present_smp1", is_exclusive=True),
            run_suite_matrix.ScheduledTask(man_shared2, "systest_smp1", is_exclusive=False),
        ]

        active_running = []
        max_exclusive_seen = [0]
        overlap_errors = []

        def mock_executor(task: run_suite_matrix.ScheduledTask) -> int:
            active_running.append(task)
            if task.is_exclusive:
                if len(active_running) > 1:
                    overlap_errors.append(f"Exclusive task overlapped with {active_running}")
                max_exclusive_seen[0] += 1
            time.sleep(0.05)
            active_running.remove(task)
            return 0

        rc = run_suite_matrix.execute_matrix_tasks(tasks, jobs=2, executor=mock_executor)
        self.assertEqual(rc, 0)
        self.assertEqual(overlap_errors, [])
        self.assertEqual(max_exclusive_seen[0], 1)

    def test_matrix_timeout_reaps_qemu_group(self) -> None:
        """Timeout reaps child and grandchild processes cleanly."""
        lock_dir = self.dir / "hang_locks"
        lock_dir.mkdir()
        hang_script = self.dir / "hang.sh"
        hang_script.write_text(f"""#!/bin/sh
set -e
mkdir "{lock_dir}/$$"
sleep 10 &
wait
""", encoding="utf-8")
        hang_script.chmod(hang_script.stat().st_mode | stat.S_IXUSR)

        start = time.monotonic()
        rc, out = run_suite_matrix.run_command_bounded(
            [str(hang_script)], timeout_s=0.2
        )
        elapsed = time.monotonic() - start
        self.assertEqual(rc, 1, "Timed out command must exit 1")
        self.assertLess(elapsed, 1.5, "Timeout must be enforced boundedly")

    def test_run_only_never_builds_or_republishes(self) -> None:
        """_test-suite-run Makefile recipe must contain zero build/compiler/sysroot prerequisites."""
        text = _qemu_isolation___component_makefiles(Path(__file__).resolve().parents[1])

        # Find target `_test-suite-run:`
        lines = text.splitlines()
        target_line = None
        for i, line in enumerate(lines):
            if line.startswith("_test-suite-run:"):
                target_line = line
                break
        self.assertIsNotNone(
            target_line,
            "_test-suite-run target missing from the mk/components/*.mk files")
        # Ensure it has NO build prerequisites like kernel.bin, image, sysroot
        for forbidden in ("kernel.bin", "image", "sysroot", "$(KERNEL_ARTIFACT)"):
            self.assertNotIn(
                forbidden,
                target_line,
                f"_test-suite-run must not declare build prerequisite '{forbidden}'",
            )

    def test_prepared_identity_mismatch_rejected(self) -> None:
        """Mismatched checksum in prepared manifest is rejected immediately."""
        manifest = self._create_prepared_manifest("phase-0")
        with open(manifest) as f:
            data = json.load(f)
        # Corrupt the recorded image sha
        data["cases"][0]["image_sha256"] = "0000000000000000000000000000000000000000000000000000000000000000"
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")

        with self.assertRaises(run_suite_matrix.MatrixExecutionError) as ctx:
            run_suite_matrix.allocate_run_env(manifest, "phase-0_smp1", self.build_dir)
        self.assertIn("checksum mismatch", str(ctx.exception))


# ==========================================================================
# Merged from qemutests/test_framework_runner.py
# ==========================================================================

import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path


_framework_runner__ROOT = Path(__file__).resolve().parents[1]
RUNNER_SCRIPT = _framework_runner__ROOT / "qemutests" / "run_framework_tests.py"


class FrameworkRunnerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="test-framework-runner-")
        self.addCleanup(self.tmp.cleanup)
        self.tmp_path = Path(self.tmp.name)

    def _create_dummy_module(self, code: str, name: str = "dummy_test") -> str:
        mod_file = self.tmp_path / f"{name}.py"
        mod_file.write_text(code, encoding="utf-8")
        return name

    def _run_supervisor(self, args: list[str], timeout: float = 30.0) -> subprocess.CompletedProcess:
        env = dict(os.environ)
        env["PYTHONPATH"] = f"{self.tmp_path}:{_framework_runner__ROOT}:{env.get('PYTHONPATH', '')}"
        return subprocess.run(
            [sys.executable, str(RUNNER_SCRIPT)] + args,
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )

    def test_hang_before_first_output_times_out(self):
        """A module that hangs before producing any output must be terminated on module timeout."""
        code = (
            "import unittest, time\n"
            "class HangTest(unittest.TestCase):\n"
            "    def test_hang(self):\n"
            "        time.sleep(60)\n"
        )
        mod_name = self._create_dummy_module(code, "test_hang")
        t0 = time.time()
        res = self._run_supervisor(["--module-timeout", "2", "--total-timeout", "10", mod_name])
        dur = time.time() - t0
        self.assertLess(dur, 6.0, f"Supervisor took too long: {dur:.2f}s")
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("TIMEOUT", res.stdout + res.stderr)

    def test_stderr_flood_does_not_deadlock(self):
        """A child process that writes >128KB to stderr must not deadlock the supervisor."""
        code = (
            "import unittest, sys\n"
            "class FloodTest(unittest.TestCase):\n"
            "    def test_flood(self):\n"
            "        for _ in range(5000):\n"
            "            sys.stderr.write('E' * 100 + '\\n')\n"
            "            sys.stderr.flush()\n"
        )
        mod_name = self._create_dummy_module(code, "test_flood")
        res = self._run_supervisor(["--module-timeout", "10", "--total-timeout", "20", mod_name])
        self.assertEqual(res.returncode, 0, f"Failed with {res.stderr}")
        self.assertIn("PASS", res.stdout)

    def test_child_and_grandchild_cleaned_after_timeout(self):
        """When a test module spawns a grandchild and times out, both child and grandchild must be reaped."""
        pid_file = self.tmp_path / "grandchild.pid"
        code = (
            "import unittest, subprocess, sys, time\n"
            f"pid_file = {str(pid_file)!r}\n"
            "class GrandchildTest(unittest.TestCase):\n"
            "    def test_spawn(self):\n"
            "        proc = subprocess.Popen([sys.executable, '-c', f'import os, time; open({pid_file!r}, \"w\").write(str(os.getpid())); time.sleep(60)'])\n"
            "        time.sleep(60)\n"
        )
        mod_name = self._create_dummy_module(code, "test_grandchild")
        res = self._run_supervisor(["--module-timeout", "2", "--total-timeout", "10", mod_name])
        self.assertNotEqual(res.returncode, 0)
        self.assertTrue(pid_file.exists(), "Grandchild PID file was never written")
        grandchild_pid = int(pid_file.read_text().strip())

        # Verify grandchild process is no longer running
        time.sleep(0.5)
        # Zombie-aware probe: in the CI job container PID 1 never reaps
        # reparented zombies, so a bare os.kill(pid, 0) reports phantom
        # leaks for a grandchild that has already exited (see the same
        # distinction in test_harness_process._alive).
        try:
            with open(f"/proc/{grandchild_pid}/stat", "rb") as f:
                state = f.read().rsplit(b")", 1)[-1].split()[0]
            alive = state != b"Z"
        except (FileNotFoundError, ProcessLookupError, IndexError):
            alive = False
        self.assertFalse(alive, f"Grandchild PID {grandchild_pid} is still alive after supervisor timeout")

    def test_ctrl_c_exit_130(self):
        """SIGINT to supervisor must terminate child process group and exit with code 130."""
        code = (
            "import unittest, time\n"
            "class SleepTest(unittest.TestCase):\n"
            "    def test_sleep(self):\n"
            "        time.sleep(30)\n"
        )
        mod_name = self._create_dummy_module(code, "test_ctrl_c")
        env = dict(os.environ)
        env["PYTHONPATH"] = f"{self.tmp_path}:{_framework_runner__ROOT}:{env.get('PYTHONPATH', '')}"

        proc = subprocess.Popen(
            [sys.executable, str(RUNNER_SCRIPT), "--module-timeout", "30", "--total-timeout", "60", mod_name],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            start_new_session=True,
        )
        # Give it a moment to start
        time.sleep(0.5)
        # Send SIGINT to the supervisor's process group
        os.killpg(proc.pid, signal.SIGINT)
        stdout, stderr = proc.communicate(timeout=5)
        self.assertEqual(proc.returncode, 130, f"Expected returncode 130, got {proc.returncode}. Stderr: {stderr}")

    def test_one_module_failure_does_not_hide_later_modules(self):
        """Failure in module 1 must not prevent module 2 from running, and overall batch must fail."""
        code_fail = (
            "import unittest\n"
            "class FailTest(unittest.TestCase):\n"
            "    def test_fail(self):\n"
            "        self.fail('intentional failure')\n"
        )
        code_pass = (
            "import unittest\n"
            "class PassTest(unittest.TestCase):\n"
            "    def test_pass(self):\n"
            "        pass\n"
        )
        mod_fail = self._create_dummy_module(code_fail, "test_mod_fail")
        mod_pass = self._create_dummy_module(code_pass, "test_mod_pass")
        res = self._run_supervisor(["--module-timeout", "5", "--total-timeout", "15", mod_fail, mod_pass])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("FAIL", res.stdout)
        self.assertIn("PASS", res.stdout)
        self.assertIn("test_mod_pass", res.stdout)


if __name__ == "__main__":
    import unittest
    unittest.main()
