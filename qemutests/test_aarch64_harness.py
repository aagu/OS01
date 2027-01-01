#!/usr/bin/env python3
"""Fixture tests for the AArch64 process/output/archive migration (Task 10).

Task 10 moves the AArch64 suite scripts onto the shared ``ProcessSession``
+ ``RunArchive`` layer built by Tasks 3-9.  It replaces **only** the common
process/output/archive code; every suite-owned acceptance rule
(``acceptance_evidence``, ``sync_fault_evidence``, ``spi_verdict``,
``probe_evidence``, M1 evidence) and the diagnostic-DTB generation stay
exactly where they are.

Two contract facts drive the whole file:

* **Suite-unit adapter, never fabricated guest v1 cases.**  None of these
  AArch64 suites publish the ``[TEST]`` v1 protocol — they emit their own
  platform markers.  Per spec §6.2 they are *legacy/fatal* suites, so their
  ``result.json`` must record ``count_unit == "suite"`` with
  ``declared_ids is None`` and ``observed_ids is None``.  These fixtures
  assert that; they never invent case records.
* **The sync-fault Review Focus.**  *An expected sync fault followed by
  spontaneous QEMU exit must FAIL, while a runner-owned stop after ordered
  evidence must PASS.*

Every lifecycle fixture drives the **production entry mode** — the scripts
are imported and executed through their own ``run_case`` / ``main`` /
``--self-test`` entry points, and ``ScriptModeTests`` runs each script as a
*script* (``python3 -I qemutests/<x>.py``), where ``sys.path[0]`` is the
script's directory (Ruling 7).

This module is grown one MODE per commit (Ruling 4); each class below lands
with the migration it guards.

Run with::

    python3 -m unittest qemutests.test_aarch64_harness
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_aarch64_harness",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_runners.unit"],
}


ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import qemutests.aarch64_uefi_smp as smp        # noqa: E402
import qemutests.aarch64_gic_spi as gspi        # noqa: E402
import qemutests.aarch64_sync_fault as sflt     # noqa: E402
import qemutests.aarch64_m3_probe as m3p        # noqa: E402
import qemutests.aarch64_m1_matrix as m1m       # noqa: E402
import qemutests.aarch64_m1_evidence as m1ev    # noqa: E402
import qemutests.aarch64_scheduler as asched    # noqa: E402


# ───────────────────────────────────────────────────────────────────
# Fake session — the seam the migrated ``run_case`` functions expose.
#
# The real ``ProcessSession`` reads a QEMU process; these fixtures need
# to reproduce the *lifecycle outcomes* that decide PASS/FAIL: whether the
# runner stopped QEMU, whether QEMU self-exited after the evidence, and
# whether the deadline tripped.  The fake never touches the network.
# ───────────────────────────────────────────────────────────────────


class FakeSession:
    """Minimal ``ProcessSession`` stand-in for lifecycle fixtures.

    ``self_exited=True`` models QEMU exiting on its own *after* the
    evidence line: ``returncode`` is already set when the fixture starts,
    so a subsequent ``stop()`` does **not** set ``stopped_by_runner``.
    With ``self_exited=False`` the fake keeps ``returncode is None`` until
    ``stop()``, which then records a runner-owned stop.
    """

    def __init__(self, *, text="", matched=True, timed_out=False,
                 self_exited=False, returncode=0, exit_in_window=False,
                 append_in_window="", start_exc=None):
        self._text = text
        self._matched = matched
        self._timed_out = timed_out
        self._self_exited = self_exited
        self._exit_in_window = exit_in_window
        self._append_in_window = append_in_window
        self._rc = returncode
        self._returncode = returncode if self_exited else None
        self._stopped_by_runner = False
        self._start_exc = start_exc
        self.run_dir = None
        self.calls = []

    def start(self):
        self.calls.append("start")
        if self._start_exc is not None:
            raise self._start_exc

    def wait_for(self, predicate):
        self.calls.append("wait_for")
        if self._matched and predicate(self._text):
            return self._text
        self._timed_out = True
        return ""

    def observe(self, seconds):
        self.calls.append(("observe", seconds))
        self._text += self._append_in_window
        if self._exit_in_window:
            self._returncode = self._rc
        return ""

    def stop(self):
        self.calls.append("stop")
        if self._returncode is None:
            self._stopped_by_runner = True
            self._returncode = self._rc
        return self._returncode

    def close(self):
        self.calls.append("close")

    @property
    def text(self):
        return self._text

    @property
    def returncode(self):
        return self._returncode

    @property
    def stopped_by_runner(self):
        return self._stopped_by_runner

    @property
    def timed_out(self):
        return self._timed_out


def _factory(session):
    """Return a ``session_factory`` that always yields ``session``."""
    def make(**kwargs):
        session.run_dir = kwargs.get("run_dir")
        return session
    return make


# ───────────────────────────────────────────────────────────────────
# Shared helpers
# ───────────────────────────────────────────────────────────────────


def _stage_inputs(tmp: Path):
    fw = tmp / "firmware.fd"
    fw.write_bytes(b"fw-stub")
    img = tmp / "disk.img"
    img.write_bytes(b"img-stub")
    return fw, img


def _one_archive(build: Path, suite: str):
    """Return the single ``result.json`` dict under the suite's archive."""
    base = Path(build) / "logs" / "tests" / suite
    results = sorted(base.glob("*/result.json"))
    if len(results) != 1:
        raise AssertionError(
            f"expected exactly one archive under {base}, found {results}")
    return json.loads(results[0].read_text())


def _one_metadata(build: Path, suite: str):
    """Return the single ``metadata.json`` dict under the suite's archive.

    The m1 matrix runner writes a human-facing ``metadata.json`` next to
    the ``result.json``; the two signals must agree.
    """
    base = Path(build) / "logs" / "tests" / suite
    metas = sorted(base.glob("*/metadata.json"))
    if len(metas) != 1:
        raise AssertionError(
            f"expected exactly one metadata.json under {base}, found {metas}")
    return json.loads(metas[0].read_text())


def _ns(**kw):
    base = dict(
        qemu="qemu-system-aarch64", firmware=None, image=None,
        log_dir=None, timeout=5.0, ram_mib=512, diagnostic_dtb=None,
        expect_no_ack=None, cpus=1,
    )
    base.update(kw)
    return argparse.Namespace(**base)


# ───────────────────────────────────────────────────────────────────
# Suite-unit adapter: a report must be suite-counted with no fabricated
# guest v1 case records.
# ───────────────────────────────────────────────────────────────────


class SuiteUnitAdapterTests(unittest.TestCase):
    """The migrated AArch64 suites never publish the v1 protocol, so the
    archive must count by ``suite`` and must NOT carry invented case IDs."""

    def assert_suite_unit(self, data):
        self.assertEqual(data["count_unit"], "suite")
        self.assertIsNone(data["declared_ids"])
        self.assertIsNone(data["observed_ids"])

    def assert_hash_before_unset(self, data):
        """Only a post-run hash is recorded.

        All input hashes are taken at report time, so a ``*_before`` field
        computed the same way is a fake mutation check — the plan's other
        runners leave ``*_before = None`` and fill only ``*_after``
        (`run_kernel_selftest.py`, `run_hosttests.py`)."""
        self.assertIsNone(data["firmware_sha256_before"])
        self.assertIsNone(data["image_sha256_before"])
        self.assertIsNotNone(data["firmware_sha256_after"])
        self.assertIsNotNone(data["image_sha256_after"])

    def assert_exit_code_matches_status(self, data, code):
        """The archive status must tell the same story as the exit code."""
        self.assertEqual(data["runner_exit_code"], code)
        if code == 0:
            self.assertEqual(data["status"], "PASS")
        elif code == 1:
            self.assertIn(data["status"], ("FAIL", "TIMEOUT"))
        elif code == 2:
            self.assertEqual(data["status"], "ERROR")


# ───────────────────────────────────────────────────────────────────
# sync-fault — recorded-log evidence fixtures (ordering / uniqueness /
# register fields) plus the lifecycle Review Focus.
# ───────────────────────────────────────────────────────────────────


class SyncFaultEvidenceTests(unittest.TestCase):
    def test_valid_log_accepted(self):
        self.assertTrue(sflt.sync_fault_evidence(sflt.valid_log))

    def test_valid_log_alt_registers_accepted(self):
        self.assertTrue(sflt.sync_fault_evidence(sflt.valid_log_alt_regs))

    def test_the_malformed_sync_fault_logs_are_rejected(self):
        """A log whose armed marker, FAR or EC is wrong must be rejected.

        One subTest per log shape: the ``armed`` marker removed, a FAR
        that is not the fault's own FAR, and an EC that is not the
        fault's own EC.  Each is the recorded-log evidence fixture for
        one field of the sync-fault record.
        """
        cases = [
            ("missing-armed",
             sflt.valid_log.replace("[aarch64-sync-test] armed\n", "")),
            ("wrong-far",
             sflt.valid_log.replace("far=0xffff800000000000",
                                    "far=0xdeadbeef")),
            ("wrong-ec",
             sflt.valid_log.replace("ec=0x25", "ec=0x24")),
        ]
        for name, text in cases:
            with self.subTest(case=name):
                self.assertFalse(sflt.sync_fault_evidence(text))

    def test_duplicate_armed_rejected(self):
        self.assertFalse(sflt.sync_fault_evidence(
            sflt.valid_log + "[aarch64-sync-test] armed\n"))

    def test_armed_after_fatal_rejected(self):
        reordered = (
            sflt.valid_log.replace(
                "[aarch64-sync-test] armed\n[aarch64-sync] FATAL ",
                "[aarch64-sync] FATAL ", 1)
            + "\n[aarch64-sync-test] armed\n")
        self.assertFalse(sflt.sync_fault_evidence(reordered))

    def test_tick_after_fatal_rejected(self):
        self.assertFalse(sflt.sync_fault_evidence(
            sflt.valid_log + "[tick] 1\n"))


