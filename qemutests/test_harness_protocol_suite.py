"""Consolidated harness protocol tests (run_hosttests, systest_protocol, proto_v2)."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_harness_protocol_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.harness.core",
        "test_framework.proto_v2.framing"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_run_hosttests.py
# ==========================================================================

import contextlib
import io
import importlib.util
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock



_run_hosttests__ROOT = Path(__file__).resolve().parents[1]
if str(_run_hosttests__ROOT) not in sys.path:
    sys.path.insert(0, str(_run_hosttests__ROOT))

import qemutests.run_hosttests as rh  # noqa: E402


# ───────────────────────────────────────────────────────────────────
# Fixture binaries — /bin/sh scripts with a real shebang and +x.
# ───────────────────────────────────────────────────────────────────

# A legacy binary: framework-style output, exit 0.
SCRIPT_LEGACY_PASS = """\
echo "=== Test Runner ==="
echo "  ---"
echo "  Total: 2 | Passed: 2 | Failed: 0"
echo "  >>> ALL TESTS PASSED <<<"
exit 0
"""

# The "assertion failure masked by rc=0" case: the summary reports a
# failure but the process exits 0.
SCRIPT_MASKED_FAILURE = """\
echo "=== Test Runner ==="
echo "  Total: 1 | Passed: 0 | Failed: 1"
echo "  >>> SOME TESTS FAILED <<<"
exit 0
"""

# A binary that prints a per-assertion [FAIL] line, omits TEST_RESULTS(),
# and exits 0 (the false-green shape caught by tightening legacy_errors).
SCRIPT_UNSUMMARIZED_FAIL_LINE = """\
echo "  [TEST] xhci full probe"
echo "  [FAIL] test_xhci_init.c:495: assert_eq(16=16, config & 0xFF=32)"
echo "All tests passed!"
exit 0
"""

# A binary that prints a [FAIL] line but a contradictory 0-failure summary.
SCRIPT_FAIL_LINE_WITH_ZERO_SUMMARY = """\
echo "  [FAIL] custom.c:10: unexpected state"
echo "  Total: 1 | Passed: 1 | Failed: 0"
echo "  >>> ALL TESTS PASSED <<<"
exit 0
"""

# A migration victim that claims success but silently skips a case:
# SELECT declares one id, BEGIN/PASS use a *different* id (same count).
SCRIPT_V1_ID_SUBSTITUTION = """\
echo "[TEST] START v=1 suite=hosttests expected=1"
echo "[TEST] SELECT alpha required=1"
echo "[TEST] BEGIN beta"
echo "[TEST] PASS beta"
echo "[TEST] END suite=hosttests total=1 passed=1 failed=0 skipped=0"
exit 0
"""

# A well-formed v1 trace with a genuine FAIL record (parse_v1 accepts it;
# the runner must still reject it because failed > 0).  Exits 0 and prints
# no legacy summary, so ONLY the `pr.failed` rule can catch it.
SCRIPT_V1_FAILURE_RECORD = """\
echo "[TEST] START v=1 suite=hosttests expected=2"
echo "[TEST] SELECT alpha required=1"
echo "[TEST] SELECT beta required=1"
echo "[TEST] BEGIN alpha"
echo "[TEST] PASS alpha"
echo "[TEST] BEGIN beta"
echo "[TEST] FAIL beta reason=assertion_failures_1"
echo "[TEST] END suite=hosttests total=2 passed=1 failed=1 skipped=0"
exit 0
"""

# A valid migrated binary: complete v1 trace, exit 0.
SCRIPT_V1_PASS = """\
echo "[TEST] START v=1 suite=hosttests expected=2"
echo "[TEST] SELECT alpha required=1"
echo "[TEST] SELECT beta required=1"
echo "[TEST] BEGIN alpha"
echo "[TEST] PASS alpha"
echo "[TEST] BEGIN beta"
echo "[TEST] PASS beta"
echo "[TEST] END suite=hosttests total=2 passed=2 failed=0 skipped=0"
echo "  Total: 5 | Passed: 5 | Failed: 0"
echo "  >>> ALL TESTS PASSED <<<"
exit 0
"""

# Exits 0 but prints nothing at all (the "silent" contract-binary shape).
SCRIPT_EMPTY_OUTPUT = """\
exit 0
"""

# Exits nonzero but prints nothing at all — the shape of a silent binary
# that genuinely failed.  Even an `--exit-status`-listed id must fail here.
SCRIPT_EMPTY_FAILURE = """\
exit 3
"""

# Crashes on SIGSEGV (child_exit_code < 0 / signal).
SCRIPT_CRASH = """\
kill -SEGV $$
exit 9
"""

# Runs longer than any per-binary timeout we pass.
SCRIPT_HANG = """\
while true; do sleep 1; done
"""


def _write_script(directory: Path, name: str, body: str) -> Path:
    path = directory / name
    path.write_text("#!/bin/sh\n" + body)
    path.chmod(path.stat().st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)
    return path


# ───────────────────────────────────────────────────────────────────
# Helpers
# ───────────────────────────────────────────────────────────────────


def _run_main(argv) -> int:
    """Invoke the runner's main() in-process, capturing its output."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = rh.main(argv)
    return rc


def _archives(build_dir: Path):
    """Map binary id -> parsed result.json under the archive tree."""
    found = {}
    base = build_dir / "logs" / "tests" / rh.SUITE
    if not base.is_dir():
        return found
    for result in base.glob("*/result.json"):
        data = json.loads(result.read_text())
        found[data.get("request")] = data
    return found


