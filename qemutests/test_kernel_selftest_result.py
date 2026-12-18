#!/usr/bin/env python3
"""Fixtures for the kernel-selftest gate and its runner (Tasks 6, 9).

Three layers:

1. ``KernelSelftestResult`` — the *legacy* diagnostic helpers in
   ``check_kernel_selftest.failures(log)``.  They remain pinned as a
   helper contract but are no longer the runner's success gate
   (Task 9 replaced the gate with protocol v1).

2. ``KernelSelftestRunnerTests`` / ``KernelSelftestRunArchiveTests`` —
   end-to-end fixtures for ``qemutests/run_kernel_selftest.py``.  The
   staged trace is protocol v1 (plus the legacy diagnostics the kernel
   still prints); the runner stops QEMU controlled and archives.

3. Task 9 layers — ``KernelSelftestRunnerGateTests`` (the runner gates
   on v1 *only*, with no legacy fallback), ``KernelSelftestAarch64*``
   (early-only boot completion) and the source-level C contracts
   ``KernelSelftestPipePlaceholderTests`` /
   ``KernelSelftestCoordinatorContractTests``.

No real QEMU is launched: the runner's ``session_factory`` seam is fed a
``FakeProcessSession`` stand-in (from ``test_run_test_harness``).

The fake used here is ``ReceivedOnlyFakeProcessSession``: its ``text``
property returns only the bytes *received so far*, mirroring the real
``ProcessSession`` (whose ``text`` grows only as reads drain the pipe).
The stock fake exposes the whole staged transcript, which would let a
late (post-completion) kernel panic leak into the pre-observation log
and mask the observation-window gate — an anti-tautology hazard.  The
received-only variant keeps the late-panic fixture honest.

Run with::

    python3 -m unittest qemutests.test_kernel_selftest_result
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import List, Optional

TEST_MANIFEST = {
    "id": "test_kernel_selftest_result",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

# Repo root so ``import qemutests.*`` works both as a script and via -m.
ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

try:
    from qemutests.check_kernel_selftest import failures, v1_failures
except ImportError:  # pragma: no cover — script-mode fallback
    from check_kernel_selftest import failures, v1_failures  # type: ignore[no-redef]

import qemutests.run_kernel_selftest as rks
from qemutests.harness.result import parse_v1
from qemutests.test_run_test_harness import FakeProcessSession
from qemutests.test_make_qemu_failure import _extract_recipe, _read_runmk


# The suite id the kernel coordinator publishes and the runner parses.
SUITE = "kernel-selftest"


COMPLETE = '''[selftest] running built-in tests...
[selftest] 31 total: 31 passed, 0 failed
[selftest] done
[selftest] task tests done
qemu: terminating on timeout
'''


class KernelSelftestResult(unittest.TestCase):
    def test_complete_success_with_expected_timeout(self):
        self.assertEqual([], failures(COMPLETE))

    def test_boot_success_cannot_hide_stalled_task_tests(self):
        self.assertTrue(failures(COMPLETE.replace('[selftest] task tests done', '')))

    def test_late_failures_are_detected(self):
        """Every late failure signal must be reported by `failures`.

        One subTest per late failure shape:

        * a crash after the passing markers;
        * an interleaved failure comment;
        * a later failure summary.
        """
        cases = [
            ("late-crash-after-passing-markers",
             "do_general_protection(13),ERROR_CODE:0"),
            ("interleaved-failure",
             "\n# FAIL (no slot interaction)"),
            ("later-failure-summary",
             "[selftest] 2 total: 1 passed, 1 failed"),
        ]
        for name, suffix in cases:
            with self.subTest(case=name):
                self.assertTrue(failures(COMPLETE + suffix))

    def test_summary_must_count_every_test(self):
        self.assertTrue(failures(COMPLETE.replace('31 passed', '30 passed')))


# ────────────────────────────────────────────────────────────────────
# Runner fixtures (Task 6)
# ────────────────────────────────────────────────────────────────────


class ReceivedOnlyFakeProcessSession(FakeProcessSession):
    """``FakeProcessSession`` whose ``text`` reflects only received bytes.

    The production ``ProcessSession.text`` is cumulative over everything
    *read from the pipe*, not over everything the child will ever emit.
    Capturing the log before the observation window is therefore the
    honest way to keep a late panic out of the ``failures`` input.  The
    stock fake exposes the whole staged transcript via ``text`` (for the
    file-serial suites), which would defeat that separation here.
    """

    @property
    def text(self) -> str:  # type: ignore[override]
        return self._text[:self._available]


# A canonical *passing* selftest trace.  Since Task 9 the kernel emits
# protocol v1 (START/SELECT/BEGIN/terminal/END) **and** keeps its legacy
# `[selftest] ...` diagnostics; this trace carries both, exactly as the
# migrated kernel does.  In particular the END record precedes the final
# `[selftest] task tests done` marker (``selftest_end_run()`` runs before
# the marker in ``kernel/arch/x86_64/cpu/sched_boot.c``), so the runner has the complete
# v1 evidence once the completion markers are seen.  ``deep_copy_argv_empty``
# is the boot-time (early) case; ``mutex_basic`` is the scheduled (late) one.
# Since the intr-dispatch Task 6 gate the runner additionally requires the
# ``uaccess`` recovery evidence (SELECT + PASS + the Task 5 marker emitted
# by the case body, before the coordinator's terminal PASS) and the
# ``msr_safe`` probe case, so the canonical passing trace carries them.
GOOD_LOG: List[bytes] = [
    b"percpu: 8 CPU(s) registered\n",
    b"[selftest] running built-in tests...\n",
    b"[TEST] START v=1 suite=kernel-selftest expected=5\n",
    b"[TEST] SELECT deep_copy_argv_empty required=1\n",
    b"[TEST] SELECT mutex_basic required=1\n",
    b"[TEST] SELECT uaccess required=1\n",
    b"[TEST] SELECT msr_safe required=1\n",
    b"[TEST] SELECT x86_intr required=1\n",
    b"[TEST] BEGIN deep_copy_argv_empty\n",
    b"[TEST] PASS deep_copy_argv_empty\n",
    b"[selftest] deep_copy_argv_empty... PASS\n",
    b"[selftest] 2 total: 2 passed, 0 failed\n",
    b"[selftest] done\n",
    b"[TEST] BEGIN mutex_basic\n",
    b"[TEST] PASS mutex_basic\n",
    b"[selftest] mutex_basic... PASS\n",
    b"[TEST] BEGIN uaccess\n",
    b"[selftest] uaccess... ",
    b"[selftest] uaccess: dispatch longjmp restore OK\n",
    b"PASS\n",
    b"[TEST] PASS uaccess\n",
    b"[TEST] BEGIN msr_safe\n",
    b"[selftest] msr_safe... PASS\n",
    b"[TEST] PASS msr_safe\n",
    b"[TEST] BEGIN x86_intr\n",
    b"[TEST] PASS x86_intr\n",
    b"[TEST] END suite=kernel-selftest total=5 passed=5 failed=0 skipped=0\n",
    b"[selftest] task tests done\n",
]


def _factory(chunks, *, returncode: int = 0, start_exc=None,
             mark_exited: bool = False):
    def f(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
        s = ReceivedOnlyFakeProcessSession(
            argv=argv, run_dir=run_dir, timeout_s=timeout_s,
            writable_stdin=writable_stdin, chunks=chunks,
            returncode=returncode, start_exc=start_exc,
        )
        if mark_exited:
            s.mark_exited()
        return s
    return f


class KernelSelftestRunnerTests(unittest.TestCase):
    """End-to-end fixtures for ``run_kernel_selftest`` against a fake QEMU."""

    def setUp(self) -> None:
        self.last_session = None

    def _run(self, chunks, *, returncode: int = 0, timeout_s: float = 5.0,
             cpu: int = 4, build_dir: Optional[str] = None,
             mark_exited: bool = False) -> int:
        inner = _factory(chunks, returncode=returncode, mark_exited=mark_exited)

        def wrap(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            s = inner(argv, run_dir, timeout_s, writable_stdin=writable_stdin)
            self.last_session = s
            return s

        return rks.run_kernel_selftest(
            qemu="qemu-system-x86_64",
            firmware="/tmp/fw-not-real",
            image="/tmp/img-not-real",
            cpu=cpu,
            memory="512M",
            timeout_s=timeout_s,
            build_dir=build_dir,
            session_factory=wrap,
        )

    # ── positive + controlled stop ──────────────────────────────

    def test_positive_completion_passes_and_stops_qemu(self) -> None:
        rc = self._run(GOOD_LOG)
        self.assertEqual(rc, 0)
        # The runner owns termination: it stopped QEMU rather than
        # letting an external timeout reap it.
        self.assertTrue(self.last_session.stopped_by_runner)
        self.assertGreaterEqual(self.last_session.stop_calls, 1)

    def test_completion_predicate_matches_boot_and_task_markers(self) -> None:
        # The predicate is what decides when to stop; pin its content so
        # a future edit cannot silently drop a required marker.
        self.assertTrue(rks._completion_reached(
            "[selftest] running built-in tests...\n[selftest] done\n"
            "[selftest] task tests done\n"))
        self.assertFalse(rks._completion_reached(
            "[selftest] running built-in tests...\n[selftest] done\n"))

    # ── negative: boot summary passes, task marker absent ───────

    # ── negative: runner must reject a broken run -----------------

    def test_runner_failures_return_one(self) -> None:
        """Every failing runner scenario must exit with status 1.

        One subTest per scenario:

        * the boot summary passes but the task marker is absent;
        * a scheduled (late) case reports failure through the protocol-v1
          FAIL record.  (Before Task 9 this staged a legacy
          ``[selftest] mutex_basic... FAIL`` diagnostic; the runner now
          carries the failure in the v1 record instead — same assertion,
          same behaviour, v1 evidence.);
        * QEMU produced neither a boot summary nor the markers, then died.
        """
        cases = [
            ("missing-task-marker",
             [c for c in GOOD_LOG if b"task tests done" not in c
              and b"mutex_basic" not in c],
             {}),
            ("task-failure-marker",
             [
                 b"[selftest] running built-in tests...\n",
                 b"[TEST] START v=1 suite=kernel-selftest expected=2\n",
                 b"[TEST] SELECT deep_copy_argv_empty required=1\n",
                 b"[TEST] SELECT mutex_basic required=1\n",
                 b"[TEST] BEGIN deep_copy_argv_empty\n",
                 b"[TEST] PASS deep_copy_argv_empty\n",
                 b"[selftest] done\n",
                 b"[TEST] BEGIN mutex_basic\n",
                 b"[TEST] FAIL mutex_basic reason=assertion_failure\n",
                 b"[TEST] END suite=kernel-selftest total=2 passed=1 failed=1 skipped=0\n",
                 b"[selftest] task tests done\n",
             ],
             {}),
            ("early-qemu-exit",
             [b"random junk\n", b"more junk\n"],
             {"returncode": 1, "mark_exited": True}),
        ]
        for name, chunks, kwargs in cases:
            with self.subTest(case=name):
                rc = self._run(chunks, **kwargs)
                self.assertEqual(rc, 1)

    # ── negative: panic after the summary (1s window) ───────────

    def test_panic_after_summary_in_observe_window_fails(self) -> None:
        # The panic arrives in a *separate* chunk after the completion
        # markers, so only the observation window can read it.
        chunks = list(GOOD_LOG) + [b"Kernel panic: late fault\n"]
        rc = self._run(chunks)
        self.assertEqual(rc, 1)

    def test_bare_fail_diagnostic_without_panic_is_not_a_late_fault(self) -> None:
        # Review Focus: a diagnostic line containing the word FAIL alone
        # is not a late fault.  Here it arrives *after* completion (in
        # the observation window) but is not a panic, so the run still
        # passes.
        chunks = list(GOOD_LOG) + [b"note: no FAIL here after all\n"]
        rc = self._run(chunks)
        self.assertEqual(rc, 0)

    # ── error path ──────────────────────────────────────────────

    def test_launch_failure_is_error_exit_2(self) -> None:
        inner = _factory([], start_exc=FileNotFoundError("no qemu"))

        def wrap(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            s = inner(argv, run_dir, timeout_s, writable_stdin=writable_stdin)
            self.last_session = s
            return s

        rc = rks.run_kernel_selftest(
            qemu="qemu-system-x86_64", firmware="/f", image="/i",
            cpu=2, memory="512M", timeout_s=1.0, session_factory=wrap,
        )
        self.assertEqual(rc, 2)


class KernelSelftestRunArchiveTests(unittest.TestCase):
    """``RunArchive`` evidence for the selftest runner (spec §7.2)."""

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="os01-selftest-arc-")
        self.addCleanup(self._tmp.cleanup)
        self.build_dir = self._tmp.name

    def _run(self, chunks, *, cpu: int = 8):
        def factory(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            return ReceivedOnlyFakeProcessSession(
                argv=argv, run_dir=run_dir, timeout_s=timeout_s,
                writable_stdin=writable_stdin, chunks=chunks,
            )
        return rks.run_kernel_selftest(
            qemu="qemu-system-x86_64", firmware="/f", image="/i",
            cpu=cpu, memory="512M", timeout_s=5.0,
            build_dir=self.build_dir, profile="x86_64-clang",
            session_factory=factory,
        )

    def _report(self):
        reports = list(Path(self.build_dir).rglob("result.json"))
        self.assertEqual(len(reports), 1,
                         "exactly one result.json must be archived")
        return json.loads(reports[0].read_text())

    def test_pass_run_archives_pass_report(self) -> None:
        rc = self._run(GOOD_LOG, cpu=8)
        self.assertEqual(rc, 0)
        data = self._report()
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(data["suite"], "kernel-selftest")
        self.assertEqual(data["runner_exit_code"], 0)
        self.assertEqual(data["cpu_count"], 8)
        self.assertTrue(data["stopped_by_runner"])
        # The runner publishes protocol-v1 per-case records
        # (declared_ids/observed_ids + per-case outcomes), so the count
        # unit is the individual case, not the suite aggregate.
        self.assertEqual(data["count_unit"], "case")
        # Archive path: <build_dir>/logs/tests/kernel-selftest/<UTC>-<uuid>/
        reports = list(Path(self.build_dir).rglob("result.json"))
        rel = reports[0].relative_to(self.build_dir)
        self.assertEqual(rel.parts[:3], ("logs", "tests", "kernel-selftest"))

    def test_fail_run_archives_fail_report(self) -> None:
        rc = self._run([b"junk\n"], cpu=4)
        self.assertEqual(rc, 1)
        data = self._report()
        self.assertEqual(data["status"], "FAIL")
        self.assertEqual(data["runner_exit_code"], 1)

    def test_error_run_labels_suite_not_case(self) -> None:
        # The launch-failure ERROR path publishes no per-case records
        # (declared_ids=None, no case outcomes), so its count_unit must
        # describe the suite aggregate.  ``case`` is reserved for runs
        # that actually published individual case records — the same
        # rule that makes a normal run "case" (build.md, count unit).
        def factory(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            return ReceivedOnlyFakeProcessSession(
                argv=argv, run_dir=run_dir, timeout_s=timeout_s,
                writable_stdin=writable_stdin, chunks=[],
                start_exc=FileNotFoundError("no qemu"))

        rc = rks.run_kernel_selftest(
            qemu="qemu-system-x86_64", firmware="/f", image="/i",
            cpu=4, memory="512M", timeout_s=5.0,
            build_dir=self.build_dir, profile="x86_64-clang",
            session_factory=factory)
        self.assertEqual(rc, 2)
        data = self._report()
        self.assertEqual(data["status"], "ERROR")
        self.assertIsNone(data["declared_ids"])
        self.assertEqual(data["count_unit"], "suite")


class KernelSelftestMakeWiringTests(unittest.TestCase):
    """Source-level pin of the ``test-kernel-selftest`` Make wiring.

    The recipe must route through the new runner with explicit values,
    keep ``KERNEL_SELFTEST_SMP`` compatibility, and retain the systest
    prohibition.  It must no longer wrap QEMU in the external
    ``timeout 75`` (the runner now stops QEMU controlled).
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.text = _read_runmk()
        cls.recipe = _extract_recipe(cls.text, "test-kernel-selftest")

    def test_recipe_invokes_new_runner(self) -> None:
        self.assertRegex(
            self.recipe, r"python3\s+qemutests/run_kernel_selftest\.py",
            "test-kernel-selftest must invoke qemutests/run_kernel_selftest.py",
        )

    def test_recipe_passes_explicit_values(self) -> None:
        for flag, value in (
            ("--firmware", r'"?\$\(OVMF_FIRMWARE\)"?'),
            ("--image", r'"?\$\(TEST_SELFTEST_IMAGE\)"?'),
            ("--qemu", r'"?\$\(QEMU_BIN\)"?'),
            ("--cpu", r'"?\$\(KERNEL_SELFTEST_SMP\)"?'),
            ("--memory", r'"?\$\(MEMORY\)"?'),
            ("--timeout", r"\d+"),
            ("--build-dir", r'"?\$\(abspath\s+\$\(BUILD_DIR\)\)"?'),
        ):
            self.assertRegex(
                self.recipe, rf"{re.escape(flag)}\s+{value}",
                f"recipe must pass {flag} <{value}> explicitly",
            )

    def test_recipe_retains_systest_prohibition(self) -> None:
        self.assertIn("OS01_SYSTEST", self.recipe,
                      "recipe must retain the selftest/systest prohibition")
        self.assertRegex(self.recipe, r'must not be combined with OS01_SYSTEST')

    def test_recipe_no_longer_uses_external_timeout(self) -> None:
        # The old recipe began a line with a bare ``timeout 75
        # "$(QEMU_BIN)"`` command.  The new recipe passes ``--timeout 75``
        # to the runner as a value, never shelling out to ``timeout``.
        self.assertNotRegex(
            self.recipe, r"(?m)^\s*timeout\s+\d+",
            "the external 'timeout N ...' wrapper must be gone; the runner "
            "owns the deadline and stops QEMU controlled",
        )

    def test_recipe_keeps_selftest_image_build(self) -> None:
        self.assertRegex(
            self.recipe, r"KERNEL_SELFTEST=1\s+image",
            "recipe must still build the selftest image (KERNEL_SELFTEST=1 image)",
        )