class SyncFaultLifecycleTests(SuiteUnitAdapterTests):
    """Review Focus: fatal-then-spontaneous-exit FAILs; runner-owned stop
    after ordered evidence PASSes; an ordinary timeout is never success."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-sf-"))
        fw, img = _stage_inputs(self.tmp)
        self.build = self.tmp / "build"
        self.args = argparse.Namespace(
            qemu="qemu-system-aarch64", firmware=str(fw), image=str(img),
            log_dir=str(self.tmp / "logs"), timeout=5.0)

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, session):
        return sflt.run_case(
            self.args, session_factory=_factory(session),
            build_dir=str(self.build), profile="test")

    def test_runner_owned_stop_after_evidence_passes(self):
        session = FakeSession(text=sflt.valid_log, self_exited=False)
        self.assertEqual(self._run(session), 0)
        self.assertIn("stop", session.calls)
        data = _one_archive(self.build, sflt.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "PASS")
        self.assert_exit_code_matches_status(data, 0)
        self.assert_hash_before_unset(data)
        self.assertTrue(data["stopped_by_runner"])

    def test_spontaneous_exit_after_evidence_fails(self):
        # Evidence is complete, but QEMU exited on its own — weak evidence.
        session = FakeSession(text=sflt.valid_log, self_exited=True)
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, sflt.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)
        self.assertFalse(data["stopped_by_runner"])

    def test_ordinary_timeout_fails(self):
        # No evidence ever arrives; the deadline trips — the exit-1 slot.
        session = FakeSession(text="UEFI: booting OS01\n", matched=False)
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, sflt.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)

    def test_self_exit_during_observation_window_fails(self):
        # QEMU survives the wait but exits inside the post-fatal drain.
        session = FakeSession(text=sflt.valid_log, exit_in_window=True)
        self.assertEqual(self._run(session), 1)

    def test_spawn_error_exits_2_and_archives_error(self):
        # A QEMU that cannot launch is a configuration/environment ERROR
        # (exit 2), not the FAIL/exit-1 slot the archive previously
        # disagreed with.
        session = FakeSession(start_exc=FileNotFoundError("no-such-qemu"))
        self.assertEqual(self._run(session), 2)
        data = _one_archive(self.build, sflt.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "ERROR")
        self.assert_exit_code_matches_status(data, 2)


# ───────────────────────────────────────────────────────────────────
# uefi_smp — DTB/AP acknowledgement and the no-ack degraded path.
# ───────────────────────────────────────────────────────────────────


class UefiSmpEvidenceTests(unittest.TestCase):
    def test_complete_2cpu_log_accepted(self):
        self.assertTrue(smp.acceptance_evidence(
            _ns(expect_no_ack=None), smp.current_log_for_2_cpus, 2))

    def test_no_ack_fail_closed_log_accepted(self):
        self.assertTrue(smp.acceptance_evidence(
            _ns(expect_no_ack=1), smp.current_degraded_log, 2))

    # ── Unified SMP boot: the NO_ACK Fail-Closed evidence pair ───
    FATAL = "[boot-1] FATAL cpu=1 stage=online"
    BOOT3 = "[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1"

    def test_the_broken_two_cpu_and_no_ack_logs_are_rejected(self):
        """A broken two-CPU log, or a broken degraded No-Ack log, is rejected.

        One subTest per broken log: the ordinary two-CPU log with the
        second CPU's acknowledgement removed, the ordinary two-CPU log
        with the spinlock total wrong, the degraded No-Ack log without
        its BOOT3 stop, the degraded No-Ack log without its FATAL line,
        and the degraded No-Ack log whose BOOT3 stop arrives before its
        FATAL line.
        """
        cases = [
            ("missing-second-cpu-ack",
             smp.current_log_for_2_cpus.replace(
                 "[smp] cpu=1 online mpidr=0x1\n", ""),
             None),
            ("wrong-spinlock-total",
             smp.current_log_for_2_cpus.replace(
                 "total=2000000", "total=1999999"),
             None),
            ("no-ack-without-boot3-stop",
             smp.current_degraded_log.replace(self.BOOT3 + "\n", ""),
             1),
            ("no-ack-without-fatal-line",
             smp.current_degraded_log.replace(self.FATAL + "\n", ""),
             1),
            ("no-ack-boot3-before-fatal",
             smp.current_degraded_log.replace(
                 self.FATAL + "\n" + self.BOOT3,
                 self.BOOT3 + "\n" + self.FATAL),
             1),
        ]
        for name, text, expect_no_ack in cases:
            with self.subTest(case=name):
                self.assertFalse(smp.acceptance_evidence(
                    _ns(expect_no_ack=expect_no_ack), text, 2))

    def test_the_stray_and_missing_no_ack_records_are_rejected(self):
        """A degraded No-Ack stream with a stray record is rejected, and so is a normal-mode stream carrying the fault-image-only record.

        One subTest per stream: the banner-only stream, the degraded log
        with a duplicated BOOT3 record, the degraded log carrying the
        retired a64-no-ack runtime-qualification record (its appearance
        anywhere is continuation evidence the Fail-Closed stop must
        never be accompanied by), and the ordinary two-CPU log carrying
        that same fault-image-only record (a normal-mode stream that
        carries it is running the wrong image).
        """
        record = ("[boot-1] a64-no-ack cpu=1 online=1 ipi_ready=1 "
                  "scheduler_ok=0 accepted=0")
        cases = [
            ("no-ack-banner-only", "UEFI: booting OS01\n", 1),
            ("no-ack-duplicate-boot3",
             smp.current_degraded_log + self.BOOT3 + "\n", 1),
            ("no-ack-retired-record",
             smp.current_degraded_log + record + "\n", 1),
            ("normal-mode-rejects-no-ack-record",
             smp.current_log_for_2_cpus + record + "\n", None),
        ]
        for name, text, expect_no_ack in cases:
            with self.subTest(case=name):
                self.assertFalse(smp.acceptance_evidence(
                    _ns(expect_no_ack=expect_no_ack), text, 2))

    def test_no_ack_wrong_field_values_rejected(self):
        for old, new in (
                ("cpu=1 stage=online", "cpu=1 stage=scheduler"),
                ("cpu=1 stage=online", "cpu=2 stage=online"),
                ("component=online", "component=scheduler"),
                ("rc=-110", "rc=0"),
                ("phase=-1", "phase=8")):
            with self.subTest(record=new):
                broken = smp.current_degraded_log.replace(old, new)
                self.assertFalse(smp.acceptance_evidence(
                    _ns(expect_no_ack=1), broken, 2))

    def test_no_ack_truncated_boot3_rejected(self):
        broken = smp.current_degraded_log.replace(
            self.BOOT3, self.BOOT3[: -len(" cpu=1")])
        self.assertFalse(smp.acceptance_evidence(
            _ns(expect_no_ack=1), broken, 2))

    def test_no_ack_any_continuation_rejected(self):
        for extra in ("[spinlock] status=SKIP\n", "SHOOTDOWN-PROBE: OK\n",
                      "[tick] 1\n"):
            with self.subTest(extra=extra):
                self.assertFalse(smp.acceptance_evidence(
                    _ns(expect_no_ack=1),
                    smp.current_degraded_log + extra, 2))


class UefiSmpLifecycleTests(SuiteUnitAdapterTests):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-smp-"))
        self.fw, self.img = _stage_inputs(self.tmp)
        self.build = self.tmp / "build"

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _args(self):
        return _ns(firmware=str(self.fw), image=str(self.img),
                   log_dir=str(self.tmp / "logs"), timeout=5.0, ram_mib=512)

    def test_passing_case_archives_suite_unit(self):
        session = FakeSession(text=smp.current_log_for_2_cpus)
        rc = smp.run_case(self._args(), 2, 1, session_factory=_factory(session),
                          build_dir=str(self.build), profile="test")
        self.assertEqual(rc, 0)
        data = _one_archive(self.build, smp.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "PASS")
        self.assert_exit_code_matches_status(data, 0)
        self.assert_hash_before_unset(data)
        self.assertEqual(data["cpu_count"], 2)

    def test_failing_case_archives_fail(self):
        session = FakeSession(text="UEFI: booting OS01\n", matched=False)
        rc = smp.run_case(self._args(), 2, 1, session_factory=_factory(session),
                          build_dir=str(self.build), profile="test")
        self.assertEqual(rc, 1)
        data = _one_archive(self.build, smp.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)

    def test_spawn_error_exits_2_and_archives_error(self):
        # A QEMU that cannot launch is a configuration/environment ERROR,
        # which the plan puts in the exit-2 slot — not the FAIL/TIMEOUT
        # exit-1 slot the archive previously disagreed with.
        session = FakeSession(start_exc=FileNotFoundError("no-such-qemu"))
        rc = smp.run_case(self._args(), 2, 1, session_factory=_factory(session),
                          build_dir=str(self.build), profile="test")
        self.assertEqual(rc, 2)
        data = _one_archive(self.build, smp.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "ERROR")
        self.assert_exit_code_matches_status(data, 2)

    def test_unavailable_session_exits_2_and_archives_error(self):
        # With ``MachineSession`` unavailable the run must still exit 2 with
        # status ERROR, and the archive directory it created must not be
        # left orphaned without a result.json.
        saved = smp.MachineSession
        smp.MachineSession = None
        try:
            rc = smp.run_case(self._args(), 2, 1, build_dir=str(self.build),
                              profile="test")
        finally:
            smp.MachineSession = saved
        self.assertEqual(rc, 2)
        data = _one_archive(self.build, smp.SUITE)
        self.assertEqual(data["status"], "ERROR")
        self.assert_exit_code_matches_status(data, 2)


# ───────────────────────────────────────────────────────────────────
# gic-spi — PL011 RX -> GIC SPI verdict, and the live socket path.
# ───────────────────────────────────────────────────────────────────


class GicSpiVerdictTests(unittest.TestCase):
    def test_the_spi_verdicts_are_exact(self):
        """Every SPI verdict shape must be exact.

        One subTest per verdict: the armed-then-handled sequence passes,
        the armed-only sequence opens the injection window, the
        handled-only sequence is rejected, and a stream that reports the
        wrong INTID fails.
        """
        wrong = gspi.ARMED_ONLY + "[gic-spi] intid=40 handled count=1\n"
        interleaved = (
            gspi.ARMED_ONLY
            + "[aarch64] ID_AA64MMFR2_EL1.BBM = [gic-spi] intid=33 handled count=1\n0\n"
        )
        cases = [
            ("armed-then-handled", gspi.ARMED_HANDLED, True, "first", "pass"),
            ("interleaved-irq-line", interleaved, True, "first", "pass"),
            ("armed-only", gspi.ARMED_ONLY, False, "all", (None, True)),
            ("handled-only", gspi.HANDLED_ONLY, False, "all", (None, False)),
            ("wrong-intid", wrong, True, "first", "fail"),
        ]
        for name, log, injected, pick, expected in cases:
            with self.subTest(case=name):
                verdict = gspi.spi_verdict(log, injected=injected)
                self.assertEqual(
                    verdict[0] if pick == "first" else verdict, expected)

class _SpiServer(threading.Thread):
    """A tiny AF_UNIX peer that feeds a PL011 marker sequence to the
    harness and records the injected byte."""

    def __init__(self, path):
        super().__init__(daemon=True)
        self.path = path
        self.ready = threading.Event()
        self.injected = bytearray()

    def run(self):
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(self.path)
        server.listen(1)
        self.ready.set()
        conn, _ = server.accept()
        try:
            conn.sendall(gspi.ARMED_ONLY.encode())
            data = conn.recv(8)
            self.injected.extend(data or b"")
            conn.sendall(gspi.HANDLED_ONLY.encode())
            time.sleep(1.5)
        finally:
            conn.close()
            server.close()


class GicSpiLifecycleTests(SuiteUnitAdapterTests):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-gspi-"))
        fw, img = _stage_inputs(self.tmp)
        self.dtb = self.tmp / "qemu-virt.dtb"
        self.dtb.write_bytes(b"dtb")
        self.build = self.tmp / "build"
        self.sock = str(self.tmp / "pl011.sock")
        self.args = argparse.Namespace(
            qemu="qemu-system-aarch64", firmware=str(fw), image=str(img),
            log_dir=str(self.tmp / "logs"), cpus=1, timeout=5.0)

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_armed_and_handled_over_real_socket_passes(self):
        server = _SpiServer(self.sock)
        server.start()
        self.assertTrue(server.ready.wait(5.0))
        session = FakeSession(text="")
        rc = gspi.run_case(
            self.args, str(self.dtb), session_factory=_factory(session),
            build_dir=str(self.build), profile="test", sock_path=self.sock)
        self.assertEqual(rc, 0)
        self.assertEqual(bytes(server.injected), b"G")
        data = _one_archive(self.build, gspi.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "PASS")
        self.assert_exit_code_matches_status(data, 0)
        self.assert_hash_before_unset(data)
        self.assertTrue((Path(data["stdout_log"]).parent / "serial.log").exists())

    def _args(self, timeout):
        return argparse.Namespace(
            qemu="qemu-system-aarch64", firmware=self.args.firmware,
            image=self.args.image, log_dir=self.args.log_dir, cpus=1,
            timeout=timeout)

    def test_dead_qemu_before_bind_is_fail_not_timeout(self):
        # QEMU dies before it ever binds the serial socket.  The base loop's
        # ``proc.poll()`` liveness gate caught this as FAIL; the migrated
        # loop must too — it is a FAIL (exit 1), not the TIMEOUT/exit-2
        # bucket it fell into once ``proc.poll`` was dropped.
        session = FakeSession(text="", exit_in_window=True)
        rc = gspi.run_case(
            self._args(0.5), str(self.dtb), session_factory=_factory(session),
            build_dir=str(self.build), profile="test",
            sock_path=str(self.tmp / "never-bound.sock"))
        self.assertEqual(rc, 1)
        data = _one_archive(self.build, gspi.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)

    def test_ordinary_timeout_exits_1(self):
        # No socket ever appears and QEMU stays alive: the deadline trips.
        # The contract puts TIMEOUT in the exit-1 slot (it was exit 2).
        session = FakeSession(text="")
        rc = gspi.run_case(
            self._args(0.3), str(self.dtb), session_factory=_factory(session),
            build_dir=str(self.build), profile="test",
            sock_path=str(self.tmp / "never-bound.sock"))
        self.assertEqual(rc, 1)
        data = _one_archive(self.build, gspi.SUITE)
        self.assertEqual(data["status"], "TIMEOUT")
        self.assert_exit_code_matches_status(data, 1)


# ───────────────────────────────────────────────────────────────────
# m3-probe — production shootdown probe evidence and lifecycle.
# ───────────────────────────────────────────────────────────────────


class M3ProbeEvidenceTests(unittest.TestCase):
    # Independent wire fixtures: do not derive these from the runner's
    # fixtures, which previously drifted together and hid the mismatch.
    WIRE_START = "SHOOTDOWN-PROBE: START\n"
    WIRE_OK = "SHOOTDOWN-PROBE: OK\n"

    def test_current_wire_line_endings(self):
        for ending in ("\n", "\r\n", "\n\r"):
            with self.subTest(ending=repr(ending)):
                text = (self.WIRE_START + self.WIRE_OK).replace("\n", ending)
                self.assertTrue(m3p.probe_evidence(text))

    def test_current_wire_rejects_invalid_sequences(self):
        good = self.WIRE_START + self.WIRE_OK
        cases = {
            "empty": "",
            "missing start": self.WIRE_OK,
            "missing ok": self.WIRE_START,
            "reversed": self.WIRE_OK + self.WIRE_START,
            "duplicate start": self.WIRE_START + good,
            "duplicate ok": good + self.WIRE_OK,
            "old prefix": good.replace("SHOOTDOWN-PROBE:", "M3-SHOOTDOWN-PROBE:"),
            "near start": good.replace("START", "STARTED"),
            "near ok": good.replace(": OK", ": OKK"),
            "embedded": good.replace("SHOOTDOWN-PROBE:", "noise SHOOTDOWN-PROBE:"),
        }
        for marker in ("FAIL ap-read-B", "SKIP (single-CPU boot)"):
            line = f"SHOOTDOWN-PROBE: {marker}\n"
            cases[f"{marker} before"] = line + good
            cases[f"{marker} after"] = good + line
        for name, text in cases.items():
            with self.subTest(name=name):
                self.assertFalse(m3p.probe_evidence(text))

    def test_valid_log_accepted(self):
        self.assertTrue(m3p.probe_evidence(m3p.valid_log))

    def test_the_invalid_probe_logs_are_rejected(self):
        """A FAIL line, a single-CPU SKIP and an OK before START are rejected.

        One subTest per recorded log: the AP-not-ready FAIL log, the
        single-CPU SKIP log, and the log whose OK arrives before its
        START.
        """
        cases = [
            ("fail-line", m3p.fail_ap_not_ready),
            ("skip-single-cpu", m3p.skip_single_cpu),
            ("ok-before-start", m3p.ok_before_start),
        ]
        for name, text in cases:
            with self.subTest(case=name):
                self.assertFalse(m3p.probe_evidence(text))

class M3ProbeProducerTests(unittest.TestCase):
    """Feed logs from the compiled production probe body to the parser."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="os01-probe-wire-")
        cls.addClassCleanup(cls.tmp.cleanup)
        root = Path(cls.tmp.name)
        wrapper = root / "probe.c"
        # Reuse the existing MMU/IPI mocks, but execute the real inline
        # producer rather than copying its marker strings into Python.
        fixture = ROOT / "hosttests/cases/test_vmm_standalone_suite.c"
        wrapper.write_text(
            '#define main probe_fixture_main\n'
            f'#include "{fixture}"\n'
            '#undef main\n'
            'int main(int argc, char **argv) {\n'
            '  (void)probe_fixture_main;\n'
            '  if (argc > 1) test_ap_read_B_stale_fails();\n'
            '  else test_happy_path_two_cpus();\n'
            '  printf("%s", mock_log);\n'
            '  return __test_stats.failed ? 1 : 0;\n'
            '}\n'
        )
        cls.binary = root / "probe"
        command = ['clang', '-Wno-macro-redefined',
                   f'-DOS01_KERNEL_SRC="{ROOT}"',
                   '-I', str(ROOT / 'hosttests/include'),
                   '-I', str(ROOT / 'kernel/include'),
                   '-I', str(ROOT / 'shared/include'),
                   '-I', str(ROOT / 'hosttests/mock/page_table_aarch64_include'),
                   '-I', str(ROOT / 'libc/include'),
                   str(wrapper), '-o', str(cls.binary)]
        result = subprocess.run(command, text=True, capture_output=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def log(self, *args):
        result = subprocess.run([str(self.binary), *args], text=True,
                                capture_output=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_production_success_log_accepted(self):
        self.assertTrue(m3p.probe_evidence(self.log()))

    def test_production_failure_invalidates_success(self):
        # Remove the failing run's START so rejection cannot be caused
        # merely by two STARTs; it must recognize the producer's FAIL.
        failure = '\n'.join(line for line in self.log('fail').splitlines()
                            if not line.endswith(': START'))
        self.assertIn('SHOOTDOWN-PROBE: FAIL ap-read-B', failure)
        self.assertFalse(m3p.probe_evidence(self.log() + failure))


class M3ProbeLifecycleTests(SuiteUnitAdapterTests):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-m3-"))
        fw, img = _stage_inputs(self.tmp)
        self.build = self.tmp / "build"
        self.args = argparse.Namespace(
            qemu="qemu-system-aarch64", firmware=str(fw), image=str(img),
            log_dir=str(self.tmp / "logs"), timeout=5.0, diagnostic_dtb=None)

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, session):
        return m3p.run_case(
            self.args, session_factory=_factory(session),
            build_dir=str(self.build), profile="test")

    def test_probe_ok_archives_suite_unit_pass(self):
        session = FakeSession(text=m3p.valid_log)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, m3p.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "PASS")
        self.assert_exit_code_matches_status(data, 0)
        self.assert_hash_before_unset(data)

    def test_missing_ok_times_out(self):
        session = FakeSession(text="UEFI: booting OS01\n", matched=False)
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, m3p.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)

    def test_spawn_error_exits_2_and_archives_error(self):
        # A QEMU that cannot launch is a configuration/environment ERROR
        # (exit 2), not the FAIL/exit-1 slot the archive previously
        # disagreed with.
        session = FakeSession(start_exc=FileNotFoundError("no-such-qemu"))
        self.assertEqual(self._run(session), 2)
        data = _one_archive(self.build, m3p.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "ERROR")
        self.assert_exit_code_matches_status(data, 2)