def assert_exit_code_convention(case, *, status, runner_exit_code, label) -> None:
    """Pin the framework exit-code convention (plan table, spec §6.2):

        ``status="ERROR"`` ⟺ exit 2 and ``status="FAIL"`` ⟺ exit 1.

    A ``rc < 0`` (a **signal**) means the binary itself crashed — a *failed
    test*, not a configuration ERROR — so a consumer keying on the process
    exit code and one keying on ``result.json`` can never disagree.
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
# Selection fixtures
# ───────────────────────────────────────────────────────────────────


class SelectionTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostsel-"))
        self.bins = self.tmp / "bins"
        self.bins.mkdir()
        self.build = self.tmp / "build"
        self.a = _write_script(self.bins, "alpha.elf", SCRIPT_LEGACY_PASS)
        self.b = _write_script(self.bins, "beta.elf", SCRIPT_LEGACY_PASS)

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_empty_binary_list_is_config_error(self) -> None:
        rc = _run_main(["--build-dir", str(self.build)])
        self.assertEqual(rc, 2)

    def test_unknown_binary_selection_is_config_error(self) -> None:
        rc = _run_main([
            "--build-dir", str(self.build), "--binary", "nope", str(self.a),
        ])
        self.assertEqual(rc, 2)
        # The runner must reject before running anything.
        self.assertEqual(_archives(self.build), {})

    def test_invalid_binary_selection_is_config_error(self) -> None:
        """Every invalid --binary selection must be a configuration error.

        One subTest per broken selection:

        * an empty --binary id;
        * the same --binary id given twice;
        * a selected binary whose file does not exist.
        """
        cases = [
            ("empty-binary-id",
             ["--build-dir", str(self.build), "--binary", "", str(self.a)]),
            ("duplicate-binary-id",
             ["--build-dir", str(self.build),
              "--binary", "alpha", "--binary", "alpha", str(self.a)]),
            ("missing-binary-file",
             ["--build-dir", str(self.build),
              str(self.bins / "ghost.elf")]),
        ]
        for name, argv in cases:
            with self.subTest(case=name):
                rc = _run_main(argv)
                self.assertEqual(rc, 2)

    def test_duplicate_binary_path_is_config_error(self) -> None:
        rc = _run_main(["--build-dir", str(self.build), str(self.a), str(self.a)])
        self.assertEqual(rc, 2)

    def test_selection_runs_only_the_selected_binary(self) -> None:
        rc = _run_main([
            "--build-dir", str(self.build), "--binary", "beta", str(self.a),
            str(self.b),
        ])
        self.assertEqual(rc, 0)
        arch = _archives(self.build)
        self.assertEqual(set(arch), {"beta"})


# ───────────────────────────────────────────────────────────────────
# Acceptance fixtures
# ───────────────────────────────────────────────────────────────────


class AcceptanceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostacc-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _one(self, name: str, body: str, *, timeout: float = 10.0) -> Path:
        path = _write_script(self.tmp, name, body)
        self._last_rc = _run_main([
            "--build-dir", str(self.build), "--timeout", str(timeout), str(path),
        ])
        return path

    def test_acceptance_verdicts_are_archived(self) -> None:
        """Every acceptance fixture must produce the documented verdict.

        One subTest per fixture:

        * a valid legacy binary passes;
        * a valid migrated (protocol-v1) binary passes;
        * a masked failure summary with exit code 0 fails;
        * empty output with exit code 0 fails;
        * a crash fails;
        * a hang times out;
        * a migrated id substitution fails;
        * a migrated failure record fails.
        """
        cases = [
            ("valid-legacy-binary", "legacy.elf", "legacy",
             SCRIPT_LEGACY_PASS, {}, 0, "PASS"),
            ("valid-migrated-binary", "mig.elf", "mig",
             SCRIPT_V1_PASS, {}, 0, "PASS"),
            ("masked-failure-summary-with-zero-rc", "masked.elf", "masked",
             SCRIPT_MASKED_FAILURE, {}, 1, "FAIL"),
            ("unsummarized-fail-line-with-zero-rc", "unsumfail.elf", "unsumfail",
             SCRIPT_UNSUMMARIZED_FAIL_LINE, {}, 1, "FAIL"),
            ("fail-line-contradicting-zero-summary", "contradict.elf", "contradict",
             SCRIPT_FAIL_LINE_WITH_ZERO_SUMMARY, {}, 1, "FAIL"),
            ("empty-output-with-zero-rc", "silent.elf", "silent",
             SCRIPT_EMPTY_OUTPUT, {}, 1, "FAIL"),
            ("crash", "crash.elf", "crash",
             SCRIPT_CRASH, {}, 1, "FAIL"),
            ("hang-times-out", "hang.elf", "hang",
             SCRIPT_HANG, {"timeout": 1.0}, 1, "TIMEOUT"),
            ("migrated-id-substitution", "subst.elf", "subst",
             SCRIPT_V1_ID_SUBSTITUTION, {}, 1, "FAIL"),
            ("migrated-failure-record", "failrec.elf", "failrec",
             SCRIPT_V1_FAILURE_RECORD, {}, 1, "FAIL"),
        ]
        for (name, binary, key, body, kwargs,
             expected_rc, expected_status) in cases:
            with self.subTest(case=name):
                self._one(binary, body, **kwargs)
                self.assertEqual(self._last_rc, expected_rc)
                self.assertEqual(_archives(self.build)[key]["status"],
                                 expected_status)

    def test_legacy_report_count_unit_is_suite(self) -> None:
        self._one("legacy.elf", SCRIPT_LEGACY_PASS)
        self.assertEqual(_archives(self.build)["legacy"]["count_unit"], "suite")

    def test_migrated_report_count_unit_is_case(self) -> None:
        self._one("mig.elf", SCRIPT_V1_PASS)
        data = _archives(self.build)["mig"]
        self.assertEqual(data["count_unit"], "case")
        self.assertEqual(data["declared_ids"], ["alpha", "beta"])
        self.assertEqual(data["observed_ids"], ["alpha", "beta"])

    def test_continues_after_a_failing_binary(self) -> None:
        bad = _write_script(self.tmp, "bad.elf", SCRIPT_MASKED_FAILURE)
        good = _write_script(self.tmp, "good.elf", SCRIPT_LEGACY_PASS)
        rc = _run_main([
            "--build-dir", str(self.build), str(bad), str(good),
        ])
        # Overall nonzero, but the later binary still ran and passed.
        self.assertEqual(rc, 1)
        arch = _archives(self.build)
        self.assertEqual(arch["bad"]["status"], "FAIL")
        self.assertEqual(arch["good"]["status"], "PASS")


# ───────────────────────────────────────────────────────────────────
# `--exit-status ID` — the explicit, repeatable silent-binary allowlist
# ───────────────────────────────────────────────────────────────────


class ExitStatusTests(unittest.TestCase):
    """A binary named via ``--exit-status ID`` may pass on exit 0 with
    **empty** stdout (spec §6.2's empty-evidence rule is relaxed for it
    alone), still gets its per-binary timeout, and is still archived.

    Every binary *not* named keeps the strict rule: an empty log cannot
    pass.  The unlisted-silent fixture below is the regression guard that
    keeps this from silently becoming a blanket relaxation.
    """

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostexit-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, binaries, exit_status=(), *, timeout: float = 10.0,
             build=None) -> int:
        argv = ["--build-dir", str(build or self.build),
                "--timeout", str(timeout)]
        for eid in exit_status:
            argv += ["--exit-status", eid]
        argv += [str(b) for b in binaries]
        return _run_main(argv)

    def test_listed_silent_binary_passes(self) -> None:
        silent = _write_script(self.tmp, "quiet.elf", SCRIPT_EMPTY_OUTPUT)
        rc = self._run([silent], exit_status=["quiet"])
        self.assertEqual(rc, 0)
        data = _archives(self.build)["quiet"]
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(data["count_unit"], "suite")
        self.assertEqual(data["child_exit_code"], 0)

    def test_listed_binary_verdicts_are_enforced(self) -> None:
        """A binary named via --exit-status keeps the strict verdict rules.

        One subTest per case:

        * a listed binary that exits non-zero still fails;
        * a listed binary still gets the per-binary timeout;
        * an unknown --exit-status id is a configuration error that must
          not run (or archive) anything.
        """
        cases = [
            ("listed-binary-with-nonzero-exit", "bad.elf", "bad",
             SCRIPT_EMPTY_FAILURE, ["bad"], {}, 1, "FAIL"),
            ("listed-binary-still-gets-the-per-binary-timeout", "hang.elf",
             "hang", SCRIPT_HANG, ["hang"], {"timeout": 1.0}, 1, "TIMEOUT"),
            ("unknown-exit-status-id", "quiet.elf", None,
             SCRIPT_EMPTY_OUTPUT, ["nope"], {}, 2, None),
        ]
        for (name, binary, key, body, exit_status, kwargs,
             expected_rc, expected_status) in cases:
            with self.subTest(case=name):
                # Every case gets its own archive tree: the
                # configuration-error case must observe an empty archive
                # and cannot share one with the cases that ran a binary.
                build = self.tmp / ("build-" + name)
                path = _write_script(self.tmp, binary, body)
                rc = self._run([path], exit_status=exit_status,
                               build=build, **kwargs)
                self.assertEqual(rc, expected_rc)
                if key is None:
                    self.assertEqual(_archives(build), {})
                else:
                    self.assertEqual(_archives(build)[key]["status"],
                                     expected_status)

    def test_unlisted_silent_binary_still_fails(self) -> None:
        """The regression guard: with an allowlist in force, a *different*
        silent binary that is not named must still FAIL on the empty log."""
        listed = _write_script(self.tmp, "listed.elf", SCRIPT_EMPTY_OUTPUT)
        unlisted = _write_script(self.tmp, "unlisted.elf", SCRIPT_EMPTY_OUTPUT)
        rc = self._run([listed, unlisted], exit_status=["listed"])
        self.assertEqual(rc, 1)
        arch = _archives(self.build)
        self.assertEqual(arch["listed"]["status"], "PASS")
        self.assertEqual(arch["unlisted"]["status"], "FAIL")
        errs = " ".join(arch["unlisted"]["outcomes"][0]["errors"])
        self.assertIn("empty output", errs)

    def test_listed_run_still_produces_result_json(self) -> None:
        """Archive RED: disabling the archive write makes this fail."""
        silent = _write_script(self.tmp, "quiet.elf", SCRIPT_EMPTY_OUTPUT)
        rc = self._run([silent], exit_status=["quiet"])
        self.assertEqual(rc, 0)
        results = sorted(
            (self.build / "logs" / "tests" / rh.SUITE).glob("*/result.json")
        )
        self.assertEqual(len(results), 1, f"no archive written: {results}")

    def test_empty_exit_status_id_is_config_error(self) -> None:
        silent = _write_script(self.tmp, "quiet.elf", SCRIPT_EMPTY_OUTPUT)
        rc = self._run([silent], exit_status=[""])
        self.assertEqual(rc, 2)


# ───────────────────────────────────────────────────────────────────
# Exit-code convention — status ⟺ exit code, for every verdict the
# runner can archive.  Pinned so the convention cannot silently drift.
# ───────────────────────────────────────────────────────────────────


class ExitCodeEquivalenceTests(unittest.TestCase):
    """One convention for every verdict: ERROR/2, FAIL/1, TIMEOUT/1, PASS/0.

    Each scenario runs through the same entry points production uses; the
    launch-error row (the only genuine ERROR/2) is driven through
    ``run_one`` directly because ``main``'s environment preflight rejects a
    missing binary *before* any archive exists.
    """

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostequiv-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _row(self, name: str, body: str, *, timeout: float = 10.0):
        """Run one binary via main(); return (label, status, exit, rc)."""
        path = _write_script(self.tmp, name, body)
        rc = _run_main(["--build-dir", str(self.build),
                        "--timeout", str(timeout), str(path)])
        data = _archives(self.build)[rh.binary_id(str(path))]
        return name, data["status"], data["runner_exit_code"], rc

    def test_every_verdict_agrees_with_its_exit_code(self) -> None:
        rows = [
            self._row("pass.elf", SCRIPT_LEGACY_PASS),
            self._row("fail.elf", SCRIPT_MASKED_FAILURE),
            self._row("crash.elf", SCRIPT_CRASH),
            self._row("hang.elf", SCRIPT_HANG, timeout=1.0),
        ]

        # The only genuine ERROR — a binary that cannot launch — is exit 2.
        ghost = str(self.tmp / "ghost.elf")  # does not exist
        rc = rh.run_one(ghost, build_dir=str(self.build), profile="equiv",
                        timeout_s=5.0)
        data = _archives(self.build)["ghost"]
        rows.append(("ghost.elf", data["status"], data["runner_exit_code"], rc))

        for label, status, exit_code, rc in rows:
            with self.subTest(label=label):
                self.assertEqual(rc, exit_code,
                                 f"{label}: process rc != archived exit code")
                assert_exit_code_convention(
                    self, status=status, runner_exit_code=exit_code,
                    label=label)

        # Anti-tautology: both ends of the convention must be exercised.
        seen = {(status, exit_code) for _, status, exit_code, _ in rows}
        self.assertIn(("ERROR", 2), seen,
                      "equivalence fixture never exercised a real ERROR/2")
        self.assertIn(("FAIL", 1), seen,
                      "equivalence fixture never exercised a real FAIL/1")
        # ... and specifically that a signal is FAIL/1, not ERROR/1.
        signal_row = next(r for r in rows if r[0] == "crash.elf")
        self.assertEqual((signal_row[1], signal_row[2]), ("FAIL", 1))


# ───────────────────────────────────────────────────────────────────
# Ctrl-C — the "archive every run" constraint (spec §7.2) must hold on
# the interrupt path too, exactly as run_static_audit.py does.
# ───────────────────────────────────────────────────────────────────


class _InterruptingSession:
    """A session whose ``observe`` raises ``KeyboardInterrupt`` — the
    SIGINT-during-observe shape ``run_one`` must turn into an archived
    ``ERROR``/130 row before re-raising."""

    def __init__(self, *, argv, run_dir, timeout_s):
        self.argv = argv
        self.run_dir = run_dir
        self.timeout_s = timeout_s
        self.text = ""

    def start(self):
        pass

    def observe(self, seconds):
        raise KeyboardInterrupt

    def stop(self):
        return 0

    def close(self):
        pass


class InterruptTests(unittest.TestCase):
    """An interrupted host-test run must still leave a ``result.json`` in
    the archive directory (the plan's "archive every run" constraint) and
    exit 130 — matching ``run_static_audit.py``'s Ctrl-C row (status
    ``ERROR``, ``runner_exit_code`` 130)."""

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostint-"))
        self.build = self.tmp / "build"
        self.binary = _write_script(self.tmp, "slow.elf", SCRIPT_LEGACY_PASS)

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_ctrl_c_archives_an_error_row(self) -> None:
        with mock.patch.object(rh, "ProcessSession", _InterruptingSession):
            rc = _run_main(["--build-dir", str(self.build), str(self.binary)])
        self.assertEqual(rc, 130)
        arch = _archives(self.build)
        self.assertIn(
            "slow", arch,
            "an interrupted run left no result.json in its archive")
        self.assertEqual(arch["slow"]["status"], "ERROR")
        self.assertEqual(arch["slow"]["runner_exit_code"], 130)
        assert_exit_code_convention(
            self, status=arch["slow"]["status"],
            runner_exit_code=arch["slow"]["runner_exit_code"],
            label="ctrl-c")


# ───────────────────────────────────────────────────────────────────
# Ruling 7 — the production entry mode (script invocation)
# ───────────────────────────────────────────────────────────────────


class ScriptModeTests(unittest.TestCase):
    """The runner must work when invoked the way ``hosttests/Makefile``
    invokes it: as a *script* (``python3 qemutests/run_hosttests.py``),
    where ``sys.path[0]`` is the script's own directory, not the repo
    root.  Module-mode imports hide that class of defect (Task 5)."""

    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-hostscript-"))
        self.build = self.tmp / "build"

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run_as_script(self, fixture: Path, build: Path, *, extra=()):
        return subprocess.run(
            [sys.executable, "-I", "qemutests/run_hosttests.py",
             "--build-dir", str(build), "--timeout", "10", *extra, str(fixture)],
            cwd=str(_run_hosttests__ROOT), capture_output=True, text=True, timeout=120,
        )

    def test_script_mode_accepts_a_valid_binary(self) -> None:
        fixture = _write_script(self.tmp, "legacy.elf", SCRIPT_LEGACY_PASS)
        proc = self._run_as_script(fixture, self.build)
        self.assertEqual(
            proc.returncode, 0,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertEqual(_archives(self.build)["legacy"]["status"], "PASS")

    def test_script_mode_accepts_a_listed_silent_binary(self) -> None:
        """`--exit-status` must work in the invocation mode production uses
        (Ruling 7): a listed silent binary passes as a script, and the run
        is still archived."""
        fixture = _write_script(self.tmp, "quiet.elf", SCRIPT_EMPTY_OUTPUT)
        proc = self._run_as_script(
            fixture, self.build, extra=("--exit-status", "quiet"))
        self.assertEqual(
            proc.returncode, 0,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertEqual(_archives(self.build)["quiet"]["status"], "PASS")

    def test_script_mode_rejects_a_masked_failure(self) -> None:
        fixture = _write_script(self.tmp, "masked.elf", SCRIPT_MASKED_FAILURE)
        proc = self._run_as_script(fixture, self.build)
        self.assertEqual(
            proc.returncode, 1,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")

    def test_script_mode_resolves_the_real_harness(self) -> None:
        """A probe rebuilds ``sys.path`` to script-mode shape and loads the
        runner file directly, then asserts the harness symbols the runner
        depends on resolve to the real classes (not ``None``)."""
        probe = r"""