# ────────────────────────────────────────────────────────────────────
# Task 9 — protocol-v1 gate and the kernel coordinator contract.
# ────────────────────────────────────────────────────────────────────


def _kernel_v1_trace(early, late=(), *, failed=(), end=True,
                     summary=True, task_marker=True,
                     marker_count=1) -> List[bytes]:
    """Build a kernel-selftest transcript as a list of byte chunks.

    ``early`` are boot-time cases (BEGIN/PASS before the boot summary);
    ``late`` are scheduled cases (BEGIN/PASS after ``[selftest] done``).
    ``failed`` ids emit a v1 FAIL record instead of PASS.  ``end=False``
    models a run that never reaches ``selftest_end_run()`` (e.g. a
    scheduled case that hangs); ``task_marker=False`` drops the
    ``[selftest] task tests done`` completion marker too.

    When ``uaccess`` is among the cases, the Task 5 recovery marker is
    emitted inside its BEGIN..PASS interval, exactly as the production
    case body does (``test_uaccess.c`` prints it after all cleanup, the
    coordinator's terminal PASS follows).  ``marker_count`` lets the
    negative fixtures stage a missing (0) or duplicated (2) marker.
    """
    failed = set(failed)
    ids = list(early) + list(late)
    lines = ["[selftest] running built-in tests..."]
    lines.append(f"[TEST] START v=1 suite={SUITE} expected={len(ids)}")
    for cid in ids:
        lines.append(f"[TEST] SELECT {cid} required=1")

    def case_lines(cid):
        out = [f"[TEST] BEGIN {cid}"]
        if cid == "uaccess":
            out.extend(["[selftest] uaccess: dispatch longjmp restore OK"]
                       * marker_count)
        out.append(f"[TEST] FAIL {cid} reason=assertion_failure"
                   if cid in failed else f"[TEST] PASS {cid}")
        return out

    for cid in early:
        lines.extend(case_lines(cid))
    if summary:
        p = sum(1 for c in early if c not in failed)
        lines.append(f"[selftest] {len(early)} total: {p} passed, "
                     f"{len(early) - p} failed")
    lines.append("[selftest] done")
    for cid in late:
        lines.extend(case_lines(cid))
    if end:
        npass = len(ids) - len(failed)
        lines.append(f"[TEST] END suite={SUITE} total={len(ids)} "
                     f"passed={npass} failed={len(failed)} skipped=0")
    if task_marker:
        lines.append("[selftest] task tests done")
    return [ln.encode() + b"\n" for ln in lines]


