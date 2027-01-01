"""Consolidated GUI desktop/input, GFX runner, and framebuffer pixel verify dimension tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_gui_and_gfx_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_gui_desktop_runner.py
# ==========================================================================

import json
import re
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path


_gui_desktop_runner__ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(_gui_desktop_runner__ROOT))

from qemutests.gui_desktop_test import (  # noqa: E402
    DesktopCaseRunner,
    _ACTIVE_RUNNERS,
    _kill_active_runners,
    run_matrix,
)
from qemutests.harness.ppm import Surface  # noqa: E402
from qemutests.harness.process import ProcessSession  # noqa: E402


def _proc_state(pid: int) -> str:
    """The process state from /proc: "" when the pid is gone, "Z" when
    it is a zombie (dead, but not yet reaped)."""
    try:
        data = Path(f"/proc/{pid}/stat").read_text(encoding="utf-8")
    except OSError:
        return ""
    # The comm field may contain spaces and parentheses: skip past the
    # last ')' before reading the state character.
    tail = data.rsplit(")", 1)[-1].split()
    return tail[0] if tail else ""


def _alive(pid: int) -> bool:
    """True while the pid is a live (non-zombie) process."""
    state = _proc_state(pid)
    return state not in ("", "Z")


def _wait_gone(pid: int, timeout: float = 10.0) -> bool:
    """Wait until the pid is dead (or a zombie)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not _alive(pid):
            return True
        time.sleep(0.05)
    return not _alive(pid)


class OnlyCloseSession:
    """A session that exposes ONLY the real teardown method.

    It deliberately has NO ``cleanup()``: that was the historical bug —
    the runner called a method that does not exist and the ``except:
    pass`` around it hid the AttributeError.  Any other method name now
    fails loudly instead of leaving a live QEMU behind.
    """

    def __init__(self) -> None:
        self.closed = False

    def close(self) -> None:
        self.closed = True


class ExplodingSession:
    """A session whose ``start()`` fails, like a bad QEMU path."""

    def __init__(self, *args, **kwargs) -> None:
        self.closed = False

    def start(self) -> None:
        raise RuntimeError("simulated QEMU launch failure")

    def close(self) -> None:
        self.closed = True


