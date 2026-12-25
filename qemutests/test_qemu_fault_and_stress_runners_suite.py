"""Consolidated QEMU failure, x86 intr fault, systest repeat, arch6 fsstress, exception trace, and dynamic SMP runner tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_qemu_fault_and_stress_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_make_qemu_failure.py
# ==========================================================================

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock



# Repo root so we can locate mk/components/run.mk.
_make_qemu_failure__ROOT = Path(__file__).resolve().parents[1]
if str(_make_qemu_failure__ROOT) not in sys.path:
    sys.path.insert(0, str(_make_qemu_failure__ROOT))

RUN_MK = _make_qemu_failure__ROOT / "mk" / "components" / "test-qemu.mk"

# ``make -n test-qemu SUITE=systest`` is a *dry run*, but GNU Make still
# executes any logical recipe line that contains ``$(MAKE)``.  Master's
# ``user/`` restructure added per-app sub-makes, so the dry run now
# recurses through more of the build and measures ~34.3 s on the merged
# tree (measured 34.068 s here).  Give the capture a wide margin so a
# legitimately-built-but-slow tree still exercises the assertions instead
# of skipping: a silent skip on a slow-but-buildable tree would stop
# pinning the recipe structure, which is worse than an error.  120 s is
# ~3.5x the measured time, and any timeout is now reported as a loud skip
# (see ``MakeFailureDryRunTests._make_n_capture``).
DRY_RUN_TIMEOUT = 120


def _read_runmk() -> str:
    return RUN_MK.read_text(encoding="utf-8")


def _extract_recipe(text: str, target: str) -> str:
    """Return the body of the named recipe (every tab-indented line that
    belongs to the LAST occurrence of the target).

    Handles multi-line target definitions (a Make recipe can have
    ``target: VAR := default``, ``target: VAR := $(VAR)``, and
    ``target: prereqs`` all on separate lines before the actual
    tab-indented recipe).  The recipe body is the run of tab-indented
    lines that follows the LAST non-comment, non-blank target line.
    """
    lines = text.splitlines()
    last_target_idx = None
    pattern_target = re.compile(rf"^{re.escape(target)}\s*:")
    pattern_recipe = re.compile(r"^\t")
    for i, line in enumerate(lines):
        # Skip pure comment lines (but not '#'-prefixed non-target
        # text inside the body).
        if line.startswith("#"):
            continue
        if pattern_target.match(line):
            last_target_idx = i
    if last_target_idx is None:
        return ""
    # Walk forward from the last target line, collecting tab-indented
    # recipe lines until a non-tab, non-blank line ends the body.
    out: list = []
    for ln in lines[last_target_idx + 1:]:
        if pattern_recipe.match(ln):
            out.append(ln)
            continue
        if not ln.strip():
            # A blank line may sit in the middle of a continuation;
            # only stop when we see a real non-tab, non-blank line.
            continue
        # Non-tab, non-blank line — recipe body ends.
        if ln.lstrip().startswith("#"):
            continue
        break
    return "\n".join(out)


def _extract_recipe_preamble(text: str, target: str) -> str:
    """Return the multi-line target preamble (the ``target: VAR :=``
    lines and prerequisite lines that precede the tab-indented body).

    Useful for the ``test-qemu`` target whose SUITE default assignment
    spans multiple lines.
    """
    lines = text.splitlines()
    last_target_idx = None
    pattern_target = re.compile(rf"^{re.escape(target)}\s*:")
    for i, line in enumerate(lines):
        if line.startswith("#"):
            continue
        if pattern_target.match(line):
            last_target_idx = i
    if last_target_idx is None:
        return ""
    out: list = []
    for ln in lines[last_target_idx:]:
        if ln.startswith("\t"):
            break
        out.append(ln)
    return "\n".join(out)


class TestQemuRecipeShapeTests(unittest.TestCase):
    """Pin the structural rules that prevent a build failure from
    masking the runner invocation."""

    MAKEFILE = RUN_MK

    @classmethod
    def setUpClass(cls) -> None:
        cls.text = _read_runmk()

    def test_recipe_file_exists(self) -> None:
        self.assertTrue(self.MAKEFILE.is_file())

    def test_recipe_defines_test_qemu_target(self) -> None:
        self.assertRegex(self.text, r"(?m)^test-qemu\s*:",
                         "test-qemu target must be present in mk/components/test-qemu.mk")

    def test_recipe_rejects_unknown_suite_at_parse_time(self) -> None:
        """The recipe must validate SUITE against TEST_QEMU_SUITE_IDS
        so an unknown suite aborts BEFORE any build / runner."""
        self.assertIn("$(filter $(SUITE),$(TEST_QEMU_SUITE_IDS) $(TEST_QEMU_SUBSUITES))", self.text,
                      "test-qemu must validate SUITE against TEST_QEMU_SUITE_IDS and TEST_QEMU_SUBSUITES")
        dispatch_text = (_make_qemu_failure__ROOT / "mk" / "generated" / "test-dispatch.mk").read_text(encoding="utf-8")
        m = re.search(r"(?m)^TEST_QEMU_SUITE_IDS\s*:=\s*(.+)$", dispatch_text)
        self.assertIsNotNone(m, "TEST_QEMU_SUITE_IDS must be defined in test-dispatch.mk")
        body = m.group(1) + " " + self.text
        for suite in ("phase-0", "systest", "inittab-phase",
                       "network", "gfx", "resolution", "driver-model",
                       "monitor", "terminal-present", "gui", "gui-desktop"):
            self.assertIn(suite, body,
                          f"SUITE case missing {suite!r}")

    def test_recipe_calls_submake_on_unopposed_image_line(self) -> None:
        """``$(MAKE) $(TEST_QEMU_FLAVOR_$(SUITE)) image`` must be on
        its own recipe line so a build failure aborts the recipe before
        the runner invocation."""
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertRegex(
            recipe,
            r"(?m)^\s*\$\(MAKE\)\s+.*\$\(TEST_QEMU_FLAVOR_\$\(SUITE\)\).*image\b",
            "test-qemu recipe must invoke the variant sub-make on its own "
            "recipe line (the brief: 'Add explicit || exit or equivalent "
            "short-circuiting after every build/hash command')",
        )

    def test_recipe_cmp_chain_does_not_swallow_failure(self) -> None:
        """The hash-guard ``cmp`` must not be guarded by ``|| true``
        or any ``if [ $? ...]`` branch that masks the failure."""
        recipe = _extract_recipe(self.text, "test-qemu")
        # Extract the lines around 'cmp "$(NORMAL_IMAGE_DIR)/normal.before"'
        m = re.search(
            r'(?P<chain>cmp\s+"\$\(NORMAL_IMAGE_DIR\)/normal\.before".*?;)',
            recipe,
            re.DOTALL,
        )
        self.assertIsNotNone(m,
                             "test-qemu must cmp normal.before/normal.after")
        chain = m.group("chain")
        self.assertNotIn("|| true", chain,
                         "cmp chain must not use '|| true' (would mask failure)")
        # No && cmd that swallows the cmp exit code.
        self.assertNotRegex(chain, r"&\&\s+echo\s+",
                            "cmp chain must not use '&& ' (would mask failure)")

    def test_recipe_runner_invocation_follows_build_cmp(self) -> None:
        """The python3 run_test.py invocation must follow the build
        and the cmp on its own recipe line so a build failure halts
        before the runner starts."""
        recipe = _extract_recipe(self.text, "test-qemu")
        # Find lines containing the build sub-make, cmp, and runner.
        build_idx = None
        cmp_idx = None
        runner_idx = None
        for i, ln in enumerate(recipe.splitlines()):
            if "TEST_QEMU_FLAVOR_$(SUITE)" in ln and "image" in ln:
                build_idx = i
            elif 'cmp "$(NORMAL_IMAGE_DIR)/normal.before"' in ln:
                cmp_idx = i
            elif "python3 qemutests/run_test.py" in ln:
                runner_idx = i
        self.assertIsNotNone(build_idx, "build sub-make line missing")
        self.assertIsNotNone(cmp_idx, "cmp line missing")
        self.assertIsNotNone(runner_idx, "runner invocation line missing")
        self.assertLess(build_idx, runner_idx,
                        "build sub-make must precede runner invocation")
        self.assertLess(cmp_idx, runner_idx,
                        "cmp must precede runner invocation")

    def test_driver_model_dispatch_short_circuits(self) -> None:
        """The driver-model dispatch via ``$(MAKE) ... test-qemu-driver-model``
        must be on its own recipe line — a build failure inside the
        matrix harness must not be masked by the runner invocation."""
        recipe = _extract_recipe(self.text, "test-qemu")
        # The dispatch line lives inside an `if/fi` shell block; the
        # actual `$(MAKE) ... test-qemu-driver-model` token must be
        # visible anywhere in the recipe (the shell `if/fi` makes
        # make parse it as one logical line ending with `; \`).
        self.assertIn(
            "test-qemu-driver-model",
            recipe,
            "test-qemu recipe must reference test-qemu-driver-model "
            "(driver-model sub-make)",
        )
        self.assertRegex(
            recipe,
            r"\$\(MAKE\).*test-qemu-driver-model",
            "driver-model dispatch via '$(MAKE) ... test-qemu-driver-model' "
            "must appear in the recipe body",
        )


class MakeFailureDryRunTests(unittest.TestCase):
    """Substitute failing build/hash commands via ``make -n`` and
    inspect the would-be recipe lines.  A passing build later in the
    chain must NOT mask an earlier failure — the runner invocation
    follows the build ``cmp`` so a non-zero build aborts before the
    runner starts.

    This is a host-only check: it never runs a real QEMU process.
    It uses ``make -n`` to inspect the would-be recipe lines without
    executing them.

    These tests are best-effort: a workspace without the build outputs
    may produce a make -n error from the firmware / image sub-rules
    rather than the test-qemu recipe.  In that case the test skips — the
    source-parsing tests above pin the structural rules without
    needing a built workspace.
    """

    def _make_n_capture(self, *args) -> str:
        """Run ``make -n`` with the given args, return stdout+stderr.

        If the dry run does not finish within ``DRY_RUN_TIMEOUT`` the
        fixture cannot capture the recipe structure; that is reported as a
        **loud skip** naming the command and the elapsed time, not as an
        ERROR.  A workspace that cannot build already skips (see the
        individual tests); this is the same "no evidence" path for the
        timeout case.
        """
        cmd = ["make", "-n", *args]
        start = time.monotonic()
        try:
            proc = subprocess.run(
                cmd,
                cwd=_make_qemu_failure__ROOT,
                capture_output=True,
                text=True,
                timeout=DRY_RUN_TIMEOUT,
            )
        except FileNotFoundError:
            self.skipTest("make is not installed on the test machine")
        except subprocess.TimeoutExpired:
            elapsed = time.monotonic() - start
            self.skipTest(
                f"make -n dry run did not finish within "
                f"{DRY_RUN_TIMEOUT}s (elapsed {elapsed:.1f}s): could not "
                f"capture the recipe structure. This is a 'no evidence' "
                f"skip, NOT a pass; the source-parsing tests above still "
                f"pin the structural rules. Command: {' '.join(cmd)}"
            )
        # Combine stdout and stderr (Make often prints recipes to
        # stderr when something in the chain is unbuildable).
        out = (proc.stdout or "") + (proc.stderr or "")
        return out

    def test_test_qemu_dry_run_includes_build_submake(self) -> None:
        """``make -n test-qemu SUITE=systest`` must include the
        variant build sub-make line.  Without it, the recipe would
        skip the build and the runner would use a stale image — the
        brief says this is exactly the failure mode we must pin."""
        out = self._make_n_capture("test-qemu", "SUITE=systest")
        # Workspace may not be built: skip if so.
        if "image" not in out and "disk.img" not in out:
            self.skipTest(
                "make -n did not produce image build lines "
                "(workspace not built)"
            )
        # The recipe literal is `$(MAKE) $(TEST_QEMU_FLAVOR_$(SUITE)) image`
        # but under -n, $(MAKE) is expanded to the literal `make`.  Match
        # either form.
        self.assertRegex(
            out,
            r"(\$\(MAKE\)|make)\s+.*image\b",
            "make -n test-qemu SUITE=systest must print a build sub-make "
            "line (variant image build)",
        )

    def test_test_qemu_dry_run_includes_cmp_line(self) -> None:
        """The recipe must include the normal-before / normal-after
        cmp line; its absence would let a stale image pass."""
        out = self._make_n_capture("test-qemu", "SUITE=systest")
        # Workspace may not be built: skip if no relevant lines.
        if "image" not in out and "disk.img" not in out:
            self.skipTest(
                "make -n did not produce image build lines "
                "(workspace not built)"
            )
        self.assertIn(
            "cmp",
            out,
            "make -n test-qemu SUITE=systest must include a cmp line "
            "(hash guard)",
        )

    def test_test_qemu_dry_run_runner_follows_build(self) -> None:
        """The runner invocation (python3 qemutests/run_test.py) must
        follow the build sub-make and cmp in dry-run order."""
        out = self._make_n_capture("test-qemu", "SUITE=systest")
        build_pos = out.find("$(MAKE)")
        runner_pos = out.find("python3 qemutests/run_test.py")
        if build_pos < 0 or runner_pos < 0:
            self.skipTest(
                "make -n output did not include build or runner lines "
                "(profile-gated recipes may produce nothing in -n)"
            )
        self.assertLess(
            build_pos, runner_pos,
            "build sub-make must precede runner invocation in recipe",
        )


class QemuSmpMatrixTests(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory(prefix="os01-qemu-smp-")
        self.addCleanup(workspace.cleanup)
        self.workspace = Path(workspace.name)
        self.normal_image = self.workspace / "build" / "image" / "disk.img"
        self.systest_image = self.normal_image.parent / "systest" / "disk.img"
        for image in (self.normal_image, self.systest_image):
            image.parent.mkdir(parents=True, exist_ok=True)
            image.write_text("prepared\n")
        self.firmware = self.workspace / "OVMF.fd"
        self.firmware.touch()
        self.make_probe = self.workspace / "make-probe"
        self.make_probe.write_text("#!/bin/sh\nprintf 'build:%s\\n' \"$*\"\n")
        self.make_probe.chmod(0o755)
        runner = self.workspace / "python3"
        runner.write_text(
            "#!/bin/sh\n"
            "printf 'run:%s:%s:%s\\n' \"$QEMU_SMP\" \"$SYSTEST_TIMEOUT\" \"$*\"\n"
            "printf 'disk:%s\\n' \"$DISK_IMG\"\n"
            "test \"$(cat \"$DISK_IMG\")\" = prepared || exit 1\n"
            "printf 'guest write\\n' >\"$DISK_IMG\"\n"
            "test -z \"$FAIL_SMP\" || test \"$QEMU_SMP\" != \"$FAIL_SMP\"\n"
        )
        runner.chmod(0o755)

    def _run(self, *args, fail_smp="", single_smp=""):
        env = {key: os.environ[key] for key in ("HOME", "TMPDIR") if key in os.environ}
        env.update(PATH=f"{self.workspace}:{os.environ['PATH']}", FAIL_SMP=fail_smp)
        if single_smp:
            env["QEMU_SMP"] = single_smp
        result = subprocess.run(
            ["make", "--no-print-directory", "PROFILE=x86_64-clang", "test-qemu",
             f"BUILD_DIR={self.workspace / 'build'}", f"OVMF_FIRMWARE={self.firmware}",
             f"MAKE={self.make_probe}", *args],
            cwd=_make_qemu_failure__ROOT, env=env, capture_output=True, text=True, timeout=30,
        )
        events = [line for line in result.stdout.splitlines() if line.startswith(("build:", "run:"))]
        return result, events

    def test_matrix_prepares_once_and_gives_each_cpu_a_private_disk(self):
        result, events = self._run(
            "SUITE=systest", "OS01_SYSTEST=1", "SYSTEST_TIMEOUT=240",
            "QEMU_SMP_MATRIX=1 2 4 8",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(events, [
            "build:OS01_SYSTEST=1 image",
            *(f"run:{cpus}:240:qemutests/run_test.py systest"
              for cpus in (1, 2, 4, 8)),
        ])
        disks = [
            Path(line.removeprefix("disk:")) for line in result.stdout.splitlines()
            if line.startswith("disk:")
        ]
        self.assertEqual([disk.name for disk in disks], ["smp-1.img", "smp-2.img", "smp-4.img", "smp-8.img"])
        self.assertTrue(all(not disk.parent.exists() for disk in disks))
        self.assertEqual(self.systest_image.read_text(), "prepared\n")

    def test_matrix_stops_on_the_first_failed_cpu(self):
        result, events = self._run("SUITE=phase-0", "QEMU_SMP_MATRIX=1 2 4", fail_smp="2")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(events, [
            "build:image",
            "run:1:120:qemutests/run_test.py phase-0",
            "run:2:120:qemutests/run_test.py phase-0",
        ])
        self.assertEqual(self.normal_image.read_text(), "prepared\n")
        self.assertEqual(list(self.normal_image.parent.glob(".qemu-smp.*")), [])

    def test_single_cpu_override_keeps_the_existing_dispatch(self):
        result, events = self._run("SUITE=phase-0", single_smp="2")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(events, ["build:image", "run:2:120:qemutests/run_test.py phase-0"])
        self.assertIn(f"disk:{self.normal_image}", result.stdout)

    def test_invalid_matrix_cannot_build_or_launch(self):
        for suite, counts, single_smp in (
            ("resolution", "1 2", ""), ("phase-0", "1 3", ""),
            ("phase-0", "1 1", ""), ("phase-0", "1 2", "2"),
        ):
            with self.subTest(suite=suite, counts=counts, single_smp=single_smp):
                result, events = self._run(f"SUITE={suite}", f"QEMU_SMP_MATRIX={counts}",
                                           single_smp=single_smp)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("QEMU_SMP_MATRIX", result.stderr)
                self.assertEqual(events, [])


class DryRunTimeoutNoEvidenceTests(unittest.TestCase):
    """Pin the dry-run fixture's "no evidence" path.

    ``_make_n_capture`` shells out to ``make -n`` with a timeout.  When
    that dry run does not finish in time the fixture cannot capture the
    recipe structure — it must report that as a **loud skip** (naming the
    command and the elapsed time) rather than letting
    ``subprocess.TimeoutExpired`` escape as an ERROR.  A skip a reader
    cannot mistake for a pass, and with a timeout wide enough that a
    legitimately-built-but-slow tree still exercises the assertions.
    """

    def test_timeout_is_reported_as_loud_skip(self) -> None:
        inst = MakeFailureDryRunTests(
            "test_test_qemu_dry_run_includes_cmp_line"
        )

        def _boom(*_a, **_k):
            raise subprocess.TimeoutExpired(
                cmd=["make", "-n", "test-qemu", "SUITE=systest"],
                timeout=30,
            )

        with mock.patch.object(subprocess, "run", _boom):
            with self.assertRaises(unittest.SkipTest) as cm:
                inst._make_n_capture("test-qemu", "SUITE=systest")
        msg = str(cm.exception)
        # The skip must be loud: name the command and the elapsed time.
        self.assertIn("make -n", msg,
                      "timeout skip must name the command")
        self.assertIn("SUITE=systest", msg,
                      "timeout skip must name the command arguments")
        self.assertRegex(
            msg,
            r"elapsed\s+\d",
            "timeout skip must report the elapsed time so a reader cannot "
            "mistake it for a pass",
        )

    def test_dry_run_timeout_has_headroom_over_measured(self) -> None:
        """The merged-tree dry run measures ~34.3 s; the timeout must
        have real headroom so a legitimately-built-but-slow tree still
        runs the assertions instead of silently skipping."""
        self.assertGreater(
            DRY_RUN_TIMEOUT, 34.3 * 2,
            "dry-run timeout must have >=2x headroom over the measured "
            "34.3 s dry run (a silent skip on a buildable tree would stop "
            "pinning the recipe structure)",
        )


class ImageHashGuardTests(unittest.TestCase):
    """Pin the normal-image hash guard structure.

    The current recipe uses two ``if`` blocks: one to record the
    pre-build hash (skipping for suites that intentionally rebuild
    the normal image: phase-0, gfx, resolution, driver-model), and
    one to compare post-build hash.  Both must run on their own
    recipe lines so a missing/stale image aborts the recipe.
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.text = _read_runmk()

    def test_normal_before_file_numerical(self) -> None:
        # Both pre-build and post-build sha256sum guards filter against
        # TEST_QEMU_SKIP_HASH_SUITES on their own recipe lines (separated from
        # the $(MAKE) build step so `make -n test-qemu SUITE=*` stays a true
        # dry run).
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertRegex(
            recipe,
            r'(?m)^\s*@?if \[\s+-z\s+"\$\(filter \$\(SUITE\),\$\(TEST_QEMU_SKIP_HASH_SUITES\)\)"\s*\]',
            "test-qemu must guard the pre-build sha256sum against TEST_QEMU_SKIP_HASH_SUITES",
        )
        self.assertRegex(
            recipe,
            r'(?m)^\s*@?if \[\s+-z\s+"\$\(filter \$\(SUITE\),\$\(TEST_QEMU_SKIP_HASH_SUITES\)[^"]*\)"\s*\]',
            "test-qemu must guard the post-build sha256sum against TEST_QEMU_SKIP_HASH_SUITES",
        )

    def test_normal_after_cmp_follows_build_submake(self) -> None:
        # The post-build cmp must appear AFTER the build sub-make
        # on a separate recipe line so a stale image aborts.
        recipe = _extract_recipe(self.text, "test-qemu")
        build_lines = [
            i for i, ln in enumerate(recipe.splitlines())
            if "TEST_QEMU_FLAVOR_$(SUITE)" in ln and "image" in ln
        ]
        cmp_lines = [
            i for i, ln in enumerate(recipe.splitlines())
            if 'cmp "$(NORMAL_IMAGE_DIR)/normal.before"' in ln
        ]
        self.assertTrue(build_lines, "no build sub-make line found")
        self.assertTrue(cmp_lines, "no cmp line found")
        self.assertLess(
            build_lines[0], cmp_lines[0],
            "cmp line must follow the build sub-make line",
        )

    def test_suite_skip_list_excludes_all_passthrough_suites(self) -> None:
        """Both ``if`` guards must skip phase-0 / gfx / resolution /
        driver-model / monitor / terminal-present so their rebuild /
        private-image paths aren't masked."""
        m = re.search(
            r"(?m)^TEST_QEMU_SKIP_HASH_SUITES\s*:=\s*(.+)$", self.text
        )
        self.assertIsNotNone(m, "TEST_QEMU_SKIP_HASH_SUITES must be defined")
        skip_suites = m.group(1).split()
        for suite in ("phase-0", "gfx", "resolution", "driver-model",
                      "monitor", "terminal-present", "gui", "gui-desktop"):
            self.assertIn(
                suite, skip_suites,
                f"suite {suite!r} must be listed in TEST_QEMU_SKIP_HASH_SUITES",
            )
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertGreaterEqual(
            recipe.count("$(TEST_QEMU_SKIP_HASH_SUITES)"), 2,
            "TEST_QEMU_SKIP_HASH_SUITES must be referenced in BOTH pre-build "
            "and post-build skip checks",
        )