def _read_kernel_source(relpath: str) -> str:
    """Return a kernel source file's text, or ``""`` if it is absent."""
    path = ROOT / relpath
    if not path.is_file():
        return ""
    return path.read_text(encoding="utf-8")


_REGISTER_RE = re.compile(r'selftest_register\(\s*"([^"]+)"')
_REGISTER_LATE_RE = re.compile(r'selftest_register_late\(\s*"([^"]+)"')

# The late selftest TU. BOOT-5 moved the late-selftest execution
# and the coordinator's END out of kernel/arch/x86_64/cpu/sched_boot.c
# into kernel/selftest/boot_late.c; the contract itself ("END follows
# every late record") is unchanged.
BOOT_LATE_SELFTEST_SRC = "kernel/selftest/boot_late.c"
X86_SCHED_BOOT_SRC = BOOT_LATE_SELFTEST_SRC


def _registered_case_ids(relpath: str) -> List[str]:
    """Early case ids declared by ``selftest_register("id", fn)`` in source."""
    return _REGISTER_RE.findall(_read_kernel_source(relpath))


class KernelSelftestRunnerGateTests(unittest.TestCase):
    """``run_kernel_selftest`` gates on protocol v1 **only** (Task 9).

    Each fixture stages a trace through the runner's ``session_factory``
    seam and asserts the runner's decision, so a regression in the
    production gate — not in the staged data — turns a fixture red.
    """

    def setUp(self) -> None:
        self.last_session = None

    def _run(self, chunks, *, timeout_s: float = 5.0) -> int:
        inner = _factory(chunks)

        def wrap(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            s = inner(argv, run_dir, timeout_s, writable_stdin=writable_stdin)
            self.last_session = s
            return s

        return rks.run_kernel_selftest(
            qemu="qemu-system-x86_64", firmware="/f", image="/i",
            cpu=4, memory="512M", timeout_s=timeout_s, session_factory=wrap,
        )

    def test_runner_gate_accepts_and_rejects_v1_traces(self) -> None:
        """The runner gate must accept only a complete protocol-v1 trace.

        One subTest per trace shape:

        * a valid v1 trace passes (exit 0);
        * a valid v1 trace without the legacy `[selftest] N total: ...`
          boot summary also passes — the summary is a diagnostic now, not
          a gate: a run that emits only v1 must pass;
        * a scheduled case that never terminates cannot produce END; the
          boot summary alone must not pass the run;
        * the late case hangs: no END *and* no `task tests done` marker;
        * the v1 FAIL record is the only failure signal (the legacy
          summary still reports success);
        * a *fully valid* protocol-v1 trace that lacks the
          uaccess/msr_safe selection and the recovery marker must fail:
          the real x86 gate passes require_intr_dispatch=True
          (intr-dispatch Task 6).
        """
        valid = ["deep_copy_argv_empty", "uaccess", "msr_safe", "x86_intr"]
        cases = [
            ("valid-v1-trace-passes", valid, ["mutex_basic"], {}, 0),
            ("v1-trace-without-legacy-summary-passes", valid,
             ["mutex_basic"], {"summary": False}, 0),
            ("missing-end", ["deep_copy_argv_empty"], ["mutex_basic"],
             {"end": False}, 1),
            ("scheduled-hang-missing-task-marker", ["deep_copy_argv_empty"],
             ["mutex_basic"], {"end": False, "task_marker": False}, 1),
            ("failed-scheduled-case", ["deep_copy_argv_empty"],
             ["mutex_basic"], {"failed": ["mutex_basic"]}, 1),
            ("valid-v1-trace-without-intr-dispatch-evidence",
             ["deep_copy_argv_empty"], ["mutex_basic"], {}, 1),
        ]
        for name, early, late, kwargs, expected in cases:
            with self.subTest(case=name):
                rc = self._run(_kernel_v1_trace(early, late, **kwargs))
                self.assertEqual(rc, expected)

    def test_legacy_only_log_is_rejected(self) -> None:
        # A *complete* legacy log (boot summary + markers, no v1) used to
        # pass.  With no legacy fallback it must fail.
        chunks = [
            b"[selftest] running built-in tests...\n",
            b"[selftest] 2 total: 2 passed, 0 failed\n",
            b"[selftest] done\n",
            b"[selftest] task tests done\n",
        ]
        self.assertEqual(self._run(chunks), 1)

    def test_duplicate_late_id_rejected(self) -> None:
        # A scheduled case declared twice is a duplicate SELECT.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty"], ["mutex_basic"])
        sel = b"[TEST] SELECT mutex_basic required=1\n"
        chunks.insert(chunks.index(sel), sel)
        self.assertEqual(self._run(chunks), 1)

    def test_extra_legacy_fail_word_does_not_fail_a_valid_run(self) -> None:
        # Review Focus: a bare "FAIL" in a diagnostic (not a v1 record)
        # does not fail the run.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty", "uaccess",
                                   "msr_safe", "x86_intr"], ["mutex_basic"])
        chunks.insert(-1, b"note: this diagnostic says FAIL harmlessly\n")
        self.assertEqual(self._run(chunks), 0)

    # ── Task 6: the runner enforces the intr-dispatch evidence ──

    def test_marker_straddling_stream_chunks_is_still_found_once(self) -> None:
        # The production runner reads the log in streaming chunks; the
        # marker may be split mid-line across two reads.  The joined log
        # must still carry the marker exactly once and the run must pass.
        chunks = _kernel_v1_trace(["uaccess", "msr_safe", "x86_intr"], ["mutex_basic"])
        marker = b"[selftest] uaccess: dispatch longjmp restore OK\n"
        idx = chunks.index(marker)
        half = len(marker) // 2
        chunks[idx:idx + 1] = [marker[:half], marker[half:]]
        rc = self._run(chunks)
        self.assertEqual(rc, 0)

    def test_marker_only_in_log_without_selection_is_rejected(self) -> None:
        # A stray marker line cannot satisfy the gate on its own: without
        # the v1 SELECT of uaccess/msr_safe the run fails (no legacy or
        # textual shortcut around the protocol records).
        chunks = _kernel_v1_trace(["deep_copy_argv_empty"], ["mutex_basic"])
        chunks.insert(-1, b"[selftest] uaccess: dispatch longjmp restore OK\n")
        self.assertEqual(self._run(chunks), 1)


