"""Shared process-boundary harness for the boot-* QEMU case runners.

The BOOT-1/2/3/4 runners — ``boot_lifecycle.py``, ``boot_irq_time.py``,
``boot_failure.py``, ``boot_contract.py`` — all expose the SAME
``run_case(args, session_factory=...)`` contract:

  * the runner drives QEMU through a ProcessSession-like factory,
  * it must stop QEMU itself (a self-exit is weak evidence),
  * it must observe >= 1 s after a fatal,
  * a timeout is never a PASS, and
  * it archives stdout/stderr plus a metadata.json verdict.

Each runner's test module used to carry its OWN copy of the FakeSession
stand-in, the argparse.Namespace builder, the ELF fixture writer and
the process-boundary assertions — four copies of the same scaffolding.
This module is the single implementation; a runner's test module keeps
only what is genuinely specific to that runner (its own cases, ELF
markers, streams and metadata fields).

The shared assertions live in ``RunCaseProcessBoundaryTests``; a
runner subclasses it and supplies:

  * ``RUNNER``         — the runner module under test,
  * ``ELF_MARKERS``     — case -> ELF marker bytes,
  * ``FATAL_CASE``      — the case that must reach the fatal path,
  * ``normal_case_stream()`` / ``fatal_case_stream()`` — the
    synthetic serial streams for the normal and fatal cases.

A runner that records MORE than the common metadata overrides the
``assert_*`` hooks; a runner that records LESS keeps the base.
"""

from __future__ import annotations

import argparse
import json
import shutil
import tempfile
import unittest
from pathlib import Path


class FakeSession:
    """Minimal MachineSession stand-in driven by a canned serial stream."""

    def __init__(self, stream: str, *, wait_matches: int = 1,
                 observe_seconds: float | None = None,
                 self_exit: bool = False):
        self._stream = stream
        self._wait_matches = wait_matches
        self.profile = None
        self.argv: list[str] = []
        self.run_dir: Path | None = None
        self.timeout_s = 0.0
        self.text = ""
        self.returncode: int | None = None
        self.stopped_by_runner = False
        self.timed_out = False
        self.deadline = float("inf")
        self.observe_log: list[float] = []
        self.stopped = False
        self.captured_reasons: list[str] = []
        self._self_exit = self_exit
        self._observe_seconds_spy = observe_seconds

    def build_command(self) -> list[str]:
        if self.argv:
            return list(self.argv)
        if self.profile is not None:
            return [getattr(self.profile, "qemu_bin", None) or "qemu-system-x86_64"]
        return ["qemu-system-x86_64"]

    def start(self) -> None:
        self.text = ""
        if self.run_dir is not None:
            rd = Path(self.run_dir)
            rd.mkdir(parents=True, exist_ok=True)
            (rd / "serial.log").write_text(self._stream)
            (rd / "stdout.log").write_text(self._stream)
            (rd / "stderr.log").write_text("")
        if self._self_exit:
            # QEMU exited on its own before producing anything more.
            self.returncode = 0
            self.text = self._stream
            self._exited = True
        self._cursor = 0

    def _drain_all(self) -> None:
        self.text = self._stream

    def wait_serial(self, predicate, *, timeout: float = 30.0, poll_interval: float = 0.05) -> tuple[str, bool]:
        self._drain_all()
        if not predicate(self.text):
            self.timed_out = True
            return self.text, True
        return self.text, False

    def observe_serial(self, seconds: float, *, poll_interval: float = 0.05) -> str:
        self.observe_log.append(seconds)
        return self.text

    def finish_testchan(self):
        from qemutests.harness.proto_v2 import TestChanResult
        return TestChanResult()

    def capture_failure(self, reason: str, panic_event=None):
        self.captured_reasons.append(reason)
        return {}

    def wait_for(self, predicate) -> str:
        self._drain_all()
        if not predicate(self.text[self._cursor:]):
            self.timed_out = True
        self._cursor = len(self.text)
        return self.text

    def observe(self, seconds: float) -> str:
        self.observe_log.append(seconds)
        return self.text

    def stop(self) -> int | None:
        self.stopped = True
        if not self._self_exit:
            # A live child is terminated by the runner.
            self.stopped_by_runner = True
            self.returncode = -15
        # An already-exited child: stop() reaps it without a terminate.
        return self.returncode

    def close(self) -> None:
        pass


def write_variant_elf(tmp: Path, case: str, markers: dict) -> str:
    """Write the per-case ELF fixture and return its path.

    The marker table is the runner's own: the audit rejects an ELF that
    does not carry the variant marker of the case being run.
    """
    p = tmp / f"kernel-{case}.elf"
    p.write_bytes(markers[case] + b"\x00")
    return str(p)