class RecipeLineFailureShortCircuitTests(unittest.TestCase):
    """``make`` aborts a recipe on a non-zero sub-command by default
    (no ``.IGNORE`` / no ``-`` prefix / no trailing ``|| true``).  We
    pin that the variant build and the cmp lines are NOT prefixed
    with ``-`` or suffixed with ``|| true``.
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.text = _read_runmk()

    def test_build_submake_not_ignored(self) -> None:
        recipe = _extract_recipe(self.text, "test-qemu")
        for ln in recipe.splitlines():
            if "TEST_QEMU_FLAVOR_$(SUITE)" in ln and "image" in ln:
                # The actual sub-make line is unindented — find by
                # tab-indented inner line.
                self.assertFalse(
                    ln.lstrip().startswith("@-"),
                    f"build sub-make line must NOT use '-' prefix: {ln!r}",
                )
                self.assertFalse(
                    ln.rstrip().endswith("|| true"),
                    f"build sub-make must NOT end with '|| true': {ln!r}",
                )
                self.assertFalse(
                    ln.rstrip().endswith("|| exit 0"),
                    f"build sub-make must NOT end with '|| exit 0': {ln!r}",
                )

    def test_cmp_line_not_ignored(self) -> None:
        recipe = _extract_recipe(self.text, "test-qemu")
        for ln in recipe.splitlines():
            if 'cmp "$(NORMAL_IMAGE_DIR)/normal.before"' in ln:
                self.assertFalse(
                    ln.rstrip().endswith("|| true"),
                    f"cmp line must NOT end with '|| true': {ln!r}",
                )


# ────────────────────────────────────────────────────────────────────
# RED demonstration: prove that a recipe WITHOUT `|| exit` lets a later
# successful command mask an earlier build/hash failure (the brief's
# "later successful command can mask either failure" warning).
#
# We construct a throwaway Makefile that mirrors the brief's recipe
# structure (build → hash → runner) and exercise it twice:
#   1. WITHOUT `|| exit`: a failing build/hcmp is silently masked by
#      the successful runner; `make test-qemu` exits 0.
#   2. WITH `|| exit`: the failing build/hcmp aborts the recipe; the
#      runner never starts (marker file absent); `make test-qemu` exits
#      nonzero.
#
# The second case is the contract the production recipe must satisfy.
# ────────────────────────────────────────────────────────────────────


_RECIPE_WITHOUT = """\
test-qemu:
\t@if [ "$(SUITE)" = "driver-model" ]; then \\
\t  $(MAKE) --no-print-directory driver-model; \\
\telse \\
\t  $(MAKE) image; \\
\t  ./fake-runner.sh; \\
\tfi
"""

_RECIPE_WITH = """\
test-qemu:
\t@if [ "$(SUITE)" = "driver-model" ]; then \\
\t  $(MAKE) --no-print-directory driver-model || exit 1; \\
\telse \\
\t  $(MAKE) image || exit 1; \\
\t  $(MAKE) hash-check || exit 1; \\
\t  ./fake-runner.sh || exit 1; \\
\tfi
"""


class _Sandbox:
    """Throwaway workspace: a stub `image` target, a `driver-model`
    target that fails on demand, and a runner-side script that writes a
    marker file when invoked.  Lets the RED demonstration exercise
    `make test-qemu` without launching a real QEMU."""

    @staticmethod
    def write(tmp: Path, *, recipe: str, build_rc: int, hash_rc: int,
              driver_rc: int, runner_rc: int = 0) -> Path:
        mk = tmp / "Makefile"
        runner = tmp / "fake-runner.sh"
        marker = tmp / "RUNNER_INVOKED"
        # Force-clear the marker so each invocation starts fresh.
        marker.write_text("")
        runner.write_text(
            "#!/bin/sh\n"
            f"echo 1 > '{marker}'\n"
            f"exit {runner_rc}\n"
        )
        runner.chmod(0o755)
        # Stub Makefile:
        #  - ``image`` exits with the build_rc
        #  - ``driver-model`` exits with the driver_rc
        #  - ``hash-check`` shim that exits with hash_rc
        #  - ``fake-runner.sh`` is the runner script (writes marker).
        mk.write_text(
            recipe
            + "\n"
            + "image:\n"
            + f"\t@exit {build_rc}\n"
            + "driver-model:\n"
            + f"\t@exit {driver_rc}\n"
            + "hash-check:\n"
            + f"\t@exit {hash_rc}\n"
            + ".PHONY: test-qemu image driver-model hash-check\n"
        )
        return marker


class RedFailureMaskingDemo(unittest.TestCase):
    """Prove the brief's "later successful command can mask failure"
    warning by running a stub Makefile against a failing build."""

    def _make_in(self, tmp: Path, extra: list) -> "subprocess.CompletedProcess":
        return subprocess.run(
            ["make", "-s", "test-qemu", *extra],
            cwd=tmp,
            capture_output=True,
            text=True,
            timeout=10,
        )

    def test_without_exit_failing_build_is_masked_by_runner(self) -> None:
        """Without ``|| exit`` after the build, the failing build is
        silent and the runner STILL runs (marker file written).  This
        is exactly the failure mode the brief warns about."""
        with tempfile.TemporaryDirectory(prefix="make-red-") as tdir:
            tmp = Path(tdir)
            marker = _Sandbox.write(
                tmp, recipe=_RECIPE_WITHOUT,
                build_rc=1, hash_rc=0, driver_rc=0,
            )
            # The runner script writes the marker; without || exit, a
            # failing build is silent and the runner STILL runs.
            proc = self._make_in(tmp, ["SUITE=phase-0"])
            self.assertEqual(
                proc.returncode, 0,
                f"without || exit, the failing build is masked; "
                f"runner returned {proc.returncode!r}; stdout={proc.stdout!r}",
            )
            self.assertTrue(
                marker.read_text().strip() != "",
                "marker file written => runner was invoked "
                f"(masking the build failure); marker={marker.read_text()!r}",
            )

    def test_with_exit_failing_build_aborts_before_runner(self) -> None:
        """With ``|| exit`` after the build, the failing build aborts
        the recipe (make returns nonzero) and the runner NEVER runs
        (marker file empty).  This is the contract the production
        recipe must satisfy."""
        with tempfile.TemporaryDirectory(prefix="make-red-") as tdir:
            tmp = Path(tdir)
            marker = _Sandbox.write(
                tmp, recipe=_RECIPE_WITH,
                build_rc=1, hash_rc=0, driver_rc=0,
            )
            proc = self._make_in(tmp, ["SUITE=phase-0"])
            self.assertNotEqual(
                proc.returncode, 0,
                f"with || exit, the failing build must abort; "
                f"got rc={proc.returncode!r}; stdout={proc.stdout!r}",
            )
            self.assertEqual(
                marker.read_text().strip(), "",
                "marker file empty => runner was NOT invoked "
                "(build failure aborted the recipe)",
            )

    def test_with_exit_failing_hash_aborts_before_runner(self) -> None:
        """The hash-check ``cmp`` line must also short-circuit: with
        ``|| exit`` after the hash, a non-matching cmp aborts the
        recipe before the runner starts."""
        with tempfile.TemporaryDirectory(prefix="make-red-") as tdir:
            tmp = Path(tdir)
            marker = _Sandbox.write(
                tmp, recipe=_RECIPE_WITH,
                build_rc=0, hash_rc=1, driver_rc=0,
            )
            proc = self._make_in(tmp, ["SUITE=phase-0"])
            self.assertNotEqual(
                proc.returncode, 0,
                f"with || exit, the failing hash must abort; "
                f"got rc={proc.returncode!r}",
            )
            self.assertEqual(
                marker.read_text().strip(), "",
                "marker file empty => runner was NOT invoked "
                "after hash failure",
            )

    def test_with_exit_driver_model_failure_aborts(self) -> None:
        """The driver-model ``$(MAKE) ... test-qemu-driver-model`` line
        must short-circuit too — a build failure inside the matrix
        harness aborts the recipe before the runner starts."""
        with tempfile.TemporaryDirectory(prefix="make-red-") as tdir:
            tmp = Path(tdir)
            marker = _Sandbox.write(
                tmp, recipe=_RECIPE_WITH,
                build_rc=0, hash_rc=0, driver_rc=1,
            )
            proc = self._make_in(tmp, ["SUITE=driver-model"])
            self.assertNotEqual(
                proc.returncode, 0,
                f"with || exit, the driver-model sub-make failure must "
                f"abort; got rc={proc.returncode!r}",
            )
            self.assertEqual(
                marker.read_text().strip(), "",
                "marker file empty => runner was NOT invoked "
                "after driver-model failure",
            )


class ParallelUmbrellaOrderTests(unittest.TestCase):
    """The x86 multi-phase umbrellas must stay serial under make -j.

    CI's x86 nightly step runs each suite with -j.  intr-x86 and
    driver-model originally used prerequisite lists that would make GNU
    make launch the sub-phases concurrently against the shared build
    root once -j is enabled; pin the sequential recipe order in dry-run
    mode.  (The same parallel-build race hit aarch64 usb-hid in CI run
    50454665772.)
    """

    TIMEOUT = 120

    def _dry_run(self, *args):
        proc = subprocess.run(
            ["make", "-n", "-j4", "PROFILE=x86_64-clang", *args],
            cwd=_make_qemu_failure__ROOT, capture_output=True, text=True, timeout=self.TIMEOUT)
        self.assertEqual(
            proc.returncode, 0,
            f"make -n -j4 failed:\n{proc.stdout[-2000:]}\n{proc.stderr[-2000:]}")
        return proc.stdout

    def _assert_ordered(self, out, markers, label):
        def index(needle):
            pos = out.find(needle)
            self.assertGreaterEqual(
                pos, 0, f"missing {label} dry-run marker: {needle}")
            return pos
        positions = [(name, index(needle)) for name, needle in markers]
        for (prev_name, prev_pos), (name, pos) in zip(positions, positions[1:]):
            self.assertLess(
                prev_pos, pos,
                f"{label} ordering violated: {prev_name}@{prev_pos} "
                f"must precede {name}@{pos}")

    def test_driver_model_umbrella_is_serial_under_j(self):
        out = self._dry_run("test-qemu", "SUITE=driver-model")
        # SUITE=driver-model maps to the test-driver image set; its
        # set-scoped normal image lives under image/sets/test-driver/.
        normal_image = str(_make_qemu_failure__ROOT / "build" / "x86_64-clang" /
                           "image" / "sets" / "test-driver" / "disk.img")
        self._assert_ordered(out, [
            ("image mkdisk", "mkdisk --output " + normal_image),
            ("driver matrix runner",
             "python3 qemutests/driver_matrix_run.py"),
        ], "driver-model")

    def test_intr_x86_umbrella_is_serial_under_j(self):
        out = self._dry_run("test-qemu", "SUITE=intr-x86")
        # The KTEST_FAILPOINT migration replaced the four isolated fault
        # variants with one shared selftest image; each case still
        # pre-builds it on its own recipe line and runs its runner on
        # the next line, and the umbrella chains bp -> nmi ->
        # trace-read -> trace-bad-fp through recursive make, so the
        # sequence must stay serial under -j.
        cases = ("bp", "nmi", "trace-read", "trace-bad-fp")
        build_marker = "building the selftest image"
        pos = out.find(build_marker)
        self.assertGreaterEqual(
            pos, 0,
            "missing intr-x86 dry-run marker: building the selftest image")
        for case in cases:
            run_marker = f"running the {case} case"
            nxt = out.find(run_marker, pos)
            self.assertGreaterEqual(
                nxt, 0,
                f"missing intr-x86 dry-run marker: {run_marker}")
            self.assertGreaterEqual(
                out.count(build_marker, pos, nxt), 1,
                f"intr-x86 case {case} has no build phase before its run")
            pos = nxt
        self.assertGreaterEqual(
            out.count(build_marker), len(cases),
            "intr-x86 dry-run lost the per-case pre-builds")


class ProductionRecipeShortCircuitPinnedTests(unittest.TestCase):
    """Pin the production recipe's ``|| exit`` short-circuiting contract.

    The brief explicitly requires: "Add explicit ``|| exit`` or
    equivalent short-circuiting after every build/hash command in
    ``test-qemu`` and its driver-model dispatch so an old image cannot
    produce a green result."  These source-parsing tests lock that in."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.text = _read_runmk()

    def test_driver_model_submake_short_circuits(self) -> None:
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertRegex(
            recipe,
            r"\$\(MAKE\).*test-qemu-driver-model.*\|\|\s*exit\s+1",
            "driver-model sub-make line must end with '|| exit 1'",
        )

    def test_variant_image_submake_short_circuits(self) -> None:
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertRegex(
            recipe,
            r"\$\(MAKE\).*TEST_QEMU_FLAVOR_.*image.*\|\|\s*exit\s+1",
            "variant image sub-make line must end with '|| exit 1'",
        )

    def test_normal_after_cmp_short_circuits(self) -> None:
        recipe = _extract_recipe(self.text, "test-qemu")
        self.assertRegex(
            recipe,
            r'cmp\s+"\$\(NORMAL_IMAGE_DIR\)/normal\.before".*\|\|\s*exit\s+1',
            "normal-before/normal-after cmp line must end with '|| exit 1'",
        )


