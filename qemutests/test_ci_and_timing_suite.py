"""Consolidated CI artifact/local/schedule/toolchain, flake report, and timing policy tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_ci_and_timing_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.catalog_policy.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_ci_artifact.py
# ==========================================================================

import json
import os
import stat
import tempfile
import unittest
from pathlib import Path

from qemutests import ci_artifact



class CIArtifactContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="os01-ci-artifact-")
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.image = self.dir / "disk.img"
        self.image.write_bytes(b"TEST_IMAGE_DATA_1234567890")
        self.manifest = self.dir / "disk.img.manifest.json"

    def test_create_and_verify_success(self) -> None:
        manifest_data = ci_artifact.create_manifest(
            image_path=self.image,
            profile="x86_64-clang",
            variant="normal",
            commit="abcdef1234567890",
            output_path=self.manifest,
        )
        self.assertTrue(self.manifest.is_file())
        self.assertEqual(manifest_data["schema_version"], 1)
        self.assertEqual(manifest_data["commit"], "abcdef1234567890")
        self.assertEqual(manifest_data["profile"], "x86_64-clang")
        self.assertEqual(manifest_data["variant"], "normal")
        self.assertEqual(manifest_data["size_bytes"], len(b"TEST_IMAGE_DATA_1234567890"))

        # Verification must pass
        ci_artifact.verify_artifact(
            manifest_path=self.manifest,
            image_path=self.image,
            expected_commit="abcdef1234567890",
            expected_profile="x86_64-clang",
            expected_variant="normal",
        )

    def test_verify_sha256_mismatch(self) -> None:
        ci_artifact.create_manifest(
            image_path=self.image,
            profile="x86_64-clang",
            variant="normal",
            commit="abcdef1234567890",
            output_path=self.manifest,
        )
        # Corrupt image bytes while keeping size identical
        self.image.write_bytes(b"TEST_IMAGE_DATA_123456789X")
        with self.assertRaises(ci_artifact.ArtifactVerificationError) as ctx:
            ci_artifact.verify_artifact(
                manifest_path=self.manifest,
                image_path=self.image,
                expected_commit="abcdef1234567890",
                expected_profile="x86_64-clang",
                expected_variant="normal",
            )
        self.assertIn("checksum mismatch", str(ctx.exception))

    def test_verify_size_mismatch(self) -> None:
        ci_artifact.create_manifest(
            image_path=self.image,
            profile="x86_64-clang",
            variant="normal",
            commit="abcdef1234567890",
            output_path=self.manifest,
        )
        self.image.write_bytes(b"SHORT_DATA")
        with self.assertRaises(ci_artifact.ArtifactVerificationError) as ctx:
            ci_artifact.verify_artifact(
                manifest_path=self.manifest,
                image_path=self.image,
                expected_commit="abcdef1234567890",
                expected_profile="x86_64-clang",
                expected_variant="normal",
            )
        self.assertIn("size mismatch", str(ctx.exception))

    def test_verify_identity_mismatches(self) -> None:
        """A manifest whose identity fields differ must be rejected.

        One subTest per mismatched field:

        * ``verify_commit_mismatch`` — the manifest was built from
          another commit;
        * ``verify_profile_mismatch`` — the manifest was built for
          another profile;
        * ``verify_variant_mismatch`` — the manifest was built for
          another variant.
        """
        cases = [
            ("verify_commit_mismatch",
             {"commit": "commit_AAA"},
             {"expected_commit": "commit_BBB"},
             "commit mismatch"),
            ("verify_profile_mismatch",
             {},
             {"expected_profile": "aarch64-clang"},
             "profile mismatch"),
            ("verify_variant_mismatch",
             {},
             {"expected_variant": "systest"},
             "variant mismatch"),
        ]
        for name, manifest_overrides, expect_overrides, needle in cases:
            with self.subTest(case=name):
                manifest_args = dict(
                    image_path=self.image,
                    profile="x86_64-clang",
                    variant="normal",
                    commit="abcdef1234567890",
                    output_path=self.manifest,
                )
                manifest_args.update(manifest_overrides)
                ci_artifact.create_manifest(**manifest_args)
                verify_args = dict(
                    manifest_path=self.manifest,
                    image_path=self.image,
                    expected_commit="abcdef1234567890",
                    expected_profile="x86_64-clang",
                    expected_variant="normal",
                )
                verify_args.update(expect_overrides)
                with self.assertRaises(
                        ci_artifact.ArtifactVerificationError) as ctx:
                    ci_artifact.verify_artifact(**verify_args)
                self.assertIn(needle, str(ctx.exception))

    def test_verify_missing_manifest(self) -> None:
        missing_manifest = self.dir / "nonexistent.json"
        with self.assertRaises(ci_artifact.ArtifactVerificationError) as ctx:
            ci_artifact.verify_artifact(
                manifest_path=missing_manifest,
                image_path=self.image,
                expected_commit="abcdef",
                expected_profile="x86_64-clang",
                expected_variant="normal",
            )
        self.assertIn("manifest not found", str(ctx.exception))

    def test_verify_missing_image(self) -> None:
        ci_artifact.create_manifest(
            image_path=self.image,
            profile="x86_64-clang",
            variant="normal",
            commit="abcdef1234567890",
            output_path=self.manifest,
        )
        self.image.unlink()
        with self.assertRaises(ci_artifact.ArtifactVerificationError) as ctx:
            ci_artifact.verify_artifact(
                manifest_path=self.manifest,
                image_path=self.image,
                expected_commit="abcdef1234567890",
                expected_profile="x86_64-clang",
                expected_variant="normal",
            )
        self.assertIn("image file not found", str(ctx.exception))

    def test_verify_corrupted_json(self) -> None:
        self.manifest.write_text("not json content", encoding="utf-8")
        with self.assertRaises(ci_artifact.ArtifactVerificationError) as ctx:
            ci_artifact.verify_artifact(
                manifest_path=self.manifest,
                image_path=self.image,
                expected_commit="abcdef1234567890",
                expected_profile="x86_64-clang",
                expected_variant="normal",
            )
        self.assertIn("corrupted JSON", str(ctx.exception))


# ==========================================================================
# Merged from qemutests/test_ci_local.py
# ==========================================================================

import os
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest

_ci_local__ROOT = Path(__file__).resolve().parents[1]
SCRIPT = _ci_local__ROOT / "tools" / "tests" / "ci_local.sh"



def _write_fake_runtime(bindir: Path, name: str, inspect_rc: int, log_file: Path) -> None:
    script = bindir / name
    script.write_text(
        f"""#!/bin/sh
