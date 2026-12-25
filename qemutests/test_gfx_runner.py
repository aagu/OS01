#!/usr/bin/env python3
"""Adversarial tests for qemutests/run_test.py's gfx suite runner.

The plan (docs/superpowers/plans/2026-09-30-2d-graphics-api.md Task 5)
defines a separate transport for the gfx suite: ``-serial stdio`` with
a writable stdin so the runner can type ``/bin/test_gfx`` into the
shell.  Other suites must retain file-serial behaviour (write-only,
sequential ProcessSession-backed QEMU with no TTY).  This file's
tests pin those contracts without invoking real QEMU — every QEMU
process is replaced by a FakeProcessSession that records the argv,
keeps stdin in a buffer, and surfaces serial output on demand.

Run with:
    python3 -m unittest qemutests.test_gfx_runner
"""

from __future__ import annotations

import os
import re
import sys
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_gfx_runner",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}


# Repo root so we can `import qemutests.run_test` without installing.
ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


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
            b"/bin/desktop smoke\n"
            b"[DESKTOP] SMOKE PASS\n",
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
            self.assertIn("/bin/desktop smoke", tester.process.sent_text())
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
          before the terminal/desktop stages and must not declare PASS
          when the tetris smoke step fails to print its marker,
          regardless of any later markers in the log;
        * ``gfx_suite_rejects_missing_terminal_marker`` — gfx and
          tetris markers are present but no [TERM SCREEN TEST] PASS: the
          terminal stage is a separate visual-screen E2E binary
          (``/bin/test_terminal_screen``), so a silent regression to
          the older two-stage suite must not be accepted;
        * ``gfx_suite_rejects_missing_desktop_marker`` — gfx, tetris
          and terminal markers are present but no [DESKTOP] SMOKE PASS:
          the desktop stage is the final visual E2E, so a regression
          that lets the suite pass after the terminal step would mask a
          real desktop failure.
        """
        cases = [
            ("gfx_suite_rejects_missing_tetris_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TERM SCREEN TEST] PASS\n"
             b"[DESKTOP] SMOKE PASS\n",
             "/bin/tetris smoke"),
            ("gfx_suite_rejects_missing_terminal_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TETRIS] SMOKE PASS\n"
             b"[DESKTOP] SMOKE PASS\n",
             "/bin/test_terminal_screen"),
            ("gfx_suite_rejects_missing_desktop_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TETRIS] SMOKE PASS\n"
             b"[TERM SCREEN TEST] PASS\n",
             "/bin/desktop smoke"),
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
            b"[DESKTOP] SMOKE PASS\n",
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
            b"[DESKTOP] SMOKE PASS\n",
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
            b"[DESKTOP] SMOKE PASS\n",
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

    DISPATCH_MK = ROOT / "mk/generated/test-dispatch.mk"

    def setUp(self) -> None:
        self.text = _component_makefiles(ROOT)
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


if __name__ == "__main__":
    unittest.main()