# ───────────────────────────────────────────────────────────────────
# M1 — runtime direct-map evidence and the expected-failure adapter.
# ───────────────────────────────────────────────────────────────────


class M1EvidenceTests(unittest.TestCase):
    def test_normal_and_selftest_fixtures_accepted(self):
        for cpus in (1, 2, 4):
            self.assertTrue(
                m1ev.m1_evidence_ok(m1ev._fixture(cpus), cpus, False, 512))
            self.assertTrue(
                m1ev.m1_evidence_ok(m1ev._fixture(cpus, selftest=True),
                                    cpus, True, 512))

    def test_ram_exhaustion_negative_adapter_rules(self):
        # The negative adapter requires the evidence signature AND
        # stayed_alive; a QEMU that did not stay alive must not pass.
        self.assertTrue(m1ev.m1_failure_evidence_ok(
            "M1 FATAL reason=arena-exhaust\n", "arena-exhaust", 1, True))
        self.assertFalse(m1ev.m1_failure_evidence_ok(
            "M1 FATAL reason=arena-exhaust\n", "arena-exhaust", 1, False))
        # The wrong variant must not be accepted by the adapter.
        self.assertFalse(m1ev.m1_failure_evidence_ok(
            "M1 FATAL reason=arena-exhaust\n", "table-exhaust", 1, True))

    def test_arena_exhaust_evidence_matches_kernel(self):
        # Verbatim output captured from a CI run (run 49005681025, 2026-12-12
        # full-matrix aarch64 job, AArch64 M1 RAM-exhaustion MODEs /
        # arena-exhaust variant).  If the kernel FATAL text drifts, this
        # fails locally instead of in the schedule job.  Update
        # allowed_diagnostics in qemutests/aarch64_m1_evidence.py AND
        # this fixture together.  The kernel prints its addresses with a
        # plain "%lx" (no "0x" prefix) — the fixture keeps that shape.
        kernel_text = (
            "UEFI firmware (version  built at 14:28:13 on Dec 12 2026)\n"
            "BdsDxe: loading Boot0002 \"UEFI Misc Device\" "
            "from VenHw(837DCA9E-E874-4D82-B29A-23FE0E23D1E2,003E000A00000000)\n"
            "BdsDxe: starting Boot0002 \"UEFI Misc Device\" "
            "from VenHw(837DCA9E-E874-4D82-B29A-23FE0E23D1E2,003E000A00000000)\n"
            "UEFI-A64: layout entry=40080000 context=45d6d000 size=216\n"
            "[cpu] MIDR_EL1 = 410fd034 (arch=f)\n"
            "[boot] early device window base=8000000 end=9200000\n"
            "UEFI-A64: RAM ranges=3 pages2m=235 bytes=492830720\n"
            "M1 FATAL reason=arena-exhaust\n"
            "[smp] FATAL: aarch64 M1 arena preflight failed\n"
            "[smp] FATAL: arena need=20 MiB (metadata + slab_meta + 8 * 2 MiB + "
            "table pool, 2 MiB-aligned)\n"
            "[smp] FATAL: no RAM in [40200000, 80000000) window\n"
            "[smp] FATAL: aarch64 M1 arena preflight failed\n"
        )
        self.assertTrue(
            m1ev.m1_failure_evidence_ok(
                kernel_text, "arena-exhaust", 1, stayed_alive=True),
            "kernel FATAL output for arena-exhaust must be accepted "
            "(regex drift between kernel/.../early_arena.c and "
            "aarch64_m1_evidence.py)",
        )
        # stayed_alive=False still rejects, even with the full kernel text.
        self.assertFalse(m1ev.m1_failure_evidence_ok(
            kernel_text, "arena-exhaust", 1, stayed_alive=False))

    def test_ap_bad_root_evidence_matches_kernel(self):
        # Verbatim output captured from a local run of the M1 ap-bad-root
        # variant (2026-12-13, aarch64-clang profile).  The AP is started
        # with a deliberately broken runtime root: the AP's own root
        # verify fails, it never publishes its boot ACK, and the BSP stops
        # Fail-Closed at the online stage (spec 2026-11-19 §4.2.3 — no
        # degraded continuation).  If the kernel text drifts, this fails
        # locally instead of in the schedule job.  Update the ap-bad-root
        # branch in qemutests/aarch64_m1_evidence.py AND this fixture
        # together.
        kernel_text = (
            "M1 PRUNE PASS pa=200000 before=valid after=fault\n"
            "M1 CLEANUP PASS slot=256\n"
            "M1 EDGE PASS zone=0 first=41800000 last=43e00000\n"
            "M1 EDGE PASS zone=1 first=44200000 last=45a00000\n"
            "M1 EDGE PASS zone=2 first=48000000 last=5fc00000\n"
            "M1 WALK PASS frames=235\n"
            "M1 SELFTEST PASS\n"
            "M1 ZONE id=0 start=40200000 end=44000000 frames=31\n"
            "M1 ZONE id=1 start=44200000 end=45c00000 frames=13\n"
            "M1 ZONE id=2 start=48000000 end=5fe00000 frames=191\n"
            "M1 COVERAGE id=0 start=40200000 end=44000000\n"
            "M1 COVERAGE id=1 start=44200000 end=45c00000\n"
            "M1 COVERAGE id=2 start=48000000 end=5fe00000\n"
            "M1 BSP PASS root=41400000 ranges=3\n"
            "M1 PROBE PASS pa=41800000\n"
            "[smp] topology source=uefi-dtb cpus=2\n"
            "[smp-test] no_ack_cpu=1\n"
            "M1 AP FAIL cpu=1\n"
            "[smp] cpu=0 online mpidr=0x0\n"
            "[smp] cpu=1 reason=online-timeout\n"
            "[boot-1] FATAL cpu=1 stage=online\n"
            "[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1\n"
        )
        self.assertTrue(
            m1ev.m1_failure_evidence_ok(
                kernel_text, "ap-bad-root", 2, stayed_alive=True),
            "kernel output for ap-bad-root must be accepted (regex drift "
            "between the SMP Fail-Closed stop and aarch64_m1_evidence.py)",
        )
        # stayed_alive=False still rejects, even with the full kernel text.
        self.assertFalse(m1ev.m1_failure_evidence_ok(
            kernel_text, "ap-bad-root", 2, stayed_alive=False))