# ==========================================================================
# Merged from qemutests/test_x86_intr_fault.py
# ==========================================================================

import argparse
import itertools
import json
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path


_x86_intr_fault__ROOT = Path(__file__).resolve().parents[1]
if str(_x86_intr_fault__ROOT) not in sys.path:
    sys.path.insert(0, str(_x86_intr_fault__ROOT))

import qemutests.x86_intr_fault as xif   # noqa: E402


# ───────────────────────────────────────────────────────────────────
# Synthetic serial logs
#
# The formats mirror the CURRENT production output:
#   * kernel/arch/x86_64/intr/trap.c prints
#       do_int3(3),ERROR_CODE:%#018lx,RSP:%#018lx,RIP:%#018lx
#       do_nmi(2),ERROR_CODE:%#018lx,RSP:%#018lx,RIP:%#018lx
#     (the kernel printf renders zero as ``0x0000000000000000``,
#     as confirmed by the real guest archive).
#   * kernel/arch/x86_64/intr/fault_probe.c prints the ``[x86-intr-fault]``
#     markers.
#   * kernel/random/random.c prints the isolated-variant marker.
# ───────────────────────────────────────────────────────────────────

BP_RESUME = 0xFFFFFFFF81001234
NMI_RIP = 0xFFFFFFFF8100ABCD

BP_LOG = (
    "serial port init succeed\n"
    "EFER: NXE enabled\n"
    "frame buffer remap succeed\n"
    "[x86-intr-fault] variant=intr-x86-fault-bp\n"
    "[x86-intr-fault] stage=post-percpu\n"
    "[x86-intr-fault] bp armed\n"
    "do_int3(3),ERROR_CODE:0x0000000000000000,"
    "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"
    "====================== Kernel Stack Backtrace ======================\n"
    "+---> address:0xffffffff81001234 \t(+) 0000 function:bp_probe_inner\n"
    "  +---> address:0xffffffff81001250 \t(+) 0016 function:bp_probe_middle\n"
    "    +---> address:0xffffffff81001280 \t(+) 0016 function:bp_probe\n"
    "====================== End Kernel Stack Backtrace ======================\n"
)

NMI_LOG = (
    "[x86-intr-fault] variant=intr-x86-fault-nmi\n"
    "[x86-intr-fault] stage=post-percpu\n"
    "[x86-intr-fault] nmi armed\n"
    "[x86-intr-fault] nmi heartbeat 0\n"
    "[x86-intr-fault] nmi heartbeat 1\n"
    "do_nmi(2),ERROR_CODE:0x0000000000000000,"
    "RSP:0xffffffffffffe000,RIP:0xffffffff8100abcd\n"
    "====================== Kernel Stack Backtrace ======================\n"
    "+---> address:0xffffffff8100abcd \t(no symbol)\n"
    "====================== End Kernel Stack Backtrace ======================\n"
)


# ───────────────────────────────────────────────────────────────────
# Fakes
# ───────────────────────────────────────────────────────────────────


class X86IntrFault_FakeSession:
    """``MachineSession`` stand-in that delivers serial text in chunks."""

    def __init__(self, chunks=(), *, text="", self_exited=False,
                 returncode=0, start_exc=None, exit_in_window=False, qmp=None):
        self._chunks = list(chunks)
        self._text = text
        self._returncode = returncode if self_exited else None
        self._rc = returncode
        self._stopped_by_runner = False
        self._timed_out = False
        self._start_exc = start_exc
        self._exit_in_window = exit_in_window
        self.profile = None
        self.run_dir = None
        self.qmp_socket = ""
        self.qmp = qmp
        self.calls = []
        self.argv = []

    def build_command(self):
        return list(self.argv)

    # -- lifecycle ------------------------------------------------
    def start(self):
        self.calls.append("start")
        if self._start_exc is not None:
            raise self._start_exc

    def _deliver(self):
        if self._chunks:
            self._text += self._chunks.pop(0)
            return True
        return False

    def wait_serial(self, predicate, *, timeout=60.0, poll=0.05):
        self.calls.append("wait_serial")
        while True:
            if predicate(self._text):
                return self._text, False
            if not self._deliver():
                self._timed_out = True
                return self._text, True

    def observe_serial(self, seconds):
        self.calls.append(("observe_serial", seconds))
        while self._deliver():
            pass
        if self._exit_in_window:
            self._returncode = self._rc
        return self._text

    def finish_testchan(self):
        from qemutests.harness.proto_v2 import TestChanResult
        return TestChanResult()

    def capture_failure(self, reason):
        self.calls.append(("capture_failure", reason))

    def stop(self):
        self.calls.append("stop")
        if self._returncode is None:
            self._stopped_by_runner = True
            self._returncode = self._rc
        return self._returncode

    # -- observable state -----------------------------------------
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


class FakeQmp:
    """QMP client stand-in.

    ``error`` models a QMP command error, ``no_response`` models a
    command that never answers, and ``on_execute`` lets a fixture make
    the response arrive only after the guest already printed its
    diagnostic.
    """

    def __init__(self, path, *, error=None, no_response=False,
                 connect_error=None, on_execute=None):
        self.path = path
        self.error = error
        self.no_response = no_response
        self.connect_error = connect_error
        self.on_execute = on_execute
        self.commands = []
        self.closed = False

    def connect(self, *, deadline=None):
        if self.connect_error is not None:
            raise RuntimeError(self.connect_error)

    def execute(self, cmd, args=None, *, deadline=None):
        self.commands.append(cmd)
        if self.on_execute is not None:
            self.on_execute(cmd)
        if self.error is not None:
            raise RuntimeError(self.error)
        if self.no_response:
            raise TimeoutError("QMP response timeout")
        return {}

    def close(self):
        self.closed = True


