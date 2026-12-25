#!/usr/bin/env python3
"""Tests for tools/tests/check_ci_schedule.py."""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS_TESTS = ROOT / "tools" / "tests"
if str(TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(TOOLS_TESTS))

TEST_MANIFEST = {
    "id": "test_ci_schedule_check",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.catalog_policy.unit"],
}


class CiScheduleCheckTests(unittest.TestCase):
    def _copy_minimal_repo(self, tmpdir: Path) -> Path:
        (tmpdir / "config").mkdir(parents=True, exist_ok=True)
        (tmpdir / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / "config" / "test-ci-schedule.json", tmpdir / "config" / "test-ci-schedule.json")
        shutil.copy2(ROOT / "config" / "test-catalog.json", tmpdir / "config" / "test-catalog.json")
        shutil.copy2(ROOT / ".github" / "workflows" / "ci.yml", tmpdir / ".github" / "workflows" / "ci.yml")
        return tmpdir

    def test_current_ci_yml_matches_schedule(self):
        import check_ci_schedule

        self.assertEqual(check_ci_schedule.main(ROOT), 0)

    def test_harness_runs_ci_schedule_gate_once(self):
        import check_ci_schedule

        ci_text = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        direct_checks = [
            line
            for step in check_ci_schedule._parse_ci_steps(ci_text)
            if step["job"] == "harness"
            for line in step["lines"]
            if "check-ci-schedule" in line.split() and not line.lstrip().startswith("#")
        ]
        self.assertEqual(direct_checks, [])

        result = subprocess.run(
            ["make", "--no-print-directory", "-n", "PROFILE=x86_64-clang",
             "MAKE=true", "test-harness"],
            cwd=ROOT, capture_output=True, text=True, timeout=30, check=True,
        )
        self.assertEqual(result.stdout.count("python3 tools/tests/check_ci_schedule.py "), 1)

    def test_cpu_sweeps_cannot_lose_cases_timeout_or_run_twice(self):
        import check_ci_schedule

        for original, changed, job, suite in (
            ('SUITE=phase-0 QEMU_SMP_MATRIX="1 2"', 'SUITE=phase-0 QEMU_SMP_MATRIX="1"',
             "x86-checks", "phase-0"),
            ('test-syscall QEMU_SMP_MATRIX="1 2 4 8"', 'test-syscall QEMU_SMP_MATRIX="1 2 4"',
             "full-matrix-x86", "systest"),
            ("OS01_SYSTEST=1 SYSTEST_TIMEOUT=240 test-syscall", "OS01_SYSTEST=1 test-syscall",
             "full-matrix-x86", "systest"),
            ('make -j"$(nproc)" OS01_SYSTEST=1 SYSTEST_TIMEOUT=240 test-syscall',
             "make OS01_SYSTEST=1 SYSTEST_TIMEOUT=240 test-syscall",
             "full-matrix-x86", "systest"),
            ('run: make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"',
             'run: |\n          QEMU_SMP=1 make test-qemu SUITE=phase-0\n'
             '          make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"',
             "x86-checks", "phase-0"),
            ('MODE=systest QEMU_SMP_MATRIX="1 2"', 'MODE=systest QEMU_SMP_MATRIX="1"',
             "aarch64-checks", "aarch64-systest"),
            ('MODE=systest QEMU_SMP_MATRIX="1 2 4"', 'MODE=systest QEMU_SMP_MATRIX="1 2"',
             "full-matrix-aarch64", "aarch64-systest"),
            ('make -j"$(nproc)" PROFILE=aarch64-clang test-aarch64 MODE=systest',
             'make PROFILE=aarch64-clang test-aarch64 MODE=systest',
             "full-matrix-aarch64", "aarch64-systest"),
            ('QEMU_SMP_MATRIX="1 2" SYSTEST_TIMEOUT=300',
             'QEMU_SMP_MATRIX="1 2"',
             "aarch64-checks", "aarch64-systest"),
            ('QEMU_SMP_MATRIX="1 2 4" SYSTEST_TIMEOUT=300',
             'QEMU_SMP_MATRIX="1 2 4"',
             "full-matrix-aarch64", "aarch64-systest"),
        ):
            with self.subTest(original=original, changed=changed), tempfile.TemporaryDirectory() as tmp:
                tmp_root = self._copy_minimal_repo(Path(tmp))
                ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
                ci_text = ci_path.read_text(encoding="utf-8")
                self.assertIn(original, ci_text)
                ci_path.write_text(ci_text.replace(original, changed), encoding="utf-8")
                self.assertTrue(any(
                    f"{job} must run one {suite} CPU sweep" in error
                    for error in check_ci_schedule.check(tmp_root)
                ))

    def test_aarch64_systest_budget_is_pinned(self):
        """Both aarch64 systest legs must declare the whole-suite budget.

        The leg runs the WHOLE 149-case suite inside one timeout, so a
        ceiling that is too small truncates the run on a loaded CI
        runner and reports it as a guest failure (CI run 48804020413:
        the 2-CPU leg was killed at 148/149 cases by the old 150 s
        default).  The budget is pinned here so it cannot silently
        regress.
        """
        import check_ci_schedule

        ci_text = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        for cpus in ("1 2", "1 2 4"):
            with self.subTest(cpus=cpus):
                self.assertIn(
                    f'QEMU_SMP_MATRIX="{cpus}" '
                    f"SYSTEST_TIMEOUT={check_ci_schedule.AARCH64_SYSTEST_TIMEOUT}",
                    ci_text,
                )

    def test_missing_nightly_suite_fails(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn('make -j"$(nproc)" test-qemu SUITE=network', ci_text)
            ci_path.write_text(
                ci_text.replace(
                    '          make -j"$(nproc)" test-qemu SUITE=network\n', ""
                ),
                encoding="utf-8",
            )
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)

    def test_missing_curl_dns_nightly_target_fails(self):
        """Both dual-arch test-curl-dns nightly calls must be recognized."""
        import check_ci_schedule

        calls = (
            ("x86_64-clang", "curl-dns-x86_64"),
            ("aarch64-clang", "curl-dns-aarch64"),
        )
        ci_text = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        for profile, suite_id in calls:
            with self.subTest(removed=profile), tempfile.TemporaryDirectory() as tmp:
                tmp_root = self._copy_minimal_repo(Path(tmp))
                ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
                self.assertIn(f"PROFILE={profile} test-curl-dns", ci_text)
                filtered = [
                    line
                    for line in ci_text.splitlines(keepends=True)
                    if not (
                        "test-curl-dns" in line and f"PROFILE={profile}" in line
                    )
                ]
                self.assertNotEqual(filtered, ci_text.splitlines(keepends=True))
                ci_path.write_text("".join(filtered), encoding="utf-8")
                errors = check_ci_schedule.check(tmp_root)
                self.assertTrue(
                    any(suite_id in error for error in errors),
                    f"missing {suite_id} not reported: {errors}",
                )

        for original_profile, other_profile, missing_id in (
            ("x86_64-clang", "aarch64-clang", "curl-dns-x86_64"),
            ("aarch64-clang", "x86_64-clang", "curl-dns-aarch64"),
        ):
            with self.subTest(swapped=original_profile), tempfile.TemporaryDirectory() as tmp:
                tmp_root = self._copy_minimal_repo(Path(tmp))
                ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
                original = f"PROFILE={original_profile} test-curl-dns"
                swapped = f"PROFILE={other_profile} test-curl-dns"
                self.assertIn(original, ci_text)
                ci_path.write_text(
                    ci_text.replace(original, swapped, 1), encoding="utf-8"
                )
                errors = check_ci_schedule.check(tmp_root)
                self.assertTrue(
                    any(missing_id in error for error in errors),
                    f"swapped profile did not report missing {missing_id}: {errors}",
                )

    def test_missing_aarch64_gui_nightly_target_fails(self):
        """The standalone wm targets must count as nightly suites."""
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("test-aarch64-terminal-wm", ci_text)
            ci_path.write_text(
                ci_text.replace(
                    "make -j\"$(nproc)\" PROFILE=aarch64-clang test-aarch64-terminal-wm",
                    "make -j\"$(nproc)\" PROFILE=aarch64-clang test-aarch64-term-wm",
                ),
                encoding="utf-8",
            )
            errors = check_ci_schedule.check(tmp_root)
            self.assertTrue(any("aarch64-terminal-wm" in error for error in errors))

    def test_timing_mismatch_fails(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            sched_path = tmp_root / "config" / "test-ci-schedule.json"
            sched = json.loads(sched_path.read_text(encoding="utf-8"))
            for item in sched["nightly"]:
                if item["suite"] == "network":
                    item["timing"] = "tolerant"
            sched_path.write_text(json.dumps(sched, indent=2) + "\n", encoding="utf-8")
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)

    def test_strict_suite_with_retry_wrapper_fails(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            ci_path.write_text(
                ci_text.replace(
                    'make -j"$(nproc)" test-qemu SUITE=network',
                    '( tolerant_suite make -j"$(nproc)" test-qemu SUITE=network ) || true',
                ),
                encoding="utf-8",
            )
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)

    def test_catalog_drift_gate_is_wired_in_ci(self):
        """The generated-catalog drift gate must run in CI.

        `make check-test-catalog` is the only byte-level guard on the
        generated files under config/ and mk/generated/.  The harness
        modules compare semantics (extracted fields), so a byte-level
        drift that survives them still has to be caught here.
        """
        import check_ci_schedule

        ci_text = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        self.assertIn("make check-test-catalog", ci_text)

    def test_scenario_catalog_gate_is_wired_in_ci(self):
        """The scenario-catalog rule gate must run in CI, before the regression.

        config/test-scenarios.json has no generator, so a new host test
        that names a scenario (or must own one) leaves the rule set
        incomplete until the scenario is registered.  The gate has to run
        as its own step so the failure arrives in seconds instead of
        ~13 minutes into the pipeline with the framework regression.
        """
        import check_ci_schedule

        ci_text = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        harness_cmds = "\n".join(
            line
            for step in check_ci_schedule._parse_ci_steps(ci_text)
            if step["job"] == "harness"
            for line in step["lines"]
            if not line.lstrip().startswith("#")
        )
        self.assertIn("make check-scenarios", harness_cmds)
        self.assertLess(
            harness_cmds.index("make check-scenarios"),
            harness_cmds.index("make test-harness"),
            "the scenario gate must run before the framework regression",
        )

    def test_missing_scenario_catalog_gate_fails(self):
        """Dropping the scenario-catalog gate from CI must be rejected."""
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("make check-scenarios", ci_text)
            ci_path.write_text(
                ci_text.replace("        run: make check-scenarios\n", ""),
                encoding="utf-8",
            )
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)
        self.assertEqual(check_ci_schedule.main(ROOT), 0)

    def test_missing_catalog_drift_gate_fails(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("make check-test-catalog", ci_text)
            ci_path.write_text(
                ci_text.replace("        run: make check-test-catalog\n", ""),
                encoding="utf-8",
            )
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)

    def test_full_matrix_log_upload_missing_always_fails(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            # Force each full-matrix segment's log upload back to if: failure()
            for step_name in ("Upload x86 run logs", "Upload aarch64 run logs"):
                marker = f"      - name: {step_name}\n        if: always()"
                self.assertIn(marker, ci_text)
                ci_text = ci_text.replace(marker, f"      - name: {step_name}\n        if: failure()")
            ci_path.write_text(ci_text, encoding="utf-8")
            self.assertEqual(check_ci_schedule.main(tmp_root), 1)


    def test_flake_ledger_reporter_must_run_in_nightly(self):
        """The nightly job must invoke the reporter (roadmap P0 gap)."""
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("flake_report.py", ci_text)
            ci_path.write_text(
                ci_text.replace("flake_report.py", "flake_report_disabled.py"),
                encoding="utf-8",
            )
            errors = check_ci_schedule.check(tmp_root)
            self.assertTrue(any("flake ledger reporter" in error for error in errors))

    def test_flake_ledger_artifact_upload_must_exist(self):
        import check_ci_schedule

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("name: flake-ledger", ci_text)
            ci_path.write_text(
                ci_text.replace("name: flake-ledger", "name: gone-ledger"),
                encoding="utf-8",
            )
            errors = check_ci_schedule.check(tmp_root)
            self.assertTrue(any("flake-ledger artifact" in error for error in errors))


if __name__ == "__main__":
    unittest.main()