class M1ExpectedFailureLifecycleTests(SuiteUnitAdapterTests):
    """``run_expected_failure`` is the expected-fatal adapter: PASS only
    while QEMU stays alive after the failure signature."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-m1ef-"))
        fw, img = _stage_inputs(self.tmp)
        self.dtb = self.tmp / "qemu-virt.dtb"
        self.dtb.write_bytes(b"dtb")
        self.build = self.tmp / "build"
        self.args = argparse.Namespace(
            qemu="qemu-system-aarch64", firmware=str(fw), image=str(img),
            log_dir=str(self.tmp / "logs"), timeout=5.0,
            variant="arena-exhaust", diagnostic_dtb=str(self.dtb))

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, session):
        return m1m.run_expected_failure(
            self.args, session_factory=_factory(session),
            build_dir=str(self.build), profile="test")

    def test_stayed_alive_after_evidence_passes(self):
        session = FakeSession(text="M1 FATAL reason=arena-exhaust\n")
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, m1m.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "PASS")
        self.assert_exit_code_matches_status(data, 0)
        self.assert_hash_before_unset(data)

    def test_exit_before_acceptance_fails(self):
        session = FakeSession(text="M1 FATAL reason=arena-exhaust\n",
                              exit_in_window=True)
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, m1m.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assert_exit_code_matches_status(data, 1)

    def test_spawn_error_exits_2_and_archives_error(self):
        # A QEMU that cannot launch is a configuration/environment ERROR
        # (exit 2), not the FAIL/exit-1 slot the archive previously
        # disagreed with.
        session = FakeSession(start_exc=FileNotFoundError("no-such-qemu"))
        self.assertEqual(self._run(session), 2)
        data = _one_archive(self.build, m1m.SUITE)
        self.assert_suite_unit(data)
        self.assertEqual(data["status"], "ERROR")
        self.assert_exit_code_matches_status(data, 2)


class M1ExitCodeFoldTests(unittest.TestCase):
    """The m1 runner folds its child processes' exit codes; a
    configuration/environment ERROR (2) must survive the fold instead of
    collapsing to a plain FAIL (1)."""

    def test_normalize_child_return_code(self):
        self.assertEqual(m1m._normalize_rc(0), 0)
        self.assertEqual(m1m._normalize_rc(1), 1)
        self.assertEqual(m1m._normalize_rc(2), 2)
        # A signal-killed child is a failure, never a PASS.
        self.assertEqual(m1m._normalize_rc(-9), 1)

    def test_aggregate_case_codes(self):
        self.assertEqual(m1m._aggregate_exit_codes([0, 0]), 0)
        self.assertEqual(m1m._aggregate_exit_codes([0, 1]), 1)
        self.assertEqual(m1m._aggregate_exit_codes([0, 2]), 2)
        self.assertEqual(m1m._aggregate_exit_codes([1, 2]), 2)


# ───────────────────────────────────────────────────────────────────
# Exit-code contract through the real script entry (Ruling 7):
# 0=PASS, 1=FAIL/TIMEOUT, 2=configuration/environment ERROR.
# ───────────────────────────────────────────────────────────────────


class RunnerExitCodeScriptTests(SuiteUnitAdapterTests):
    """The plan's global exit-code contract through the **real script
    entry** (Ruling 7).  A missing QEMU binary is a configuration ERROR,
    so every script must exit 2 *and* archive ``status="ERROR"`` — the two
    signals must tell the same story (never exit 1 while archiving ERROR,
    or exit 2 while archiving FAIL).

    The fixture uses a bogus ``--qemu`` so ``ProcessSession.start()``
    raises ``FileNotFoundError`` through the production code path."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-exit-"))
        self.fw, self.img = _stage_inputs(self.tmp)
        self.build = self.tmp / "build"
        self.log = self.tmp / "logs"
        self.dtb = self.tmp / "qemu-virt.dtb"
        self.dtb.write_bytes(b"dtb")
        self.qemu = str(self.tmp / "no-such-qemu")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _env_error(self, script, suite, extra):
        proc = subprocess.run(
            [sys.executable, "-I", f"qemutests/{script}",
             "--firmware", str(self.fw), "--image", str(self.img),
             "--qemu", self.qemu, "--log-dir", str(self.log),
             "--build-dir", str(self.build), "--profile", "test", *extra],
            cwd=str(ROOT), capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(
            proc.returncode, 2,
            f"{script} must exit 2 on a missing QEMU\n{proc.stdout}\n{proc.stderr}")
        data = _one_archive(self.build, suite)
        self.assert_suite_unit(data)
        self.assert_exit_code_matches_status(data, 2)

    def test_the_scripts_exit_2_on_a_missing_qemu(self):
        """Each script must exit 2 and archive status=ERROR on a missing QEMU.

        One subTest per script entry: the uefi_smp, the sync_fault and
        the m3_probe script.  The fixture uses a bogus ``--qemu`` so
        ``ProcessSession.start()`` raises ``FileNotFoundError`` through
        the production code path.
        """
        cases = [
            ("uefi-smp", "aarch64_uefi_smp.py", smp.SUITE,
             ["--cpus", "1", "--repeat", "1", "--timeout", "5"]),
            ("sync-fault", "aarch64_sync_fault.py", sflt.SUITE,
             ["--timeout", "5"]),
            ("m3-probe", "aarch64_m3_probe.py", m3p.SUITE,
             ["--timeout", "5"]),
        ]
        for name, script, suite, extra in cases:
            with self.subTest(case=name):
                self._env_error(script, suite, extra)

    def test_gic_spi_missing_qemu_exits_2(self):
        self._env_error("aarch64_gic_spi.py", gspi.SUITE,
                        ["--cpus", "1", "--timeout", "5",
                         "--diagnostic-dtb", str(self.dtb)])

    def test_m1_matrix_missing_qemu_exits_2(self):
        # ``--variant`` takes the m1 expected-failure path; an explicit
        # ``--diagnostic-dtb`` skips DTB generation (which needs QEMU), so
        # the missing QEMU surfaces as the session launch error.
        self._env_error("aarch64_m1_matrix.py", m1m.SUITE,
                        ["--variant", "arena-exhaust", "--timeout", "5",
                         "--diagnostic-dtb", str(self.dtb)])
        # The m1 matrix writes a *second* signal, ``metadata.json``.  On the
        # environment-error path it must record ``ERROR`` too — it used to
        # say ``FAIL`` while ``result.json`` said ``ERROR``/exit 2, the exact
        # "two signals disagree" class this framework removes.
        data = _one_archive(self.build, m1m.SUITE)
        meta = _one_metadata(self.build, m1m.SUITE)
        self.assertEqual(meta["result"], "ERROR")
        self.assertEqual(meta["result"], data["status"])

    def test_uefi_smp_aggregates_case_codes(self):
        # Multi-case runs fold to the plan's contract: 0 all-pass, 2 if any
        # case was a configuration/environment ERROR, else 1.
        self.assertEqual(smp._aggregate_exit_codes([0, 0]), 0)
        self.assertEqual(smp._aggregate_exit_codes([0, 1]), 1)
        self.assertEqual(smp._aggregate_exit_codes([0, 2]), 2)
        self.assertEqual(smp._aggregate_exit_codes([1, 2]), 2)


# ───────────────────────────────────────────────────────────────────
# Ruling 7 — production entry mode (script invocation).
# ───────────────────────────────────────────────────────────────────


class ScriptModeTests(unittest.TestCase):
    """``mk/components/run.mk`` invokes these scripts as *scripts*
    (``python3 qemutests/<x>.py``), where ``sys.path[0]`` is the script's
    own directory, not the repo root.  Module-mode imports hide that
    class of breakage (Task 5's Critical defect), so these fixtures run
    the real script entry and rebuild ``sys.path`` to script-mode shape."""

    _SELF_TEST_SCRIPTS = ("aarch64_uefi_smp.py", "aarch64_gic_spi.py",
                          "aarch64_sync_fault.py", "aarch64_m3_probe.py",
                          "aarch64_scheduler.py", "aarch64_boot_logo.py")
    _ALL_SCRIPTS = ("aarch64_uefi_smp.py", "aarch64_gic_spi.py",
                    "aarch64_sync_fault.py", "aarch64_m3_probe.py",
                    "aarch64_m1_matrix.py", "aarch64_scheduler.py",
                    "aarch64_boot_logo.py")

    _PROBE = r"""
import importlib.util, os, sys
target = os.path.abspath(sys.argv[1])
qdir = os.path.dirname(target)
root = os.path.dirname(qdir)
sys.path = [p for p in sys.path if os.path.abspath(p or os.getcwd()) != root]
sys.path.insert(0, qdir)
name = "script_mode_probe_" + os.path.splitext(os.path.basename(target))[0]
spec = importlib.util.spec_from_file_location(name, target)
mod = importlib.util.module_from_spec(spec)
sys.modules[name] = mod
spec.loader.exec_module(mod)
import qemutests.harness.machine as _m
import qemutests.harness.result as _r
assert _m.MachineSession is not None, "harness MachineSession unavailable"
assert _r.RunArchive is not None, "harness RunArchive unavailable"
assert getattr(mod, "MachineSession", None) is not None, "module MachineSession is None"
assert getattr(mod, "RunArchive", None) is not None, "module RunArchive is None"
print("SCRIPT_MODE_OK", os.path.basename(target))
"""

    def test_self_tests_pass_in_script_mode(self):
        for script in self._SELF_TEST_SCRIPTS:
            with self.subTest(script=script):
                proc = subprocess.run(
                    [sys.executable, "-I", f"qemutests/{script}", "--self-test"],
                    cwd=str(ROOT), capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(
                    proc.returncode, 0,
                    f"{script} --self-test failed\n{proc.stdout}\n{proc.stderr}")

    def test_scripts_resolve_harness_in_script_mode(self):
        for script in self._ALL_SCRIPTS:
            with self.subTest(script=script):
                proc = subprocess.run(
                    [sys.executable, "-I", "-c", self._PROBE,
                     str(ROOT / "qemutests" / script)],
                    cwd=str(ROOT), capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(
                    proc.returncode, 0,
                    f"{script} script-mode probe failed\n{proc.stdout}\n{proc.stderr}")
                self.assertIn("SCRIPT_MODE_OK", proc.stdout)


# ───────────────────────────────────────────────────────────────────
# MODE=sched strict evidence parser (aarch64 EL1 scheduler plan,
# Phase 5 Task 2).  The fixtures below are synthetic protocol-v1 traces
# in the same style as ``valid_log`` / ``valid_log_alt_regs`` in the
# sync-fault module: the wire shape mirrors the kernel exactly (the
# case body prints its ``[sched-evidence]`` record, THEN
# ``selftest_record_late`` prints BEGIN and the terminal).
# ───────────────────────────────────────────────────────────────────


def _sched_wire_log(cpus: int = 1) -> str:
    """A complete, correct 14-case scheduler trace at ``cpus`` CPUs."""
    ids = list(asched.EXPECTED_IDS)
    evidence = {
        "aarch64_sched_yield":
            "a_yields=10000 b_yields=10000 switches=20003",
        "aarch64_sched_regs":
            "reg_fail=0 stack_fail=0 sp_fail=0",
        "aarch64_sched_entry":
            "entries=1 arg_ok=1 pre_c_sp_ok=1 irq_enabled=1 current_ok=1",
        "aarch64_sched_irq":
            "on_switch=1 off_switch=1 on_noswitch=1 off_noswitch=1",
        "aarch64_sched_blocker":
            "already=1 explicit=1 pre_switch=1 scan=1 duplicate_enqueue=0",
        "aarch64_sched_reclaim":
            "created=1000 stack_live=0 thread_live=0 fpu_live=0 "
            "next_stack=1 list_delta=0 rq_delta=0",
        "aarch64_sched_idle":
            "idle_in_tree=0 idle_observed=1 wake_ticks=0",
        "aarch64_sched_timer":
            "tick_delta=4 irq_frame_ok=1 nested_schedule=0 irq_switches=0",
    }
    lines = ["[smp] topology source=uefi-dtb cpus=%d" % cpus]
    lines.append("[TEST] START v=1 suite=kernel-selftest expected=16")
    lines += [f"[TEST] SELECT {cid} required=1" for cid in asched.EXPECTED_SELECT_IDS]
    for cid in ids:
        lines.append("[selftest] %s... " % cid)
        if cid.startswith("aarch64_sched_"):
            if cid == "aarch64_sched_ap":
                for cpu in range(1, cpus):
                    lines.append(
                        "[sched-evidence] id=aarch64_sched_ap cpu=%d "
                        "scheduler_ok=1 nr_running=0 work_ok=1" % cpu)
                lines.append("[sched-evidence] id=aarch64_sched_ap "
                             "cpu_count=%d cpu0_only=1 default_cpu0=1 "
                             "pinned_ap_ok=1" % cpus)
            else:
                lines.append("[sched-evidence] id=%s %s"
                             % (cid, evidence[cid]))
        lines.append(f"[TEST] BEGIN {cid}")
        lines.append(f"[TEST] PASS {cid}")
    lines.append("[TEST] END suite=kernel-selftest total=16 passed=16 "
                 "failed=0 skipped=0")
    return "\n".join(lines) + "\n"


class SchedulerEvidenceParserTests(unittest.TestCase):
    """Spec §10.1 item 5 / §10.2: the strict per-case evidence parser."""

    def setUp(self):
        self.log = _sched_wire_log(cpus=2)

    def _ok(self, text, cpus=2):
        ok, errors = asched.parse_sched_evidence(text, cpus=cpus)
        return ok, errors

    def test_complete_trace_accepted_at_each_cpu_count(self):
        for cpus in (1, 2, 4, 8):
            with self.subTest(cpus=cpus):
                ok, errors = self._ok(_sched_wire_log(cpus=cpus), cpus=cpus)
                self.assertTrue(ok, errors)


    def test_missing_expected_case_rejected(self):
        text = self.log.replace(
            "[sched-evidence] id=aarch64_sched_regs reg_fail=0 "
            "stack_fail=0 sp_fail=0\n[TEST] BEGIN aarch64_sched_regs\n"
            "[TEST] PASS aarch64_sched_regs\n", "")
        text = text.replace("[TEST] SELECT aarch64_sched_regs required=1\n",
                            "").replace("expected=16", "expected=15")
        text = text.replace("total=16 passed=16", "total=15 passed=15")
        ok, errors = self._ok(text)
        self.assertFalse(ok, "a missing case must fail")

    def test_the_duplicated_and_empty_traces_are_rejected(self):
        """A duplicated terminal, an empty trace and a late fatal are rejected.

        One subTest per broken trace: the trace with the yield case's
        terminal duplicated, the empty trace (a timeout with no evidence
        at all), and the trace with a fatal arriving after the END.
        """
        cases = [
            ("duplicated-case",
             self.log + "[TEST] PASS aarch64_sched_yield\n",
             "a duplicated terminal must fail"),
            ("empty-trace", "", "timeout with no evidence must fail"),
            ("fatal-after-end",
             self.log + "[aarch64] context fatal code=9 sp=0x1 base=0x2 "
                       "top=0x3\n",
             "a fatal arriving after END must fail"),
        ]
        for name, text, message in cases:
            with self.subTest(case=name):
                ok, errors = self._ok(text, cpus=2)
                self.assertFalse(ok, message)

    def test_the_duplicate_and_late_records_are_rejected(self):
        """A duplicated evidence record, a coordinator ERROR and a fatal are rejected.

        One subTest per broken trace: the trace whose yield case carries
        its evidence record twice, the trace whose END is preceded by a
        coordinator ERROR diagnostic, the trace whose END is preceded by
        a PANIC, and the trace whose AP case is preceded by an unknown
        evidence record.
        """
        dup = ("[sched-evidence] id=aarch64_sched_yield "
               "a_yields=10000 b_yields=10000 switches=1\n")
        cases = [
            ("duplicate-evidence-record",
             self.log.replace("[TEST] BEGIN aarch64_sched_yield\n",
                              dup + "[TEST] BEGIN aarch64_sched_yield\n"),
             "a duplicated evidence record must fail"),
            ("coordinator-error",
             self.log.replace("[TEST] END",
                              "[selftest] ERROR: duplicate late record\n"
                              "[TEST] END"),
             "coordinator ERROR diagnostics must fail"),
            ("fatal-anywhere",
             self.log.replace("[TEST] END", "PANIC: kernel bug\n[TEST] END"),
             None),
            ("unknown-late-record",
             self.log.replace(
                 "[TEST] BEGIN aarch64_sched_ap\n",
                 "[sched-evidence] id=aarch64_sched_bogus x=1\n"
                 "[TEST] BEGIN aarch64_sched_ap\n"),
             None),
        ]
        for name, text, message in cases:
            with self.subTest(case=name):
                ok, errors = self._ok(text, cpus=2)
                self.assertFalse(ok, message)

    def test_reordered_select_rejected(self):
        ids = list(asched.EXPECTED_IDS)
        a, b = ids[5], ids[6]
        text = self.log.replace(f"[TEST] SELECT {a} required=1\n", "@@A@@") \
                       .replace(f"[TEST] SELECT {b} required=1\n",
                                f"[TEST] SELECT {a} required=1\n") \
                       .replace("@@A@@", f"[TEST] SELECT {b} required=1\n")
        ok, errors = self._ok(text)
        self.assertFalse(ok, "SELECT order must match the manifest")

    def test_swapped_complete_case_blocks_rejected(self):
        ids = list(asched.EXPECTED_IDS)
        a, b = asched.LATE_IDS[1], asched.LATE_IDS[2]   # regs <-> entry (late cases)
        block_a = ("[sched-evidence] id=%s %s\n[TEST] BEGIN %s\n"
                   "[TEST] PASS %s\n")
        ev = {a: "reg_fail=0 stack_fail=0 sp_fail=0",
              b: "entries=1 arg_ok=1 pre_c_sp_ok=1 irq_enabled=1 current_ok=1"}
        ta = block_a % (a, ev[a], a, a)
        tb = block_a % (b, ev[b], b, b)
        self.assertIn(ta, self.log)
        self.assertIn(tb, self.log)
        text = self.log.replace(ta, "@@A@@").replace(tb, ta).replace("@@A@@", tb)
        ok, errors = self._ok(text)
        self.assertFalse(ok, "swapped complete case blocks must fail")

    def test_reduced_self_consistent_manifest_rejected(self):
        """13/13 with a coherent END is still wrong: the manifest is 14."""
        ids = list(asched.EXPECTED_IDS)
        dropped = ids[-1]
        text = self.log.replace(f"[TEST] SELECT {dropped} required=1\n", "")
        for line in list(text.splitlines()):
            if dropped in line and "[TEST]" in line:
                text = text.replace(line + "\n", "")
        text = text.replace(
            "[sched-evidence] id=aarch64_sched_ap cpu_count=2 cpu0_only=1 "
            "default_cpu0=1 pinned_ap_ok=1\n",
            "").replace(
            "[sched-evidence] id=aarch64_sched_ap cpu=1 scheduler_ok=1 "
            "nr_running=0 work_ok=1\n", "")
        text = text.replace("expected=16", "expected=15")
        text = text.replace("total=16 passed=16", "total=15 passed=15")
        ok, errors = self._ok(text)
        self.assertFalse(ok, errors or "a reduced manifest must fail")

    def test_the_failed_skipped_and_duplicated_cases_are_rejected(self):
        """A FAIL record, a SKIP record and a duplicated AP record are rejected.

        One subTest per broken trace: the trace whose blocker case
        reports FAIL, the structurally valid trace whose early case
        reports FAIL (Even a self-consistent early-case FAIL is a
        failure (§10.2).), the trace whose timer case reports SKIP, and
        the two-CPU trace whose AP observation is duplicated.
        """
        failed = self.log.replace(
            "[TEST] PASS aarch64_sched_blocker\n",
            "[TEST] FAIL aarch64_sched_blocker reason=rc_-1\n")
        failed = failed.replace("total=16 passed=16", "total=16 passed=15")
        failed = failed.replace("failed=0 skipped=0", "failed=1 skipped=0")
        early = self.log.replace(
            "[TEST] PASS slab_alloc_free\n",
            "[TEST] FAIL slab_alloc_free reason=rc_-1\n")
        early = early.replace("total=16 passed=16", "total=16 passed=15")
        early = early.replace("failed=0 skipped=0", "failed=1 skipped=0")
        skipped = self.log.replace(
            "[TEST] PASS aarch64_sched_timer\n",
            "[TEST] SKIP aarch64_sched_timer reason=1-cpu-shootdown\n")
        skipped = skipped.replace("total=16 passed=16", "total=16 passed=15")
        skipped = skipped.replace("failed=0 skipped=0", "failed=0 skipped=1")
        dup = ("[sched-evidence] id=aarch64_sched_ap cpu=1 scheduler_ok=1 "
               "nr_running=0 work_ok=1\n")
        duplicated = self.log.replace("cpu_count=2", dup + "cpu_count=2")
        cases = [
            ("fail-record", failed, "a FAIL record must fail"),
            ("structurally-valid-early-fail", early, None),
            ("skip-record", skipped, "a scheduler-case SKIP must fail"),
            ("ap-duplicate-cpu", duplicated, "duplicate AP cpu ids must fail"),
        ]
        for name, text, message in cases:
            with self.subTest(case=name):
                ok, errors = self._ok(text, cpus=2)
                self.assertFalse(ok, message)

    def test_the_malformed_scheduler_traces_are_rejected(self):
        """A truncated trace, a wrong total and a wrong or missing field are rejected.

        One subTest per broken trace: the trace without its END record,
        the trace whose END totals fewer than expected, the trace whose
        reclaim record lost its frozen ``next_stack`` field (the spec:
        the observation must be present), the trace without the per-case
        timer record, the trace with a duplicated field inside one
        record, the trace whose AP ``cpu_count`` does not match the QEMU
        ``-smp`` value, the two-CPU trace without its one AP observation,
        and the trace whose AP ``cpu_count`` is zero.
        """
        cases = [
            ("trace-without-end",
             self.log.replace(
                 "[TEST] END suite=kernel-selftest total=16 passed=16 "
                 "failed=0 skipped=0\n", ""),
             "a crashed/truncated trace must fail"),
            ("partial-pass-totals",
             self.log.replace("total=16 passed=16", "total=16 passed=15"),
             "END totals fewer than expected must fail"),
            ("missing-evidence-field",
             self.log.replace(
                 "[sched-evidence] id=aarch64_sched_reclaim created=1000 "
                 "stack_live=0 thread_live=0 fpu_live=0 next_stack=1 "
                 "list_delta=0 rq_delta=0",
                 "[sched-evidence] id=aarch64_sched_reclaim created=1000 "
                 "stack_live=0 thread_live=0 fpu_live=0 list_delta=0 rq_delta=0"),
             "a missing frozen field must fail"),
            ("missing-timer-record",
             self.log.replace(
                 "[sched-evidence] id=aarch64_sched_timer tick_delta=4 "
                 "irq_frame_ok=1 nested_schedule=0 irq_switches=0\n", ""),
             "a missing per-case record must fail"),
            ("duplicate-field-in-record",
             self.log.replace("switches=20003", "switches=20003 switches=1"),
             "duplicate fields in one record must fail"),
            ("ap-cpu-count-mismatch",
             self.log.replace("cpu_count=2", "cpu_count=4"),
             "cpu_count must match the QEMU -smp value"),
            ("ap-observation-count-mismatch",
             self.log.replace(
                 "[sched-evidence] id=aarch64_sched_ap cpu=1 scheduler_ok=1 "
                 "nr_running=0 work_ok=1\n", ""),
             "cpus=2 requires exactly one AP observation"),
            ("ap-zero-cpu-count",
             self.log.replace("cpu_count=2", "cpu_count=0"),
             None),
        ]
        for name, text, message in cases:
            with self.subTest(case=name):
                ok, errors = self._ok(text, cpus=2)
                self.assertFalse(ok, message)

    def test_extra_end_rejected(self):
        ok, errors = self._ok(self.log + self.log.splitlines()[-1] + "\n")
        self.assertFalse(ok, "a second END must fail")

    def test_predicate_violations_rejected(self):
        mutations = (
            ("a_yields=10000", "a_yields=9999"),
            ("b_yields=10000", "b_yields=0"),
            ("switches=20003", "switches=0"),
            ("reg_fail=0", "reg_fail=1"),
            ("entries=1", "entries=2"),
            ("arg_ok=1", "arg_ok=0"),
            ("pre_c_sp_ok=1", "pre_c_sp_ok=0"),
            ("irq_enabled=1", "irq_enabled=0"),
            ("current_ok=1", "current_ok=0"),
            ("on_switch=1", "on_switch=0"),
            ("off_noswitch=1", "off_noswitch=0"),
            ("already=1", "already=0"),
            ("scan=1", "scan=0"),
            ("duplicate_enqueue=0", "duplicate_enqueue=1"),
            ("created=1000", "created=999"),
            ("stack_live=0", "stack_live=1"),
            ("thread_live=0", "thread_live=2"),
            ("fpu_live=0", "fpu_live=7"),
            ("next_stack=1", "next_stack=0"),
            ("list_delta=0", "list_delta=3"),
            ("rq_delta=0", "rq_delta=1"),
            ("idle_in_tree=0", "idle_in_tree=1"),
            ("idle_observed=1", "idle_observed=0"),
            ("wake_ticks=0", "wake_ticks=11"),
            ("tick_delta=4", "tick_delta=2"),
            ("irq_frame_ok=1", "irq_frame_ok=0"),
            ("nested_schedule=0", "nested_schedule=1"),
            ("irq_switches=0", "irq_switches=2"),
        )
        for old, new in mutations:
            with self.subTest(mutation=new):
                self.assertIn(old, self.log)
                ok, errors = self._ok(self.log.replace(old, new))
                self.assertFalse(ok, errors or f"{new} must fail")

    def test_single_cpu_has_zero_ap_lines(self):
        ok, errors = self._ok(_sched_wire_log(cpus=1), cpus=1)
        self.assertTrue(ok, errors)
        bad = _sched_wire_log(cpus=1).replace(
            "cpu_count=1",
            "cpu=3 scheduler_ok=0 nr_running=0 work_ok=1\n"
            "[sched-evidence] id=aarch64_sched_ap cpu_count=1")
        ok, errors = self._ok(bad, cpus=1)
        self.assertFalse(ok, "an AP line at one CPU must fail")

    def test_evidence_after_terminal_rejected(self):
        text = self.log.replace(
            "[TEST] PASS aarch64_sched_yield\n",
            "[TEST] PASS aarch64_sched_yield\n")  # anchor
        late = ("[sched-evidence] id=aarch64_sched_yield a_yields=10000 "
                "b_yields=10000 switches=1\n")
        text = text.replace(
            "[TEST] BEGIN aarch64_sched_regs\n",
            late + "[TEST] BEGIN aarch64_sched_regs\n")
        ok, errors = self._ok(text)
        self.assertFalse(ok, "an evidence record after its terminal must fail")


class SchedulerRunnerLifecycleTests(unittest.TestCase):
    """A valid trace is insufficient if QEMU exits before the drain ends."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-sched-life-"))
        fw, img = _stage_inputs(self.tmp)
        elf = self.tmp / "kernel.elf"
        elf.write_bytes(b"ELF")
        self.args = argparse.Namespace(
            qemu="qemu-system-aarch64", build_dir=None,
            log_dir=str(self.tmp / "logs"), profile="test")
        self.paths = {"firmware": str(fw), "image": str(img),
                      "elf": str(elf)}

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, variant, text, *, self_exited=False, exit_in_window=False,
             returncode=0, timed_out=False, append_in_window=""):
        session = FakeSession(text=text, self_exited=self_exited,
                              exit_in_window=exit_in_window,
                              returncode=returncode, timed_out=timed_out,
                              append_in_window=append_in_window)
        with mock.patch.object(
                asched, "generate_diagnostic_dtb", return_value="/tmp/test.dtb"):
            rc = asched.run_sched_boot(
                self.args, variant, 1, 1, self.paths,
                session_factory=_factory(session))
        return rc, session

    def test_natural_exit_during_drain_rejected_for_positive_and_fault(self):
        cases = (("positive", _sched_wire_log(1)),
                 ("sp-top", SchedulerFaultEvidenceTests()._fault_log("sp-top")))
        for variant, trace in cases:
            for code in (0, 1):
                with self.subTest(variant=variant, code=code):
                    rc, session = self._run(
                        variant, trace, exit_in_window=True, returncode=code)
                    self.assertEqual(rc, 1)
                    self.assertFalse(session.stopped_by_runner)

    def test_live_child_stopped_by_runner_after_drain_passes(self):
        rc, session = self._run("positive", _sched_wire_log(1))
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped_by_runner)

    def test_incomplete_evidence_and_timeout_fail(self):
        for code in (0, 1):
            with self.subTest(code=code):
                rc, _ = self._run("positive", "UEFI: booting OS01\n",
                                  self_exited=True, returncode=code)
                self.assertEqual(rc, 1)
        rc, _ = self._run("positive", "", timed_out=True)
        self.assertEqual(rc, 1)

    def test_late_fatal_during_drain_fails(self):
        rc, _ = self._run("positive", _sched_wire_log(1),
                          append_in_window="PANIC: late fatal\n")
        self.assertEqual(rc, 1)


class SchedulerFaultEvidenceTests(unittest.TestCase):
    """Phase 5 Task 3: the fault-injection negative evidence parser."""

    def _fault_log(self, case, *, extra_after=b"", switches="0"):
        pid = "3"
        reason = asched.FAULT_REASONS[case]
        lines = [
            "[smp] topology source=uefi-dtb cpus=2",
            "[sched] idle-ready cpu=0 scheduler_ok=1 irq=on",
            "[sched-evidence] id=aarch64_sched_yield a_yields=0 "
            "b_yields=0 switches=0",  # never reached: no record is emitted
        ]
        # The fault fires at the FIRST switch to the victim kthread, so
        # nothing below the handoff marker appears except the fault pair.
        lines = lines[:2]
        lines.append(f"[sched-fault] case={case} phase=pre-switch "
                     f"target={pid} switches_to_target={switches}")
        lines.append(f"[aarch64] context reject code=6 reason={reason} "
                     "sp=0x10000 pc=0x10000 range=0x0..0x10000")
        text = "\n".join(lines) + "\n"
        if extra_after:
            text += extra_after if isinstance(extra_after, str) \
                else extra_after.decode()
        return text

    def test_each_fault_accepted(self):
        for case in asched.SCHED_FAULT_CASES:
            with self.subTest(case=case):
                ok, errors = asched.parse_sched_fault(
                    self._fault_log(case), case=case, cpus=2)
                self.assertTrue(ok, errors)

    def test_expected_rejection_is_negative_case_pass(self):
        ok, errors = asched.parse_sched_fault(
            self._fault_log("sp-top"), case="sp-top", cpus=1)
        self.assertTrue(ok, errors)

    def test_the_wrong_fault_records_are_rejected(self):
        """A fault record with the wrong reason, case or fatal kind is rejected.

        One subTest per broken fault log: the sp-top record whose reason
        is not the production fatal reason, the pc-low record that names
        the wrong case, and the sp-top log whose fatal is an unrelated
        exception rather than the expected context reject.
        """
        cases = [
            ("wrong-reason",
             self._fault_log("sp-top").replace(
                 asched.FAULT_REASONS["sp-top"], "valid"),
             "sp-top",
             "the production fatal reason must match"),
            ("wrong-case-in-record",
             self._fault_log("pc-low").replace("case=pc-low", "case=sp-top"),
             "pc-low",
             None),
            ("unrelated-exception",
             self._fault_log("sp-top").replace(
                 "[aarch64] context reject code=6",
                 "[aarch64] context fatal code=4"),
             "sp-top",
             "an unrelated fatal must fail"),
        ]
        for name, text, case, message in cases:
            with self.subTest(case=name):
                ok, errors = asched.parse_sched_fault(
                    text, case=case, cpus=2)
                self.assertFalse(ok, message)

    def test_missing_fault_record_rejected(self):
        ok, errors = asched.parse_sched_fault(
            "UEFI: booting OS01\nnothing here\n", case="pc-low", cpus=2)
        self.assertFalse(ok, "timeout/no evidence must fail")

    def test_the_fault_continuation_records_are_rejected(self):
        """A committed switch, or any record after the expected fatal, is rejected.

        One subTest per broken fault log: the sp-low log whose switch
        counter to the victim is not zero (the fault fires at the FIRST
        switch to the victim kthread), the pc-data log followed by the
        suite END record, and the pc-data log followed by the victim's
        own entry evidence.
        """
        cases = [
            ("nonzero-switch-counter",
             self._fault_log("sp-low", switches="2"),
             "sp-low",
             "a committed switch to the victim must fail"),
            ("continuation-after-fatal",
             self._fault_log("pc-data",
                             extra_after="[TEST] END suite=kernel-selftest "
                                         "total=15 passed=15 failed=0 "
                                         "skipped=0\n"),
             "pc-data",
             "records after the expected fatal must fail"),
            ("victim-entry-after-fatal",
             self._fault_log("pc-data",
                             extra_after="[sched-evidence] "
                                         "id=aarch64_sched_entry entries=1 "
                                         "arg_ok=1 pre_c_sp_ok=1 "
                                         "irq_enabled=1 current_ok=1\n"),
             "pc-data",
             None),
        ]
        for name, text, case, message in cases:
            with self.subTest(case=name):
                ok, errors = asched.parse_sched_fault(
                    text, case=case, cpus=2)
                self.assertFalse(ok, message)

    def test_duplicate_fault_record_rejected(self):
        ok, errors = asched.parse_sched_fault(
            self._fault_log("sp-top") + self._fault_log("sp-top"),
            case="sp-top", cpus=2)
        self.assertFalse(ok)

    def test_duplicate_fatal_rejected(self):
        log = self._fault_log("sp-top")
        fatal = [ln for ln in log.splitlines() if "context reject" in ln][0]
        ok, errors = asched.parse_sched_fault(log + fatal + "\n",
                                              case="sp-top", cpus=2)
        self.assertFalse(ok)


class SchedMakeContractTests(unittest.TestCase):
    """Phase 5 Task 1: the MODE=sched build contract, driven through
    real ``make`` subprocesses with checkable exit codes (never a
    text-only fixture).  Every invocation is a dry run or a parse-time
    error — nothing is built."""

    TIMEOUT = 120

    def _make(self, *args, expect_rc=0):
        proc = subprocess.run(
            ["make", "PROFILE=aarch64-clang", *args],
            cwd=str(ROOT), capture_output=True, text=True,
            timeout=self.TIMEOUT)
        self.assertEqual(
            proc.returncode, expect_rc,
            f"make {' '.join(args)}: rc={proc.returncode}\n"
            f"stdout:\n{proc.stdout[-2000:]}\nstderr:\n{proc.stderr[-2000:]}")
        return proc

    def test_mode_sched_conflicts_rejected_at_parse_time(self):
        cases = (
            ("KERNEL_TEST_FORCE_NO_RNDRRS=1",),
            ("KERNEL_CANARY_SELFTEST=1",),
            ("OS01_SYSTEST=1",),
        )
        for conflict in cases:
            with self.subTest(conflict=" ".join(conflict)):
                self._make("test-aarch64", "MODE=sched", "-n", *conflict,
                           expect_rc=2)

    def test_mode_sched_without_selector_still_rejects_conflicts(self):
        self._make("test-aarch64", "MODE=sched", "KERNEL_TEST_FORCE_NO_RNDRRS=1",
                   "-n", expect_rc=2)

    def test_invalid_selector_values_rejected(self):
        for value in ("bogus", "Positive", "sp_top"):
            with self.subTest(value=value):
                self._make("test-aarch64", "MODE=sched", "-n",
                           f"AARCH64_SCHED_TEST={value}", expect_rc=2)

    def test_invalid_sched_case_rejected(self):
        self._make("test-aarch64", "MODE=sched", "-n", "SCHED_CASE=bogus",
                   expect_rc=2)

    def test_selector_requires_kernel_selftest_in_direct_build(self):
        for value in asched.SCHED_FAULT_CASES:
            with self.subTest(value=value):
                self._make("image", "-n",
                           f"AARCH64_SCHED_TEST={value}", expect_rc=2)

    def test_valid_direct_variant_builds_dry_run(self):
        self._make("image", "-n", "KERNEL_SELFTEST=1",
                   "AARCH64_SCHED_TEST=sp-top")
        self._make("image", "-n", "KERNEL_SELFTEST=1",
                   "AARCH64_SCHED_TEST=positive")

    def test_mode_sched_all_dry_run(self):
        proc = self._make("test-aarch64", "MODE=sched", "-n")
        out = proc.stdout
        for value in ("positive", "sp-top", "sp-low", "pc-low", "pc-data"):
            self.assertIn(f"AARCH64_SCHED_TEST={value} image", out)
            self.assertIn(f"image/sched-fault-{value}/disk.img"
                          if value != "positive"
                          else "image/sched/disk.img", out)
            self.assertIn(f"kernel/sched-fault-{value}/kernel.elf"
                          if value != "positive"
                          else "kernel/sched/kernel.elf", out)
        # The runner consumes explicit paths and never rebuilds.
        self.assertIn("qemutests/aarch64_scheduler.py", out)
        self.assertIn("--case all", out)
        # The five sequential controlled submakes are visible.
        prep_count = sum(out.count(f"AARCH64_SCHED_TEST={v} image")
                         for v in ("positive", "sp-top", "sp-low",
                                   "pc-low", "pc-data"))
        self.assertEqual(prep_count, 5)

    def test_mode_sched_single_case_dry_run(self):
        proc = self._make("test-aarch64", "MODE=sched", "-n",
                          "SCHED_CASE=positive")
        self.assertIn("AARCH64_SCHED_TEST=positive image",
                      proc.stdout)
        self.assertNotIn("AARCH64_SCHED_TEST=sp-top", proc.stdout)
        self.assertIn("--case positive", proc.stdout)

    def test_submake_propagation_visible(self):
        proc = self._make("test-aarch64", "MODE=sched", "-n",
                          "SCHED_CASE=sp-low")
        self.assertIn("AARCH64_SCHED_TEST=sp-low", proc.stdout)
        self.assertNotIn("-DAARCH64_SCHED_FAULT_SP_LOW=1", proc.stdout)
        self.assertIn("-DOS01_SELFTEST=1", proc.stdout)
        self.assertIn("kernel/sched-fault-sp-low/kernel.elf", proc.stdout)

    def test_normal_selftest_build_has_no_sched_selector(self):
        proc = self._make("test-aarch64", "MODE=smp", "-n")
        self.assertNotIn("AARCH64_SCHED_TEST", proc.stdout)
        self.assertNotIn("image/sched/", proc.stdout)


class BootContractMakeOrderTests(unittest.TestCase):
    """The shared boot matrix is serial-only and must stay serial under -j.

    CI run 50451201561 invoked MODE=boot-contract with make -j; the
    umbrella's sibling prerequisites raced the shared artifact/rootfs
    builds and the normal disk.img.  Drive the real make graph in dry-run
    mode with -j4 and pin the generated phase order.
    """

    TIMEOUT = 120

    def test_boot_contract_matrix_stays_serial_under_j(self):
        proc = subprocess.run(
            ["make", "-n", "-j4", "PROFILE=aarch64-clang",
             "test-aarch64", "MODE=boot-contract"],
            cwd=str(ROOT), capture_output=True, text=True,
            timeout=self.TIMEOUT)
        self.assertEqual(
            proc.returncode, 0,
            f"make -n -j4 failed:\n{proc.stdout[-2000:]}\n{proc.stderr[-2000:]}")
        out = proc.stdout
        normal_image = str(ROOT / "build" / "aarch64-clang" /
                           "image" / "disk.img")

        def index(needle, *, last=False):
            pos = out.rfind(needle) if last else out.find(needle)
            self.assertGreaterEqual(
                pos, 0, f"missing dry-run marker: {needle}")
            return pos

        markers = [
            ("building the normal image",
             index("building the normal image")),
            ("normal image mkdisk",
             index("mkdisk --output " + normal_image)),
            ("normal hash before",
             index("boot-contract-aarch64.normal.before")),
            ("normal case 1cpu", index("case=normal cpus=1")),
            ("normal case 4cpu", index("case=normal cpus=4")),
            ("building reverse variant",
             index("building the reverse variant")),
            ("reverse rootfs build",
             index("image/boot-contract-reverse/rootfs.manifest", last=True)),
            ("reverse case", index("case=reverse cpus=2")),
            ("building missing variant",
             index("building the missing variant")),
            ("missing rootfs build",
             index("image/boot-contract-missing/rootfs.manifest", last=True)),
            ("missing case", index("case=missing cpus=1")),
            ("building cycle variant",
             index("building the cycle variant")),
            ("cycle rootfs build",
             index("image/boot-contract-cycle/rootfs.manifest", last=True)),
            ("cycle case", index("case=cycle cpus=1")),
            ("normal hash after",
             index("boot-contract-aarch64.normal.after")),
        ]
        for (prev_name, prev_pos), (name, pos) in zip(markers, markers[1:]):
            self.assertLess(
                prev_pos, pos,
                f"boot-contract ordering violated: {prev_name}@{prev_pos} "
                f"must precede {name}@{pos}")


class UsbHidMakeOrderTests(unittest.TestCase):
    """The aarch64 USB HID target must build image then probe under -j.

    CI run 50454665772 invoked test-aarch64-usb-hid with make -j; the
    single recursive make line requested `image` and the probe ELF as
    two concurrent goals, racing the shared build root.  Pin the split
    recursive invocations so the image finishes before the probe goal.
    """

    TIMEOUT = 120

    def test_usb_hid_builds_image_before_probe_under_j(self):
        proc = subprocess.run(
            ["make", "-n", "-j4", "PROFILE=aarch64-clang",
             "test-aarch64-usb-hid"],
            cwd=str(ROOT), capture_output=True, text=True,
            timeout=self.TIMEOUT)
        self.assertEqual(
            proc.returncode, 0,
            f"make -n -j4 failed:\n{proc.stdout[-2000:]}\n{proc.stderr[-2000:]}")
        out = proc.stdout
        normal_image = str(ROOT / "build" / "aarch64-clang" /
                           "image" / "disk.img")
        probe_elf = str(ROOT / "build" / "aarch64-clang" /
                        "artifacts" / "user" / "usb_hid_probe.elf")

        def index(needle):
            pos = out.find(needle)
            self.assertGreaterEqual(
                pos, 0, f"missing dry-run marker: {needle}")
            return pos

        markers = [
            ("image sub-make",
             index("make --no-print-directory image")),
            ("image mkdisk",
             index("mkdisk --output " + normal_image)),
            ("probe sub-make",
             index("make --no-print-directory " + probe_elf)),
            ("usb-hid runner",
             index("python3 qemutests/usb_hid.py")),
        ]
        for (prev_name, prev_pos), (name, pos) in zip(markers, markers[1:]):
            self.assertLess(
                prev_pos, pos,
                f"usb-hid ordering violated: {prev_name}@{prev_pos} "
                f"must precede {name}@{pos}")


class LmaLayoutEvidenceTests(unittest.TestCase):
    """LMA Task 5 evidence fixtures for the direct runner's new modes.

    Positive: the relocated layout (B = 0x42000000) selftest boot log —
    the layout line must carry the ACTUAL entry/context for the base,
    the boot-map selftest must pass, the M1 evidence must hold and no
    M1 ZONE may intersect the boot block. Mutations: a wrong address in
    the layout line, and a zone overlapping B, must each be rejected.

    Negative (mismatch mode): the dedicated diagnostic plus the generic
    loader failure are required; a log missing the diagnostic, or one
    where the kernel still took over, must fail.
    """

    BASE = 0x42000000

    @classmethod
    def setUpClass(cls):
        fixture = m1ev._fixture(2, selftest=True)
        lines = fixture.splitlines()
        # Insert the layout evidence + boot-map selftest where the
        # kernel prints them (arch_early_init, before the RAM summary).
        ram_index = next(i for i, l in enumerate(lines)
                         if l.startswith("UEFI-A64: RAM ranges="))
        lines[ram_index:ram_index] = [
            "UEFI-A64: boot map selftest OK",
            "UEFI-A64: layout entry=0x42080000 context=0x43000000",
        ]
        cls.positive = "\n".join(lines) + "\n"

    def test_positive_accepted(self):
        self.assertTrue(smp.lma_layout_evidence_ok(
            self.positive, self.BASE, cpus=2, ram_mib=512))

    def test_wrong_address_rejected(self):
        wrong = self.positive.replace(
            "UEFI-A64: layout entry=0x42080000 context=0x43000000",
            "UEFI-A64: layout entry=0x40080000 context=0x43000000")
        self.assertFalse(smp.lma_layout_evidence_ok(
            wrong, self.BASE, cpus=2, ram_mib=512))

    def test_context_inside_boot_block_or_above_2g_rejected(self):
        in_b = self.positive.replace(
            "UEFI-A64: layout entry=0x42080000 context=0x43000000",
            "UEFI-A64: layout entry=0x42080000 context=0x421e0000")
        self.assertFalse(smp.lma_layout_evidence_ok(
            in_b, self.BASE, cpus=2, ram_mib=512))
        above_2g = self.positive.replace(
            "UEFI-A64: layout entry=0x42080000 context=0x43000000",
            "UEFI-A64: layout entry=0x42080000 context=0x80000000")
        self.assertFalse(smp.lma_layout_evidence_ok(
            above_2g, self.BASE, cpus=2, ram_mib=512))

    def test_zone_overlapping_b_rejected(self):
        # Move zone 0 (with its coverage/edge/walk bookkeeping) so it
        # intersects B = [0x42000000, 0x43000000): everything else stays
        # M1-consistent, so the rejection is attributable to the
        # boot-block disjointness check.
        overlapped = (self.positive
                      .replace("M1 ZONE id=0 start=40000000 end=40200000 frames=1",
                               "M1 ZONE id=0 start=42000000 end=42400000 frames=2")
                      .replace("M1 COVERAGE id=0 start=40000000 end=40200000",
                               "M1 COVERAGE id=0 start=42000000 end=42400000")
                      .replace("M1 EDGE PASS zone=0 first=40000000 last=40000000",
                               "M1 EDGE PASS zone=0 first=42000000 last=42200000")
                      .replace("M1 WALK PASS frames=3", "M1 WALK PASS frames=4"))
        self.assertFalse(smp.lma_layout_evidence_ok(
            overlapped, self.BASE, cpus=2, ram_mib=512))

    def test_prune_pa_inside_relocated_b_rejected(self):
        # The prune probe PA must be disjoint from the boot's ACTUAL
        # boot block, not the default-layout B window: 0x42000000 is
        # 2 MiB aligned, inside M0, outside D and outside the default
        # B — but sits inside the relocated B [0x42000000, 0x43000000).
        pruned = self.positive.replace(
            "M1 PRUNE PASS pa=0x00200000 before=valid after=fault",
            "M1 PRUNE PASS pa=0x42e00000 before=valid after=fault")
        self.assertFalse(smp.lma_layout_evidence_ok(
            pruned, self.BASE, cpus=2, ram_mib=512))

    def test_mismatch_accepted(self):
        text = ("BdsDxe: starting Boot0002\n"
                "UEFI-A64: kernel entry mismatch\r\n"
                "UEFI: kernel load failed\r\n")
        self.assertTrue(smp.lma_mismatch_evidence_ok(text))

    def test_mismatch_without_dedicated_diagnostic_rejected(self):
        text = "BdsDxe: starting Boot0002\nUEFI: kernel load failed\r\n"
        self.assertFalse(smp.lma_mismatch_evidence_ok(text))

    def test_mismatch_with_kernel_takeover_rejected(self):
        text = ("UEFI-A64: kernel entry mismatch\r\n"
                "UEFI: kernel load failed\r\n"
                "UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872\r\n"
                "[smp] topology source=uefi-dtb cpus=2\r\n")
        self.assertFalse(smp.lma_mismatch_evidence_ok(text))

    def test_mismatch_retry_attempt_accepted(self):
        # The firmware retries Boot0002 after the load failure, so the
        # dedicated diagnostic legitimately repeats across attempts.
        text = ("BdsDxe: starting Boot0002\n"
                "UEFI-A64: kernel entry mismatch\r\n"
                "UEFI: kernel load failed\r\n"
                "BdsDxe: failed to start Boot0002: Load Error\n"
                "BdsDxe: starting Boot0002\n"
                "UEFI-A64: kernel entry mismatch\r\n"
                "UEFI: kernel load failed\r\n"
                "BdsDxe: No bootable option or device was found.\n")
        self.assertTrue(smp.lma_mismatch_evidence_ok(text))


if __name__ == "__main__":
    unittest.main(verbosity=2)