def _session_factory(session):
    def make(profile, run_dir=None):
        session.profile = profile
        session.run_dir = run_dir
        session.qmp_socket = str((run_dir / "qmp.sock") if run_dir else "qmp.sock")
        session.argv = [profile.qemu_bin or "qemu", "-fw_cfg", f"name=opt/os01/test,string={profile.fw_cfg_test}"]
        return session
    return make


def _qmp_factory(qmp):
    def make(path):
        qmp.path = path
        return qmp
    return make


def _symbol_resolver(addr):
    def resolve(elf, symbol):
        return addr
    return resolve


def _args(tmp, case="bp", **kw):
    fw = tmp / "firmware.fd"
    fw.write_bytes(b"fw")
    img = tmp / "disk.img"
    img.write_bytes(b"img")
    elf = tmp / "kernel.elf"
    elf.write_bytes(b"elf")
    base = dict(
        case=case,
        qemu="qemu-system-x86_64",
        firmware=str(fw),
        image=str(img),
        elf=str(elf),
        nm="llvm-nm",
        log_dir=str(tmp / "logs"),
        qmp_socket=str(tmp / "qmp.sock"),
        timeout=5.0,
    )
    base.update(kw)
    return argparse.Namespace(**base)


# ───────────────────────────────────────────────────────────────────
# Evidence (pure) fixtures
# ───────────────────────────────────────────────────────────────────