class KernelSelftestPassArchiveGateTests(unittest.TestCase):
    """A v1 pass archives a PASS report with per-case evidence (Task 9)."""

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="os01-selftest-v1-")
        self.addCleanup(self._tmp.cleanup)
        self.build_dir = self._tmp.name

    def _run(self, chunks):
        def factory(argv, run_dir, timeout_s, *, writable_stdin: bool = False):
            return ReceivedOnlyFakeProcessSession(
                argv=argv, run_dir=run_dir, timeout_s=timeout_s,
                writable_stdin=writable_stdin, chunks=chunks)
        return rks.run_kernel_selftest(
            qemu="qemu-system-x86_64", firmware="/f", image="/i",
            cpu=4, memory="512M", timeout_s=5.0,
            build_dir=self.build_dir, profile="x86_64-clang",
            session_factory=factory)

    def test_v1_pass_records_declared_and_observed_ids(self) -> None:
        rc = self._run(_kernel_v1_trace(["deep_copy_argv_empty", "uaccess",
                                         "msr_safe", "x86_intr"], ["mutex_basic"]))
        self.assertEqual(rc, 0)
        reports = list(Path(self.build_dir).rglob("result.json"))
        self.assertEqual(len(reports), 1)
        data = json.loads(reports[0].read_text())
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(set(data["declared_ids"]),
                         {"deep_copy_argv_empty", "uaccess", "msr_safe", "x86_intr",
                          "mutex_basic"})
        self.assertEqual(set(data["observed_ids"]),
                         {"deep_copy_argv_empty", "uaccess", "msr_safe", "x86_intr",
                          "mutex_basic"})