def make_case_args(tmp: Path, case: str, cpus: int, markers: dict, *,
                   timeout: float = 90.0, extra: dict | None = None):
    """Build the argparse.Namespace the boot-* runners expect."""
    namespace = argparse.Namespace(
        case=case,
        cpus=cpus,
        timeout=timeout,
        qemu="qemu-system-x86_64",
        firmware=str(tmp / "fw"),
        image=str(tmp / "img"),
        kernel_elf=write_variant_elf(tmp, case, markers),
        log_dir=str(tmp / "run"),
        build_dir=None,
        profile="x86_64-clang",
    )
    for key, value in (extra or {}).items():
        setattr(namespace, key, value)
    return namespace


class RunCaseProcessBoundaryMixin:
    """The process-boundary contract every boot-* case runner must meet.

    This is a MIXIN, not a TestCase: a concrete runner test class is
    ``class Foo(RunCaseProcessBoundaryMixin, unittest.TestCase)``.  A
    TestCase base would be collected on its own and run with no runner
    wired in.
    """

    # ── runner-specific wiring ────────────────────────────────────────
    RUNNER = None
    ELF_MARKERS: dict = {}
    TMP_PREFIX = "boot-case-test-"
    NORMAL_CASE = "normal"
    FATAL_CASE = ""
    NORMAL_CPUS = 2
    FATAL_CPUS = 1

    # ── runner-specific hooks ─────────────────────────────────────────
    def normal_case_stream(self, cpus: int) -> str:
        raise NotImplementedError

    def fatal_case_stream(self) -> str:
        raise NotImplementedError

    def args_extra(self) -> dict:
        return {}

    # ── optional extra assertions (default: the common set only) ─────
    def assert_normal_archived(self, session, args) -> None:
        """Extra assertions for the normal case."""

    def assert_self_exit_rejected(self, session) -> None:
        """Extra assertions for the self-exit case."""

    def assert_fatal_archived(self, session, args, metadata) -> None:
        """Extra assertions for the fatal case."""

    # ── shared implementation ─────────────────────────────────────────
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix=self.TMP_PREFIX))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def make_args(self, case, cpus, stream, *, self_exit=False):
        return make_case_args(self.tmp, case, cpus, self.ELF_MARKERS,
                               extra=self.args_extra())

    def _run(self, case, cpus, stream, *, self_exit=False):
        args = self.make_args(case, cpus, stream, self_exit=self_exit)
        session = FakeSession(stream, self_exit=self_exit)

        def factory(profile, *, run_dir=None, **kw):
            session.profile = profile
            session.run_dir = run_dir
            session.argv = session.build_command()
            return session

        rc = self.RUNNER.run_case(args, session_factory=factory)
        return rc, session, args

    # ── the shared contract ───────────────────────────────────────────
    def test_normal_case_passes_and_archives(self) -> None:
        rc, session, args = self._run(self.NORMAL_CASE, self.NORMAL_CPUS,
                                      self.normal_case_stream(self.NORMAL_CPUS))
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)
        self.assert_normal_archived(session, args)

    def test_qemu_self_exit_is_weak_evidence(self) -> None:
        rc, session, _ = self._run(self.NORMAL_CASE, self.NORMAL_CPUS,
                                   self.normal_case_stream(self.NORMAL_CPUS),
                                   self_exit=True)
        self.assertEqual(rc, 1)
        self.assert_self_exit_rejected(session)

    def test_timeout_is_never_a_pass(self) -> None:
        # A stream that never satisfies the normal-case evidence.
        rc, _, args = self._run(self.NORMAL_CASE, self.NORMAL_CPUS,
                                "hello world\n")
        self.assertEqual(rc, 1)
        metadata = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(metadata["result"], "FAIL")

    def test_fatal_case_passes_and_archives(self) -> None:
        rc, session, args = self._run(self.FATAL_CASE, self.FATAL_CPUS,
                                      self.fatal_case_stream())
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped, "runner must stop QEMU itself")
        self.assertGreaterEqual(min(session.observe_log), 1.0)
        run_dir = Path(args.log_dir)
        self.assertTrue((run_dir / "stdout.log").is_file())
        metadata = json.loads((run_dir / "metadata.json").read_text())
        self.assertEqual(metadata["result"], "PASS")
        self.assertEqual(metadata["case"], self.FATAL_CASE)
        self.assert_fatal_archived(session, args, metadata)

    def test_elf_identity_audit(self) -> None:
        # A normal-case run against a FAULT ELF must fail the audit.
        stream = self.normal_case_stream(self.NORMAL_CPUS)
        args = self.make_args(self.NORMAL_CASE, self.NORMAL_CPUS, stream)
        args.kernel_elf = write_variant_elf(self.tmp, self.FATAL_CASE,
                                             self.ELF_MARKERS)
        rc = self.RUNNER.run_case(
            args, session_factory=lambda *a, **kw: FakeSession(stream))
        self.assertEqual(rc, 2)