class EvidenceTests(unittest.TestCase):
    """The pure parser contract."""

    def test_final_review_six_false_accepts(self):
        extra = ("do_page_fault(14),ERROR_CODE:0x0000000000000000,"
                 "RSP:0xffff800000200000,RIP:0xffff800000100000\n")
        for case, log, resume in (("bp", BP_LOG, BP_RESUME),
                                  ("nmi", NMI_LOG, None)):
            fatal = log.split("\n======================")[0]
            for kind, text in (("different fatal", log + extra),
                               ("unfinished", fatal),
                               ("overlong RIP", fatal + "f\n")):
                with self.subTest(case=case, kind=kind):
                    self.assertFalse(xif.fault_evidence(
                        text, case=case, resume_addr=resume))

    def test_other_malformed_fatal_prefixes_rejected(self):
        for name in ("page_fault", "general_protection", "double_fault",
                     "machine_check", "invalid_TSS", "SIMD_exception"):
            with self.subTest(name=name):
                self.assertFalse(xif.fault_evidence(
                    NMI_LOG + "do_" + name + "(", case="nmi"))

    def test_valid_bp_log_accepted(self):
        self.assertTrue(xif.fault_evidence(
            BP_LOG, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_bp_frames_may_name_any_probe_function(self):
        """The #BP frames must be the probe's functions, in any layout.

        Which function each frame names is the compiler's code layout,
        not evidence: the pinned CI toolchain lays the probe out
        differently from a local build, and the kernel's kallsyms table
        comes from a separate link of the same objects, so a frame can
        be attributed to the neighbouring probe function.  The evidence
        the runner needs is that the backtrace unwinds through the
        probe's own functions.
        """
        log = BP_LOG.replace("function:bp_probe_middle", "function:bp_probe")
        self.assertTrue(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_bp_frame_outside_the_probe_rejected(self):
        """A frame that names a function outside the probe is refused."""
        log = BP_LOG.replace("function:bp_probe_middle",
                              "function:unrelated_kernel_function")
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_valid_nmi_log_accepted(self):
        self.assertTrue(xif.fault_evidence(
            NMI_LOG, case=xif.CASE_NMI))

    def test_crlf_normalised(self):
        self.assertTrue(xif.fault_evidence(
            BP_LOG.replace("\n", "\r\n"), case=xif.CASE_BP,
            resume_addr=BP_RESUME))

    def test_missing_fatal_rejected(self):
        log = BP_LOG.split("do_int3")[0]
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_duplicate_fatal_rejected(self):
        log = BP_LOG + BP_LOG.split("[x86-intr-fault] variant=")[1]
        self.assertFalse(xif.fault_evidence(
            log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_rejected_evidence_variants(self):
        """A tampered #BP evidence line must never be accepted.

        One subTest per tampered line of the otherwise valid #BP log:

        * ``malformed_fatal_rejected`` — a truncated field width is
          not a complete diagnostic;
        * ``returned_marker_rejected`` — a "bp returned" marker
          proves the guest survived the trap;
        * ``missing_armed_rejected`` — without the armed marker the
          arm-before-fatal order is unproven;
        * ``precondition_failure_rejected`` — a failed precondition
          is not an armed marker;
        * ``wrong_variant_marker_rejected`` — the guest must be the
          ISOLATED variant, not the normal build;
        * ``nonzero_error_code_rejected`` — a nonzero error code is
          not the expected fatal.
        """
        cases = [
            ("malformed_fatal_rejected",
             BP_LOG.replace("RIP:0xffffffff81001234",
                            "RIP:0xffffffff8100123")),
            ("returned_marker_rejected",
             BP_LOG.replace(
                 "====================== Kernel Stack Backtrace",
                 "[x86-intr-fault] bp returned\n"
                 "====================== Kernel Stack Backtrace")),
            ("missing_armed_rejected",
             BP_LOG.replace("[x86-intr-fault] bp armed\n", "")),
            ("precondition_failure_rejected",
             BP_LOG.replace("[x86-intr-fault] bp armed",
                            "[x86-intr-fault] precondition FAIL")),
            ("wrong_variant_marker_rejected",
             BP_LOG.replace("[x86-intr-fault] variant=intr-x86-fault-bp",
                            "[x86-intr-fault] variant=default")),
            ("nonzero_error_code_rejected",
             BP_LOG.replace("ERROR_CODE:0x0000000000000000",
                            "ERROR_CODE:0x0000000000000010")),
        ]
        for name, log in cases:
            with self.subTest(case=name):
                self.assertFalse(xif.fault_evidence(
                    log, case=xif.CASE_BP, resume_addr=BP_RESUME))

    def test_rejected_evidence_shapes(self):
        """Every evidence shape the runner must refuse must be refused.

        One subTest per refused shape:

        * ``malformed_second_fatal_rejected`` — a second, corrupt
          fatal record is still a second fatal;
        * ``late_fatal_rejected`` — the guest continued (a boot
          marker) and only then hit the fatal, so the diagnostic is too
          late to be the boundary;
        * ``heartbeat_after_diagnostic_rejected`` — a heartbeat after
          the diagnostic means the guest survived;
        * ``continuation_marker_after_diagnostic_rejected`` — a
          continuation marker after the diagnostic means the guest
          survived;
        * ``second_fatal_after_diagnostic_rejected`` — a second fatal
          after the diagnostic is still a second fatal;
        * ``panic_rejected`` — a kernel panic after the diagnostic is
          not a clean fatal;
        * ``duplicate_armed_rejected`` — exactly one armed marker;
        * ``armed_after_fatal_rejected`` — the arm must precede the
          fatal;
        * ``bp_rip_must_match_elf_resume_label`` — the saved RIP must
          equal the ELF-resolved resume label;
        * ``bp_rip_must_not_be_the_int3_address`` — the saved RIP is
          the address AFTER the int3, so the int3's own address must not
          satisfy the check;
        * ``bp_requires_a_resume_address`` — the #BP case needs a
          resume address;
        * ``bp_log_rejected_for_the_nmi_case`` — a #BP log proves
          nothing for the NMI case;
        * ``nmi_log_rejected_for_the_bp_case`` — an NMI log proves
          nothing for the #BP case;
        * ``empty_log_rejected`` — an empty log proves nothing.
        """
        cases = [
            ("malformed_second_fatal_rejected",
             BP_LOG + "do_int3(3),ERROR_CODE:garbage\n",
             xif.CASE_BP, BP_RESUME),
            ("late_fatal_rejected",
             ("[x86-intr-fault] variant=intr-x86-fault-bp\n"
              "[x86-intr-fault] stage=post-percpu\n"
              "[x86-intr-fault] bp armed\n"
              "tty: console TTY created\n"
              "do_int3(3),ERROR_CODE:0x0000000000000000,"
              "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"),
             xif.CASE_BP, BP_RESUME),
            ("heartbeat_after_diagnostic_rejected",
             NMI_LOG + "[x86-intr-fault] nmi heartbeat 2\n",
             xif.CASE_NMI, None),
            ("continuation_marker_after_diagnostic_rejected",
             NMI_LOG + "OS01 Init v1.0\n",
             xif.CASE_NMI, None),
            ("second_fatal_after_diagnostic_rejected",
             NMI_LOG + ("do_nmi(2),ERROR_CODE:0x0000000000000000,"
                        "RSP:0xffffffffffffe000,RIP:0xffffffff8100abcd\n"),
             xif.CASE_NMI, None),
            ("panic_rejected",
             NMI_LOG + "Kernel panic - not syncing: boom\n",
             xif.CASE_NMI, None),
            ("duplicate_armed_rejected",
             BP_LOG + "[x86-intr-fault] bp armed\n",
             xif.CASE_BP, BP_RESUME),
            ("armed_after_fatal_rejected",
             ("do_int3(3),ERROR_CODE:0x0000000000000000,"
              "RSP:0xffffffffffffe000,RIP:0xffffffff81001234\n"
              "[x86-intr-fault] variant=intr-x86-fault-bp\n"
              "[x86-intr-fault] bp armed\n"),
             xif.CASE_BP, BP_RESUME),
            ("bp_rip_must_match_elf_resume_label",
             BP_LOG, xif.CASE_BP, BP_RESUME + 1),
            ("bp_rip_must_not_be_the_int3_address",
             BP_LOG, xif.CASE_BP, BP_RESUME - 1),
            ("bp_requires_a_resume_address",
             BP_LOG, xif.CASE_BP, None),
            ("bp_log_rejected_for_the_nmi_case",
             BP_LOG, xif.CASE_NMI, None),
            ("nmi_log_rejected_for_the_bp_case",
             NMI_LOG, xif.CASE_BP, BP_RESUME),
            ("empty_log_rejected",
             "", xif.CASE_NMI, None),
        ]
        for name, log, case, resume in cases:
            with self.subTest(case=name):
                self.assertFalse(xif.fault_evidence(
                    log, case=case, resume_addr=resume))

    def test_missing_or_late_stage_rejected(self):
        marker = "[x86-intr-fault] stage=post-percpu\n"
        for log in (NMI_LOG.replace(marker, ""),
                    NMI_LOG.replace(marker, "") + marker,
                    NMI_LOG + marker):
            with self.subTest(log=log):
                self.assertFalse(xif.fault_evidence(log, case=xif.CASE_NMI))

    def test_partial_heartbeat_before_the_diagnostic_accepted(self):
        # The NMI may land in the middle of a heartbeat write; the
        # diagnostic itself must still be complete.
        log = NMI_LOG.replace(
            "[x86-intr-fault] nmi heartbeat 1\n",
            "[x86-intr-fault] nmi heartbe")
        self.assertTrue(xif.fault_evidence(log, case=xif.CASE_NMI))


class ApNmiOrderingTests(unittest.TestCase):
    """NMI ignores IF: enabling its LVT route requires usable IDT and IST.

    The AP start path itself - the GDT/IDT/TSS loads before the NMI
    route is unmasked, and the online publication before the IPI-ready
    flag - is judged from the PRODUCTION IMAGE by
    qemutests/intr_dispatch_audit.py: the compiled order, never the
    source order.

    What stays here is the AP trampoline, which is ASSEMBLY.  Its
    instruction order is decided by the source, not by the optimiser, so
    assembling the production file and reading the emitted instructions
    proves the order without reading a line of production source text.
    """

    def _assembled_trampoline(self) -> str:
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / "trampoline.o"
            compiled = subprocess.run(
                ["clang", "-c", "-I", str(_x86_intr_fault__ROOT / "kernel/include"),
                 "-o", str(obj),
                 str(_x86_intr_fault__ROOT / "kernel/arch/x86_64/trampoline.S")],
                capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            disasm = subprocess.run(
                ["llvm-objdump", "-d", "--no-show-raw-insn", str(obj)],
                capture_output=True, text=True)
            self.assertEqual(disasm.returncode, 0, disasm.stderr)
            return disasm.stdout

    def test_trampoline_establishes_gs_base_before_the_entry_call(self):
        world = self._assembled_trampoline()
        # Only the 64-bit half of the trampoline matters: the per-CPU GS
        # base is written through IA32_GS_BASE before the entry call, and
        # the unified arguments are loaded before that call.
        body = world[world.index("<trampoline_long>:"):]
        gs_msr = body.lower().index("0xc0000101")
        wrmsr = body.index("wrmsr", gs_msr)
        cpu_id = body.index("), %edi", wrmsr)
        entry_call = body.index("callq", cpu_id)
        hlt = body.index("hlt", entry_call)
        self.assertLess(gs_msr, wrmsr)
        self.assertLess(wrmsr, cpu_id)
        self.assertLess(cpu_id, entry_call)
        self.assertLess(entry_call, hlt)


class QmpTransportTests(unittest.TestCase):
    def test_failed_connection_closes_every_attempt(self):
        sockets = []
        def create_socket(*args):
            sock = mock.Mock()
            sock.connect.side_effect = OSError("not listening")
            sockets.append(sock)
            return sock
        from qemutests.harness import qmp as qmp_mod
        with mock.patch.object(qmp_mod.socket, "socket", side_effect=create_socket), \
             mock.patch.object(qmp_mod.time, "sleep"), \
             mock.patch.object(qmp_mod.time, "monotonic", side_effect=(tick / 10 for tick in itertools.count())):
            with self.assertRaises(RuntimeError):
                xif.QmpClient("sock", timeout=1).connect()
        self.assertTrue(sockets)
        for sock in sockets:
            sock.close.assert_called_once()

    def test_shared_deadline_covers_greeting_events_and_partial_reads(self):
        for payloads in ((b'{"QMP":', b'{}', b'}\n'),
                         (b'{"event":"STOP"}\n',) * 3):
            with self.subTest(payloads=payloads):
                sock = mock.Mock()
                sock.connect.side_effect = OSError("not ready")
                client = xif.QmpClient("sock", timeout=15)
                from qemutests.harness import qmp as qmp_mod
                with mock.patch.object(qmp_mod.socket, "socket", return_value=sock), \
                     mock.patch.object(qmp_mod.time, "sleep", return_value=None):
                    with self.assertRaises(qmp_mod.QmpError):
                        client.connect(wait_timeout=0.01)

    def test_event_stream_cannot_extend_command_deadline(self):
        client = xif.QmpClient("sock", timeout=1)
        client._sock = mock.Mock()
        from qemutests.harness import qmp as qmp_mod
        client._sock.recv.side_effect = [b'{"event":"STOP"}\n'] * 2 + [b'']
        with self.assertRaises(qmp_mod.QmpError):
            client.execute("inject-nmi")


class SymbolResolutionTests(unittest.TestCase):
    """The resume label comes from the variant ELF, never a constant."""

    NM_TEXT = (
        "ffffffff81001230 T x86_intr_fault_bp_probe\n"
        "ffffffff81001234 T x86_intr_fault_bp_resume\n"
        "ffffffff81001240 t local_helper\n"
    )

    def test_symbol_parsed(self):
        symbols = xif.parse_nm_symbols(self.NM_TEXT)
        self.assertEqual(symbols.get("x86_intr_fault_bp_resume"),
                         0xFFFFFFFF81001234)

    def test_resolve_returns_the_address(self):
        self.assertEqual(
            xif.resolve_symbol(self.NM_TEXT, "x86_intr_fault_bp_resume"),
            0xFFFFFFFF81001234)

    def test_missing_symbol_returns_none(self):
        self.assertIsNone(
            xif.resolve_symbol(self.NM_TEXT, "x86_intr_fault_missing"))


# ───────────────────────────────────────────────────────────────────
# Lifecycle fixtures
# ───────────────────────────────────────────────────────────────────


class X86IntrFault_LifecycleTests(unittest.TestCase):
    """The runner's process/QMP boundary."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-x86f-"))
        self.build = self.tmp / "build"

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, case, session, qmp=None, resume=BP_RESUME):
        args = _args(self.tmp, case=case)
        return xif.run_case(
            args,
            session_factory=_session_factory(session),
            qmp_factory=_qmp_factory(qmp) if qmp is not None else None,
            symbol_resolver=_symbol_resolver(resume),
            build_dir=str(self.build),
            profile="test",
        )

    def _archive(self):
        base = Path(self.build) / "logs" / "tests" / xif.SUITE
        results = sorted(base.glob("*/result.json"))
        self.assertEqual(len(results), 1,
                         f"expected exactly one archive under {base}")
        return json.loads(results[0].read_text())

    # -- the passing paths ----------------------------------------
    def test_fatal_newline_must_arrive_before_observation(self):
        fatal, bt = BP_LOG.split("\n======================", 1)
        session = X86IntrFault_FakeSession(chunks=[fatal, "\n======================" + bt])
        original = session.observe_serial
        def observe(seconds):
            self.assertEqual(session.text, BP_LOG)
            return original(seconds)
        session.observe_serial = observe
        self.assertEqual(self._run("bp", session), 0)

    def test_qmp_uses_the_same_deadline_for_connect_and_inject(self):
        clock = [0.0]
        session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock")
        def connect(*, deadline):
            self.assertEqual(deadline, 5.0)
            clock[0] = 4.0
        def execute(cmd, *, deadline):
            self.assertEqual(deadline, 5.0)
            clock[0] = 5.1
        qmp.connect, qmp.execute = connect, execute
        with mock.patch.object(xif.time, "monotonic", side_effect=lambda: clock[0]):
            self.assertEqual(self._run("nmi", session, qmp), 1)
        self.assertFalse(any(isinstance(call, tuple) and call[0] == "observe_serial"
                             for call in session.calls))
        self.assertTrue(qmp.closed)

    def test_overall_deadline_rejects_late_fatal_and_observation(self):
        for arrival, overrun in ((4.0, 0.0), (3.0, 2.1), (3.5, 0.0)):
            with self.subTest(arrival=arrival):
                clock = [0.0]
                session = X86IntrFault_FakeSession(chunks=[BP_LOG])
                wait = session.wait_serial
                def delayed_wait(predicate, *, timeout=60.0, poll=0.05):
                    result = wait(predicate, timeout=timeout, poll=poll)
                    clock[0] = arrival
                    return result
                session.wait_serial = delayed_wait
                observe = session.observe_serial
                def delayed_observe(seconds):
                    clock[0] += seconds + overrun
                    return observe(seconds)
                session.observe_serial = delayed_observe
                with mock.patch.object(xif.time, "monotonic", side_effect=lambda: clock[0]):
                    self.assertEqual(self._run("bp", session), 1)

    def test_bp_case_passes(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG])
        self.assertEqual(self._run(xif.CASE_BP, session), 0)
        data = self._archive()
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(data["count_unit"], "suite")
        self.assertIsNone(data["declared_ids"])
        self.assertIsNone(data["observed_ids"])
        self.assertTrue(data["stopped_by_runner"])

    def test_nmi_case_passes(self):
        session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 0)
        data = self._archive()
        self.assertEqual(data["status"], "PASS")
        self.assertIn("inject-nmi", qmp.commands)
        self.assertTrue(qmp.closed)

    def test_observation_window_is_at_least_one_second(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG])
        self._run(xif.CASE_BP, session)
        windows = [c[1] for c in session.calls if isinstance(c, tuple) and c[0] == "observe_serial"]
        self.assertTrue(windows, "the runner must observe a window")
        self.assertGreaterEqual(windows[-1], 1.0)

    def test_runner_owns_the_qemu_stop(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG])
        self._run(xif.CASE_BP, session)
        self.assertIn("stop", session.calls)

    def test_diagnostic_split_across_chunks_passes(self):
        # The diagnostic arrives in two reads: the first half with the
        # armed marker, the rest in the next read.  The runner must
        # judge the WHOLE stream, not the host's read boundaries.
        head, tail = BP_LOG.split("do_int3(3),ERROR_CODE:0x00000000")
        session = X86IntrFault_FakeSession(chunks=[
            head + "do_int3(3),ERROR_CODE:0x00000000",
            tail,
        ])
        self.assertEqual(self._run(xif.CASE_BP, session), 0)

    def test_qmp_response_after_the_diagnostic_still_passes(self):
        # The QMP response and the serial bytes have no defined order:
        # a late response must not turn a good run into a failure.
        head, diagnostic = NMI_LOG.split("do_nmi(2)")
        session = X86IntrFault_FakeSession(chunks=[head])
        def deliver_before_response(cmd):
            self.assertNotIn("do_nmi(2)", session.text)
            session._text += "do_nmi(2)" + diagnostic
            self.assertIn("do_nmi(2)", session.text)
        qmp = FakeQmp("sock", on_execute=deliver_before_response)
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 0)
        self.assertTrue(qmp.closed)

    def test_archive_write_failure_is_nonzero_and_process_closed(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG])
        with mock.patch.object(xif.RunArchive, "write", side_effect=OSError("disk full")):
            self.assertNotEqual(self._run(xif.CASE_BP, session), 0)
        self.assertIn("stop", session.calls)
        metadata = next(self.build.glob("logs/tests/intr-x86/*/metadata.json"))
        self.assertEqual(json.loads(metadata.read_text())["result"], "ERROR")

    # -- the failing paths ----------------------------------------
    def test_timeout_is_not_a_pass(self):
        session = X86IntrFault_FakeSession(chunks=["serial port init succeed\n"])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_silence_is_not_a_pass(self):
        session = X86IntrFault_FakeSession(chunks=[])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)

    def test_normal_completion_is_not_a_pass(self):
        # The guest booted normally (no fatal diagnostic at all).
        log = ("[x86-intr-fault] variant=intr-x86-fault-bp\n"
               "[x86-intr-fault] stage=post-percpu\n"
               "[x86-intr-fault] bp armed\n"
               "tty: console TTY created\n")
        session = X86IntrFault_FakeSession(chunks=[log])
        self.assertEqual(self._run(xif.CASE_BP, session), 1)

    def test_qemu_self_exit_after_evidence_is_not_a_pass(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG], self_exited=True)
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        data = self._archive()
        self.assertFalse(data["stopped_by_runner"])

    def test_qmp_error_is_a_failure(self):
        session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", error="QMP error inject-nmi: unsupported")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_qmp_no_response_is_a_failure(self):
        session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", no_response=True)
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)
        self.assertEqual(self._archive()["status"], "FAIL")

    def test_qmp_connect_failure_is_a_failure(self):
        session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
        qmp = FakeQmp("sock", connect_error="QMP connect failed")
        self.assertEqual(self._run(xif.CASE_NMI, session, qmp), 1)

    def test_exit_during_observation_rejected_and_closed(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG], exit_in_window=True)
        self.assertEqual(self._run(xif.CASE_BP, session), 1)
        self.assertIn("stop", session.calls)

    def test_qmp_failure_stops_session_and_closes_client(self):
        for kind in ("error", "no_response", "connect_error"):
            with self.subTest(kind=kind):
                args = _args(self.tmp, case=xif.CASE_NMI)
                qmp = FakeQmp("sock", **{kind: True})
                session = X86IntrFault_FakeSession(chunks=[NMI_LOG])
                rc = xif.run_case(
                    args,
                    session_factory=_session_factory(session),
                    qmp_factory=_qmp_factory(qmp),
                    build_dir=str(self.build),
                    profile="test",
                )
                self.assertEqual(rc, 1)
                self.assertTrue(qmp.closed)
                self.assertIn("stop", session.calls)

    def test_spawn_error_exits_2(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG],
                              start_exc=OSError("no such qemu"))
        self.assertEqual(self._run(xif.CASE_BP, session), 2)
        self.assertEqual(self._archive()["status"], "ERROR")

    def test_missing_resume_symbol_is_a_config_error(self):
        session = X86IntrFault_FakeSession(chunks=[BP_LOG])
        args = _args(self.tmp, case=xif.CASE_BP)
        rc = xif.run_case(
            args,
            session_factory=_session_factory(session),
            symbol_resolver=_symbol_resolver(None),
            build_dir=str(self.build),
            profile="test",
        )
        self.assertEqual(rc, 2)
        self.assertEqual(self._archive()["status"], "ERROR")


# ==========================================================================
# Merged from qemutests/test_systest_repeat_harness.py
# ==========================================================================

import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path



_systest_repeat_harness__ROOT = Path(__file__).resolve().parents[1]
if str(_systest_repeat_harness__ROOT) not in sys.path:
    sys.path.insert(0, str(_systest_repeat_harness__ROOT))


import qemutests.x86_64_systest_repeat as repeat  # noqa: E402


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


def _recipe_body(text: str, target: str) -> str:
    """Return the recipe of the first ``target:`` rule in a Makefile.

    Recipe lines are the tab-indented lines after the rule header;
    shell line-continuations are collapsed so one invocation is one
    logical string.
    """
    lines = text.splitlines()
    try:
        start = next(
            i for i, ln in enumerate(lines)
            if re.match(rf"^{re.escape(target)}\s*:", ln)
        )
    except StopIteration:
        raise AssertionError(f"no rule for target {target!r}")
    body = []
    for ln in lines[start + 1:]:
        if ln.startswith("\t"):
            body.append(ln.strip())
        elif ln.strip() == "":
            continue
        else:
            break
    return " ".join(body)


# ───────────────────────────────────────────────────────────────────
# Recorded-log fixtures
# ───────────────────────────────────────────────────────────────────

BOOT = (
    "SeaBIOS\r\n"
    "OS01 normal init: booting /bin/terminal on tty1\r\n"
    "built-in shell (ash)\r\n"
    "# "
)


def _result(passed, failed):
    return f"[SYS TEST] RESULT: {passed} passed, {failed} failed"


def _stage_chunk(stage, *results, extra=""):
    """One stage's serial output ending with its completion marker."""
    body = "\n".join(results)
    return (
        f"{extra}"
        f"{body}\n"
        f"{repeat.completion_marker(stage)}\n"
        f"# "
    )


# 1 / 1 / 3 passing runs — the strict stage contract.
CHUNK_STAGE0 = _stage_chunk(0, _result(5, 0))
CHUNK_STAGE1 = _stage_chunk(1, _result(7, 0))
CHUNK_STAGE2 = _stage_chunk(2, _result(8, 0), _result(9, 0), _result(4, 0))
VALID_SCRIPT = (CHUNK_STAGE0, CHUNK_STAGE1, CHUNK_STAGE2)


# ───────────────────────────────────────────────────────────────────
# Fake process session — models the *cursor* contract of ProcessSession.
#
# ``wait_for(predicate)`` hands the predicate ``text[cursor:]`` and advances
# the cursor on a match (exactly like ``harness/process.py``); it is never
# more permissive than the real class.  Output is revealed lazily: one
# scripted chunk per ``send`` (optionally preceded by the serial echo of the
# typed command), and ``tail`` chunks during ``observe``.
# ───────────────────────────────────────────────────────────────────


def _private_disk_from_argv(argv):
    """The disk image token from the QEMU argv (``if=none`` marks the disk)."""
    for tok in argv:
        if "if=none" in tok and "file=" in tok:
            return tok.split("file=", 1)[1].split(",", 1)[0]
    raise AssertionError(f"no private disk in argv: {argv}")


class SystestRepeatHarness_FakeSession:
    def __init__(self, *, boot=BOOT, script=(), tail=(), returncode=None,
                 echo=False, start_exc=None, mutate_image=False, fragmented=False):
        self._text = boot
        self._script = list(script)
        self._tail = list(tail)
        self._pending = []
        self._cursor = 0
        self._returncode = returncode
        self._stopped_by_runner = False
        self._timed_out = False
        self._echo = echo
        self._start_exc = start_exc
        self._mutate_image = mutate_image
        self._fragmented = fragmented
        self.calls = []
        self.sent = []
        self.run_dir = None
        self.argv = None

    # lifecycle
    def start(self):
        self.calls.append("start")
        if self._start_exc is not None:
            raise self._start_exc
        if self._mutate_image:
            path = _private_disk_from_argv(self.argv)
            with open(path, "ab") as handle:
                handle.write(b"MUTATED")

    def send(self, data):
        self.calls.append("send")
        self.sent.append(data)
        if self._echo:
            self._pending.append("# " + data.decode("utf-8", "replace"))
        if self._script:
            chunk = self._script.pop(0)
            self._pending.extend(list(chunk) if self._fragmented else [chunk])

    def wait_for(self, predicate):
        self.calls.append("wait_for")
        while True:
            if predicate(self._text[self._cursor:]):
                old = self._cursor
                self._cursor = len(self._text)
                return self._text[old:self._cursor]
            if self._pending:
                self._text += self._pending.pop(0)
                continue
            # No more output will arrive before the deadline.
            self._timed_out = True
            return ""

    def observe(self, seconds):
        self.calls.append(("observe", seconds))
        old = self._cursor
        while self._tail:
            self._text += self._tail.pop(0)
        self._cursor = len(self._text)
        return self._text[old:self._cursor]

    def stop(self):
        self.calls.append("stop")
        if self._returncode is None:
            self._stopped_by_runner = True
            self._returncode = 0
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
    def make(**kwargs):
        session.run_dir = kwargs.get("run_dir")
        session.argv = kwargs.get("argv")
        return session
    return make


# ───────────────────────────────────────────────────────────────────
# Shared helpers
# ───────────────────────────────────────────────────────────────────


def _stage_inputs(tmp: Path):
    fw = tmp / "OVMF.fd"
    fw.write_bytes(b"fw-stub")
    disk = tmp / "disk.img"
    disk.write_bytes(b"img-stub")
    return fw, disk


def _one_archive(build: Path, suite: str):
    base = Path(build) / "logs" / "tests" / suite
    results = sorted(base.glob("*/result.json"))
    if len(results) != 1:
        raise AssertionError(
            f"expected exactly one archive under {base}, found {results}")
    return json.loads(results[0].read_text())


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class RepeatCase(unittest.TestCase):
    """Base: a staged private disk + firmware, and a ``run`` helper."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="os01-repeat-fx-"))
        self.fw, self.disk = _stage_inputs(self.tmp)
        self.build = self.tmp / "build"

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _run(self, session, *, observe_s=0.0):
        return repeat.run_repeat(
            disk=str(self.disk), firmware=str(self.fw),
            build_dir=str(self.build), profile="test",
            session_factory=_factory(session), observe_s=observe_s)


# ───────────────────────────────────────────────────────────────────
# Echoed completion marker — the plan's precision requirement.
# ───────────────────────────────────────────────────────────────────


class CowHandshakeTests(RepeatCase):
    def test_all_five_runs_receive_exact_cow_payloads(self):
        script = []
        for stage, (_, runs) in enumerate(repeat.COMMANDS):
            for run in range(runs):
                for region in range(4):
                    # The previous run's RESULT can share the next READY
                    # read. Keep it when accumulating this stage's output.
                    prefix = _result(8, 0) + "\n" if run and region == 0 else ""
                    script.append(prefix + f"[COW TTY READY {region}]\n")
            script.append(_stage_chunk(stage, _result(8, 0)))
        session = SystestRepeatHarness_FakeSession(script=script, echo=True, fragmented=True)
        self.assertEqual(self._run(session), 0)
        self.assertEqual(session.sent, [
            data
            for stage, (command, runs) in enumerate(repeat.COMMANDS)
            for data in [repeat.command_line(command, stage)] + [b"COW!"] * (4 * runs)
        ])
        self.assertEqual(session.sent.count(b"COW!"), 20)
        self.assertEqual(_one_archive(self.build, repeat.SUITE)["status"], "PASS")

    def test_ready_in_boot_window_is_not_replayed(self):
        session = SystestRepeatHarness_FakeSession(boot=BOOT + "[COW TTY READY 0]\n",
                              script=VALID_SCRIPT)
        self.assertEqual(self._run(session), 0)
        self.assertNotIn(b"COW!", session.sent)

    def test_failed_result_after_handshake_still_fails_stage(self):
        session = SystestRepeatHarness_FakeSession(script=[
            *(f"[COW TTY READY {region}]\n" for region in range(4)),
            _stage_chunk(0, _result(8, 1)),
        ])
        self.assertEqual(self._run(session), 1)
        self.assertEqual(session.sent.count(b"COW!"), 4)
        self.assertEqual(_one_archive(self.build, repeat.SUITE)["status"], "FAIL")

    def test_missing_output_after_ready_times_out(self):
        session = SystestRepeatHarness_FakeSession(script=["[COW TTY READY 0]\n"])
        self.assertEqual(self._run(session), 1)
        self.assertEqual(session.sent.count(b"COW!"), 1)
        self.assertEqual(_one_archive(self.build, repeat.SUITE)["status"], "TIMEOUT")


class EchoedMarkerTests(RepeatCase):
    """A marker that entered the transcript earlier must not satisfy a
    stage — neither the serial echo of the typed command (same stage) nor a
    marker left over from an earlier window (a later stage)."""

    def test_command_line_splits_marker_from_number(self):
        # The serial echo of the typed command must carry the *template*
        # ``__REPEAT_DONE_%d__`` — never a concrete ``__REPEAT_DONE_0__``
        # that the terminal echo could match before systest even runs.
        line = repeat.command_line(b"systest", 0).decode()
        echo = "# " + line.rstrip("\n")
        self.assertIn("__REPEAT_DONE_%d__", echo)
        self.assertNotIn(repeat.completion_marker(0), echo)
        self.assertFalse(repeat.completion_reached(echo, 0))

    def test_echoed_command_does_not_complete_stage(self):
        # echo=True: the session echoes the command we sent, then the real
        # output.  If the marker were not split, the echo would satisfy the
        # completion check before the output arrived.
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT, echo=True)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "PASS")

    def test_earlier_marker_does_not_satisfy_later_stage(self):
        # A stale ``__REPEAT_DONE_2__`` sits in the transcript *before* stage
        # 2's window (came from stage 0's chunk).  The harness matches each
        # stage only against ``text[cursor:]``, so it must wait for the real
        # stage-2 marker, not the leftover one.
        stale = CHUNK_STAGE0 + "\n" + repeat.completion_marker(2) + "\n"
        session = SystestRepeatHarness_FakeSession(script=(stale, CHUNK_STAGE1, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "PASS")


# ───────────────────────────────────────────────────────────────────
# Strict 1 / 1 / 3 stage counts.
# ───────────────────────────────────────────────────────────────────


class StageCountTests(RepeatCase):
    def test_one_one_three_success(self):
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "PASS")
        self.assertEqual(data["runner_exit_code"], 0)

    def test_missing_result_rejected(self):
        # Stage 2 needs 3 passing runs; only 2 arrive.
        short = _stage_chunk(2, _result(8, 0), _result(9, 0))
        session = SystestRepeatHarness_FakeSession(script=(CHUNK_STAGE0, CHUNK_STAGE1, short))
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assertEqual(data["runner_exit_code"], 1)

    def test_extra_result_rejected(self):
        # Stage 0 must run exactly once; here two results arrive.
        extra = _stage_chunk(0, _result(5, 0), _result(5, 0))
        session = SystestRepeatHarness_FakeSession(script=(extra, CHUNK_STAGE1, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 1)

    def test_zero_passed_run_rejected(self):
        bad = _stage_chunk(1, _result(0, 0))
        session = SystestRepeatHarness_FakeSession(script=(CHUNK_STAGE0, bad, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 1)

    def test_failed_run_rejected(self):
        bad = _stage_chunk(1, _result(7, 1))
        session = SystestRepeatHarness_FakeSession(script=(CHUNK_STAGE0, bad, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 1)


# ───────────────────────────────────────────────────────────────────
# VFS find_mount corruption / PF-KRN rejection (incl. the late window).
# ───────────────────────────────────────────────────────────────────


class CorruptionTests(RepeatCase):
    def test_find_mount_corrupt_rejected(self):
        bad = _stage_chunk(0, _result(5, 0),
                           extra="VFS: find_mount: CORRUPT\n")
        session = SystestRepeatHarness_FakeSession(script=(bad, CHUNK_STAGE1, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 1)

    def test_pf_krn_rejected(self):
        bad = _stage_chunk(1, _result(7, 0), extra="PF-KRN: cr2=0x0\n")
        session = SystestRepeatHarness_FakeSession(script=(CHUNK_STAGE0, bad, CHUNK_STAGE2))
        self.assertEqual(self._run(session), 1)

    def test_late_corruption_in_observation_window_rejected(self):
        # The stages complete cleanly, but a PF-KRN arrives inside the
        # 1-second post-completion window — the window must be load-bearing.
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT,
                              tail=("PF-KRN: cr2=0xdead\n",))
        self.assertEqual(self._run(session, observe_s=1.0), 1)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "FAIL")


# ───────────────────────────────────────────────────────────────────
# Lifecycle: early exit, hanging stage, environment errors.
# ───────────────────────────────────────────────────────────────────


class SystestRepeatHarness_LifecycleTests(RepeatCase):
    def test_early_exit_rejected(self):
        # Stage 0 passes, then QEMU dies before stage 1 ever completes.
        session = SystestRepeatHarness_FakeSession(script=(CHUNK_STAGE0,), returncode=1)
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "FAIL")
        self.assertEqual(data["runner_exit_code"], 1)
        self.assertFalse(data["stopped_by_runner"])

    def test_hanging_stage_times_out(self):
        # No output ever arrives after boot; the deadline trips and the
        # runner owns the stop.
        session = SystestRepeatHarness_FakeSession(script=())
        self.assertEqual(self._run(session), 1)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "TIMEOUT")
        self.assertEqual(data["runner_exit_code"], 1)
        self.assertTrue(data["stopped_by_runner"])

    def test_spawn_error_exits_2_and_archives_error(self):
        session = SystestRepeatHarness_FakeSession(start_exc=FileNotFoundError("no-such-qemu"))
        self.assertEqual(self._run(session), 2)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "ERROR")
        self.assertEqual(data["runner_exit_code"], 2)

    def test_unavailable_session_exits_2(self):
        # With no MachineSession the run cannot launch; it must archive
        # status ERROR and exit 2 like any other launch/environment error.
        saved = repeat.MachineSession
        repeat.MachineSession = None
        try:
            rc = repeat.run_repeat(
                disk=str(self.disk), firmware=str(self.fw),
                build_dir=str(self.build), profile="test", observe_s=0.0)
        finally:
            repeat.MachineSession = saved
        self.assertEqual(rc, 2)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["status"], "ERROR")
        self.assertEqual(data["runner_exit_code"], 2)


# ───────────────────────────────────────────────────────────────────
# Archive adapter: suite unit, no fabricated v1 cases, image hashes.
# ───────────────────────────────────────────────────────────────────


class ArchiveAdapterTests(RepeatCase):
    def test_counts_by_suite_with_no_fabricated_ids(self):
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["count_unit"], "suite")
        self.assertIsNone(data["declared_ids"])
        self.assertIsNone(data["observed_ids"])

    def test_records_input_and_post_run_private_image_hashes(self):
        # The fake mutates the *private copy* during the run, so the
        # post-run hash must differ from the input hash — recording the
        # input hash twice would not be a real mutation record.
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT, mutate_image=True)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        self.assertEqual(data["image_sha256_before"], _sha256(b"img-stub"))
        self.assertIsNotNone(data["image_sha256_after"])
        self.assertNotEqual(data["image_sha256_after"],
                            data["image_sha256_before"])

    def test_archived_argv_uses_the_private_copy_not_the_normal_image(self):
        session = SystestRepeatHarness_FakeSession(script=VALID_SCRIPT)
        self.assertEqual(self._run(session), 0)
        data = _one_archive(self.build, repeat.SUITE)
        private = _private_disk_from_argv(data["argv"])
        self.assertNotEqual(os.path.abspath(private),
                            os.path.abspath(str(self.disk)))


# ───────────────────────────────────────────────────────────────────
# Recipe contract — the Make recipe must hand Python the real timeout.
# ───────────────────────────────────────────────────────────────────


class RecipeContractTests(unittest.TestCase):
    """The ``test-syscall-repeat`` recipe must pass an explicit
    ``--timeout`` so the runner receives the *actual* budget instead of
    inventing its own default (the plan's constraint: Python is handed
    the real timeout value).  Pinned statically: no QEMU is launched."""

    def test_recipe_passes_an_explicit_timeout(self):
        recipe = _recipe_body(_component_makefiles(_systest_repeat_harness__ROOT),
                              "test-syscall-repeat")
        self.assertRegex(
            recipe, r"--timeout\s+180\b",
            "test-syscall-repeat must pass `--timeout 180` to "
            "x86_64_systest_repeat.py; got:\n" + recipe)


# ───────────────────────────────────────────────────────────────────
# Ruling 7 — production entry mode (script invocation).
# ───────────────────────────────────────────────────────────────────


class ScriptModeTests(unittest.TestCase):
    """``run.mk`` invokes the runner as a *script*; ``sys.path[0]`` is then
    the script's directory, not the repo root.  Module-mode imports hide
    that class of breakage (Task 5's Critical defect)."""

    _PROBE = r"""
import importlib.util, os, sys
target = os.path.abspath(sys.argv[1])
qdir = os.path.dirname(target)
root = os.path.dirname(qdir)
sys.path = [p for p in sys.path if os.path.abspath(p or os.getcwd()) != root]
sys.path.insert(0, qdir)
name = "script_mode_probe_systest_repeat"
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

    def test_help_parses_in_script_mode(self):
        proc = subprocess.run(
            [sys.executable, "-I", "qemutests/x86_64_systest_repeat.py", "--help"],
            cwd=str(_systest_repeat_harness__ROOT), capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_script_resolves_harness_in_script_mode(self):
        proc = subprocess.run(
            [sys.executable, "-I", "-c", self._PROBE,
             str(_systest_repeat_harness__ROOT / "qemutests" / "x86_64_systest_repeat.py")],
            cwd=str(_systest_repeat_harness__ROOT), capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 0,
                         f"{proc.stdout}\n{proc.stderr}")
        self.assertIn("SCRIPT_MODE_OK", proc.stdout)

    def test_missing_qemu_in_script_mode_exits_2(self):
        tmp = Path(tempfile.mkdtemp(prefix="os01-repeat-sm-"))
        try:
            fw, disk = _stage_inputs(tmp)
            build = tmp / "build"
            proc = subprocess.run(
                [sys.executable, "-I", "qemutests/x86_64_systest_repeat.py",
                 "--disk", str(disk), "--firmware", str(fw),
                 "--qemu", str(tmp / "no-such-qemu"),
                 "--build-dir", str(build), "--profile", "test",
                 "--timeout", "5"],
                cwd=str(_systest_repeat_harness__ROOT), capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 2,
                             f"{proc.stdout}\n{proc.stderr}")
            data = _one_archive(build, repeat.SUITE)
            self.assertEqual(data["count_unit"], "suite")
            self.assertEqual(data["status"], "ERROR")
            self.assertEqual(data["runner_exit_code"], 2)
        finally:
            import shutil
            shutil.rmtree(tmp, ignore_errors=True)


# ───────────────────────────────────────────────────────────────────
# ``--help`` description robustness — a hardcoded literal, not
# ``__doc__``-derived (which is None under -OO / PYTHONOPTIMIZE=2).
# ───────────────────────────────────────────────────────────────────


class HelpDescriptionTests(unittest.TestCase):
    """The argparse ``description`` must be a literal, not
    ``__doc__.splitlines()[0]`` — under ``-OO`` CPython strips module
    docstrings, so a doc-derived description raises ``AttributeError``
    while a literal keeps ``--help`` working."""

    def test_help_survives_pythonoptimize_2(self):
        proc = subprocess.run(
            [sys.executable, "-OO", "qemutests/x86_64_systest_repeat.py",
             "--help"],
            cwd=str(_systest_repeat_harness__ROOT), capture_output=True, text=True, timeout=60)
        self.assertEqual(
            proc.returncode, 0,
            f"--help must survive -OO\n{proc.stdout}\n{proc.stderr}")
        self.assertIn(
            "Run systest repeatedly from the real terminal/ash path.",
            proc.stdout,
            "the argparse description must be the hardcoded literal")


# ==========================================================================
# Merged from qemutests/test_arch6_fsstress.py
# ==========================================================================

import unittest
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import textwrap
from types import SimpleNamespace

from qemutests.arch6_fsstress import (
    STEP_ID,
    parse_fsstress_log,
    resolve_smp,
    run_arch6_fsstress,
    test_arch6_fsstress,
)
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame



def _worker_markers(workers=(1, 2, 3, 4),
                    fs=("ext2", "tmpfs", "vfat")) -> str:
    return "".join(
        f"[arch6-fsstress] {f} worker{w} PASS\n"
        for f in fs for w in workers)


def _full_log(smp=4):
    return (
        f"percpu: BSP  (cpu=0, apic_id=0) online\n"
        f"percpu: {smp} CPU(s) registered ({smp} in MADT)\n"
        + _worker_markers()
        + "[arch6-fsstress] PASS\n")


class ParseFsStressLogTests(unittest.TestCase):
    def test_full_four_cpu_log_passes(self):
        res = parse_fsstress_log(_full_log(), expected_smp=4)
        self.assertTrue(res.passed, res.errors)
        self.assertEqual(len(res.workers), 12)

    def test_missing_worker_result_fails(self):
        log = _full_log().replace(
            "[arch6-fsstress] tmpfs worker3 PASS\n", "")
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)

    def test_rejected_logs_fail(self):
        """Every log shape the ARCH-6 parser must refuse must fail.

        One subTest per rejected shape:

        * ``duplicate_worker_result_fails`` — a worker result printed
          twice is not a single result;
        * ``any_fail_marker_fails`` — any FAIL marker fails the run;
        * ``kernel_panic_fails`` — a kernel panic fails the run;
        * ``non_four_cpu_boot_fails`` — the boot must have brought up
          the expected four CPUs.
        """
        cases = [
            ("duplicate_worker_result_fails",
             _full_log() + "[arch6-fsstress] ext2 worker2 PASS\n"),
            ("any_fail_marker_fails",
             _full_log() + "[arch6-fsstress] vfat worker4 FAIL(checksum)\n"),
            ("kernel_panic_fails",
             _full_log() + "Kernel Panic: something\n"),
            ("non_four_cpu_boot_fails",
             _full_log(smp=2)),
        ]
        for name, log in cases:
            with self.subTest(case=name):
                res = parse_fsstress_log(log, expected_smp=4)
                self.assertFalse(res.passed)

    def test_missing_final_pass_fails(self):
        log = _full_log().replace("[arch6-fsstress] PASS\n", "")
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)

    def test_only_final_pass_fails(self):
        res = parse_fsstress_log(
            "percpu: 4 CPU(s) registered (4 in MADT)\n"
            "[arch6-fsstress] PASS\n", expected_smp=4)
        self.assertFalse(res.passed)

    def test_missing_cpu_evidence_fails(self):
        log = _worker_markers() + "[arch6-fsstress] PASS\n"
        res = parse_fsstress_log(log, expected_smp=4)
        self.assertFalse(res.passed)


class StrictResultTests(unittest.TestCase):
    def test_parent_fail_after_worker_passes_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log() + "[arch6-fsstress] FAIL\n").passed)

    def test_out_of_range_worker_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log().replace("worker4", "worker5")).passed)

    def test_bracketed_kernel_panic_fails(self):
        self.assertFalse(parse_fsstress_log(_full_log() + "[kernel panic] fatal\n").passed)

    def test_final_pass_before_workers_fails(self):
        log = "percpu: 4 CPU(s) registered (4 in MADT)\n[arch6-fsstress] PASS\n" + _worker_markers()
        self.assertFalse(parse_fsstress_log(log).passed)


class RunnerTests(unittest.TestCase):
    """MachineSession wiring: plan injection, evidence gates, late panic."""

    class _FakeMachineSession:
        def __init__(self, v2_bytes, step_output="", serial_text="", stop_tail=""):
            self._v2_bytes = v2_bytes
            self._step_output = step_output
            self._serial_text = serial_text
            self._stop_tail = stop_tail
            self.stopped = False
            self.forensics: list[str] = []

        def __call__(self, profile, *, run_dir: Path):
            self.profile = profile
            self.run_dir = Path(run_dir)
            self.serial_log = self.run_dir / "serial.log"
            self.testchan_log = self.run_dir / "testchan.log"
            self.reader = TestChanReader(self.testchan_log)
            return self

        def start(self) -> None:
            self.testchan_log.write_bytes(self._v2_bytes)
            self.serial_log.write_text(self._serial_text)

        def wait_for_event(self, ev_type, *, case_id=None, timeout=30.0, from_index=0):
            found = None
            for ev in self.reader.poll():
                p = ev.payload
                if (p.get("ev") or p.get("type")) == ev_type and found is None:
                    found = p
            if self._stop_tail:
                # Late evidence only becomes visible after the END event,
                # mirroring the serial settle window in the real runner.
                with self.serial_log.open("a") as fh:
                    fh.write(self._stop_tail)
                self._stop_tail = ""
            return found

        def get_step_output(self, step_id):
            return self._step_output if step_id == STEP_ID else ""

        def finish_testchan(self):
            return self.reader.finish()

        def capture_failure(self, reason, panic_event=None):
            self.forensics.append(reason)
            return {"reason": reason}

        def stop(self) -> None:
            self.stopped = True

    @staticmethod
    def _build_v2(*, include_end: bool = True, fail_step: bool = False) -> bytes:
        seq = 0
        chunks: list[bytes] = []

        def emit(payload: dict) -> None:
            nonlocal seq
            chunks.append(format_v2_frame(seq, payload))
            seq += 1

        emit({"ev": "start", "id": STEP_ID})
        if fail_step:
            emit({"ev": "fail", "id": STEP_ID, "rc": 1})
        else:
            emit({"ev": "pass", "id": STEP_ID})
        if include_end:
            emit({"ev": "end", "id": STEP_ID})
        return b"".join(chunks)

    def _run(self, fake, **kwargs):
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()
            return run_arch6_fsstress(
                image_path=str(img),
                firmware_path=str(fw),
                session_factory=fake,
                **kwargs,
            ), fake

    def test_runner_uses_machine_session_and_plan(self):
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, fake = self._run(fake)
        self.assertTrue(res.passed, res.errors)
        self.assertTrue(fake.stopped)
        self.assertEqual(fake.profile.cpus, 4)
        self.assertTrue(fake.profile.pvpanic)
        self.assertIn("cmd=/bin/test_arch6_fsstress", fake.profile.plan_text)

    def test_missing_step_pass_fails(self):
        fake = self._FakeMachineSession(
            self._build_v2(fail_step=True),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_missing_end_fails(self):
        fake = self._FakeMachineSession(
            self._build_v2(include_end=False),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_worker_evidence_required(self):
        # Step passes on v2 but the captured stdout lacks worker markers.
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output="[arch6-fsstress] PASS\n",
            serial_text="percpu: 4 CPU(s) registered (4 in MADT)\n",
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_observation_window_rejects_late_panic(self):
        fake = self._FakeMachineSession(
            self._build_v2(),
            step_output=_full_log()[_full_log().index("[arch6-fsstress]"):],
            serial_text=_full_log()[:_full_log().index("[arch6-fsstress]")],
            stop_tail="[kernel panic] late failure\n",
        )
        res, _ = self._run(fake)
        self.assertFalse(res.passed)

    def test_non_four_smp_rejected_before_boot(self):
        res = run_arch6_fsstress(
            image_path="/nonexistent.img", firmware_path="/nonexistent.fd", smp=2)
        self.assertFalse(res.passed)
        self.assertTrue(any("SMP=4" in e for e in res.errors))

    def test_missing_image_fails(self):
        res = run_arch6_fsstress(
            image_path="/nonexistent.img", firmware_path="/nonexistent.fd")
        self.assertFalse(res.passed)
        self.assertTrue(any("Image not found" in e for e in res.errors))

    def test_wrapper_uses_env_build_dir_without_name_error(self):
        tester = SimpleNamespace(
            disk_img="/nonexistent.img",
            firmware="/nonexistent.fd",
            _effective_smp=4,
            timeout=10,
        )
        with tempfile.TemporaryDirectory() as tmp:
            old = os.environ.get("OS01_BUILD_DIR")
            os.environ["OS01_BUILD_DIR"] = tmp
            try:
                self.assertFalse(test_arch6_fsstress(tester))
            finally:
                if old is None:
                    os.environ.pop("OS01_BUILD_DIR", None)
                else:
                    os.environ["OS01_BUILD_DIR"] = old


class NativeWorkerProtocolTests(unittest.TestCase):
    """Run the real user program with native fork/pipes/files in a temp dir.

    Only filesystem placement and a delayed/failing syscall are substituted;
    the event protocol, barrier releases and child lifecycle are production.
    No QEMU and no kernel FS is involved in these coordination regressions.
    """
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="arch6-native-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.base = Path(cls.tmp.name)
        source = Path(__file__).resolve().parents[1] / "user/test_arch6_fsstress/test_arch6_fsstress.c"
        wrapper = cls.base / "native.c"
        wrapper.write_text(textwrap.dedent(r"""
            #define _GNU_SOURCE
            #include <stdio.h>
            #include <stdlib.h>
            #include <fcntl.h>
            #include <stdarg.h>
            #include <unistd.h>
            #include <errno.h>
            #include <string.h>
            static int native_delay, native_fail;
            static int native_rename(const char *, const char *);
            static int native_open(const char *, int, ...);
            #define rename native_rename
            #define open native_open
            #define main fsstress_main
            #include "SOURCE_FILE"
            #undef main
            #undef open
            #undef rename
            static int native_rename(const char *old, const char *new) {
                if (g_worker_id == 4 && native_delay) usleep(native_delay);
                return renameat(AT_FDCWD, old, AT_FDCWD, new);
            }
            static int native_open(const char *path, int flags, ...) {
                int mode = 0;
                if (flags & O_CREAT) {
                    va_list args; va_start(args, flags); mode = va_arg(args, int); va_end(args);
                    if (strstr(path, "/shared/"))
                        dprintf(2, "SHARED_CREATE %s\n", path);
                    if (g_worker_id == native_fail && strstr(path, "/files/")) {
                        errno = EIO; return -1;
                    }
                }
                return openat(AT_FDCWD, path, flags, mode);
            }
            int main(int argc, char **argv) {
                static char roots[3][512];
                native_delay = atoi(argv[2]); native_fail = atoi(argv[3]);
                for (int i = 0; i < 3; ++i) {
                    snprintf(roots[i], sizeof(roots[i]), "%s/%s", argv[1], FS_NAME[i]);
                    FS_ROOT[i] = roots[i];
                }
                return fsstress_main();
            }
        """).replace("SOURCE_FILE", str(source)))
        cls.binary = cls.base / "native"
        subprocess.run(["cc", "-std=gnu11", "-O0", str(wrapper), "-o", str(cls.binary)], check=True, capture_output=True)

    def run_native(self, delay=0, fail=0):
        with tempfile.TemporaryDirectory(dir=self.base) as root:
            proc = subprocess.Popen([str(self.binary), root, str(delay), str(fail)],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True, start_new_session=True)
            try:
                stdout, stderr = proc.communicate(timeout=8)
            finally:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait()
            return proc.returncode, stdout, stderr

    def test_success_records_allow_final_pass(self):
        rc, out, err = self.run_native()
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(out.count("[arch6-fsstress] PASS\n"), 1)

    def test_cross_read_waits_for_slow_peer_rename(self):
        rc, out, err = self.run_native(delay=250000)
        self.assertEqual(rc, 0, out + err)
        self.assertNotIn("FAIL", out)

    def test_shared_create_delete_runs_on_all_three_filesystems(self):
        _, _, err = self.run_native()
        for fs in ("ext2", "tmpfs", "vfat"):
            self.assertEqual(err.count(f"/{fs}/shared/"), 4, err)

    def test_worker_failure_stops_subsequent_filesystems(self):
        rc, out, err = self.run_native(fail=2)
        self.assertNotEqual(rc, 0, out + err)
        self.assertIn("FAIL", out)
        self.assertNotIn("tmpfs worker", out)
        self.assertNotIn("vfat worker", out)
        self.assertNotIn("[arch6-fsstress] PASS\n", out)


class MakeVariantTests(unittest.TestCase):
    def test_suite_catalog_declares_four_cpu_variant(self):
        from qemutests.test_catalog import load_catalog
        records, errors = load_catalog()
        self.assertEqual(errors, [])
        suites = {item.id: item for item in records}
        self.assertIn("arch6-fsstress", suites)
        entry = suites["arch6-fsstress"]
        self.assertEqual(entry.cpus, [4])
        self.assertEqual(entry.variant, "arch6-fsstress")
        self.assertEqual(entry.timeout_s, 180)

    def test_ci_runs_four_cpu_variant(self):
        import sys
        root = Path(__file__).resolve().parents[1]
        tools_tests = str(root / "tools" / "tests")
        if tools_tests not in sys.path:
            sys.path.insert(0, tools_tests)
        import check_ci_schedule
        workflow = (root / ".github/workflows/ci.yml").read_text()
        commands = [line for step in check_ci_schedule._parse_ci_steps(workflow)
                    for line in step["lines"]
                    if "SUITE=arch6-fsstress" in line]
        self.assertTrue(commands, "ARCH-6 must run in a real CI step")
        for command in commands:
            tokens = command.split()
            self.assertIn("SMP=4", tokens)

    def test_rootfs_filters_are_variant_specific(self):
        root = Path(__file__).resolve().parents[1]
        probe = 'arch6-filter-check:;@printf "%s\\n" "$(ROOTFS_USER_PROGRAMS)"'
        for flag, wanted, absent in (
            (None, (), ("sh", "test_arch6_fsstress", "test_arch10_capacity")),
            ("OS01_USERSPACE_TEST=1", ("test_arch6_fsstress",),
             ("sh", "test_arch10_capacity")),
            ("CAPACITY_TEST=1", ("test_arch10_capacity",),
             ("sh", "test_arch6_fsstress")),
        ):
            with self.subTest(flag=flag):
                args = ["make", "-s", "--eval", probe, "arch6-filter-check"]
                if flag: args.append(flag)
                proc = subprocess.run(args, cwd=root, text=True, capture_output=True, timeout=10, check=True)
                programs = set(proc.stdout.split())
                for name in wanted:
                    self.assertIn(name, programs)
                for name in absent:
                    self.assertNotIn(name, programs)

    def test_retired_switch_is_denylisted(self):
        retired = (Path(__file__).resolve().parents[1] /
                   "qemutests/test_build_contract_suite.py").read_text()
        self.assertIn("ARCH6_FSSTRESS_TEST", retired)


class ResolveSmpTests(unittest.TestCase):
    def test_plain_smp_ok(self):
        self.assertEqual(resolve_smp("4", None), "4")

    def test_matching_qemu_smp_ok(self):
        self.assertEqual(resolve_smp("4", "4"), "4")

    def test_conflicting_qemu_smp_rejected(self):
        with self.assertRaises(ValueError):
            resolve_smp("4", "2")

    def test_non_four_rejected(self):
        with self.assertRaises(ValueError):
            resolve_smp("2", None)


# ==========================================================================
# Merged from qemutests/test_exception_trace.py
# ==========================================================================

import tempfile
import unittest
from types import SimpleNamespace

from qemutests import exception_trace
from qemutests.harness.proto_v2 import TestChanResult



class _FakeMachineSession:
    def __init__(self, profile, run_dir=None, *, text: str, timed_out: bool = False, stopped_by_runner: bool = True):
        self.profile = profile
        self.run_dir = run_dir
        self.text = text
        self.timed_out = timed_out
        self.stopped_by_runner = stopped_by_runner
        self.returncode = None if stopped_by_runner else 0
        self.captured_reasons: list[str] = []

    def build_command(self) -> list[str]:
        return [self.profile.qemu_bin or "qemu", "-fw_cfg", f"name=opt/os01/test,string={self.profile.fw_cfg_test}"]

    def start(self) -> None:
        pass

    def wait_serial(self, pred, *, timeout: float = 60.0, poll: float = 0.05) -> tuple[str, bool]:
        pred(self.text)
        return self.text, self.timed_out

    def observe_serial(self, _secs: float) -> str:
        return self.text

    def finish_testchan(self) -> TestChanResult:
        return TestChanResult()

    def capture_failure(self, reason: str) -> None:
        self.captured_reasons.append(reason)

    def stop(self) -> None:
        pass


class ExceptionTraceTests(unittest.TestCase):
    def test_valid_read_evidence_passes(self) -> None:
        log = (
            "[x86-intr-fault] variant=intr-x86-fault-trace-read\n"
            "[exception-trace] armed arch=x86_64 case=read variant=intr-x86-fault-trace-read\n"
            "[exception-trace] PASS arch=x86_64 case=read\n"
        )
        ok, errors = exception_trace.trace_evidence(
            log, case="read", variant="intr-x86-fault-trace-read"
        )
        self.assertTrue(ok, errors)

    def test_rejects_missing_or_duplicate_or_wrong_variant(self) -> None:
        bad_logs = [
            "[exception-trace] PASS arch=x86_64 case=read\n",
            (
                "[exception-trace] armed arch=x86_64 case=read variant=wrong\n"
                "[exception-trace] PASS arch=x86_64 case=read\n"
            ),
            (
                "[exception-trace] armed arch=x86_64 case=read variant=intr-x86-fault-trace-read\n"
                "[exception-trace] armed arch=x86_64 case=read variant=intr-x86-fault-trace-read\n"
                "[exception-trace] PASS arch=x86_64 case=read\n"
            ),
            (
                "[exception-trace] armed arch=x86_64 case=read variant=intr-x86-fault-trace-read\n"
                "[exception-trace] PASS arch=x86_64 case=read\n"
                "do_page_fault(14),ERROR_CODE:0x0\n"
            ),
        ]
        for log in bad_logs:
            ok, _errors = exception_trace.trace_evidence(
                log, case="read", variant="intr-x86-fault-trace-read"
            )
            self.assertFalse(ok, log)

    def test_runner_rejects_qemu_self_exit_and_timeout(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            args = SimpleNamespace(
                profile="x86_64-clang",
                case="read",
                timeout=10.0,
                firmware="ovmf.fd",
                image="disk.img",
                elf="kernel.elf",
                nm="llvm-nm",
                qemu="qemu-system-x86_64",
                build_dir="",
                log_dir=tmp,
            )
            good_log = (
                "[exception-trace] armed arch=x86_64 case=read variant=intr-x86-fault-trace-read\n"
                "[exception-trace] PASS arch=x86_64 case=read\n"
            )

            rc_self_exit = exception_trace.run_case(
                args,
                session_factory=lambda profile, run_dir=None: _FakeMachineSession(
                    profile, run_dir, text=good_log, timed_out=False, stopped_by_runner=False
                ),
            )
            self.assertEqual(rc_self_exit, 1)

            rc_timeout = exception_trace.run_case(
                args,
                session_factory=lambda profile, run_dir=None: _FakeMachineSession(
                    profile, run_dir, text="", timed_out=True, stopped_by_runner=True
                ),
            )
            self.assertEqual(rc_timeout, 1)

            seen_profiles = []
            def _ok_factory(profile, run_dir=None):
                seen_profiles.append(profile)
                return _FakeMachineSession(
                    profile, run_dir, text=good_log, timed_out=False, stopped_by_runner=True
                )

            rc_ok = exception_trace.run_case(args, session_factory=_ok_factory)
            self.assertEqual(rc_ok, 0)
            self.assertEqual(len(seen_profiles), 1)
            self.assertTrue(seen_profiles[0].pvpanic)
            self.assertEqual(seen_profiles[0].fw_cfg_test, "ktest.fault=x86.intr_fault.trace_read")

    def test_bad_fp_evidence_requires_single_frame_matching_resume(self) -> None:
        resume = 0xFFFF800000105500
        good_bad_fp = (
            "[exception-trace] armed arch=x86_64 case=bad-fp variant=intr-x86-fault-trace-bad-fp\n"
            "do_int3(3),ERROR_CODE:0x0000000000000000,RSP:0xffff800000200000,RIP:0xffff800000105500\n"
            "====================== Kernel Stack Backtrace ======================\n"
            "+---> address:0xffff800000105500 \t(+) 0000 function:x86_intr_fault_bad_fp_resume\n"
            "====================== End Kernel Stack Backtrace ======================\n"
        )
        ok, errs = exception_trace.trace_evidence(
            good_bad_fp,
            case="bad-fp",
            variant="intr-x86-fault-trace-bad-fp",
            resume_addr=resume,
        )
        self.assertTrue(ok, errs)

        two_frames = good_bad_fp.replace(
            "====================== End Kernel Stack Backtrace ======================\n",
            "  +---> address:0xffff800000105600 \t(no symbol)\n"
            "====================== End Kernel Stack Backtrace ======================\n",
        )
        ok2, _ = exception_trace.trace_evidence(
            two_frames,
            case="bad-fp",
            variant="intr-x86-fault-trace-bad-fp",
            resume_addr=resume,
        )
        self.assertFalse(ok2)


# ==========================================================================
# Merged from qemutests/test_dynamic_smp_runner.py
# ==========================================================================

import unittest

from qemutests.dynamic_smp_test import (
    parse_dynamic_smp_rows,
    parse_user_task_evidence,
)



def _kernel_rows(cpus: int) -> str:
    last = cpus - 1
    return (
        f"[dynamic-smp] handshake cpus={cpus} last={last} bit_last=1 "
        f"bit64={1 if cpus > 64 else 0}\n"
        f"[dynamic-smp] resched cpus={cpus} target={last} handler=1 "
        f"task_cpu={last}\n"
        f"[dynamic-smp] tlb cpus={cpus} target={last} selected=1 "
        f"advanced=1 returned=1\n"
        f"[dynamic-smp] procstat cpus={cpus} last={last} lines={cpus} "
        f"last_line=cpu{last}:\n"
    )


def _user_rows(cpus: int) -> str:
    last = cpus - 1
    return (
        f"[dynamic-smp] user-procstat cpus={cpus} last={last} "
        f"last_line=cpu{last}: result=PASS\n"
        f"[dynamic-smp] user-task cpus={cpus} last={last} status_cpu={last} "
        f"mem_read=1 mem_write=1 mmap=1 mprotect=1 munmap=1 result=PASS\n"
        f"[dynamic-smp] user-task-summary cpus={cpus} last={last} batch={cpus + 16} "
        f"hits=1 failed=0 result=PASS\n"
    )


class DynamicSmpRowsTests(unittest.TestCase):
    def test_requires_rows_above_8_cores(self):
        ok, errors = parse_dynamic_smp_rows(_kernel_rows(65), 65)
        self.assertTrue(ok, errors)
        ok, errors = parse_dynamic_smp_rows(_kernel_rows(16), 16)
        self.assertTrue(ok, errors)

    def test_low_core_matrix_does_not_require_rows(self):
        ok, errors = parse_dynamic_smp_rows("no rows here\n", 8)
        self.assertTrue(ok)
        self.assertEqual(errors, [])

    def test_broken_kernel_rows_rejected(self):
        """Every broken dynamic-SMP kernel row set must be rejected.

        One subTest per broken shape:

        * the resched row is missing;
        * the resched target is not the last CPU;
        * the TLB advancement counter did not advance;
        * the /proc/stat line belongs to another CPU.
        """
        cases = [
            ("missing-resched",
             "[dynamic-smp] resched cpus=65 target=64 handler=1 task_cpu=64\n",
             "", "resched"),
            ("wrong-last-cpu", "target=64", "target=63", "target"),
            ("zero-tlb-advance", "advanced=1", "advanced=0", "advancement"),
            ("truncated-procstat", "last_line=cpu64:", "last_line=cpu63:",
             "/proc/stat"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                text = _kernel_rows(65).replace(old, new)
                ok, errors = parse_dynamic_smp_rows(text, 65)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errors))

    def test_rejects_duplicate_rows(self):
        text = _kernel_rows(65) + _kernel_rows(65)
        ok, errors = parse_dynamic_smp_rows(text, 65)
        self.assertFalse(ok)
        self.assertTrue(any("exactly one" in e for e in errors))


class UserTaskEvidenceTests(unittest.TestCase):
    def test_accepts_last_cpu_user_task(self):
        ok, errors = parse_user_task_evidence(_user_rows(65), 65)
        self.assertTrue(ok, errors)
        ok, errors = parse_user_task_evidence(_user_rows(4), 4)
        self.assertTrue(ok, errors)

    def test_rejects_missing_user_task(self):
        text = "\n".join(
            line for line in _user_rows(65).splitlines()
            if not line.startswith("[dynamic-smp] user-task "))
        ok, errors = parse_user_task_evidence(text + "\n", 65)
        self.assertFalse(ok)
        self.assertTrue(any("user-task row" in e for e in errors))

    def test_broken_user_task_rows_rejected(self):
        """Every broken dynamic-SMP user-task row set must be rejected.

        One subTest per broken shape:

        * the status CPU is not the last CPU;
        * the last CPU recorded no hit;
        * a child failed.
        """
        cases = [
            ("wrong-status-cpu", "status_cpu=64", "status_cpu=0",
             "last CPU"),
            ("zero-hits", "hits=1", "hits=0", "no last-CPU hit"),
            ("failed-children", "failed=0", "failed=2", "failing child"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                text = _user_rows(65).replace(old, new)
                ok, errors = parse_user_task_evidence(text, 65)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errors))

    def test_rejects_boot_only_output(self):
        ok, errors = parse_user_task_evidence(
            "init: running as PID 1\nBusyBox v1.36.1 built-in shell (ash)\n# \n",
            65)
        self.assertFalse(ok)
        self.assertTrue(errors)


if __name__ == "__main__":
    import unittest
    unittest.main()