class KernelSelftestAarch64BootOnlyTests(unittest.TestCase):
    """AArch64 runs the boot-only selection and ends after it (Task 9)."""

    def test_early_only_trace_is_valid_v1(self) -> None:
        # No late cases: the coordinator must still emit exactly one END
        # after the boot cases for the trace to be accepted.
        text = b"".join(
            _kernel_v1_trace(["slab_alloc_free", "aarch64_pt_vmm"], [])
        ).decode()
        pr = parse_v1(text, suite=SUITE)
        self.assertTrue(pr.ok, pr.errors)
        self.assertEqual(pr.failed, 0)
        self.assertEqual(pr.selected, {"slab_alloc_free", "aarch64_pt_vmm"})
        self.assertEqual(pr.end_suite, SUITE)

    def test_early_only_trace_without_end_is_invalid(self) -> None:
        # Negative control for the fixture above: dropping END (what a
        # boot-only coordinator that never calls selftest_end_run() would
        # produce) must be rejected.
        text = b"".join(
            _kernel_v1_trace(["slab_alloc_free"], [], end=False)
        ).decode()
        self.assertFalse(parse_v1(text, suite=SUITE).ok)

    def _handoff_branch(self, handoff: str, marker: str) -> str:
        """The body of ONE preprocessor branch of the aarch64 handoff.

        The handoff owns one branch per compile-affecting variant; each
        of them must emit exactly one END.  The per-variant manifests
        stay independent: the ordinary variant's nine late IDs are
        untouched by the tick variant's seven.
        """
        start = handoff.find(marker)
        self.assertNotEqual(start, -1, f"handoff must contain {marker}")
        rest = handoff[start + len(marker):]
        end = rest.find("\n#elif")
        if end == -1:
            end = rest.find("\n#endif")
        self.assertNotEqual(end, -1, f"branch {marker} must be terminated")
        return rest[:end]

    def test_aarch64_runs_late_cases_before_the_single_end(self) -> None:
        main_c = _read_kernel_source("kernel/core/main.c")
        boot = _read_kernel_source("kernel/arch/aarch64/boot/main.c")
        handoff = _read_kernel_source("kernel/arch/aarch64/cpu/task_arch.c")

        self.assertIn("arch_pre_subsys_selftest(bootctx);", main_c)
        self.assertIn("arch_boot_controllers(bootctx);", main_c)
        self.assertLess(
            main_c.find("arch_pre_subsys_selftest(bootctx);"),
            main_c.find("arch_boot_controllers(bootctx);"),
            "arch_pre_subsys_selftest must precede arch_boot_controllers in kernel_main",
        )

        self.assertIn("selftest_begin_run(arch_selftest_expected_late());", boot)
        run = boot.find("selftest_run_all();")
        begin = boot.find("selftest_begin_run(arch_selftest_expected_late());")
        self.assertLess(begin, run, "begin_run must precede early run_all")
        self.assertNotIn("selftest_end_run();", boot,
                         "END belongs after the scheduler late cases")
        # Every END-emitting branch of the handoff owns exactly one END.
        default = self._handoff_branch(handoff, "#elif defined(OS01_SELFTEST)")
        self.assertEqual(default.count("selftest_end_run();"), 1,
                         "the handoff must emit exactly one END")
        late = default.find("test_aarch64_scheduler_run();")
        end = default.find("selftest_end_run();")
        self.assertNotEqual(late, -1, "handoff must execute late cases")
        self.assertLess(late, end, "late cases must precede END")
        # The per-CPU tick variant is a SEPARATE branch with its own
        # single END; the ordinary variant's manifest is unchanged.
        tick = self._handoff_branch(handoff,
                                    "#elif defined(AARCH64_SCHED_TICK_TEST)")
        self.assertEqual(tick.count("selftest_end_run();"), 1,
                         "the tick variant must emit exactly one END")
        self.assertLess(tick.find("test_aarch64_sched_tick_run();"),
                        tick.find("selftest_end_run();"),
                        "the tick evidence batch must precede END")
        registry = _read_kernel_source("kernel/selftest/selftest.c")
        ids = re.findall(r'selftest_register_late\("(aarch64_sched_[a-z]+)"\)',
                         registry)
        self.assertEqual(ids, [
            "aarch64_sched_yield", "aarch64_sched_regs", "aarch64_sched_entry",
            "aarch64_sched_irq", "aarch64_sched_blocker", "aarch64_sched_reclaim",
            "aarch64_sched_idle", "aarch64_sched_timer", "aarch64_sched_ap",
        ])

    def test_aarch64_tick_variant_registers_its_own_seven_late_ids(self) -> None:
        """The tick variant declares EXACTLY its seven frozen case IDs."""
        registry = _read_kernel_source("kernel/selftest/selftest.c")
        branch = registry.split("#elif defined(__aarch64__) && "
                                "defined(AARCH64_SCHED_TICK_TEST)")
        self.assertEqual(len(branch), 2,
                         "the registry must own a tick-variant branch")
        ids = re.findall(r'selftest_register_late\("([a-z0-9-]+)"\)',
                         branch[1].split("#elif")[0])
        self.assertEqual(ids, [
            "tick-ready", "tick-idle", "tick-busy", "tick-yield",
            "tick-deadline", "tick-global", "tick-remote",
        ])