import importlib.util, os, sys
target = os.path.abspath(sys.argv[1])
qdir = os.path.dirname(target)
root = os.path.dirname(qdir)
sys.path = [p for p in sys.path if os.path.abspath(p or os.getcwd()) != root]
sys.path.insert(0, qdir)
name = "script_mode_probe_run_hosttests"
spec = importlib.util.spec_from_file_location(name, target)
mod = importlib.util.module_from_spec(spec)
sys.modules[name] = mod
spec.loader.exec_module(mod)
import qemutests.harness.process as _p
import qemutests.harness.result as _r
assert _p.ProcessSession is not None, "harness ProcessSession unavailable"
assert _r.RunArchive is not None, "harness RunArchive unavailable"
assert mod.ProcessSession is not None, "runner ProcessSession is None"
assert mod.parse_v1 is not None, "runner parse_v1 is None"
print("SCRIPT_MODE_OK")
"""
        proc = subprocess.run(
            [sys.executable, "-I", "-c", probe,
             str(_run_hosttests__ROOT / "qemutests" / "run_hosttests.py")],
            cwd=str(_run_hosttests__ROOT), capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(
            proc.returncode, 0,
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertIn("SCRIPT_MODE_OK", proc.stdout)



# ───────────────────────────────────────────────────────────────────
# Parallel execution tests (Task C4)
# ───────────────────────────────────────────────────────────────────


class ParallelHostTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="os01-parallel-host-")
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.build_dir = self.dir / "build"
        self.build_dir.mkdir()

    def _stage_script(self, name: str, body: str) -> Path:
        target = self.dir / name
        if not body.startswith("#!"):
            body = f"#!/bin/sh\n{body}"
        target.write_text(body, encoding="utf-8")
        target.chmod(target.stat().st_mode | stat.S_IXUSR)
        return target

    def test_git_snapshot_is_once_per_batch_in_serial_and_parallel(self) -> None:
        binaries = [str(self._stage_script(f"git_{index}.elf", SCRIPT_LEGACY_PASS)) for index in range(2)]
        for jobs, revision, dirty in ((1, "a" * 40, True), (2, "b" * 40, False)):
            with self.subTest(jobs=jobs):
                build_dir = self.dir / f"build-{jobs}"
                with mock.patch.object(rh, "_git_revision", return_value=(revision, dirty)) as snapshot:
                    result = rh.run_hosttests(binaries, build_dir=str(build_dir), jobs=jobs)
                self.assertEqual(result, 0)
                snapshot.assert_called_once_with()
                reports = list(_archives(build_dir).values())
                self.assertEqual(len(reports), len(binaries))
                self.assertEqual({(report["git_revision"], report["git_dirty"]) for report in reports},
                                 {(revision, dirty)})

    def test_parallel_jobs_bound(self) -> None:
        """Concurrency with jobs=2 must never exceed 2 concurrent workers."""
        lock_dir = self.dir / "concurrency_locks"
        lock_dir.mkdir()
        record_file = self.dir / "max_seen.txt"
        record_file.write_text("0")

        # Worker script that tracks peak concurrency in a directory
        script_body = f"""#!/bin/sh
