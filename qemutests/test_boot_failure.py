#!/usr/bin/env python3
"""Contract tests for the BOOT-3 startup failure policy and isolation suite.

Three test families mirroring BOOT-1 and BOOT-2:
1. parser behaviour — synthetic streams drive the pure check_evidence()
   (positive shapes, required markers, negatives for wrong case, missing/duplicate
   sentinels, post-fatal continuation, downstream leaks);
2. process boundary — a FakeSession proves runner-owned stop, >= 1.0 s
   post-fatal observation, timeout-never-PASS, self-exit rejection, and archiving;
3. build contract — static makefile scans and parse-time make rejections
   (invalid selector, aarch64 refusal, combination refusals with selftest/systest).
"""

from __future__ import annotations

import re
import subprocess
import sys
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_boot_failure",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.boot_runners.unit"],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import boot_failure as bf  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


def variant_line(case: str) -> str:
    return f"[boot-3-test] variant=boot-failure-{case}"


def injected_line(case: str, site: str) -> str:
    return f"[boot-3-test] injected={case} site={site}"


def fatal_line(stage: str, comp: str, rc: int, phase: int = -1, cpu: int = -1) -> str:
    return f"[boot-3] FATAL stage={stage} component={comp} rc={rc} phase={phase} cpu={cpu}"


def warn_line(stage: str, comp: str, rc: int, phase: int = -1, cpu: int = -1) -> str:
    return f"[boot-3] WARN stage={stage} component={comp} rc={rc} phase={phase} cpu={cpu}"


NORMAL_INIT_CREATED = "init: spawned user-space init, pid=1"
NORMAL_PID1 = "init: running as PID 1"
NORMAL_SHELL = "# "


def normal_stream(cpus: int = 1) -> str:
    lines = []
    if cpus > 1:
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.extend([
        NORMAL_INIT_CREATED,
        NORMAL_PID1,
        NORMAL_SHELL,
    ])
    return "\n".join(lines) + "\n"


def fatal_stream(case: str, cpus: int = 1) -> str:
    spec = bf.FATAL_SPEC[case]
    lines = [
        variant_line(case),
        injected_line(case, spec["component"]),
    ]
    # For child-fds or init, BOOT-1 complete may precede userspace attempt if cpus > 1
    if cpus > 1 and case in (bf.CASE_STDIO, bf.CASE_INIT, bf.CASE_CHILD_FDS):
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.append(fatal_line(spec["stage"], spec["component"], spec["rc"], spec["phase"], spec["cpu"]))
    if case == bf.CASE_ROOT:
        lines.append(f"[boot-3] root_diag stage=root_match source=first-disk candidates=1 disk=hda part=hda2 err={spec['rc']}")
    return "\n".join(lines) + "\n"


def optional_stream(cpus: int = 1) -> str:
    lines = [
        variant_line(bf.CASE_OPTIONAL_SUBSYS),
        injected_line(bf.CASE_OPTIONAL_SUBSYS, "boot3-optional"),
        warn_line("subsys", "boot3-optional", -5, 5, -1),
        "[boot-3-test] optional-subsys-continued status=-1 raw=-5",
        "[boot-3-test] root-ready",
        "[boot-3-test] terminal-ready",
        "[boot-3-test] stdio-ready",
    ]
    if cpus > 1:
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.extend([
        NORMAL_INIT_CREATED,
        NORMAL_PID1,
        NORMAL_SHELL,
    ])
    return "\n".join(lines) + "\n"


class CheckEvidenceNormal(unittest.TestCase):
    def test_normal_passes(self) -> None:
        for cpus in (1, 2, 4):
            with self.subTest(cpus=cpus):
                ok, errs = bf.check_evidence(normal_stream(cpus), bf.CASE_NORMAL, cpus)
                self.assertTrue(ok, errs)

    def test_normal_rejects_variant_header(self) -> None:
        stream = variant_line("root") + "\n" + normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fault-marker" in e for e in errs))

    def test_normal_rejects_injected_marker(self) -> None:
        stream = injected_line("root", "root") + "\n" + normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fault-marker" in e for e in errs))

    def test_normal_rejects_fatal_stop(self) -> None:
        stream = fatal_line("fs", "root", -5) + "\n" + normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fatal or warn" in e for e in errs))

    def test_normal_rejects_warn(self) -> None:
        stream = warn_line("subsys", "boot3-optional", -5, 5) + "\n" + normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fatal or warn" in e for e in errs))

    def test_normal_rejects_fixture_sentinels(self) -> None:
        stream = "[boot-3-test] root-ready\n" + normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fixture sentinels" in e for e in errs))

    def test_normal_missing_evidence_fails(self) -> None:
        """Every missing normal-case evidence marker must FAIL the check.

        One subTest per broken shape:

        * the "init: spawned user-space init" sentinel is missing;
        * the PID 1 sentinel is missing;
        * the shell prompt sentinel is missing;
        * the discovered/ready complete counts disagree.
        """
        cases = [
            ("missing-init-created", 1, NORMAL_INIT_CREATED + "\n", "",
             "init: spawned user-space init"),
            ("missing-pid1", 1, NORMAL_PID1 + "\n", "",
             "missing PID 1"),
            ("missing-shell", 1, NORMAL_SHELL + "\n", "",
             "missing shell prompt"),
            ("wrong-complete-counts", 2, "discovered=2 ready=2",
             "discovered=3 ready=2", "complete counts"),
        ]
        for name, cpus, old, new, expected_substring in cases:
            with self.subTest(case=name):
                stream = normal_stream(cpus).replace(old, new)
                ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, cpus)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errs))

    def test_normal_unrelated_panic_fails(self) -> None:
        stream = normal_stream(1) + "Kernel Panic: out of memory\n"
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("unrelated panic" in e for e in errs))

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bf.check_evidence(normal_stream(1), "non-existent-case", 1)