if [ "$1" = "image" ] && [ "$2" = "inspect" ]; then
    exit {inspect_rc}
fi
printf '%s\\n' "$@" > {str(log_file)!r}
exit 0
""",
        encoding="utf-8",
    )
    script.chmod(script.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


class CiLocalTests(unittest.TestCase):
    def test_no_container_runtime_exits_two_with_install_hint(self):
        with tempfile.TemporaryDirectory() as empty_bin:
            env = {"PATH": empty_bin, "HOME": os.environ.get("HOME", "/tmp")}
            proc = subprocess.run(
                ["/bin/bash", str(SCRIPT), "x86_64-clang", "test-qemu", "SUITE=phase-0"],
                cwd=str(_ci_local__ROOT),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
        self.assertEqual(proc.returncode, 2)
        combined = (proc.stderr + proc.stdout).lower()
        self.assertIn("docker", combined)
        self.assertIn("podman", combined)

    def test_missing_image_exits_two_with_pull_guidance(self):
        with tempfile.TemporaryDirectory() as tmp:
            bindir = Path(tmp)
            log_file = bindir / "argv.log"
            _write_fake_runtime(bindir, "docker", inspect_rc=1, log_file=log_file)
            env = {"PATH": f"{bindir}:/bin:/usr/bin", "HOME": os.environ.get("HOME", "/tmp")}
            proc = subprocess.run(
                ["/bin/bash", str(SCRIPT), "x86_64-clang", "test-qemu", "SUITE=phase-0"],
                cwd=str(_ci_local__ROOT),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
        self.assertEqual(proc.returncode, 2)
        self.assertIn("docker pull ghcr.io/aagu/os01-ci:latest", proc.stderr)
        self.assertFalse(log_file.exists())

    def test_fake_docker_passes_mount_workdir_image_and_make_args(self):
        with tempfile.TemporaryDirectory() as tmp:
            bindir = Path(tmp)
            log_file = bindir / "argv.log"
            _write_fake_runtime(bindir, "docker", inspect_rc=0, log_file=log_file)
            env = {"PATH": f"{bindir}:/bin:/usr/bin", "HOME": os.environ.get("HOME", "/tmp")}
            proc = subprocess.run(
                ["/bin/bash", str(SCRIPT), "x86_64-clang", "test-qemu", "SUITE=phase-0"],
                cwd=str(_ci_local__ROOT),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            argv = log_file.read_text(encoding="utf-8").splitlines()
        repo = str(_ci_local__ROOT.resolve())
        self.assertEqual(argv[0], "run")
        self.assertIn(f"{repo}:{repo}", argv)
        self.assertIn("-v", argv)
        self.assertIn("-w", argv)
        self.assertIn(repo, argv)
        self.assertIn("ghcr.io/aagu/os01-ci:latest", argv)
        idx = argv.index("make")
        self.assertEqual(
            argv[idx:],
            ["make", "PROFILE=x86_64-clang", "test-qemu", "SUITE=phase-0"],
        )
        self.assertIn("ghcr.io/aagu/os01-ci:latest", proc.stdout)

    def test_podman_fallback_when_docker_absent(self):
        with tempfile.TemporaryDirectory() as tmp:
            bindir = Path(tmp)
            log_file = bindir / "argv.log"
            _write_fake_runtime(bindir, "podman", inspect_rc=0, log_file=log_file)
            # Use only bindir so host /usr/bin/docker is not picked up if present
            env = {"PATH": str(bindir), "HOME": os.environ.get("HOME", "/tmp")}
            proc = subprocess.run(
                ["/bin/bash", str(SCRIPT), "aarch64-clang", "test-harness"],
                cwd=str(_ci_local__ROOT),
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            argv = log_file.read_text(encoding="utf-8").splitlines()
        idx = argv.index("make")
        self.assertEqual(argv[idx:], ["make", "PROFILE=aarch64-clang", "test-harness"])


# ==========================================================================
# Merged from qemutests/test_ci_schedule_check.py
# ==========================================================================

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

_ci_schedule_check__ROOT = Path(__file__).resolve().parents[1]
_ci_schedule_check__TOOLS_TESTS = _ci_schedule_check__ROOT / "tools" / "tests"
if str(_ci_schedule_check__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_ci_schedule_check__TOOLS_TESTS))



class CiScheduleCheckTests(unittest.TestCase):
    def _copy_minimal_repo(self, tmpdir: Path) -> Path:
        (tmpdir / "config").mkdir(parents=True, exist_ok=True)
        (tmpdir / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
        shutil.copy2(_ci_schedule_check__ROOT / "config" / "test-ci-schedule.json", tmpdir / "config" / "test-ci-schedule.json")
        shutil.copy2(_ci_schedule_check__ROOT / "config" / "test-catalog.json", tmpdir / "config" / "test-catalog.json")
        shutil.copy2(_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml", tmpdir / ".github" / "workflows" / "ci.yml")
        return tmpdir

    def test_current_ci_yml_matches_schedule(self):
        import check_ci_schedule

        self.assertEqual(check_ci_schedule.main(_ci_schedule_check__ROOT), 0)

    def test_harness_runs_ci_schedule_gate_once(self):
        import check_ci_schedule

        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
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
            cwd=_ci_schedule_check__ROOT, capture_output=True, text=True, timeout=30, check=True,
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

        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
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
        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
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

    def test_missing_curl_tls_nightly_target_fails(self):
        """Both dual-arch test-curl-tls nightly calls must be recognized."""
        import check_ci_schedule

        calls = (
            ("x86_64-clang", "curl-tls-x86_64"),
            ("aarch64-clang", "curl-tls-aarch64"),
        )
        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        for profile, suite_id in calls:
            with self.subTest(removed=profile), tempfile.TemporaryDirectory() as tmp:
                tmp_root = self._copy_minimal_repo(Path(tmp))
                ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
                self.assertIn(f"PROFILE={profile} test-curl-tls", ci_text)
                filtered = [
                    line
                    for line in ci_text.splitlines(keepends=True)
                    if not (
                        "test-curl-tls" in line and f"PROFILE={profile}" in line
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
            ("x86_64-clang", "aarch64-clang", "curl-tls-x86_64"),
            ("aarch64-clang", "x86_64-clang", "curl-tls-aarch64"),
        ):
            with self.subTest(swapped=original_profile), tempfile.TemporaryDirectory() as tmp:
                tmp_root = self._copy_minimal_repo(Path(tmp))
                ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
                original = f"PROFILE={original_profile} test-curl-tls"
                swapped = f"PROFILE={other_profile} test-curl-tls"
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

        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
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

        ci_text = (_ci_schedule_check__ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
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
        self.assertEqual(check_ci_schedule.main(_ci_schedule_check__ROOT), 0)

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


# ==========================================================================
# Merged from qemutests/test_ci_toolchain_check.py
# ==========================================================================

from pathlib import Path
import shutil
import sys
import tempfile
import unittest

_ci_toolchain_check__ROOT = Path(__file__).resolve().parents[1]
_ci_toolchain_check__TOOLS_TESTS = _ci_toolchain_check__ROOT / "tools" / "tests"
if str(_ci_toolchain_check__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_ci_toolchain_check__TOOLS_TESTS))


SHARED_ACTION = ".github/actions/verify-toolchain/action.yml"


class CiToolchainCheckTests(unittest.TestCase):
    def _copy_minimal_repo(self, tmpdir: Path) -> Path:
        (tmpdir / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
        (tmpdir / ".github" / "actions" / "verify-toolchain").mkdir(
            parents=True, exist_ok=True
        )
        (tmpdir / "ci").mkdir(parents=True, exist_ok=True)
        shutil.copy2(_ci_toolchain_check__ROOT / ".github" / "workflows" / "ci.yml", tmpdir / ".github" / "workflows" / "ci.yml")
        shutil.copy2(_ci_toolchain_check__ROOT / ".github" / "workflows" / "image.yml", tmpdir / ".github" / "workflows" / "image.yml")
        shutil.copy2(_ci_toolchain_check__ROOT / "ci" / "Dockerfile", tmpdir / "ci" / "Dockerfile")
        shutil.copy2(_ci_toolchain_check__ROOT / SHARED_ACTION, tmpdir / SHARED_ACTION)
        return tmpdir

    # -- helpers to mutate image.yml structurally ------------------------

    def _image_path(self, root: Path) -> Path:
        return root / ".github" / "workflows" / "image.yml"

    def _remove_step(self, text: str, step_name: str) -> str:
        """Drop a whole step (its fields and the comment block below it)."""
        lines = text.splitlines(keepends=True)
        out: list[str] = []
        i = 0
        removed = False
        while i < len(lines):
            line = lines[i]
            if not removed and line.startswith("      - name: ") and step_name in line:
                removed = True
                i += 1
                while i < len(lines) and not lines[i].startswith("      - "):
                    i += 1
                continue
            out.append(line)
            i += 1
        self.assertTrue(removed, f"step {step_name!r} not found in image.yml")
        return "".join(out)

    def _extract_step(self, text: str, step_name: str) -> tuple[str, str]:
        """Split image.yml into (step block, everything else)."""
        lines = text.splitlines(keepends=True)
        start = None
        for i, line in enumerate(lines):
            if line.startswith("      - name: ") and step_name in line:
                start = i
                break
        self.assertIsNotNone(start, f"step {step_name!r} not found in image.yml")
        end = len(lines)
        for j in range(start + 1, len(lines)):
            if lines[j].startswith("      - "):
                end = j
                break
        return "".join(lines[start:end]), "".join(lines[:start] + lines[end:])

    def _mutate_step(self, text: str, step_name: str, old: str, new: str) -> str:
        block, _ = self._extract_step(text, step_name)
        self.assertIn(old, block, f"{old!r} not found in step {step_name!r}")
        self.assertEqual(text.count(block), 1, f"step {step_name!r} is not unique")
        return text.replace(block, block.replace(old, new))

    # -- the contract itself ---------------------------------------------

    def test_current_repo_is_consistent(self):
        import check_ci_toolchain

        self.assertEqual(check_ci_toolchain.check(_ci_toolchain_check__ROOT), [])

    def test_current_repo_is_consistent_without_pyyaml(self):
        """The CI container image ships no PyYAML: the fallback parser
        must reach the same verdict as the YAML library."""
        import check_ci_toolchain

        original = check_ci_toolchain.yaml
        try:
            check_ci_toolchain.yaml = None
            self.assertEqual(check_ci_toolchain.check(_ci_toolchain_check__ROOT), [])
        finally:
            check_ci_toolchain.yaml = original

    def test_container_job_without_the_shared_assertion_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("uses: ./.github/actions/verify-toolchain", ci_text)
            ci_path.write_text(
                ci_text.replace(
                    "uses: ./.github/actions/verify-toolchain", "run: true"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without asserting the toolchain pin" in error for error in errors),
                errors,
            )

    def test_a_gutted_shared_action_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            action_path = tmp_root / SHARED_ACTION
            action_path.write_text(
                action_path.read_text(encoding="utf-8").replace(
                    "tools/tests/test_doctor.py --strict", "true"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not run 'python3 tools/tests/test_doctor.py --strict'" in error for error in errors),
                errors,
            )

    def test_a_missing_shared_action_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            (tmp_root / SHARED_ACTION).unlink()
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("missing the shared verify-toolchain action" in error for error in errors),
                errors,
            )

    def test_missing_dockerfile_pin_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            dockerfile = tmp_root / "ci" / "Dockerfile"
            dockerfile.write_text(
                dockerfile.read_text(encoding="utf-8").replace("ARG LLVM_VERSION=22.1.8", ""),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(any("LLVM_VERSION pin missing" in error for error in errors), errors)

    # -- image.yml: build, verify, publish -------------------------------

    def test_a_build_step_that_publishes_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_text = image_path.read_text(encoding="utf-8")
            self.assertIn("          push: false", image_text)
            image_path.write_text(
                image_text.replace("          push: false", "          push: true"),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("publishes the image while building it" in error for error in errors), errors
            )

    def test_a_verification_without_the_strict_doctor_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Verify built image toolchain",
                    "test_doctor.py --root /work --strict",
                    "test_doctor.py --root /work",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not run the strict doctor inside" in error for error in errors), errors
            )

    def test_a_verification_without_the_workspace_mount_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Verify built image toolchain",
                    '-v "$GITHUB_WORKSPACE:/work:ro"',
                    "-v /tmp/empty:/work:ro",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not mount the workspace" in error for error in errors), errors
            )

    def test_a_publish_without_the_runtime_precondition_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    'if [ "${{ steps.verify_toolchain.outputs.verified }}" != "true" ]; then',
                    "if true; then",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without requiring the verification output" in error for error in errors),
                errors,
            )

    def test_a_missing_published_state_assertion_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._remove_step(
                    image_path.read_text(encoding="utf-8"), "Assert published state"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not assert the published registry state" in error for error in errors),
                errors,
            )

    def test_a_hardcoded_version_tag_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_text = image_path.read_text(encoding="utf-8")
            image_path.write_text(
                image_text.replace(
                    'repo="ghcr.io/aagu/os01-ci"',
                    'repo="ghcr.io/aagu/os01-ci"\n          # ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1',
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("hard-codes the version tag" in error for error in errors), errors
            )


# ==========================================================================
# Merged from qemutests/test_flake_report.py
# ==========================================================================

import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

from qemutests import flake_ledger



def _write_result(run_dir: Path, suite: str, status: str, utc_started_at: str) -> None:
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "result.json").write_text(
        json.dumps(
            {
                "schema_version": 1,
                "suite": suite,
                "status": status,
                "utc_started_at": utc_started_at,
            }
        ),
        encoding="utf-8",
    )


class FlakeReportTests(unittest.TestCase):
    def test_three_consecutive_failures_triggers_quarantine_candidate(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            _write_result(base / "gui" / "20261110-1", "gui", "FAIL", "2026-11-10T01:00:00Z")
            _write_result(base / "gui" / "20261111-1", "gui", "FAIL", "2026-11-11T01:00:00Z")
            _write_result(base / "gui" / "20261112-1", "gui", "FAIL", "2026-11-12T01:00:00Z")

            _write_result(base / "gfx" / "20261110-1", "gfx", "FAIL", "2026-11-10T01:00:00Z")
            _write_result(base / "gfx" / "20261111-1", "gfx", "PASS", "2026-11-11T01:00:00Z")
            _write_result(base / "gfx" / "20261112-1", "gfx", "FAIL", "2026-11-12T01:00:00Z")
            _write_result(base / "gfx" / "20261113-1", "gfx", "FAIL", "2026-11-13T01:00:00Z")

            _write_result(base / "network" / "20261110-1", "network", "FAIL", "2026-11-10T01:00:00Z")
            _write_result(base / "network" / "20261111-1", "network", "PASS", "2026-11-11T01:00:00Z")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root))
            self.assertEqual(rc, 0)
            out = buf.getvalue()
            lines = {line.split("\t")[0]: line for line in out.splitlines() if "\t" in line}
            self.assertIn("gui", lines)
            self.assertIn("QUARANTINE-CANDIDATE", lines["gui"])
            self.assertIn("gfx", lines)
            self.assertNotIn("QUARANTINE-CANDIDATE", lines["gfx"])
            self.assertIn("network", lines)
            self.assertNotIn("QUARANTINE-CANDIDATE", lines["network"])

    def test_no_logs_returns_empty_table_and_zero(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            buf = io.StringIO()
            rc = flake_report.main([Path(tmp)], out=buf, root=str(tmp))
            self.assertEqual(rc, 0)
            out = buf.getvalue()
            self.assertIn("SUITE", out)
            self.assertNotIn("QUARANTINE-CANDIDATE", out)

    def test_from_ci_shares_parser_with_fake_gh(self) -> None:
        from qemutests import flake_report

        def fake_gh(cmd: list[str], **_kwargs: object) -> subprocess.CompletedProcess[str]:
            if cmd[:3] == ["gh", "run", "list"]:
                return subprocess.CompletedProcess(
                    cmd,
                    0,
                    stdout=json.dumps([{"databaseId": 101}, {"databaseId": 102}, {"databaseId": 103}]),
                    stderr="",
                )
            if cmd[:3] == ["gh", "run", "download"]:
                run_id = cmd[3]
                dir_idx = cmd.index("--dir") + 1
                dest = Path(cmd[dir_idx])
                ts = {"101": "2026-11-10T01:00:00Z", "102": "2026-11-11T01:00:00Z", "103": "2026-11-12T01:00:00Z"}[
                    run_id
                ]
                _write_result(dest / "terminal-present" / f"run-{run_id}", "terminal-present", "FAIL", ts)
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            raise AssertionError(f"unexpected gh invocation: {cmd}")

        buf = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp:
            rc = flake_report.main([], from_ci=3, gh_runner=fake_gh, out=buf, root=str(tmp))
        self.assertEqual(rc, 0)
        out = buf.getvalue()
        self.assertIn("terminal-present", out)
        self.assertIn("QUARANTINE-CANDIDATE", out)


class FlakeLedgerModelTests(unittest.TestCase):
    """Tests for qemutests/flake_ledger.py (the in-repo ledger data model)."""

    def _run(self, suite: str, run_id: str, ts: str, status: str) -> flake_ledger.LedgerRun:
        return flake_ledger.LedgerRun(
            suite=suite,
            run_id=run_id,
            utc_started_at=ts,
            status=status,
            profile="x86_64-clang",
            source="local",
        )

    def test_missing_ledger_is_empty_not_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config" / "flake-ledger.json"
            ledger, error = flake_ledger.load_ledger(path)
            self.assertIsNone(error)
            self.assertFalse(ledger.present)
            self.assertEqual(ledger.runs, [])
            self.assertEqual(ledger.decisions, {})

    def test_ledger_round_trips_runs_and_decisions(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config" / "flake-ledger.json"
            ledger = flake_ledger.Ledger(
                runs=[self._run("gui", "r1", "2026-11-21T01:00:00Z", "FAIL")],
                decisions={
                    "gui": {
                        "decision": "open",
                        "note": "nightly timing family",
                        "decided_at": "2026-11-21",
                        "decided_by": "",
                    }
                },
                present=True,
            )
            flake_ledger.save_ledger(ledger, path)

            loaded, error = flake_ledger.load_ledger(path)
            self.assertIsNone(error)
            self.assertTrue(loaded.present)
            self.assertEqual(len(loaded.runs), 1)
            self.assertEqual(loaded.runs[0].suite, "gui")
            self.assertEqual(loaded.runs[0].status, "FAIL")
            self.assertEqual(loaded.decision_for("gui"), "open")
            self.assertEqual(loaded.note_for("gui"), "nightly timing family")

    def test_malformed_ledger_is_reported_as_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config" / "flake-ledger.json"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("{not json", encoding="utf-8")
            ledger, error = flake_ledger.load_ledger(path)
            self.assertIsNotNone(error)
            self.assertEqual(ledger.runs, [])

    def test_unknown_schema_version_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "config" / "flake-ledger.json"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps({"schema_version": 99, "runs": []}), encoding="utf-8")
            ledger, error = flake_ledger.load_ledger(path)
            self.assertIsNotNone(error)
            self.assertIn("schema_version", error)
            self.assertEqual(ledger.runs, [])

    def test_merge_dedups_by_suite_and_run_id(self) -> None:
        a = self._run("gui", "r1", "2026-11-21T01:00:00Z", "FAIL")
        b = self._run("gui", "r2", "2026-11-22T01:00:00Z", "PASS")
        merged = flake_ledger.merge_runs([a, b], [a])
        self.assertEqual([r.run_id for r in merged], ["r1", "r2"])

    def test_merge_keeps_ledger_entry_when_incoming_repeats_it(self) -> None:
        old = self._run("gui", "r1", "2026-11-21T01:00:00Z", "FAIL")
        new = flake_ledger.LedgerRun(
            suite="gui",
            run_id="r1",
            utc_started_at="2026-11-21T01:00:00Z",
            status="PASS",
            profile="x86_64-clang",
        )
        merged = flake_ledger.merge_runs([old], [new])
        self.assertEqual(len(merged), 1)
        self.assertEqual(merged[0].status, "FAIL")

    def test_fragment_holds_only_runs_and_reloads(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "flake-ledger.fragment.json"
            flake_ledger.write_fragment(path, [self._run("gui", "r1", "2026-11-21T01:00:00Z", "FAIL")])
            data = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(data["kind"], "fragment")
            self.assertEqual(data["schema_version"], flake_ledger.LEDGER_SCHEMA_VERSION)
            self.assertEqual(len(data["runs"]), 1)

            runs, error = flake_ledger.load_fragment(path)
            self.assertIsNone(error)
            self.assertEqual(len(runs), 1)
            self.assertEqual(runs[0].run_id, "r1")

    def test_unknown_decision_value_normalizes_to_open(self) -> None:
        ledger = flake_ledger.Ledger(decisions={"gui": {"decision": "bogus"}})
        self.assertEqual(ledger.decision_for("gui"), "open")

    def test_mixed_timestamp_formats_sort_chronologically(self) -> None:
        """Real archives use an ISO offset; fixtures use the "Z" spelling."""
        offset = self._run("gui", "a", "2026-11-21T03:00:00.500000+00:00", "PASS")
        zulu = self._run("gui", "b", "2026-11-21T03:00:00Z", "FAIL")
        older = self._run("gui", "c", "2026-11-20T03:00:00+00:00", "PASS")
        merged = flake_ledger.merge_runs([zulu, offset], [older])
        self.assertEqual([run.run_id for run in merged], ["c", "b", "a"])


class FlakeLedgerReportTests(unittest.TestCase):
    """Report/merge/write-back behaviour against the in-repo ledger."""

    def _write_result(self, run_dir: Path, suite: str, status: str, ts: str, run_id: str = "") -> None:
        run_dir.mkdir(parents=True, exist_ok=True)
        payload = {
            "schema_version": 1,
            "suite": suite,
            "status": status,
            "utc_started_at": ts,
        }
        if run_id:
            payload["run_id"] = run_id
        (run_dir / "result.json").write_text(json.dumps(payload), encoding="utf-8")

    def _ledger_file(self, root: Path) -> Path:
        return root / "config" / "flake-ledger.json"

    def test_ledger_baseline_extends_the_consecutive_failure_streak(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ledger = flake_ledger.Ledger(
                runs=[
                    flake_ledger.LedgerRun("gui", "r1", "2026-11-19T01:00:00Z", "FAIL"),
                    flake_ledger.LedgerRun("gui", "r2", "2026-11-20T01:00:00Z", "FAIL"),
                ],
                present=True,
            )
            flake_ledger.save_ledger(ledger, self._ledger_file(root))
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root))
            self.assertEqual(rc, 0)
            lines = {line.split("\t")[0]: line for line in buf.getvalue().splitlines() if "\t" in line}
            self.assertIn("QUARANTINE-CANDIDATE", lines["gui"])

    def test_update_ledger_is_idempotent(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            for _ in range(2):
                buf = io.StringIO()
                rc = flake_report.main([root], out=buf, root=str(root), update_ledger=True)
                self.assertEqual(rc, 0)

            data = json.loads(self._ledger_file(root).read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 1)
            self.assertEqual(len(data["runs"]), 1)
            self.assertEqual(data["runs"][0]["suite"], "gui")

    def test_update_ledger_preserves_human_decisions(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ledger = flake_ledger.Ledger(
                runs=[],
                decisions={"gui": {"decision": "waive", "note": "known family"}},
                present=True,
            )
            flake_ledger.save_ledger(ledger, self._ledger_file(root))
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root), update_ledger=True)
            self.assertEqual(rc, 0)

            data = json.loads(self._ledger_file(root).read_text(encoding="utf-8"))
            self.assertEqual(data["decisions"]["gui"]["decision"], "waive")
            self.assertEqual(len(data["runs"]), 1)

    def test_emit_fragment_contains_only_new_runs(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ledger = flake_ledger.Ledger(
                runs=[flake_ledger.LedgerRun("gui", "old", "2026-11-20T01:00:00Z", "PASS")],
                present=True,
            )
            flake_ledger.save_ledger(ledger, self._ledger_file(root))
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            fragment = root / "out" / "fragment.json"
            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root), emit_fragment=str(fragment))
            self.assertEqual(rc, 0)

            data = json.loads(fragment.read_text(encoding="utf-8"))
            self.assertEqual(data["kind"], "fragment")
            self.assertEqual(len(data["runs"]), 1)
            self.assertNotEqual(data["runs"][0]["run_id"], "old")

    def test_emit_fragment_excludes_runs_already_in_the_ledger(self) -> None:
        """A fragment is a delta against the ledger baseline."""
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(
                base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z", run_id="r1"
            )
            self._write_result(
                base / "gfx" / "20261121-1", "gfx", "PASS", "2026-11-21T01:00:00Z", run_id="r2"
            )
            ledger = flake_ledger.Ledger(
                runs=[flake_ledger.LedgerRun("gui", "r1", "2026-11-21T01:00:00Z", "FAIL")],
                present=True,
            )
            flake_ledger.save_ledger(ledger, self._ledger_file(root))

            fragment = root / "out" / "fragment.json"
            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root), emit_fragment=str(fragment))
            self.assertEqual(rc, 0)

            data = json.loads(fragment.read_text(encoding="utf-8"))
            self.assertEqual([run["run_id"] for run in data["runs"]], ["r2"])

    def test_merge_fragment_adds_runs_to_the_ledger(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fragment = root / "fragment.json"
            flake_ledger.write_fragment(
                fragment,
                [flake_ledger.LedgerRun("gui", "r9", "2026-11-21T01:00:00Z", "FAIL")],
            )
            buf = io.StringIO()
            rc = flake_report.main(
                [root], out=buf, root=str(root), merge_paths=[str(fragment)], update_ledger=True
            )
            self.assertEqual(rc, 0)

            data = json.loads(self._ledger_file(root).read_text(encoding="utf-8"))
            self.assertEqual(len(data["runs"]), 1)
            self.assertEqual(data["runs"][0]["run_id"], "r9")

    def test_malformed_ledger_blocks_the_write_back(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ledger_path = self._ledger_file(root)
            ledger_path.parent.mkdir(parents=True, exist_ok=True)
            ledger_path.write_text("{ broken", encoding="utf-8")
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root), update_ledger=True)
            self.assertEqual(rc, 1)
            self.assertEqual(ledger_path.read_text(encoding="utf-8"), "{ broken")

    def test_malformed_ledger_still_reports_and_exits_zero(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ledger_path = self._ledger_file(root)
            ledger_path.parent.mkdir(parents=True, exist_ok=True)
            ledger_path.write_text("{ broken", encoding="utf-8")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root))
            self.assertEqual(rc, 0)
            self.assertIn("SUITE", buf.getvalue())

    def test_json_report_is_machine_readable(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            self._write_result(base / "gui" / "20261121-1", "gui", "FAIL", "2026-11-21T01:00:00Z")

            buf = io.StringIO()
            rc = flake_report.main([root], out=buf, root=str(root), fmt="json")
            self.assertEqual(rc, 0)
            data = json.loads(buf.getvalue())
            self.assertEqual(data["quarantine_threshold"], 3)
            self.assertEqual(data["suites"][0]["suite"], "gui")
            self.assertIn("pending_adjudication", data)

    def test_quarantine_candidate_is_pending_until_adjudicated(self) -> None:
        from qemutests import flake_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = root / "build" / "x86_64-clang" / "logs" / "tests"
            for day in ("19", "20", "21"):
                self._write_result(
                    base / "gui" / f"202611{day}-1", "gui", "FAIL", f"2026-11-{day}T01:00:00Z"
                )

            buf = io.StringIO()
            flake_report.main([root], out=buf, root=str(root), fmt="json")
            data = json.loads(buf.getvalue())
            self.assertEqual(data["pending_adjudication"], ["gui"])

            ledger = flake_ledger.Ledger(
                decisions={"gui": {"decision": "fix", "note": "owner assigned"}}, present=True
            )
            flake_ledger.save_ledger(ledger, self._ledger_file(root))

            buf = io.StringIO()
            flake_report.main([root], out=buf, root=str(root), fmt="json")
            data = json.loads(buf.getvalue())
            self.assertEqual(data["pending_adjudication"], [])


class FlakeLedgerSeedTests(unittest.TestCase):
    """The committed ledger seed and the make target wiring."""

    def test_committed_ledger_seed_is_valid_and_records_known_families(self) -> None:
        root = Path(__file__).resolve().parents[1]
        ledger, error = flake_ledger.load_ledger(root / flake_ledger.LEDGER_RELATIVE_PATH)
        self.assertIsNone(error)
        self.assertTrue(ledger.present)
        for suite in ("gui", "gui-desktop", "terminal-present", "aarch64-sched-ap"):
            self.assertIn(suite, ledger.decisions)
            self.assertEqual(ledger.decision_for(suite), "open")

    def test_committed_ledger_seed_carries_no_fabricated_history(self) -> None:
        root = Path(__file__).resolve().parents[1]
        ledger, error = flake_ledger.load_ledger(root / flake_ledger.LEDGER_RELATIVE_PATH)
        self.assertIsNone(error)
        self.assertEqual(ledger.runs, [])

    def test_make_target_exposes_the_ledger_variables(self) -> None:
        root = Path(__file__).resolve().parents[1]
        # The make target lives in whichever mk/components/*.mk file owns
        # the flake-ledger rules -- scan them all instead of pinning one.
        components = "\n".join(
            p.read_text(encoding="utf-8")
            for p in sorted((root / "mk" / "components").glob("*.mk"))
        )
        self.assertIn("--update-ledger", components)
        self.assertIn("--emit-fragment", components)
        self.assertIn("--ledger", components)
        self.assertIn("--format", components)


# ==========================================================================
# Merged from qemutests/test_timing.py
# ==========================================================================

import json
import tempfile
import unittest
from pathlib import Path

from qemutests.harness.timing import (
    create_batch_manifest,
    get_git_metadata,
    read_timings,
    update_batch_execution,
    write_batch_manifest,
    write_timings,
)
from qemutests.summarize_results import calculate_p95, summarize_batch, write_summary


_timing__ROOT = Path(__file__).resolve().parents[1]


class TimingAndBatchContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="timing-test-")
        self.addCleanup(self.tmp.cleanup)
        self.work_dir = Path(self.tmp.name)

    def _create_mock_run(
        self,
        suite: str,
        run_id: str,
        status: str = "PASS",
        duration_s: float = 1.0,
        phases_s: dict | None = None,
        profile: str = "x86_64-clang",
    ) -> Path:
        run_dir = self.work_dir / "logs" / suite / run_id
        run_dir.mkdir(parents=True, exist_ok=True)
        report = {
            "schema_version": 1,
            "run_id": run_id,
            "suite": suite,
            "profile": profile,
            "status": status,
            "duration_s": duration_s,
        }
        with open(run_dir / "result.json", "w", encoding="utf-8") as f:
            json.dump(report, f)

        if phases_s is not None:
            write_timings(run_dir, run_id, phases_s)

        return run_dir

    def test_legacy_report_without_timings_readable(self):
        """A legacy run directory with result.json but no timings.json must be read without errors."""
        run_dir = self._create_mock_run("legacy-suite", "run-legacy-1", phases_s=None)
        self.assertIsNone(read_timings(run_dir))

        # Include in batch and summarize
        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-1",
            "rev123",
            False,
            [{"execution_id": "exec-1", "suite": "legacy-suite", "run_id": "run-legacy-1", "run_dir": str(run_dir), "status": "done"}],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertTrue(ok)
        self.assertEqual(summary["total"], 1)
        self.assertEqual(summary["passed"], 1)
        exec_info = summary["executions"][0]
        self.assertEqual(exec_info["status"], "PASS")
        for phase, val in exec_info["phases_s"].items():
            self.assertIsNone(val)

    def test_unknown_phase_is_null(self):
        """Unmeasured phases must be serialized as null (None), never fabricated as 0."""
        run_dir = self._create_mock_run(
            "phase-suite",
            "run-phase-1",
            phases_s={"metadata": 0.05, "process": 1.2, "archive": 0.01, "build": None},
        )
        timings = read_timings(run_dir)
        self.assertIsNotNone(timings)
        self.assertIsNone(timings["phases_s"]["build"])
        self.assertEqual(timings["phases_s"]["metadata"], 0.05)

    def test_summary_preserves_failures(self):
        """Any failed, error or timeout run must be accurately reported and make batch ok=False."""
        run_pass = self._create_mock_run("suite-a", "run-p", status="PASS")
        run_fail = self._create_mock_run("suite-b", "run-f", status="FAIL")
        run_timeout = self._create_mock_run("suite-c", "run-t", status="TIMEOUT")

        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-failures",
            "rev123",
            False,
            [
                {"execution_id": "e1", "suite": "suite-a", "run_id": "run-p", "run_dir": str(run_pass), "status": "done"},
                {"execution_id": "e2", "suite": "suite-b", "run_id": "run-f", "run_dir": str(run_fail), "status": "done"},
                {"execution_id": "e3", "suite": "suite-c", "run_id": "run-t", "run_dir": str(run_timeout), "status": "done"},
            ],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertFalse(ok)
        self.assertEqual(summary["total"], 3)
        self.assertEqual(summary["passed"], 1)
        self.assertEqual(summary["failed"], 1)
        self.assertEqual(summary["timeouts"], 1)
        self.assertEqual(summary["errors"], 0)

    def test_p95_requires_twenty_comparable_samples(self):
        """P95 percentile is calculated if and only if sample count >= 20; otherwise None."""
        # 19 samples
        samples_19 = [float(i) for i in range(1, 20)]
        self.assertIsNone(calculate_p95(samples_19))

        # 20 samples
        samples_20 = [float(i) for i in range(1, 21)]
        p95 = calculate_p95(samples_20)
        self.assertIsNotNone(p95)
        self.assertGreaterEqual(p95, 19.0)

    def test_git_metadata_collected_once_per_batch(self):
        """Batch manifest captures git revision and dirty status at batch initialization."""
        rev, dirty = get_git_metadata(_timing__ROOT)
        self.assertTrue(isinstance(rev, str))
        self.assertTrue(isinstance(dirty, bool))

        manifest = create_batch_manifest("batch-git", rev, dirty, [])
        self.assertEqual(manifest["git_revision"], rev)
        self.assertEqual(manifest["git_dirty"], dirty)

    def test_archive_failure_not_reported_as_success(self):
        """An execution with an unreadable or corrupt result archive must be marked ERROR."""
        corrupt_dir = self.work_dir / "corrupt_run"
        corrupt_dir.mkdir(parents=True, exist_ok=True)
        (corrupt_dir / "result.json").write_text("NOT A VALID JSON")

        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-corrupt",
            "rev123",
            False,
            [{"execution_id": "e1", "suite": "suite-x", "run_id": "run-corrupt", "run_dir": str(corrupt_dir), "status": "done"}],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertFalse(ok)
        self.assertEqual(summary["errors"], 1)
        self.assertEqual(summary["passed"], 0)

    def test_stale_logs_excluded_from_batch(self):
        """Historical log directories from previous runs must not be scanned or included in batch summary."""
        # Create stale run from old execution
        self._create_mock_run("stale-suite", "run-stale-999", status="PASS")

        # Current batch only expects active run
        active_dir = self._create_mock_run("active-suite", "run-active-1", status="PASS")
        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-fresh",
            "rev123",
            False,
            [{"execution_id": "e1", "suite": "active-suite", "run_id": "run-active-1", "run_dir": str(active_dir), "status": "done"}],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertTrue(ok)
        self.assertEqual(summary["total"], 1)
        self.assertEqual(summary["executions"][0]["run_id"], "run-active-1")
        # Stale run is not in executions
        run_ids = [e["run_id"] for e in summary["executions"]]
        self.assertNotIn("run-stale-999", run_ids)

    def test_started_without_result_is_error(self):
        """An execution marked started with a run_id but missing result.json must be recorded as ERROR."""
        missing_run_dir = self.work_dir / "nonexistent_run"

        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-missing",
            "rev123",
            False,
            [{"execution_id": "e1", "suite": "suite-m", "run_id": "run-started-but-crashed", "run_dir": str(missing_run_dir), "status": "started"}],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertFalse(ok)
        self.assertEqual(summary["errors"], 1)
        self.assertEqual(summary["passed"], 0)
        self.assertEqual(summary["executions"][0]["status"], "ERROR")

    def test_unstarted_execution_is_not_run(self):
        """An execution with status=pending and run_id=None must be reported as not_run."""
        batch_path = self.work_dir / "batch.json"
        manifest = create_batch_manifest(
            "batch-unstarted",
            "rev123",
            False,
            [{"execution_id": "e1", "suite": "suite-u", "run_id": None, "run_dir": None, "status": "pending"}],
        )
        write_batch_manifest(batch_path, manifest)

        summary, ok = summarize_batch(batch_path)
        self.assertFalse(ok)
        self.assertEqual(summary["total"], 1)
        self.assertEqual(summary["not_run"], 1)
        self.assertEqual(summary["passed"], 0)
        self.assertEqual(summary["executions"][0]["status"], "not_run")


# ==========================================================================
# Merged from qemutests/test_timing_policy.py
# ==========================================================================

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_timing_policy__ROOT = Path(__file__).resolve().parents[1]
_timing_policy__TOOLS_TESTS = _timing_policy__ROOT / "tools" / "tests"
if str(_timing_policy__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_timing_policy__TOOLS_TESTS))

import scan_tests  # noqa: E402
from qemutests.test_catalog import parse_catalog_tsv  # noqa: E402



def _make_suite_entry(suite_id: str, **extra: object) -> dict[str, object]:
    entry: dict[str, object] = {
        "kind": "suite",
        "id": suite_id,
        "layer": "qemu_e2e",
        "subsystem": "general",
        "tier": "nightly",
        "scenarios": [],
        "profile": "x86_64-clang",
        "capability": "rootfs",
        "variant": "none",
        "cpus": "1",
        "memory_mib": 512,
        "timeout_s": 60,
        "image_policy": "read-only",
        "resource": "shared",
        "entrypoint": f"test-qemu SUITE={suite_id}",
        "prepare_target": "_test-suite-prepare",
        "run_target": "_test-suite-run",
        "source": "mk/tests/catalog.mk",
    }
    entry.update(extra)
    return entry


class TimingPolicyTests(unittest.TestCase):
    def test_missing_timing_defaults_to_strict(self) -> None:
        manifest = scan_tests.parse_manifest(
            "/* @os01-test\n * id: sample_test\n * layer: host\n * subsystem: memory\n */\n"
        )
        self.assertIsNotNone(manifest)
        self.assertEqual(manifest["timing"], "strict")

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(
                json.dumps({"schema_version": 1, "entries": [_make_suite_entry("phase-0")], "ignored": []}),
                encoding="utf-8",
            )
            out_dir = root / "out"
            scan_tests.emit(str(root), str(bridge_path), str(out_dir))
            schedule = json.loads((out_dir / "config" / "test-ci-schedule.json").read_text(encoding="utf-8"))
            self.assertEqual(schedule["nightly"][0]["timing"], "strict")

        tsv_13col = (
            "phase-0\tx86_64-clang\trootfs\tnone\t1,2\t512\t60\tread-only\tshared\tpr\t"
            "test-qemu SUITE=phase-0\t-\t-\n"
        )
        records, errors = parse_catalog_tsv(tsv_13col)
        self.assertEqual(errors, [])
        self.assertEqual(records[0].timing, "strict")

    def test_tolerant_outside_allowlist_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "entries": [_make_suite_entry("network", timing="tolerant")],
                        "ignored": [],
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.emit(str(root), str(bridge_path), str(root / "out"))

    def test_tolerant_with_nonexistent_timing_note_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "entries": [
                            _make_suite_entry(
                                "network",
                                timing="tolerant",
                                **{"timing-note": "docs/does-not-exist.md"},
                            )
                        ],
                        "ignored": [],
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.emit(str(root), str(bridge_path), str(root / "out"))

    def test_tolerant_with_existing_timing_note_allowed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            (root / "docs").mkdir(parents=True)
            (root / "docs" / "flake-network.md").write_text("# Flake record\n", encoding="utf-8")
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "entries": [
                            _make_suite_entry(
                                "network",
                                timing="tolerant",
                                **{"timing-note": "docs/flake-network.md"},
                            )
                        ],
                        "ignored": [],
                    }
                ),
                encoding="utf-8",
            )
            out_dir = root / "out"
            scan_tests.emit(str(root), str(bridge_path), str(out_dir))
            schedule = json.loads((out_dir / "config" / "test-ci-schedule.json").read_text(encoding="utf-8"))
            self.assertEqual(schedule["nightly"][0]["timing"], "tolerant")

    def test_invalid_timing_value_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "entries": [_make_suite_entry("network", timing="flaky")],
                        "ignored": [],
                    }
                ),
                encoding="utf-8",
            )
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.emit(str(root), str(bridge_path), str(root / "out"))

        tsv_bad_timing = (
            "network\tx86_64-clang\trootfs\tnone\t1\t512\t60\tread-only\tshared\tnightly\t"
            "test-qemu SUITE=network\t-\t-\tflaky\n"
        )
        records, errors = parse_catalog_tsv(tsv_bad_timing)
        self.assertTrue(any("timing" in err for err in errors))

    def test_repo_tolerant_allowlist_and_catalog_json_output(self) -> None:
        schedule = json.loads((_timing_policy__ROOT / "config" / "test-ci-schedule.json").read_text(encoding="utf-8"))
        by_suite = {item["suite"]: item["timing"] for item in schedule["nightly"]}
        expected_tolerant = {"terminal-present", "gui", "gui-desktop", "aarch64-sched-tolerant"}
        actual_tolerant = {sid for sid, t in by_suite.items() if t == "tolerant"}
        self.assertEqual(actual_tolerant, expected_tolerant)
        self.assertEqual(by_suite["systest"], "strict")
        self.assertEqual(by_suite["phase-0"], "strict")
        self.assertEqual(by_suite["aarch64-sched-strict"], "strict")

        res = subprocess.run(
            [sys.executable, str(_timing_policy__ROOT / "qemutests" / "test_catalog.py"), "--check", "--format", "json"],
            cwd=_timing_policy__ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        data = json.loads(res.stdout)
        self.assertIsInstance(data, list)
        self.assertGreaterEqual(len(data), 20)
        json_by_suite = {item["id"]: item for item in data}
        for sid in expected_tolerant:
            self.assertEqual(json_by_suite[sid]["timing"], "tolerant")
        self.assertEqual(json_by_suite["systest"]["timing"], "strict")


if __name__ == "__main__":
    import unittest
    unittest.main()