class KernelSelftestPipePlaceholderTests(unittest.TestCase):
    """The no-op ``pipe_basic`` must not be registered as a PASS (spec §5.2).

    ``pipe_basic`` was a no-op returning 0, so registering it produced a
    bogus PASS.  The registration list is compile-time data; the host
    contract is therefore a source-level read of the production registry.
    """

    SRC = "kernel/selftest/selftest.c"

    def test_registration_parses(self) -> None:
        ids = _registered_case_ids(self.SRC)
        self.assertGreaterEqual(
            len(ids), 5,
            f"parsed only {len(ids)} selftest_register() ids from {self.SRC} "
            "— the registration did not parse")

    def test_pipe_basic_is_not_registered(self) -> None:
        ids = _registered_case_ids(self.SRC)
        self.assertNotIn(
            "pipe_basic", ids,
            "pipe_basic is a no-op and must not be registered (it would "
            "emit a PASS); remove it or make it an explicit SKIP with a "
            "nonempty reason")

    def test_pipe_basic_noop_body_is_gone(self) -> None:
        """The former no-op body must not come back.

        The old ``test_pipe_basic`` was literally ``{ (void)0; return 0; }``,
        which produced a bogus PASS.  A future *real* pipe test may
        legitimately reuse the name, so this fixture forbids the no-op
        *body*, not the presence of the identifier — the "not registered"
        half is pinned by ``test_pipe_basic_is_not_registered``.
        """
        noop_body = re.search(
            r"int\s+test_pipe_basic\s*\([^)]*\)\s*"
            r"\{\s*\(void\)0\s*;\s*return\s+0\s*;\s*\}",
            _read_kernel_source(self.SRC))
        self.assertIsNone(
            noop_body,
            "the no-op test_pipe_basic body ((void)0; return 0;) must not "
            "remain — make it a real pipe test or an explicit SKIP")


class KernelSelftestCoordinatorContractTests(unittest.TestCase):
    """The C coordinator's suite id and records match ``parse_v1`` (Task 9)."""

    def test_suite_name_matches_parser(self) -> None:
        hdr = _read_kernel_source("kernel/include/selftest/result.h")
        m = re.search(r'#define\s+SELFTEST_SUITE_NAME\s+"([^"]+)"', hdr)
        self.assertIsNotNone(
            m, "kernel/include/selftest/result.h must define "
               "SELFTEST_SUITE_NAME")
        self.assertEqual(
            m.group(1), SUITE,
            "the C suite id must equal the id the host parser uses")

    def test_emits_every_protocol_record(self) -> None:
        src = _read_kernel_source("kernel/selftest/result.c")
        for rec in ("[TEST] START v=1 suite=", "[TEST] SELECT ",
                    "[TEST] BEGIN ", "[TEST] PASS ", "[TEST] FAIL ",
                    "[TEST] END suite="):
            self.assertIn(
                rec, src,
                f"kernel/selftest/result.c must emit {rec!r}")
        self.assertIn("total=%d passed=%d failed=%d skipped=%d", src,
                      "the END record must carry the v1 totals")

    def test_begin_declares_selection_before_any_begin(self) -> None:
        # selftest_begin_run() emits START + every SELECT before the run
        # loop emits any BEGIN, as parse_v1 requires.
        src = _read_kernel_source("kernel/selftest/result.c")
        begin_run = src.find("selftest_begin_run")
        run_all = src.find("int selftest_run_all")
        self.assertNotEqual(begin_run, -1, "selftest_begin_run not found")
        self.assertNotEqual(run_all, -1, "selftest_run_all not found")
        self.assertLess(
            begin_run, run_all,
            "selftest_begin_run must precede selftest_run_all")
        declare = src.find("[TEST] SELECT ", begin_run, run_all)
        self.assertNotEqual(declare, -1,
                            "begin_run must emit the SELECT records")

    def test_end_run_follows_every_late_record(self) -> None:
        # A hanging scheduled case must not be able to emit END: the
        # single END is issued only after ALL selftest_record_late()
        # calls, so a late case that never returns never reaches
        # selftest_end_run().
        #
        # Phase 2 of the aarch64 EL1 scheduler plan moved the x86 system
        # startup out of kernel/sched/core.c into the x86-only
        # kernel/arch/x86_64/cpu/sched_boot.c (the arch-neutral core must
        # not name the x86 late selftests).  The contract is unchanged —
        # only the file that holds the calls moved.  The init PID 1 design
        # added the init_pid case; the ARCH-6 block-cache plan added the
        # bcache_smp_coherence case; this count moves WITH the real
        # registrations, never as a standalone constant.  P4 Task 12b
        # added the conditional dynamic_smp_last_cpu case (registered/
        # recorded only when num_cpus > 8); Task 6 added x86_fork_rollback
        # and conditional x86_fork_truncate (num_cpus >= 2); monitor
        # parked ⑥ added sched_accounting: fourteen record calls now,
        # all still before the single END.
        src = _read_kernel_source(X86_SCHED_BOOT_SRC)
        records = [m.start() for m in
                   re.finditer(r"selftest_record_late\(", src)]
        self.assertEqual(
            len(records), 14,
            f"{X86_SCHED_BOOT_SRC} must record all fourteen scheduled (late) "
            "cases")
        # Scope to the real CALL site: the file also mentions
        # selftest_end_run() in its header comment and in a comment above
        # the call, so match the statement form `selftest_end_run();`.
        ends = [m.start() for m in re.finditer(r"selftest_end_run\(\);", src)]
        self.assertEqual(
            len(ends), 1,
            f"{X86_SCHED_BOOT_SRC} must issue exactly one selftest_end_run() "
            "call")
        end = ends[0]
        self.assertLess(
            max(records), end,
            "selftest_end_run() must follow every selftest_record_late(); "
            "otherwise a hanging late case could still emit END")