class DesktopRunnerTeardownTests(unittest.TestCase):
    """The runner must really kill QEMU — never quietly leave it alive."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-teardown-")
        self.addCleanup(tmp.cleanup)
        self._run_dir = Path(tmp.name)

    def _runner(self) -> DesktopCaseRunner:
        return DesktopCaseRunner(
            smp=1,
            image=Path("/nonexistent/disk.img"),
            firmware=Path("/nonexistent/OVMF.fd"),
            run_dir=self._run_dir,
        )

    def _live_session(self) -> ProcessSession:
        """A real session whose child is a sleeping process."""
        session = ProcessSession(
            argv=["sleep", "600"],
            run_dir=self._run_dir / "live",
            timeout_s=120,
        )
        session.start()
        self.addCleanup(session.close)
        return session

    # ── the regression that started it all ─────────────────────────

    def test_close_uses_the_sessions_real_close_method(self) -> None:
        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.close()
        self.assertTrue(session.closed, "close() must call session.close()")
        self.assertIsNone(runner.session, "the session must be released")

    def test_close_leaves_no_live_child(self) -> None:
        runner = self._runner()
        session = self._live_session()
        child = session.child_pid
        self.assertIsNotNone(child)
        runner.session = session  # type: ignore[assignment]
        runner.close()
        self.assertTrue(
            _wait_gone(child),  # type: ignore[arg-type]
            f"the child {child} outlived the runner's teardown",
        )

    def test_close_is_idempotent(self) -> None:
        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.close()
        runner.close()
        self.assertTrue(session.closed)

    def test_close_still_closes_the_session_when_qmp_close_fails(self) -> None:
        class ExplodingQMP:
            def close(self) -> None:
                raise RuntimeError("simulated QMP close failure")

        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.qmp = ExplodingQMP()  # type: ignore[assignment]
        runner.close()
        self.assertTrue(
            session.closed,
            "a failing QMP close must not skip the session teardown",
        )
        self.assertIsNone(runner.qmp)

    def test_failed_launch_still_closes_the_session(self) -> None:
        """A launch that fails AFTER spawning QEMU must not orphan it."""
        runner = self._runner()
        runner.session_factory = ExplodingSession  # type: ignore[assignment]
        ok, reasons, _outcomes = runner.run_all()
        self.assertFalse(ok)
        self.assertTrue(reasons)
        self.assertIsNone(
            runner.session,
            "the half-started session must be released",
        )

    # ── the signal path ────────────────────────────────────────────

    def test_kill_active_runners_kills_the_process_group(self) -> None:
        runner = self._runner()
        session = self._live_session()
        child = session.child_pid
        runner.session = session  # type: ignore[assignment]
        _ACTIVE_RUNNERS.append(runner)
        try:
            errors = _kill_active_runners()
        finally:
            _ACTIVE_RUNNERS.remove(runner)
        self.assertEqual(errors, [])
        self.assertTrue(
            _wait_gone(child),  # type: ignore[arg-type]
            f"the QEMU process group {child} survived the signal path",
        )

    def test_run_matrix_leaves_no_active_runner(self) -> None:
        """Every runner must be unregistered, whatever the outcome."""
        image = self._run_dir / "disk.img"
        firmware = self._run_dir / "OVMF.fd"
        image.write_bytes(b"not-a-real-image")
        firmware.write_bytes(b"not-a-real-firmware")
        ok, reasons = run_matrix(
            image,
            firmware,
            session_factory=ExplodingSession,
            cpus=(1,),
        )
        self.assertFalse(ok)
        self.assertIn(1, reasons)
        self.assertEqual(
            _ACTIVE_RUNNERS,
            [],
            "run_matrix must not leak a runner into the signal registry",
        )


class ProcessSessionPdeathTests(unittest.TestCase):
    """The kernel-level backstop: a child dies with its parent."""

    def test_child_dies_when_its_parent_is_sigkilled(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-pdeath-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        helper = (
            "import os, sys, time\n"
            f"sys.path.insert(0, {str(_gui_desktop_runner__ROOT)!r})\n"
            "from qemutests.harness.process import ProcessSession\n"
            f"s = ProcessSession(argv=['sleep', '600'], run_dir={str(run_dir)!r},"
            " timeout_s=120)\n"
            "s.start()\n"
            "print(s.child_pid, flush=True)\n"
            "time.sleep(600)\n"
        )
        proc = subprocess.Popen(
            [sys.executable, "-c", helper],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            assert proc.stdout is not None
            import select
            rlist, _, _ = select.select([proc.stdout], [], [], 10.0)
            self.assertTrue(rlist, "timeout waiting for helper child pid")
            line = proc.stdout.readline().strip()
            self.assertTrue(line.isdigit(), f"no child pid from {line!r}")
            child = int(line)
            self.assertTrue(_alive(child))
            # SIGKILL: the parent cannot catch it, so only PDEATHSIG can
            # take the child down.
            proc.kill()
            proc.wait(timeout=10)
            self.assertTrue(
                _wait_gone(child),
                f"the child {child} outlived its parent (PDEATHSIG)",
            )
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)
            for stream in (proc.stdout, proc.stderr):
                if stream is not None:
                    stream.close()


class ProcessSessionCleanupTests(unittest.TestCase):
    """``close()`` is a finalizer: it must never raise."""

    def test_close_is_safe_when_the_child_already_exited(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-cleanup-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        session = ProcessSession(
            argv=["true"],
            run_dir=run_dir,
            timeout_s=30,
        )
        session.start()
        session.wait_for(lambda text: True)
        session.close()
        session.close()
        self.assertIsNotNone(session.returncode)

    def test_child_pid_is_none_before_start(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-childpid-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        session = ProcessSession(argv=["true"], run_dir=run_dir, timeout_s=30)
        self.assertIsNone(session.child_pid)


# ==========================================================================
# Merged from qemutests/test_gfx_runner.py
# ==========================================================================

import os
import re
import sys
import unittest
from pathlib import Path



# Repo root so we can `import qemutests.run_test` without installing.
_gfx_runner__ROOT = Path(__file__).resolve().parents[1]
if str(_gfx_runner__ROOT) not in sys.path:
    sys.path.insert(0, str(_gfx_runner__ROOT))


def _component_makefiles(root: Path) -> str:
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


# Provide a fake OVMF_FIRMWARE path BEFORE importing run_test: the
# real module hard-fails at module load if the env var is unset or the
# file does not exist (see qemutests/run_test.py top-of-file guard).
import tempfile as _tempfile_mod
_FAKE_OVMF = Path(_tempfile_mod.gettempdir()) / "os01_test_gfx_runner_ovmf.fd"
_FAKE_OVMF.write_bytes(b"OVMF-stub")
os.environ["OVMF_FIRMWARE"] = str(_FAKE_OVMF)


def _import_run_test():
    """Import qemutests.run_test fresh.

    The runner reads QEMU_SMP / OVMF_FIRMWARE at module load, so the
    test must re-import after monkey-patching those vars."""
    sys.modules.pop("qemutests.run_test", None)
    sys.modules.pop("run_test", None)
    # Use a package-qualified import so relative imports inside the
    # module resolve.
    import qemutests.run_test as mod  # type: ignore[import-not-found]
    return mod


# ────────────────────────────────────────────────────────────────────
# FakeProcessSession factory — substitutes the QEMU boundary.
#
# Reuses the FakeProcessSession defined in qemutests/test_run_test_harness.py
# (the canonical stand-in established by Task 5).  The class is
# exposed there with the full ProcessSession interface so the
# migration to ProcessSession is a one-line swap.
# ────────────────────────────────────────────────────────────────────


class _FakeSessionFactory:
    """Builds FakeProcessSession instances with shared chunks/state.

    The TestRunner's ``start_qemu`` calls
    ``self._session_factory(argv, run_dir, timeout_s, writable_stdin=...)``
    to obtain a process boundary.  This factory is installed in
    ``setUp`` so every fixture in this file bypasses real QEMU.
    """

    def __init__(self) -> None:
        self.chunks = []
        self.returncode = 0
        self.start_exc = None
        self.created = []

    def __call__(self, argv, run_dir, timeout_s, *, writable_stdin=False):
        from qemutests.test_run_test_harness import FakeProcessSession
        s = FakeProcessSession(
            argv=argv,
            run_dir=run_dir,
            timeout_s=timeout_s,
            writable_stdin=writable_stdin,
            chunks=self.chunks,
            returncode=self.returncode,
            start_exc=self.start_exc,
        )
        self.created.append(s)
        return s

    def reset(self, chunks=(), returncode=0, start_exc=None):
        self.chunks = list(chunks)
        self.returncode = returncode
        self.start_exc = start_exc
        self.created = []


# ────────────────────────────────────────────────────────────────────
# Tests
# ────────────────────────────────────────────────────────────────────


class GfxRunnerStartQemuTests(unittest.TestCase):
    """Pin the TestRunner.start_qemu(serial_stdio=...) contract."""

    def setUp(self) -> None:
        # Force the runner into the stdio mode for gfx (default-on).
        self._saved_qemu_smp = os.environ.get("QEMU_SMP")
        os.environ["QEMU_SMP"] = "1"
        self.runner_mod = _import_run_test()
        self.factory = _FakeSessionFactory()

    def tearDown(self) -> None:
        # Restore the environment: this module must not leak QEMU_SMP
        # into the rest of the harness (the leak is fixed here, at its
        # source, not masked in a consumer).
        if self._saved_qemu_smp is None:
            os.environ.pop("QEMU_SMP", None)
        else:
            os.environ["QEMU_SMP"] = self._saved_qemu_smp

    def _make_tester(self):
        tester = self.runner_mod.TestRunner(disk_img="/tmp/fake-disk.img")
        tester._session_factory = self.factory
        return tester

    def test_gfx_suite_uses_serial_stdio_with_pipe_stdin(self) -> None:
        """gfx suite must invoke QEMU with -serial stdio and stdin=PIPE."""

        self.factory.reset()
        tester = self._make_tester()
        tester.start_qemu(serial_stdio=True)
        self.assertIsNotNone(tester.process)
        args = tester.process.argv
        # -serial stdio present
        self.assertIn("-serial", args)
        sidx = args.index("-serial")
        self.assertEqual(args[sidx + 1], "stdio")
        # serial_path was created (stdio mode writes to
        # run_dir/stdout.log; the runner exposes it as serial_path).
        self.assertTrue(tester.serial_path)
        # writable_stdin=True is set on the session for stdio mode.
        self.assertTrue(tester.process.writable_stdin)

    def test_default_file_serial_suite_uses_devnull_stdin(self) -> None:
        """Default (non-stdio) suites must keep the historical contract."""

        self.factory.reset()
        tester = self._make_tester()
        tester.start_qemu()
        args = tester.process.argv
        # The file-serial path uses -serial file:<path>.
        sidx = args.index("-serial")
        self.assertTrue(args[sidx + 1].startswith("file:"))
        # writable_stdin=False is the file-serial default.
        self.assertFalse(tester.process.writable_stdin)


class GfxRunnerShellFlowTests(unittest.TestCase):
    """Pin the gfx-suite shell flow: prompt → send command → wait marker."""

    def setUp(self) -> None:
        self._saved_qemu_smp = os.environ.get("QEMU_SMP")
        os.environ["QEMU_SMP"] = "1"
        self.runner_mod = _import_run_test()
        self.factory = _FakeSessionFactory()

    def tearDown(self) -> None:
        # Restore the environment: this module must not leak QEMU_SMP
        # into the rest of the harness (the leak is fixed here, at its
        # source, not masked in a consumer).
        if self._saved_qemu_smp is None:
            os.environ.pop("QEMU_SMP", None)
        else:
            os.environ["QEMU_SMP"] = self._saved_qemu_smp

    def _make_tester(self, timeout=2):
        tester = self.runner_mod.TestRunner(
            disk_img="/tmp/fake-disk.img", timeout=timeout)
        tester._session_factory = self.factory
        return tester

    def _stage_chunks(self, contents):
        """Push the staged chunks into the factory so the next
        ProcessSession produced by start_qemu has them as its text.

        A source line that packs the shell prompt together with the next
        marker (e.g. ``"# [GFX TEST] PASS"``) is split so the prompt is
        delivered as its own chunk: the real guest prints the prompt and
        the command's output on separate reads, and the faithful
        ProcessSession cursor consumes everything received on a match —
        so the marker must not share the prompt's chunk.
        """
        chunks = []
        for ln in contents.splitlines():
            if not ln:
                continue
            if ln.startswith(b"# ") and len(ln) > 2:
                chunks.append(b"# \n")
                chunks.append(ln[2:] + b"\n")
            else:
                chunks.append(ln + b"\n")
        self.factory.chunks = chunks

    def test_send_line_writes_command_and_flushes(self) -> None:
        """send_line() writes bytes via the ProcessSession's send."""

        self.factory.reset()
        tester = self.runner_mod.TestRunner(disk_img="/tmp/fake-disk.img")
        tester._session_factory = self.factory
        tester.start_qemu(serial_stdio=True)
        tester.send_line("/bin/test_gfx")
        # Verify the bytes were sent.
        self.assertIn("/bin/test_gfx", tester.process.sent_text())
        self.assertIn("\n", tester.process.sent_text())

    def test_gfx_suite_dispatches_to_pass_marker(self) -> None:
        """The runner's gfx entry point waits for prompt, sends test_gfx,
        waits for [GFX TEST] PASS and returns True on success."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "                                       # prompt
            b"/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK\r\n"
            b"OS01-PIE-APPLET-OK\r\n"
            b"[GFX TEST] PASS\n"
            b"/bin/tetris smoke\n"
            b"[TETRIS] SMOKE PASS\n"
            b"/bin/test_terminal_screen\n"
            b"[TERM SCREEN TEST] PASS\n"
            )
        try:
            tester.start_qemu(serial_stdio=True)
            ok = self.runner_mod.test_gfx(tester)
            self.assertTrue(ok)
            # Verify the command was sent.
            self.assertIn("/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK", tester.process.sent_text())
            self.assertIn("/bin/test_gfx", tester.process.sent_text())
            self.assertIn("/bin/tetris smoke", tester.process.sent_text())
            self.assertIn(
                "/bin/test_terminal_screen", tester.process.sent_text())
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_marker(self) -> None:
        """No [GFX TEST] PASS in serial → test_gfx returns False."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n# OS01-PIE-APPLET-OK\n[GFX TEST] FAIL: white-diagonal mismatch\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            ok = self.runner_mod.test_gfx(tester)
            self.assertFalse(ok)
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_stage_marker(self) -> None:
        """Every gfx-suite stage marker is required, in sequence.

        One subTest per missing stage marker:

        * ``gfx_suite_rejects_missing_tetris_marker`` — the gfx marker
          is present but no [TETRIS] SMOKE PASS: the runner must stop
          before the terminal stage and must not declare PASS
          when the tetris smoke step fails to print its marker,
          regardless of any later markers in the log;
        * ``gfx_suite_rejects_missing_terminal_marker`` — gfx and
          tetris markers are present but no [TERM SCREEN TEST] PASS: the
          terminal stage is a separate visual-screen E2E binary
          (``/bin/test_terminal_screen``), so a silent regression to
          the older two-stage suite must not be accepted.
        """
        cases = [
            ("gfx_suite_rejects_missing_tetris_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TERM SCREEN TEST] PASS\n",
             "/bin/tetris smoke"),
            ("gfx_suite_rejects_missing_terminal_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TETRIS] SMOKE PASS\n",
             "/bin/test_terminal_screen"),
        ]
        for name, chunks, expected_cmd in cases:
            with self.subTest(case=name):
                tester = self._make_tester()
                self._stage_chunks(chunks)
                try:
                    tester.start_qemu(serial_stdio=True)
                    ok = self.runner_mod.test_gfx(tester)
                    self.assertFalse(ok)
                    # The runner must have typed the failing stage's
                    # command before it gave up.
                    self.assertIn(expected_cmd, tester.process.sent_text())
                finally:
                    tester.cleanup()

    def test_run_test_dispatches_gfx_suite(self) -> None:
        """``python3 run_test.py gfx`` routes to test_gfx()."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"OS01-PIE-APPLET-OK\n"
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertTrue(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_echo_only_without_pie_applet_line(self) -> None:
        """Echo of the printf command without standalone OS01-PIE-APPLET-OK line fails."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK\r\n"
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertFalse(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_pie_applet_line(self) -> None:
        """Missing OS01-PIE-APPLET-OK line fails even when later markers appear."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertFalse(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()


class GfxMakeDryRunTests(unittest.TestCase):
    """Pin the Make integration: dry-run `make -n test-qemu SUITE=gfx`
    must rebuild the normal image (no variant) and exclude the normal
    image hash guard on the gfx suite path.  We test by parsing the
    Makefile source — calling ``make -n`` here would require the full
    build env (LLVM, gcc-cross, OVMF), which is overkill for a unit
    test that only needs to lock down the contract."""

    DISPATCH_MK = _gfx_runner__ROOT / "mk/generated/test-dispatch.mk"

    def setUp(self) -> None:
        self.text = _component_makefiles(_gfx_runner__ROOT)
        self.dispatch_text = self.DISPATCH_MK.read_text(encoding="utf-8")

    def test_gfx_flavor_is_empty_for_normal_image(self) -> None:
        # gfx is folded into x86-runtime-smoke; its flavor must be empty.
        self.assertRegex(self.dispatch_text,
                         r"(?m)^TEST_QEMU_FLAVOR_x86-runtime-smoke\s*=\s*$",
                         "TEST_QEMU_FLAVOR_x86-runtime-smoke must be empty (uses normal image)")

    def test_gfx_image_is_normal_image(self) -> None:
        self.assertRegex(self.dispatch_text,
                         r"(?m)^TEST_QEMU_IMG_x86-runtime-smoke\s*=\s*\$\(NORMAL_IMAGE\)\s*$",
                         "TEST_QEMU_IMG_x86-runtime-smoke must resolve to $(NORMAL_IMAGE)")

    def test_suite_allowlist_includes_gfx(self) -> None:
        # test-dispatch.mk's TEST_QEMU_SUITE_IDS must list x86-runtime-smoke alongside the others.
        m = self.dispatch_text
        for suite in ("phase-0", "systest", "x86-runtime-smoke", "network"):
            self.assertIn(suite, m, f"suite {suite!r} missing from test-qemu")

    def test_normal_image_hash_guard_excludes_gfx(self) -> None:
        # Both `if` conditions that gate the sha256 sandwich must
        # exclude BOTH phase-0 AND gfx (not just phase-0).  Spec: a gfx
        # rebuild of the normal image is allowed.
        #
        # The excluded set lives in the TEST_QEMU_SKIP_HASH_SUITES list:
        # the per-suite inline AND-chains were consolidated into it
        # (4ccef0d7) without changing the set.  The contract is therefore
        # pinned on THAT list plus the fact that BOTH sandwich bookends
        # consult it — pinning the retired inline spelling would make the
        # test a hostage to the spelling, not to the contract.
        skip_match = re.search(
            r"(?m)^TEST_QEMU_SKIP_HASH_SUITES\s*:=\s*(.*)$", self.text)
        self.assertIsNotNone(
            skip_match,
            "TEST_QEMU_SKIP_HASH_SUITES must be defined in the "
            "mk/components/*.mk files")
        skip_suites = skip_match.group(1).split()
        self.assertIn("phase-0", skip_suites,
                      "the normal-image hash guard must exclude phase-0")
        self.assertIn("gfx", skip_suites,
                      "the normal-image hash guard must exclude gfx")
        # Both bookends of the sandwich (the "before" hash and the "after"
        # hash comparison) must consult the same skip set — one bookend
        # alone would leave the guard open for one of the two directions.
        self.assertGreaterEqual(
            self.text.count("$(filter $(SUITE),$(TEST_QEMU_SKIP_HASH_SUITES)"),
            2,
            "both hash-guard conditions must consult TEST_QEMU_SKIP_HASH_SUITES")


# ==========================================================================
# Merged from qemutests/test_fb_pixel_verify_dimensions.py
# ==========================================================================

import importlib.util
import json
import os
import pathlib
import sys
import tempfile
import unittest


_fb_pixel_verify_dimensions__ROOT = pathlib.Path(__file__).resolve().parents[1]
VERIFY = _fb_pixel_verify_dimensions__ROOT / "qemutests" / "fb_pixel_verify.py"

_spec = importlib.util.spec_from_file_location("fb_pixel_verify", VERIFY)
verify = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(verify)

WIDTH = 1440
HEIGHT = 900
STRIDE = WIDTH * 4


_PPM_CACHE = {}


def _ppm_bytes(width, height, pixel_fn):
    """Build a compact P6 PPM (no guest stride involved) of the given size."""
    header = b"P6\n%d %d\n255\n" % (width, height)
    if pixel_fn is None:
        return header + b"\x00\x00\x00" * (width * height)
    buf = bytearray(width * height * 3)
    idx = 0
    for y in range(height):
        for x in range(width):
            r, g, b = pixel_fn(x, y)
            buf[idx] = r
            buf[idx + 1] = g
            buf[idx + 2] = b
            idx += 3
    return header + bytes(buf)


class FakeProc:
    def terminate(self):
        pass

    def wait(self, **kwargs):
        return 0


class FakeQmp:
    """Writes a screenshot of the configured size; nothing else changes."""

    def __init__(self, path, size=(WIDTH, HEIGHT), content="correct"):
        self.path = path
        self.size = size
        self.content = content
        self.dumps = []

    def execute(self, cmd, arguments=None, **kwargs):
        if cmd == "screendump":
            args = arguments if isinstance(arguments, dict) else kwargs
            filename = args["filename"]
            tag = os.path.basename(filename)
            if "batch" in tag:
                fn = verify.expected_after_batch
            elif "rect" in tag:
                fn = verify.expected_after_rect
            else:
                fn = verify.expected_full
            width, height = self.size
            if "batch" in tag:
                kind = "batch"
            elif "rect" in tag:
                kind = "rect"
            else:
                kind = "full"
            cache_key = (width, height, self.content, kind)
            data = _PPM_CACHE.get(cache_key)
            if data is None:
                if self.content == "correct":
                    data = _ppm_bytes(width, height, fn)
                elif self.content == "old":
                    data = _ppm_bytes(
                        width,
                        height,
                        lambda x, y: verify.pattern_pixel(verify.FRAME_OLD, x, y),
                    )
                else:
                    data = _ppm_bytes(width, height, None)
                _PPM_CACHE[cache_key] = data
            with open(filename, "wb") as fh:
                fh.write(data)
            self.dumps.append(filename)
            return {"return": {}}
        return {"return": {}}

    def close(self):
        pass


class FakeSession:
    """Minimal MachineSession stand-in for fb_pixel_verify.main()."""

    def __init__(self, profile, *, run_dir, timeout_s=120.0, qmp=None):
        self.profile = profile
        self.run_dir = pathlib.Path(run_dir)
        self.timeout_s = timeout_s
        self.argv = ["qemu-system-x86_64"]
        self.serial_log = self.run_dir / "serial.log"
        self.testchan_log = self.run_dir / "testchan.log"
        self.forensics_json = self.run_dir / "forensics.json"
        self.text = ""
        self.qmp = qmp
        self.proc = FakeProc()

    def build_command(self):
        return list(self.argv)

    def start(self):
        pass

    def stop(self):
        pass

    def close(self):
        pass


class DimensionGateTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="fb-pixel-dim-")
        self._argv = sys.argv
        self._session = verify.MachineSession
        self._wait_for_line = verify.wait_for_line

    def tearDown(self):
        sys.argv = self._argv
        verify.MachineSession = self._session
        verify.wait_for_line = self._wait_for_line

    def _run(self, size, content="correct"):
        """Run the real main() with a fake QMP of the given screenshot size."""
        out = os.path.join(self.tmp, "out-%d-%d-%s" % (size[0], size[1], content))
        os.makedirs(out, exist_ok=True)

        def fake_wait_for_line(session, needle, timeout):
            if needle == "FULL_DONE":
                return ("FULL_DONE frame=2 width=%d height=%d stride=%d "
                        "format=0" % (WIDTH, HEIGHT, STRIDE))
            if needle == "RECT_DONE":
                return ("RECT_DONE frame=3 x=%d y=%d w=%d h=%d width=%d height=%d "
                        "stride=%d" % (verify.RECT_X, verify.RECT_Y,
                                       verify.RECT_W, verify.RECT_H,
                                       WIDTH, HEIGHT, STRIDE))
            return ("BATCH_DONE frame=4 n=2 r0=%d,%d,%d,%d r1=%d,%d,%d,%d "
                    "width=%d height=%d stride=%d"
                    % (verify.BAT_X0, verify.BAT_Y0, verify.BAT_W0, verify.BAT_H0,
                       verify.BAT_X1, verify.BAT_Y1, verify.BAT_W1, verify.BAT_H1,
                       WIDTH, HEIGHT, STRIDE))

        qmp = FakeQmp("unused.sock", size=size, content=content)
        verify.wait_for_line = fake_wait_for_line
        verify.MachineSession = lambda profile, *, run_dir, timeout_s=120.0: (
            FakeSession(profile, run_dir=run_dir, timeout_s=timeout_s, qmp=qmp)
        )
        sys.argv = ["fb_pixel_verify.py", "--disk", "unused", "--ovmf", "unused",
                    "--accel", "kvm", "--out", out]
        rc = verify.main()
        results = sorted(pathlib.Path(out).glob("result-*.json"))
        self.assertTrue(results, "no result JSON was written")
        data = json.loads(results[-1].read_text())
        return rc, data

    # ── the negative case: a cropped screenshot must FAIL ──
    def test_cropped_screenshot_fails_with_nonzero_exit(self):
        rc, data = self._run((1, 1))
        self.assertNotEqual(0, rc, "a 1x1 crop of a %dx%d display must not "
                                  "exit 0" % (WIDTH, HEIGHT))
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertFalse(data.get("ok"))
        self.assertEqual([WIDTH, HEIGHT],
                         data["full_dimensions"]["expected"])
        self.assertEqual([1, 1], data["full_dimensions"]["actual"])
        self.assertFalse(data["full_dimensions"]["ok"])
        self.assertEqual([WIDTH, HEIGHT],
                         data["rect_dimensions"]["expected"])
        self.assertEqual([1, 1], data["rect_dimensions"]["actual"])
        self.assertFalse(data["rect_dimensions"]["ok"])
        self.assertTrue(data["fail_reasons"])

    def test_smaller_but_valid_sized_screenshot_fails(self):
        """A crop that is still a sane picture must fail on size alone."""
        rc, data = self._run((640, 480))
        self.assertNotEqual(0, rc)
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertEqual([640, 480], data["full_dimensions"]["actual"])
        self.assertEqual([640, 480], data["rect_dimensions"]["actual"])

    # ── the positive control: the gate must not fail everything ──
    def test_full_size_screenshot_passes(self):
        rc, data = self._run((WIDTH, HEIGHT))
        self.assertEqual(0, rc)
        self.assertEqual("PASS", data.get("verdict"))
        self.assertTrue(data["full_dimensions"]["ok"])
        self.assertTrue(data["rect_dimensions"]["ok"])
        self.assertTrue(data["rect_geometry"]["ok"])
        self.assertEqual(0, data["full"]["mismatches"])
        self.assertEqual(0, data["rect"]["mismatches"])
        self.assertEqual(WIDTH * HEIGHT, data["full"]["pixels"])

    # ── the pixel comparison itself must still be able to fail ──
    def test_full_size_but_wrong_pixels_fails(self):
        rc, data = self._run((WIDTH, HEIGHT), content="old")
        self.assertNotEqual(0, rc)
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertGreater(data["full"]["mismatches"], 0)
        self.assertEqual("the whole screen still shows the OLD frame",
                         data["full"]["kind"])


if __name__ == "__main__":
    import unittest
    unittest.main()