class CheckEvidenceFatal(unittest.TestCase):
    def test_fatal_cases_accepted(self) -> None:
        for case in bf.FATAL_CASES:
            for cpus in (1, 2):
                with self.subTest(case=case, cpus=cpus):
                    stream = fatal_stream(case, cpus)
                    ok, errs = bf.check_evidence(stream, case, cpus)
                    self.assertTrue(ok, errs)

    def test_fatal_case_rejects_wrong_identity(self) -> None:
        """Every wrong FATAL identity field must FAIL the check.

        One subTest per broken shape:

        * the FATAL component is not the expected one;
        * the FATAL stage is not the expected one;
        * the FATAL return code is not the expected one.
        """
        cases = [
            ("wrong-component", "component=root", "component=rootfs",
             "FATAL component="),
            ("wrong-stage", "stage=fs", "stage=subsys", "FATAL stage="),
            ("wrong-rc", "rc=-5", "rc=-1", "FATAL rc="),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                stream = fatal_stream(bf.CASE_ROOT).replace(old, new)
                ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errs))

    def test_fatal_case_rejects_missing_injected(self) -> None:
        stream = fatal_stream(bf.CASE_ROOT).replace(injected_line(bf.CASE_ROOT, "root") + "\n", "")
        ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("injected lines:" in e for e in errs))

    def test_fatal_case_rejects_duplicate_variant(self) -> None:
        stream = variant_line(bf.CASE_ROOT) + "\n" + fatal_stream(bf.CASE_ROOT)
        ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("variant identity lines:" in e for e in errs))

    def test_fatal_case_rejects_wrong_variant_case(self) -> None:
        stream = fatal_stream(bf.CASE_ROOT)
        ok, errs = bf.check_evidence(stream, bf.CASE_TTY, 1)
        self.assertFalse(ok)
        self.assertTrue(any("wrong variant identity" in e for e in errs))

    def test_fatal_case_rejects_continuation(self) -> None:
        for cont in (NORMAL_INIT_CREATED, NORMAL_PID1, NORMAL_SHELL):
            with self.subTest(cont=cont):
                stream = fatal_stream(bf.CASE_ROOT) + cont + "\n"
                ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
                self.assertFalse(ok)

    def test_fatal_subsys_rejects_downstream_sentinels(self) -> None:
        stream = fatal_stream(bf.CASE_REQUIRED_SUBSYS) + "[boot-3-test] root-ready\n"
        ok, errs = bf.check_evidence(stream, bf.CASE_REQUIRED_SUBSYS, 1)
        self.assertFalse(ok)
        self.assertTrue(any("downstream sentinels" in e for e in errs))

    def test_fatal_root_rejects_boot1_complete(self) -> None:
        stream = fatal_stream(bf.CASE_ROOT) + "[boot-1] complete discovered=2 ready=2\n"
        ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("BOOT-1 complete after root failure" in e for e in errs))


class CheckEvidenceOptional(unittest.TestCase):
    def test_optional_subsys_accepted(self) -> None:
        for cpus in (1, 2):
            with self.subTest(cpus=cpus):
                ok, errs = bf.check_evidence(optional_stream(cpus), bf.CASE_OPTIONAL_SUBSYS, cpus)
                self.assertTrue(ok, errs)

    def test_optional_subsys_rejects_missing_warn(self) -> None:
        stream = optional_stream(1).replace(warn_line("subsys", "boot3-optional", -5, 5, -1) + "\n", "")
        ok, errs = bf.check_evidence(stream, bf.CASE_OPTIONAL_SUBSYS, 1)
        self.assertFalse(ok)
        self.assertTrue(any("WARN lines in optional case:" in e for e in errs))

    def test_optional_subsys_rejects_fatal_stop(self) -> None:
        stream = fatal_line("subsys", "boot3-optional", -5, 5, -1) + "\n" + optional_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_OPTIONAL_SUBSYS, 1)
        self.assertFalse(ok)
        self.assertTrue(any("FATAL lines in optional case:" in e for e in errs))

    def test_root_case_rejects_missing_or_mismatched_root_diag(self) -> None:
        base = fatal_stream(bf.CASE_ROOT)
        missing = "\n".join(l for l in base.splitlines() if "root_diag" not in l) + "\n"
        ok, errs = bf.check_evidence(missing, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("root_diag lines after FATAL" in e for e in errs))

        bad_err = base.replace("err=-5", "err=0")
        ok, errs = bf.check_evidence(bad_err, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("root_diag mismatch" in e for e in errs))

    def test_optional_subsys_rejects_missing_evidence(self) -> None:
        """Every missing optional-case evidence marker must FAIL the check.

        One subTest per broken shape:

        * the optional continuation sentinel is missing;
        * the root-ready sentinel is missing;
        * the boot stopped before the shell prompt.
        """
        cases = [
            ("missing-continuation",
             "[boot-3-test] optional-subsys-continued status=-1 raw=-5\n",
             "", "optional continuation sentinels:"),
            ("missing-root-ready", "[boot-3-test] root-ready\n", "",
             "missing root-ready sentinel"),
            ("early-halt", NORMAL_SHELL + "\n", "",
             "missing shell prompt"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                stream = optional_stream(1).replace(old, new)
                ok, errs = bf.check_evidence(stream, bf.CASE_OPTIONAL_SUBSYS, 1)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errs))