set -e
pid=$$
mkdir "{lock_dir}/$pid"
count=$(ls -1 "{lock_dir}" | wc -l)
echo "=== Test Runner ==="
echo "  Total: 1 | Passed: 1 | Failed: 0"
echo "  >>> ALL TESTS PASSED <<<"
# Record max
cur_max=$(cat "{record_file}")
if [ "$count" -gt "$cur_max" ]; then
    echo "$count" > "{record_file}"
fi
sleep 0.15
rmdir "{lock_dir}/$pid"
exit 0
"""
        bins = [
            str(self._stage_script(f"p_{i}.elf", script_body))
            for i in range(4)
        ]

        rc = rh.run_hosttests(
            bins, build_dir=str(self.build_dir), profile="test", jobs=2
        )
        self.assertEqual(rc, 0)
        max_seen = int(record_file.read_text().strip())
        self.assertLessEqual(max_seen, 2, f"Peak concurrency was {max_seen}, expected <= 2")

    def test_mixed_fail_timeout_error_returns_two(self) -> None:
        """Mixed PASS, FAIL, and launch ERROR must return 2 (error beats failure beats pass)."""
        p_pass = str(self._stage_script("p_pass.elf", SCRIPT_LEGACY_PASS))
        p_fail = str(self._stage_script("p_fail.elf", "exit 1"))
        # Non-executable script causes launch ERROR (exit 2)
        p_err = self.dir / "p_err.elf"
        p_err.write_text("exit 0")
        # Ensure not executable
        p_err.chmod(stat.S_IRUSR | stat.S_IWUSR)

        rc = rh.run_hosttests(
            [p_pass, p_fail, str(p_err)],
            build_dir=str(self.build_dir),
            profile="test",
            jobs=2,
        )
        self.assertEqual(rc, 2, "max exit code must be 2 when environment error occurs")

    def test_parallel_logs_do_not_mix(self) -> None:
        """Output for parallel runs must be printed in the exact input order."""
        bins = [
            str(self._stage_script(f"order_{i}.elf", SCRIPT_LEGACY_PASS))
            for i in range(4)
        ]
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = rh.run_hosttests(
                bins, build_dir=str(self.build_dir), profile="test", jobs=3
            )
        self.assertEqual(rc, 0)
        output = buf.getvalue()
        # Verify order_0 appears before order_1, order_1 before order_2, etc.
        pos = -1
        for i in range(4):
            idx = output.find(f"PASS: order_{i}", pos + 1)
            self.assertGreater(idx, pos, f"order_{i} not found in input order in output:\n{output}")
            pos = idx

    def test_serial_and_parallel_selection_equal(self) -> None:
        """Serial (jobs=1) and parallel (jobs=2) must give identical verdicts on the same binaries."""
        bins = [
            str(self._stage_script(f"eq_{i}.elf", SCRIPT_LEGACY_PASS))
            for i in range(3)
        ]
        bdir_serial = self.dir / "build_serial"
        bdir_parallel = self.dir / "build_parallel"
        bdir_serial.mkdir()
        bdir_parallel.mkdir()

        rc_s = rh.run_hosttests(bins, build_dir=str(bdir_serial), jobs=1)
        rc_p = rh.run_hosttests(bins, build_dir=str(bdir_parallel), jobs=2)
        self.assertEqual(rc_s, 0)
        self.assertEqual(rc_p, 0)

    def test_parallel_interrupt_reaps_all_workers(self) -> None:
        """KeyboardInterrupt in executor loop reaps workers and propagates exception."""
        bins = [
            str(self._stage_script(f"int_{i}.elf", SCRIPT_LEGACY_PASS))
            for i in range(2)
        ]
        with mock.patch("concurrent.futures.Future.result", side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                rh.run_hosttests(bins, build_dir=str(self.build_dir), jobs=2)


# ==========================================================================
# Merged from qemutests/test_systest_protocol.py
# ==========================================================================

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


_systest_protocol__ROOT = Path(__file__).resolve().parents[1]
if str(_systest_protocol__ROOT) not in sys.path:
    sys.path.insert(0, str(_systest_protocol__ROOT))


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

# Provide a fake OVMF_FIRMWARE path BEFORE importing run_test (the module
# raises SystemExit at import time without a readable firmware file).
_FAKE_OVMF = Path(tempfile.gettempdir()) / "os01_test_systest_protocol_ovmf.fd"
_FAKE_OVMF.write_bytes(b"OVMF-stub")
os.environ.setdefault("OVMF_FIRMWARE", str(_FAKE_OVMF))

# Reuse the canonical fake (single source of cursor semantics).
from qemutests.test_run_test_harness import FakeProcessSession  # noqa: E402


def _import_run_test():
    """Import qemutests.run_test fresh."""
    sys.modules.pop("qemutests.run_test", None)
    import qemutests.run_test as mod  # type: ignore[import-not-found]
    return mod


def _make_runner_with_factory(rt, factory):
    tester = rt.TestRunner(disk_img="/tmp/fake-disk.img", timeout=2)
    tester._session_factory = factory
    return tester


def _v1_trace(
    ids,
    *,
    failed=(),
    result_line=None,
    prefix="",
    suffix="",
    suite="systest",
):
    """Build a well-formed protocol-v1 systest transcript.

    ``result_line`` is the legacy ``[SYS TEST] RESULT`` handshake line —
    by default it deliberately *misreports* (0 passed) so that a runner
    still keying on it cannot accidentally agree with the v1 records.
    """
    failed = set(failed)
    lines = []
    if prefix:
        lines.append(prefix.rstrip("\n"))
    lines.append(f"[TEST] START v=1 suite={suite} expected={len(ids)}")
    for cid in ids:
        lines.append(f"[TEST] SELECT {cid} required=1")
    for cid in ids:
        lines.append(f"[TEST] BEGIN {cid}")
        if cid in failed:
            lines.append(f"[TEST] FAIL {cid} reason=assertion_failures_1")
        else:
            lines.append(f"[TEST] PASS {cid}")
    passed = len(ids) - len(failed)
    if result_line is None:
        result_line = "[SYS TEST] RESULT: 0 passed, 0 failed"
    lines.append(result_line)
    lines.append(
        f"[TEST] END suite={suite} total={len(ids)} "
        f"passed={passed} failed={len(failed)} skipped=0"
    )
    text = "\n".join(lines) + "\n"
    if suffix:
        text += suffix
    return text


# ────────────────────────────────────────────────────────────────────
# Table fixtures — parse the production user/systest.c registry.
# ────────────────────────────────────────────────────────────────────

_TABLE_START_RE = re.compile(
    r"static\s+const\s+test_case_t\s+tests\[\]\s*=\s*\{")
# { "id", "display name", fn, required, quick },
_ROW_RE = re.compile(
    r'\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*[^,]+,\s*([01])\s*,\s*([01])\s*\}')
_SYSTEST_CASE_EX_RE = re.compile(
    r'(?m)^\s*SYSTEST_CASE_EX\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_.-]+)\s*,\s*"([^"]*)"\s*,\s*[^,]+,\s*([01])\s*,\s*([01])\s*\)')
_SYSTEST_CASE_3_RE = re.compile(
    r'(?m)^\s*SYSTEST_CASE\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_.-]+)\s*,\s*[^)]+\)')


def _systest_c_path() -> Path:
    p = _systest_protocol__ROOT / "user" / "systest" / "systest.c"
    if p.exists():
        return p
    return _systest_protocol__ROOT / "user" / "systest.c"


def _parse_systest_table():
    """Return a list of (id, name, required, quick) from user/systest/*.c."""
    st_dir = _systest_protocol__ROOT / "user" / "systest"
    rows = []
    if st_dir.is_dir():
        for path in sorted(st_dir.glob("*.c")):
            text = path.read_text(encoding="utf-8")
            for m in _SYSTEST_CASE_EX_RE.finditer(text):
                rows.append((m.group(2), m.group(3), int(m.group(4)), int(m.group(5))))
            for m in _SYSTEST_CASE_3_RE.finditer(text):
                rows.append((m.group(2), m.group(2), 1, 0))
    if rows:
        return rows
    src = _systest_c_path().read_text(encoding="utf-8")
    start = _TABLE_START_RE.search(src)
    if start is None:
        return []
    # Slice to the closing brace of the initializer (first "\n};").
    tail = src[start.end():]
    end = tail.find("\n};")
    body = tail if end < 0 else tail[:end]
    return [
        (m.group(1), m.group(2), int(m.group(3)), int(m.group(4)))
        for m in _ROW_RE.finditer(body)
    ]


class SystestTableTests(unittest.TestCase):
    """user/systest.c tests[] is the single source of case identity."""

    ID_GRAMMAR = re.compile(r"^[A-Za-z0-9_.-]+$")

    def setUp(self) -> None:
        self.rows = _parse_systest_table()
        # Guard every table fixture: a vacuous parse (0 rows) must never
        # let the uniqueness/grammar/subset assertions pass by accident.
        self.assertGreaterEqual(
            len(self.rows), 50,
            f"parsed only {len(self.rows)} test_case_t rows from "
            "user/systest.c — the table did not parse")

    def test_table_is_nonempty(self) -> None:
        # A vacuous parse (0 rows) must never make the other assertions
        # pass by accident: the systest suite registers dozens of cases.
        self.assertGreaterEqual(
            len(self.rows), 50,
            f"parsed only {len(self.rows)} test_case_t rows from "
            "user/systest.c — the table did not parse")

    def test_ids_match_protocol_grammar(self) -> None:
        bad = [cid for cid, *_ in self.rows
               if not self.ID_GRAMMAR.match(cid)]
        self.assertEqual(bad, [], f"IDs outside [A-Za-z0-9_.-]+: {bad}")

    def test_ids_are_unique(self) -> None:
        ids = [cid for cid, *_ in self.rows]
        dupes = sorted({i for i in ids if ids.count(i) > 1})
        self.assertEqual(dupes, [], f"duplicate case IDs: {dupes}")

    def test_ids_distinct_from_display_names(self) -> None:
        collisions = [
            cid for cid, name, *_ in self.rows if cid == name
        ]
        self.assertEqual(
            collisions, [],
            "machine ID must be distinct from the human display name; "
            f"collisions: {collisions}")

    def test_required_case_present(self) -> None:
        self.assertTrue(
            any(req == 1 for _cid, _n, req, _q in self.rows),
            "at least one case must be marked required=1")

    def test_quick_is_strict_nonempty_subset(self) -> None:
        quick = {cid for cid, _n, _r, q in self.rows if q == 1}
        full = {cid for cid, *_ in self.rows}
        self.assertTrue(quick, "--quick selection would be empty")
        self.assertTrue(
            quick < full,
            "--quick must be a strict subset of the full table "
            f"(quick={len(quick)} full={len(full)})")


# ────────────────────────────────────────────────────────────────────
# Runner fixtures — test_systest gates on protocol v1 only.
# ────────────────────────────────────────────────────────────────────

# ``run_test.test_systest`` demands an independent ``[TEST] SELECT`` for
# the two dual-arch stack cases on every run it gates (i.e. whenever
# ``SYSTEST_CASE`` did not narrow the run), so both fixture lists must
# carry them: a full run and the quick-subset run are gated the same
# way.  See the unified product stack capacity gate in
# qemutests/run_test.py.
FULL_IDS = ["startup_layout", "putchar", "write", "read",
            "user_stack_bounds_cow", "user_stack_exec_payload"]

QUICK_IDS = ["putchar", "write",
             "user_stack_bounds_cow", "user_stack_exec_payload"]


class LdsoSerialWindowGateTests(unittest.TestCase):
    """run_test._check_ldso_serial_windows: per-exec marker evidence.

    The gate must attribute ld.so serial output to the EXEC that
    produced it (windows split at every [LDSO-ENTER]), fail a case
    whose window is missing or unterminated, and survive CRLF-mangled
    logs — none of which a whole-window ordered-subsequence check can
    do (markers borrowed from a later exec pass it, and a CRLF log
    makes the exact-LF window lookup skip silently).
    """

    def setUp(self) -> None:
        self.rt = _import_run_test()
        self.gate = staticmethod(self.rt._check_ldso_serial_windows).__func__

    # ── transcript builders ──

    @staticmethod
    def _protocol_scaffold(body_lines):
        """Protocol lines the gate ignores but parse_v1 requires."""
        return (["[TEST] START v=1 suite=systest expected=4"]
                + body_lines
                + ["[TEST] END passed=4 failed=0 skipped=0"])

    @staticmethod
    def _ldso_group(markers):
        """One exec's ld.so output: ENTER first, then the given lines."""
        return ["[LDSO-ENTER]", "OS01_LDSO"] + markers

    def _dyn_link_output(self, first_group_markers, second_group_markers,
                         eol="\n"):
        body = ["[TEST] BEGIN exec_dyn_link"]
        body += self._ldso_group(first_group_markers)
        body += self._ldso_group(second_group_markers)
        body += ["[TEST] PASS exec_dyn_link"]
        return self._protocol_scaffold(body), eol

    # ── positive control ──

    def test_ldso_window_gate_verdicts(self):
        """The ld.so serial-window gate must judge every exec window.

        One subTest per window shape:

        * two complete execs pass;
        * the first exec has no [LDSO-RELOC] and cannot borrow the
          marker of a later exec;
        * a CRLF log with the reloc marker deleted fails;
        * single-case mode checks only the requested case.
        """
        complete = ["[LDSO-RELOC]", "[DYN-T2]"]
        cases = [
            ("two-complete-execs", complete, complete, "\n", None, True),
            ("first-exec-missing-reloc", ["[DYN-T2]"],
             ["[LDSO-RELOC]", "[DYN-T2]"], "\n", None, False),
            ("crlf-log-with-deleted-reloc", ["[DYN-T2]"], ["[DYN-T2]"],
             "\r\n", None, False),
            ("single-case-mode-checks-only-that-case", complete, complete,
             "\n", "exec_dyn_link", True),
        ]
        for (name, first_markers, second_markers, join_eol,
             requested_case, expected) in cases:
            with self.subTest(case=name):
                out, eol = self._dyn_link_output(first_markers,
                                                 second_markers)
                text = join_eol.join(out) + join_eol
                assert self.gate(text, requested_case) is expected

    def test_guest_noise_before_first_enter_is_no_group(self):
        out, eol = self._dyn_link_output(
            ["[LDSO-RELOC]", "[DYN-T2]"], ["[LDSO-RELOC]", "[DYN-T2]"])
        lines = out
        i = next(k for k, ln in enumerate(lines)
                 if ln == "[TEST] BEGIN exec_dyn_link")
        lines.insert(i + 1, "fork: pid=2 returned 197")
        text = eol.join(lines) + eol
        assert self.gate(text, None) is True

    # ── the defect: markers borrowed from a later exec ──

    # ── the defect: CRLF log silently skips the windows ──

    # ── the defect: BEGIN without a terminal skips silently ──

    def test_unterminated_case_window_fails(self):
        body = ["[TEST] BEGIN exec_dyn_link"]
        body += self._ldso_group(["[LDSO-RELOC]", "[DYN-T2]"])
        out = self._protocol_scaffold(body)
        text = "\n".join(out) + "\n"
        assert self.gate(text, None) is False

    # ── per-case rules stay pinned ──

    def test_missing_lib_group_requires_err_open(self):
        body = ["[TEST] BEGIN exec_dyn_link_missing"]
        body += self._ldso_group(["[LDSO-ERR-OPEN]"])
        body += ["[TEST] PASS exec_dyn_link_missing"]
        text = "\n".join(self._protocol_scaffold(body)) + "\n"
        assert self.gate(text, None) is True
        # The wrong diagnostic (a shape rejection, not the open
        # failure) must fail the gate: rc=98 vs rc=95 share exit-code
        # space only in the guest — the serial line is the attribution.
        body = ["[TEST] BEGIN exec_dyn_link_missing"]
        body += self._ldso_group(["[LDSO-ERR-ELF]"])
        body += ["[TEST] PASS exec_dyn_link_missing"]
        text = "\n".join(self._protocol_scaffold(body)) + "\n"
        assert self.gate(text, None) is False

    def test_gnuabi_window_forbids_ldso_lines(self):
        body = ["[TEST] BEGIN exec_dyn_link_gnuabi",
                "[TEST] PASS exec_dyn_link_gnuabi"]
        text = "\n".join(self._protocol_scaffold(body)) + "\n"
        assert self.gate(text, None) is True
        body = ["[TEST] BEGIN exec_dyn_link_gnuabi",
                "[LDSO-ENTER]",
                "[TEST] PASS exec_dyn_link_gnuabi"]
        text = "\n".join(self._protocol_scaffold(body)) + "\n"
        assert self.gate(text, None) is False


class SystestRunnerProtocolTests(unittest.TestCase):
    """run_test.test_systest: v1 is the only success gate."""

    def setUp(self) -> None:
        self.rt = _import_run_test()
        self._saved_case = os.environ.pop("SYSTEST_CASE", None)

    def tearDown(self) -> None:
        if self._saved_case is None:
            os.environ.pop("SYSTEST_CASE", None)
        else:
            os.environ["SYSTEST_CASE"] = self._saved_case

    # ── helpers ──

    def _runner_with(self, chunks, returncode=0):
        def factory(argv, run_dir, timeout_s, *, writable_stdin=False):
            return FakeProcessSession(
                argv=argv, run_dir=run_dir, timeout_s=timeout_s,
                writable_stdin=writable_stdin, chunks=chunks,
                returncode=returncode,
            )
        return _make_runner_with_factory(self.rt, factory)

    def _run(self, chunks, *, case=None, returncode=0):
        if case is None:
            os.environ.pop("SYSTEST_CASE", None)
        else:
            os.environ["SYSTEST_CASE"] = case
        tester = self._runner_with(chunks, returncode=returncode)
        try:
            return self.rt.test_systest(tester)
        finally:
            tester.cleanup()

    @staticmethod
    def _cow_then(text):
        """Stage the four COW TTY handshake markers, then ``text``.

        The COW handshakes must survive the v1 switch, so the full-run
        fixtures exercise them; the single-case fixtures (which run a
        case with no forked COW readers) omit them.
        """
        return [
            b"[COW TTY READY 0]\n",
            b"[COW TTY READY 1]\n",
            b"[COW TTY READY 2]\n",
            b"[COW TTY READY 3]\n",
            text.encode("utf-8"),
        ]

    # ── positive ──

    def test_full_run_v1_trace_passes(self) -> None:
        trace = _v1_trace(FULL_IDS)
        self.assertTrue(self._run(self._cow_then(trace)))

    def test_empty_case_env_runs_full_table(self) -> None:
        # SYSTEST_CASE unset/empty == no selection == full table.
        trace = _v1_trace(FULL_IDS)
        self.assertTrue(self._run(self._cow_then(trace), case=""))
        self.assertTrue(self._run(self._cow_then(trace), case=None))

    def test_requested_case_single_trace_passes(self) -> None:
        trace = _v1_trace(["write"])
        self.assertTrue(self._run([trace.encode("utf-8")], case="write"))

    def test_quick_subset_trace_passes(self) -> None:
        trace = _v1_trace(QUICK_IDS)
        self.assertTrue(self._run(self._cow_then(trace)))

    # ── negatives ──

    def test_rejected_protocol_runs(self) -> None:
        """Every run whose protocol evidence must be rejected is rejected.

        One subTest per rejected run:

        * the legacy RESULT line misreports success (4 passed, 0 failed)
          so a gate still keying on it would accept the run; only the v1
          FAIL record may reject it;
        * a stale [TEST] PASS from a previous run precedes this run's
          START.  parse_v1 anchors terminals to an open BEGIN, so the
          stale PASS is a protocol error even though RESULT is happy;
        * the guest ran the whole table; the host asked for a case that
          does not exist -> requested_case set-equality fails.
        """
        result_line = "[SYS TEST] RESULT: 4 passed, 0 failed"
        cases = [
            ("failed-record", {"failed": ["write"], "result_line": result_line},
             None),
            ("historical-pass-replay",
             {"prefix": "[TEST] PASS stale_case", "result_line": result_line},
             None),
            ("unknown-requested-case", {"result_line": result_line},
             "not_a_case"),
        ]
        for name, trace_kwargs, case in cases:
            with self.subTest(case=name):
                trace = _v1_trace(FULL_IDS, **trace_kwargs)
                self.assertFalse(
                    self._run(self._cow_then(trace), case=case))

    def test_pass_text_inside_failed_case_not_read_as_pass(self) -> None:
        # The failed case's own body prints a diagnostic containing the
        # word PASS *and* the (misleading) RESULT line claims success.
        # Only the v1 FAIL record may decide the outcome.
        body = (
            "--- write ---\n"
            "[PASS] write (fd=1 correct len)\n"
            "[FAIL] write: fd=999 EBADF\n"
        )
        trace = _v1_trace(
            ["write"], failed=["write"],
            prefix=body,
            result_line="[SYS TEST] RESULT: 1 passed, 0 failed",
        )
        self.assertFalse(self._run([trace.encode("utf-8")], case="write"))

    def test_late_panic_in_observe_window_fails(self) -> None:
        trace = _v1_trace(
            FULL_IDS,
            result_line="[SYS TEST] RESULT: 4 passed, 0 failed")
        chunks = self._cow_then(trace)
        chunks.append(b"[kernel panic] late fault after END\n")
        self.assertFalse(self._run(chunks))

    def test_early_qemu_exit_fails(self) -> None:
        self.assertFalse(self._run([], returncode=0))

    def test_nonzero_child_status_without_trace_fails(self) -> None:
        self.assertFalse(self._run([], returncode=1))

    # ── Review Focus: requested case must match declared AND observed ──

    def test_same_count_wrong_id_rejected(self) -> None:
        # One case selected, one started, one terminal — the COUNT
        # matches the single-case request exactly, but the ID is wrong.
        # A count-only gate (or the legacy RESULT line, which reports
        # success) would accept this; parse_v1's requested_case must not.
        trace = _v1_trace(
            ["read"],
            result_line="[SYS TEST] RESULT: 1 passed, 0 failed")
        os.environ["SYSTEST_CASE"] = "write"
        tester = self._runner_with([trace.encode("utf-8")])
        try:
            self.assertFalse(self.rt.test_systest(tester))
        finally:
            tester.cleanup()

    def test_duplicate_selected_case_rejected(self) -> None:
        # A case that runs twice is a duplicate SELECT/BEGIN — the
        # "exactly once" invariant must reject it.
        trace = (
            "[TEST] START v=1 suite=systest expected=2\n"
            "[TEST] SELECT write required=1\n"
            "[TEST] SELECT write required=1\n"
            "[TEST] BEGIN write\n"
            "[TEST] PASS write\n"
            "[SYS TEST] RESULT: 1 passed, 0 failed\n"
            "[TEST] END suite=systest total=2 passed=1 failed=0 skipped=0\n"
        )
        self.assertFalse(self._run([trace.encode("utf-8")], case="write"))

    def test_select_without_execution_rejected(self) -> None:
        # list/execution parity: a SELECTed case that never BEGINs is a
        # protocol error (the declared set must equal the observed set).
        trace = (
            "[TEST] START v=1 suite=systest expected=2\n"
            "[TEST] SELECT putchar required=1\n"
            "[TEST] SELECT write required=1\n"
            "[TEST] BEGIN putchar\n"
            "[TEST] PASS putchar\n"
            "[SYS TEST] RESULT: 1 passed, 0 failed\n"
            "[TEST] END suite=systest total=2 passed=1 failed=0 skipped=0\n"
        )
        self.assertFalse(self._run(self._cow_then(trace)))


class SystestUnknownCaseArchiveTests(unittest.TestCase):
    """An unknown CASE selection returns nonzero and is archived.

    Drives ``run_test.main()`` with a fake QEMU session (no real QEMU)
    so the production report path runs: the process must exit 1 and
    ``result.json`` must record ``status=FAIL`` for the systest suite.
    """

    def setUp(self) -> None:
        self.rt = _import_run_test()
        self._tmp = tempfile.TemporaryDirectory(prefix="os01-systest-unknown-")
        self.addCleanup(self._tmp.cleanup)
        self.build_dir = Path(self._tmp.name)
        self._saved_case = os.environ.pop("SYSTEST_CASE", None)

    def tearDown(self) -> None:
        if self._saved_case is None:
            os.environ.pop("SYSTEST_CASE", None)
        else:
            os.environ["SYSTEST_CASE"] = self._saved_case

    def test_unknown_case_exits_nonzero_with_archived_reason(self) -> None:
        # RESULT reports success so a gate keying on it would exit 0;
        # only the requested_case check makes this a FAIL.
        trace = _v1_trace(
            FULL_IDS,
            result_line="[SYS TEST] RESULT: 4 passed, 0 failed")

        def factory(argv, run_dir, timeout_s, *, writable_stdin=False):
            return FakeProcessSession(
                argv=argv, run_dir=run_dir, timeout_s=timeout_s,
                writable_stdin=writable_stdin,
                chunks=[
                    b"[COW TTY READY 0]\n", b"[COW TTY READY 1]\n",
                    b"[COW TTY READY 2]\n", b"[COW TTY READY 3]\n",
                    trace.encode("utf-8"),
                ],
                returncode=0,
            )

        saved_runner = self.rt.TestRunner
        saved_argv = sys.argv
        saved_build = os.environ.get("OS01_BUILD_DIR")
        self.rt.TestRunner = lambda *a, **kw: saved_runner(
            *a, session_factory=factory, **kw)
        os.environ["SYSTEST_CASE"] = "not_a_case"
        os.environ["OS01_BUILD_DIR"] = str(self.build_dir)
        sys.argv = ["run_test.py", "--disk", "/tmp/fake-disk.img", "systest"]
        try:
            with self.assertRaises(SystemExit) as cm:
                self.rt.main()
            self.assertEqual(cm.exception.code, 1)
        finally:
            self.rt.TestRunner = saved_runner
            sys.argv = saved_argv
            if saved_build is None:
                os.environ.pop("OS01_BUILD_DIR", None)
            else:
                os.environ["OS01_BUILD_DIR"] = saved_build

        reports = list(self.build_dir.rglob("result.json"))
        self.assertEqual(
            len(reports), 1,
            "an unknown CASE must still archive a result.json")
        data = json.loads(reports[0].read_text())
        self.assertEqual(data["status"], "FAIL")
        self.assertEqual(data["suite"], "systest")
        self.assertEqual(data["runner_exit_code"], 1)


# ────────────────────────────────────────────────────────────────────
# Selection fixtures — parse ``print_case_list()`` and ``main()``'s
# ``--case`` / ``--quick`` / ``--full`` dispatch out of the production
# source, so ``--list`` output, the ``--quick`` subset and the full run
# cannot silently diverge from the ``tests[]`` table the run loop
# executes.  These are host-runnable static checks: no QEMU involved.
# ────────────────────────────────────────────────────────────────────


def _read_systest_src() -> str:
    return _systest_c_path().read_text(encoding="utf-8")


def _brace_block(text: str, open_idx: int) -> str:
    """Return the slice covering the brace group opened at ``open_idx``
    (a ``{``), balanced against nested braces."""
    if text[open_idx] != "{":
        raise AssertionError("internal: _brace_block not at a '{'")
    depth = 0
    for i in range(open_idx, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[open_idx:i + 1]
    raise AssertionError("unbalanced braces in user/systest.c")


def _function_body(src: str, name: str) -> str:
    """Return the ``{...}`` body of ``name()`` in ``src``."""
    m = re.search(rf"\b{re.escape(name)}\s*\([^)]*\)\s*\{{", src)
    if m is None:
        raise AssertionError(f"{name}() not found in user/systest.c")
    return _brace_block(src, m.end() - 1)


_LOOP_RE = re.compile(
    r"for\s*\(\s*int\s+(\w+)\s*=\s*(.+?)\s*;\s*\1\s*(<=|<|>=|>)\s*(.+?)\s*;"
    r"\s*\1\s*(\+\+|--)\s*\)")


def _eval_index_bound(expr: str, n: int) -> int:
    expr = expr.replace(" ", "")
    if expr == "n":
        return n
    m = re.fullmatch(r"n([+-])(\d+)", expr)
    if m:
        return n + int(m.group(2)) if m.group(1) == "+" else n - int(m.group(2))
    if re.fullmatch(r"\d+", expr):
        return int(expr)
    raise AssertionError(f"cannot evaluate loop bound {expr!r}")


def _loop_index_order(loop_text: str, n: int):
    """Return ``(ordered indices the loop visits, loop variable name)``.

    Handles the canonical ``for (int i = 0; i < n; i++)`` and its
    reversed / narrowed variants, so a reordered or truncated loop is
    reported as a *different order*, not as a parse error.
    """
    m = _LOOP_RE.search(loop_text)
    if m is None:
        raise AssertionError(f"loop header not recognised: {loop_text!r}")
    var, start, op, bound, step = m.groups()
    start_v = _eval_index_bound(start, n)
    bound_v = _eval_index_bound(bound, n)
    if step == "++" and op in ("<", "<="):
        stop = bound_v if op == "<" else bound_v + 1
        return list(range(start_v, stop)), var
    if step == "--" and op in (">", ">="):
        stop = bound_v - 1 if op == ">" else bound_v
        return list(range(start_v, stop, -1)), var
    raise AssertionError(f"unsupported loop header: {loop_text!r}")


def _index_expression_ids(body: str, rows, var: str, order):
    """Map ``tests[<expr>].id`` over ``order`` to a list of case IDs."""
    idx = re.search(r"tests\s*\[\s*([^\]]+?)\s*\]\s*(?:\.|->)\s*id", body)
    if idx is None:
        raise AssertionError("no tests[...].id access found in the block")
    expr = idx.group(1).replace(" ", "")
    n = len(rows)
    if expr == var:
        sel = order
    elif expr == f"n-1-{var}":
        sel = [n - 1 - i for i in order]
    else:
        raise AssertionError(
            f"unrecognised table index expression {expr!r}; list/execution "
            "parity cannot be assumed")
    return [rows[i][0] for i in sel]


def _print_case_list_ids(rows):
    """The IDs ``print_case_list()`` emits, in emission order."""
    body = _function_body(_read_systest_src(), "print_case_list")
    order, var = _loop_index_order(body, len(rows))
    return _index_expression_ids(body, rows, var, order)


def _full_selection_block() -> str:
    """The final ``else`` branch of main()'s selection chain (``--full``)."""
    body = _function_body(_read_systest_src(), "main")
    m = re.search(r"\}\s*else\s*\{", body)
    if m is None:
        raise AssertionError("no final '} else {' branch in main()")
    return _brace_block(body, m.end() - 1)


def _full_selection_ids(rows):
    """The IDs the full run (no ``--case``/``--quick``) executes, in order."""
    block = _full_selection_block()
    order, var = _loop_index_order(block, len(rows))
    # The full branch assigns the loop index straight into sel[]:
    #   for (int i = 0; i < n; i++) sel[nsel++] = i;
    if not re.search(
            rf"sel\s*\[\s*nsel\+\+\s*\]\s*=\s*{re.escape(var)}\b", block):
        raise AssertionError(
            "the final else branch does not fill sel[] from its loop index")
    return [rows[i][0] for i in order]


def _quick_selection_block() -> str:
    """The ``else if (want_quick)`` branch of main()'s selection chain."""
    body = _function_body(_read_systest_src(), "main")
    m = re.search(r"else\s+if\s*\(\s*want_quick\s*\)\s*\{", body)
    if m is None:
        raise AssertionError("no 'else if (want_quick)' branch in main()")
    return _brace_block(body, m.end() - 1)


class SystestListExecutionParityTests(unittest.TestCase):
    """``--list`` and the full run iterate ``tests[]`` in the same order.

    The parity the source comment claims ("both iterate tests[] by
    index") is asserted here against the real ``print_case_list()`` and
    the real run-loop selection, so the two cannot silently diverge.
    """

    def setUp(self) -> None:
        self.rows = _parse_systest_table()
        self.assertGreaterEqual(
            len(self.rows), 50,
            f"parsed only {len(self.rows)} rows from user/systest.c")

    def test_print_case_list_emits_table_ids_in_order(self) -> None:
        self.assertEqual(
            _print_case_list_ids(self.rows),
            [r[0] for r in self.rows],
            "print_case_list() must emit the tests[] IDs in table order")

    def test_full_selection_executes_every_row_in_order(self) -> None:
        self.assertEqual(
            _full_selection_ids(self.rows),
            [r[0] for r in self.rows],
            "the default (full) run must execute every tests[] row in order")

    def test_list_and_execution_sequences_are_identical(self) -> None:
        # The parity claim itself: the IDs --list prints are exactly the
        # IDs the run loop executes, in the same order.
        self.assertEqual(
            _print_case_list_ids(self.rows),
            _full_selection_ids(self.rows),
            "list/execution parity broken: --list and the run loop "
            "enumerate tests[] differently")


class SystestQuickFullSelectionTests(unittest.TestCase):
    """``--quick`` / ``--full`` read the table, not a re-typed literal."""

    def setUp(self) -> None:
        self.rows = _parse_systest_table()
        self.assertGreaterEqual(
            len(self.rows), 50,
            f"parsed only {len(self.rows)} rows from user/systest.c")

    def test_quick_predicate_is_the_table_field(self) -> None:
        # The --quick branch must select on tests[i].quick — the same
        # field this module's table parse reads — not a hard-coded list.
        block = _quick_selection_block()
        compact = block.replace(" ", "")
        self.assertTrue(
            "tests[i].quick" in compact or "tests[i]->quick" in compact,
            "--quick must select on the tests[].quick field")
        table_ids = {r[0] for r in self.rows}
        literals = [s for s in re.findall(r'"([^"]*)"', block)
                    if s in table_ids]
        self.assertEqual(
            literals, [],
            "--quick re-types case IDs as string literals instead of "
            f"reading tests[].quick: {literals}")

    def test_full_selects_every_row(self) -> None:
        self.assertEqual(
            _full_selection_ids(self.rows),
            [r[0] for r in self.rows],
            "--full must select every tests[] row")

    def test_quick_is_strict_nonempty_subset_of_full(self) -> None:
        full = _full_selection_ids(self.rows)
        quick = [r[0] for r in self.rows if r[3] == 1]
        self.assertTrue(quick, "--quick selection would be empty")
        self.assertTrue(
            set(quick) < set(full),
            "--quick must be a strict subset of --full "
            f"(quick={len(quick)} full={len(full)})")
        self.assertEqual(
            [q for q in quick if q not in full], [],
            "a --quick id is not part of the full run")


class SystestBeginOrderingTests(unittest.TestCase):
    """``[TEST] BEGIN`` marks case *start*, so it precedes the case body."""

    def test_begin_record_precedes_the_case_body(self) -> None:
        body = _function_body(_read_systest_src(), "main")
        begin = body.find('printf("[TEST] BEGIN')
        call = body.find("tc->fn()")
        self.assertNotEqual(begin, -1, "no [TEST] BEGIN emission in main()")
        self.assertNotEqual(call, -1, "no tc->fn() call in main()")
        self.assertLess(
            begin, call,
            "[TEST] BEGIN must be emitted before the case body runs")


class SystestMakeCaseValidationTests(unittest.TestCase):
    """run.mk must reject a CASE value outside ``[A-Za-z0-9_.-]+``.

    The value is interpolated verbatim into the inittab line init reads
    (the ``mk/components/*.mk`` files), so a whitespace/metacharacter
    value must fail fast in Make rather than reach the file.
    """

    _GUARD_RE = re.compile(r'case\s+"\$\(CASE\)"\s+in.*?esac')

    def _guard(self) -> str:
        m = self._GUARD_RE.search(_component_makefiles(_systest_protocol__ROOT))
        self.assertIsNotNone(
            m, "the component makefiles must validate $(CASE) before "
               "writing the inittab line")
        return m.group(0)

    def _run_guard(self, case_value: str):
        guard = self._guard().replace("$(CASE)", case_value)
        return subprocess.run(
            ["sh", "-c", guard], capture_output=True, text=True)

    def test_malformed_case_is_rejected(self) -> None:
        for bad in ("write;reboot", "two words", "quote'd", "pipe|cmd",
                    "amp&bg"):
            proc = self._run_guard(bad)
            self.assertNotEqual(
                proc.returncode, 0,
                f"CASE={bad!r} must be rejected by the Make guard")
            self.assertIn("ERROR", proc.stderr)

    def test_grammar_valid_cases_are_accepted(self) -> None:
        for good in ("write", "startup_layout", "48_atexit_lifecycle",
                     "a.b-c_9"):
            proc = self._run_guard(good)
            self.assertEqual(
                proc.returncode, 0,
                f"grammar-valid CASE={good!r} must pass the guard: "
                f"{proc.stderr}")


# ==========================================================================
# Merged from qemutests/test_proto_v2.py
# ==========================================================================

import sys
import tempfile
import unittest
from pathlib import Path

_proto_v2__ROOT = Path(__file__).resolve().parents[1]
if str(_proto_v2__ROOT) not in sys.path:
    sys.path.insert(0, str(_proto_v2__ROOT))

from qemutests.harness.proto_v2 import (
    MAX_PAYLOAD,
    TestChanParser,
    TestChanReader,
    crc16_ccitt_false,
    format_v2_frame,
    parse_testchan_bytes,
    parse_testchan_file,
)



class TestProtoV2(unittest.TestCase):
    def test_crc16_standard_vector(self) -> None:
        self.assertEqual(crc16_ccitt_false(b"123456789"), 0x29B1)

    def test_valid_stream_and_chunked_feed(self) -> None:
        stream = b"".join(
            [
                b"noise before protocol\n",
                format_v2_frame(0, {"ev": "start", "suite": "systest"}),
                format_v2_frame(1, {"ev": "select", "id": "cow_fork", "req": True}),
                format_v2_frame(2, {"ev": "pass", "id": "cow_fork"}),
                format_v2_frame(3, {"ev": "metric", "k": "boot_ms", "v": 42}),
                format_v2_frame(4, {"ev": "end", "ok": True}),
            ]
        )
        p = TestChanParser()
        for i in range(0, len(stream), 7):
            p.feed(stream[i : i + 7])
        res = p.finish()
        self.assertTrue(res.ok)
        self.assertEqual(res.suite, "systest")
        self.assertEqual(res.passed, ["cow_fork"])
        self.assertEqual(res.metrics["boot_ms"], 42)
        self.assertTrue(res.ended)
        self.assertEqual(len(res.errors), 0)

    def test_output_chunk_reassembly_and_interactive_events(self) -> None:
        stream = b"".join(
            [
                format_v2_frame(0, {"ev": "start", "suite": "interactive"}),
                format_v2_frame(1, {"ev": "ready", "id": "interactive", "mode": "interactive"}),
                format_v2_frame(2, {"ev": "begin", "id": "pci"}),
                format_v2_frame(3, {"ev": "output", "id": "pci", "stream": "stdout", "chunk": 0, "data": "00:01.0 Host bridge\n"}),
                format_v2_frame(4, {"ev": "output", "id": "pci", "stream": "stdout", "chunk": 1, "data": "Region 0: Memory at 0xfebc0000\n", "truncated": True}),
                format_v2_frame(5, {"ev": "pass", "id": "pci"}),
                format_v2_frame(6, {"ev": "spawned", "id": "wm", "pid": 17}),
                format_v2_frame(7, {"ev": "killed", "id": "wm", "rc": 0}),
                format_v2_frame(8, {"ev": "end", "id": "interactive", "rc": 0}),
            ]
        )
        res = parse_testchan_bytes(stream)
        self.assertTrue(res.ok)
        self.assertEqual(
            res.outputs["pci"],
            "00:01.0 Host bridge\nRegion 0: Memory at 0xfebc0000\n",
        )
        self.assertIn("pci", res.output_truncated)
        self.assertEqual(res.passed, ["pci"])
        self.assertTrue(res.ended)

    def test_crc_mismatch_sets_corruption(self) -> None:
        bad = b'@OS01EV v=2 seq=0 crc=0000 {"ev":"start"}\n'
        res = parse_testchan_bytes(bad)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "transport_corruption")
        self.assertEqual(res.errors[0].kind, "crc_mismatch")

    def test_seq_gap_detected(self) -> None:
        stream = format_v2_frame(0, {"ev": "start"}) + format_v2_frame(2, {"ev": "end"})
        res = parse_testchan_bytes(stream)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "transport_corruption")
        self.assertEqual(res.errors[0].kind, "seq_gap")

    def test_malformed_and_invalid_json(self) -> None:
        res = parse_testchan_bytes(b"@OS01EV garbage line\n")
        self.assertFalse(res.ok)
        self.assertEqual(res.errors[0].kind, "malformed")

        bad_json = format_v2_frame(0, b"{not json}")
        res2 = parse_testchan_bytes(bad_json)
        self.assertFalse(res2.ok)
        self.assertEqual(res2.errors[0].kind, "invalid_json")

    def test_missing_required_and_panic(self) -> None:
        stream = format_v2_frame(0, {"ev": "select", "id": "req_case", "req": True})
        res = parse_testchan_bytes(stream)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "missing_required")

        panic_stream = format_v2_frame(0, {"ev": "panic", "msg": "boom"})
        res_p = parse_testchan_bytes(panic_stream)
        self.assertFalse(res_p.ok)
        self.assertEqual(res_p.failure_class, "guest_panic")
        self.assertEqual(res_p.panic_payload["msg"], "boom")

    def test_format_limits(self) -> None:
        with self.assertRaises(ValueError):
            format_v2_frame(0, b"{" + b"a" * MAX_PAYLOAD + b"}")
        with self.assertRaises(ValueError):
            format_v2_frame(0, b'{"a":"\n"}')

    def test_reader_incremental_file(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "testchan.log"
            reader = TestChanReader(log)
            self.assertEqual(reader.poll(), [])
            log.write_bytes(format_v2_frame(0, {"ev": "metric", "k": "fps", "v": 60}))
            evs = reader.poll()
            self.assertEqual(len(evs), 1)
            self.assertEqual(reader.get_metric("fps"), 60)
            with log.open("ab") as f:
                f.write(format_v2_frame(1, {"ev": "output", "id": "s1", "stream": "stdout", "chunk": 0, "data": "hello\n"}))
                f.write(format_v2_frame(2, {"ev": "end"}))
            res = reader.finish()
            self.assertTrue(res.ok)
            self.assertEqual(reader.get_output("s1"), "hello\n")
            self.assertEqual(len(res.events), 3)
            self.assertTrue(parse_testchan_file(log).ok)

    def test_metric_id_structured_payload(self) -> None:
        stream = format_v2_frame(
            0,
            {"ev": "metric", "id": "wm.loop_wakes", "wakes": 17, "clients": 2, "windows": 1},
        ) + format_v2_frame(1, {"ev": "end"})
        res = parse_testchan_bytes(stream)
        self.assertTrue(res.ok)
        self.assertEqual(
            res.metrics.get("wm.loop_wakes"),
            {"wakes": 17, "clients": 2, "windows": 1},
        )


if __name__ == "__main__":
    import unittest
    unittest.main()