# ────────────────────────────────────────────────────────────────────
# intr-dispatch Task 6 — the recovery-marker gate (require_intr_dispatch).
# ────────────────────────────────────────────────────────────────────

# The exact marker kernel/selftest/test_uaccess.c emits (Task 5), only
# after every assertion AND every cleanup step succeeded.
INTR_DISPATCH_MARKER = "[selftest] uaccess: dispatch longjmp restore OK"


class KernelSelftestIntrDispatchGateTests(unittest.TestCase):
    """``v1_failures(..., require_intr_dispatch=True)`` named fixtures.

    The gate layers three additional requirements on a valid protocol-v1
    trace (spec §9.3 item 5): ``uaccess`` and ``msr_safe`` were SELECTed,
    both reached terminal PASS, and the Task 5 marker appears exactly
    once **inside** the uaccess BEGIN..PASS interval.  The default
    (``require_intr_dispatch=False``) enforces nothing x86-specific, so
    the aarch64 harness is unaffected.
    """

    def _gate(self, chunks, *, require=True) -> List[str]:
        text = b"".join(chunks).decode()
        return v1_failures(text, require_intr_dispatch=require)

    def _trace(self, *, uaccess_pass=True, marker_count=1,
               marker_case="uaccess", extra_before_end=(),
               **kw) -> List[bytes]:
        """A v1 trace over deep_copy_argv_empty + uaccess + msr_safe.

        ``marker_case`` moves the marker into another case's interval;
        ``marker_count`` 0 removes it, 2 duplicates it.  The marker is
        only emitted for a case that is actually present.
        """
        ids = ["deep_copy_argv_empty", "uaccess", "msr_safe", "x86_intr"]
        failed = [] if uaccess_pass else ["uaccess"]
        chunks = _kernel_v1_trace(
            ids, [], failed=failed, marker_count=0, **kw)
        if marker_count:
            marker = (INTR_DISPATCH_MARKER + "\n").encode()
            anchor = (f"[TEST] BEGIN {marker_case}\n").encode()
            if marker_case == "uaccess" and not uaccess_pass:
                anchor = b"[TEST] FAIL uaccess reason=assertion_failure\n"
            idx = chunks.index(anchor)
            chunks[idx + 1:idx + 1] = [marker] * marker_count
        for extra in extra_before_end:
            chunks.insert(len(chunks) - 1, extra)
        return chunks

    # ── positive ────────────────────────────────────────────────

    def test_phase2_requires_live_x86_intr_case(self):
        errors = self._gate(_kernel_v1_trace(["uaccess", "msr_safe"], []))
        self.assertTrue(any("x86_intr" in e for e in errors), errors)

    def test_complete_trace_with_single_marker_passes(self):
        self.assertEqual(self._gate(self._trace()), [])

    def test_default_gate_does_not_require_intr_dispatch(self):
        # The generic parse API must stay architecture-neutral: with the
        # option off, a valid trace without uaccess/msr_safe passes.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty"], ["mutex_basic"],
                                  marker_count=0)
        self.assertEqual(self._gate(chunks, require=False), [])

    def test_aarch64_style_trace_is_unaffected(self):
        # The aarch64 boot-only selection never contains uaccess/msr_safe;
        # it must still pass the default gate.
        chunks = _kernel_v1_trace(["slab_alloc_free", "aarch64_pt_vmm"], [],
                                  marker_count=0)
        self.assertEqual(self._gate(chunks, require=False), [])

    # ── negative: marker problems ───────────────────────────────

    def test_missing_marker_fails(self):
        errors = self._gate(self._trace(marker_count=0))
        self.assertTrue(errors)
        self.assertTrue(any("marker" in e for e in errors), errors)

    def test_broken_intr_dispatch_marker_is_reported(self):
        """Every broken intr-dispatch marker must be reported by the gate.

        One subTest per broken shape:

        * a duplicated marker — it must appear exactly once;
        * a marker emitted between msr_safe's BEGIN and PASS — outside
          the uaccess interval, so the gate must reject it even though it
          appears exactly once in a fully passing trace;
        * a uaccess case that fails instead of passing.
        """
        cases = [
            ("duplicated-marker", {"marker_count": 2}, "exactly once"),
            ("marker-in-wrong-case", {"marker_case": "msr_safe"}, "uaccess"),
            ("uaccess-fail-terminal",
             {"uaccess_pass": False, "marker_count": 0}, "uaccess"),
        ]
        for name, kwargs, expected_substring in cases:
            with self.subTest(case=name):
                errors = self._gate(self._trace(**kwargs))
                self.assertTrue(any(expected_substring in e for e in errors),
                                errors)

    def test_marker_with_wrong_letter_case_fails(self):
        # The marker is matched case-sensitively: a mangled letter case
        # ("... restore ok") is not the recovery evidence and must be
        # rejected exactly like a missing marker.
        chunks = self._trace(marker_count=0)
        mangled = INTR_DISPATCH_MARKER.replace("restore OK", "restore ok")
        self.assertNotEqual(mangled, INTR_DISPATCH_MARKER)
        anchor = b"[TEST] BEGIN uaccess\n"
        idx = chunks.index(anchor)
        chunks[idx + 1:idx + 1] = [(mangled + "\n").encode()]
        errors = self._gate(chunks)
        self.assertTrue(any("marker" in e for e in errors), errors)

    def test_marker_outside_interval_fails(self):
        # Emitted after the END record — once, but not between the uaccess
        # BEGIN and its PASS.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty", "uaccess",
                                   "msr_safe", "x86_intr"], [], marker_count=0)
        chunks.append((INTR_DISPATCH_MARKER + "\n").encode())
        errors = self._gate(chunks)
        self.assertTrue(any("interval" in e for e in errors), errors)

    # ── negative: protocol problems the gate must not forgive ──

    def test_legacy_only_log_is_rejected_even_with_marker(self):
        # A complete legacy summary plus the marker but NO protocol-v1
        # records: the gate parses through parse_v1 only — no legacy
        # fallback — so this must fail.
        text = (
            "[selftest] running built-in tests...\n"
            "[selftest] uaccess... PASS\n"
            "[selftest] uaccess: dispatch longjmp restore OK\n"
            "[selftest] msr_safe... PASS\n"
            "[selftest] 31 total: 31 passed, 0 failed\n"
            "[selftest] done\n"
            "[selftest] task tests done\n"
        )
        errors = v1_failures(text, require_intr_dispatch=True)
        self.assertTrue(errors)

    def test_cases_not_selected_fails(self):
        # BEGIN/PASS for uaccess/msr_safe without their SELECT records:
        # parse_v1 rejects the unselected BEGIN, and the selection check
        # fails too.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty", "uaccess",
                                   "msr_safe", "x86_intr"], [], marker_count=0)
        chunks = [c for c in chunks
                  if not c.startswith(b"[TEST] SELECT uaccess")
                  and not c.startswith(b"[TEST] SELECT msr_safe")
                  and not c.startswith(b"[TEST] START")]
        chunks.insert(1, b"[TEST] START v=1 suite=kernel-selftest "
                         b"expected=1\n")
        errors = self._gate(chunks)
        self.assertTrue(any("SELECT" in e or "uaccess" in e
                            for e in errors), errors)

    def test_missing_end_fails(self):
        errors = self._gate(self._trace(end=False))
        self.assertTrue(errors)

    def test_fail_after_marker_still_fails(self):
        # The gate must not stop at the marker: msr_safe FAILing after
        # uaccess passed (with its marker) still fails the run.
        chunks = _kernel_v1_trace(["deep_copy_argv_empty", "uaccess",
                                   "msr_safe", "x86_intr"], [], failed=["msr_safe", "x86_intr"])
        errors = self._gate(chunks)
        self.assertTrue(any("msr_safe" in e for e in errors), errors)