# ── Process-boundary tests (FakeSession) ────────────────────────────



_ELF_MARKERS = {
    "normal": b"OS01 kernel",
    "required-subsys": b"[boot-3-test] variant=boot-failure-required-subsys",
    "optional-subsys": b"[boot-3-test] variant=boot-failure-optional-subsys",
    "registration": b"[boot-3-test] variant=boot-failure-registration",
    "root": b"[boot-3-test] variant=boot-failure-root",
    "tty": b"[boot-3-test] variant=boot-failure-tty",
    "pty": b"[boot-3-test] variant=boot-failure-pty",
    "stdio": b"[boot-3-test] variant=boot-failure-stdio",
    "init": b"[boot-3-test] variant=boot-failure-init",
    "child-fds": b"[boot-3-test] variant=boot-failure-child-fds",
}




class RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """BOOT-3 startup-failure runner process boundary.

    The shared contract (runner-owned stop, >= 1 s post-fatal observation,
    timeout-never-PASS, archiving) lives in RunCaseProcessBoundaryMixin;
    this class supplies only the BOOT-3 cases, streams and ELF markers.
    """

    RUNNER = bf
    ELF_MARKERS = _ELF_MARKERS
    TMP_PREFIX = "boot3t-test-"
    FATAL_CASE = "root"

    def normal_case_stream(self, cpus: int) -> str:
        return normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return fatal_stream("root")



# ── Build contract ──────────────────────────────────────────────────

def _read(rel: str) -> str:
    return (_ROOT / rel).read_text()


class BuildContractStatic(unittest.TestCase):
    def test_project_mk_validates_selector(self) -> None:
        text = _read("mk/project.mk")
        self.assertIn("BOOT_FAILURE_TEST ?=", text)
        self.assertIn("BOOT_FAILURE_TESTS_VALID := none required-subsys "
                      "optional-subsys registration root tty pty stdio init child-fds", text)
        self.assertRegex(text, r"override KERNEL_EXTRA_CFLAGS.*BOOT_FAILURE_CFLAGS")
        self.assertIn("boot-failure-$(BOOT_FAILURE_CASE)", text)

    def test_profile_kernel_variant_slug(self) -> None:
        text = _read("mk/profiles/x86_64-clang.mk")
        self.assertIn("boot-failure-$(BOOT_FAILURE_CASE)", text)

    def test_aarch64_profile_rejects_selector(self) -> None:
        text = _read("mk/profiles/aarch64-clang.mk")
        self.assertIn("BOOT_FAILURE_TEST", text)

    def test_catalog_registered(self) -> None:
        self.assertRegex(_read("mk/generated/test-dispatch.mk"),
                         r"(?m)^boot-x86\tx86_64-clang\tx86-qemu\t")
        self.assertIn('"boot-x86"', _read("qemutests/test_suite_catalog.py"))


class BuildContractMake(unittest.TestCase):
    def _make(self, *flags: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", *flags, "print-run-paths"],
            cwd=_ROOT, capture_output=True, text=True, timeout=120)

    def test_invalid_selector_combinations_rejected(self) -> None:
        """Every invalid BOOT_FAILURE_TEST combination must fail the build.

        One subTest per combination:

        * an invalid case selector;
        * the aarch64 profile, which does not support the variant;
        * the variant combined with KERNEL_SELFTEST=1;
        * the variant combined with OS01_SYSTEST=1.
        """
        cases = [
            ("invalid-selector", ("BOOT_FAILURE_TEST=bogus",)),
            ("aarch64-rejects-selector",
             ("PROFILE=aarch64-clang", "BOOT_FAILURE_TEST=root")),
            ("selftest-combination",
             ("BOOT_FAILURE_TEST=root", "KERNEL_SELFTEST=1")),
            ("systest-combination",
             ("BOOT_FAILURE_TEST=root", "OS01_SYSTEST=1")),
        ]
        for name, flags in cases:
            with self.subTest(case=name):
                p = self._make(*flags)
                self.assertNotEqual(p.returncode, 0)


if __name__ == "__main__":
    unittest.main()