class KernelSelftestScriptModeTests(unittest.TestCase):
    """The runner works when invoked the way ``run.mk`` invokes it (Ruling 7).

    ``mk/components/run.mk`` runs ``python3 qemutests/run_kernel_selftest.py
    ...`` as a *script* — ``sys.path[0]`` is then the ``qemutests/``
    directory, not the repo root.  Module-mode imports hide script-mode
    breakage; these fixtures exercise the real entry point.
    """

    RUNNER = ROOT / "qemutests" / "run_kernel_selftest.py"

    def test_script_mode_help_exits_zero(self) -> None:
        proc = subprocess.run(
            [sys.executable, "-I", str(self.RUNNER), "--help"],
            cwd=str(ROOT), capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("--firmware", proc.stdout)

    def test_script_mode_resolves_real_harness(self) -> None:
        probe = (
            "import importlib.util\n"
            f"spec = importlib.util.spec_from_file_location('rks', "
            f"{str(self.RUNNER)!r})\n"
            "m = importlib.util.module_from_spec(spec)\n"
            "spec.loader.exec_module(m)\n"
            "for name in ('ProcessSession', 'RunArchive', 'RunReport',\n"
            "             'parse_v1', 'v1_failures'):\n"
            "    assert getattr(m, name) is not None, name\n"
            "print('OK')\n"
        )
        proc = subprocess.run(
            [sys.executable, "-I", "-c", probe],
            cwd=str(ROOT), capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("OK", proc.stdout)


if __name__ == '__main__':
    unittest.main()


class KernelSelftestProtoV2Tests(unittest.TestCase):
    """Verify @OS01EV v=2 event stream framing for kernel selftest suites."""

    def test_v2_suite_lifecycle_and_panic_detection(self):
        from qemutests.harness.proto_v2 import TestChanParser, format_v2_frame

        frames = [
            format_v2_frame(1, {"ev": "suite_start", "suite": "kernel_selftest", "expected": 2}),
            format_v2_frame(2, {"ev": "case_start", "suite": "kernel_selftest", "id": "ktest_a"}),
            format_v2_frame(3, {"ev": "case_end", "suite": "kernel_selftest", "id": "ktest_a", "status": "pass"}),
            format_v2_frame(4, {"ev": "case_start", "suite": "kernel_selftest", "id": "ktest_b"}),
            format_v2_frame(5, {"ev": "case_end", "suite": "kernel_selftest", "id": "ktest_b", "status": "pass"}),
            format_v2_frame(6, {"ev": "suite_end", "suite": "kernel_selftest", "total": 2, "passed": 2, "failed": 0, "skipped": 0}),
        ]
        parser = TestChanParser()
        parser.feed(b"".join(frames))
        res = parser.finish()
        self.assertTrue(res.ok, res.errors)
        self.assertEqual(len(res.events), 6)
        self.assertIsNone(res.panic_payload)

        # Panic frame must set saw_panic
        p2 = TestChanParser()
        p2.feed(format_v2_frame(1, {"ev": "panic", "msg": "ktest controlled panic"}))
        r2 = p2.finish()
        self.assertIsNotNone(r2.panic_payload)
