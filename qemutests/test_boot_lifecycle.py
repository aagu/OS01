#!/usr/bin/env python3
"""Contract tests for the BOOT-1 x86 boot-lifecycle fault matrix.

Three test families (BOOT-1 plan Task 3):

1. Parser behaviour — synthetic serial streams drive the PURE
   ``check_evidence``: every positive shape (normal 1/2/4/8, delay,
   no-online, no-scheduler) and every negative shape the plan names
   (missing / duplicate / wrong-CPU / truncated markers, wrong case,
   post-fatal continuation, PID 1 after fatal, unrelated panic,
   complete-before-ready, wrong counts).

2. Process boundary — a FakeSession proves the runner: stops QEMU
   itself (a self-exit is weak evidence), observes >= 1 s after a
   fatal, never turns a timeout into a PASS, and archives the raw
   output plus the result record.

3. Build contract — static scans of the make wiring (selector
   validation, variant slugs, suite dispatch, CI budget, catalog
   registration) plus REAL parse-time make rejections (invalid
   selector, aarch64 refusal, combination refusals) that fire before
   any toolchain validation, so this module stays runnable in the
   zero-environment harness gate.
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_boot_lifecycle",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import boot_lifecycle as bl  # noqa: E402
from qemutests import kernel_build_probe as kbp  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


# ── Synthetic stream helpers ────────────────────────────────────────

def ap_boot_line(cpu: int) -> str:
    return f"[boot-1] ready cpu={cpu} online=1 ipi_ready=1 scheduler_ok=1"


def complete_line(cpus: int) -> str:
    return f"[boot-1] complete discovered={cpus} ready={cpus}"


def fatal_line(cpu: int, stage: str) -> str:
    return f"[boot-1] FATAL cpu={cpu} stage={stage}"


def boot3_line(stage: str, cpu: int = 1, rc: int = -110) -> str:
    """The unified Fail-Closed stop line (kernel/core/boot_failure.c)."""
    return (f"[boot-3] FATAL stage=smp component={stage} "
            f"rc={rc} phase=-1 cpu={cpu}")


def variant_line(case: str) -> str:
    return f"[boot-1] variant=boot-lifecycle-{case}"


BOOT_NOISE = [
    "percpu: 2 CPU(s) registered (2 in MADT)",
    "SMP: AP 1 (APIC ID 1) booted successfully",
    "subsys: percpu lapic-timer-start cpu=0 ... ok",
    "subsys: percpu lapic-timer-start cpu=1 ... ok",
]

PID1_BLOCK = [
    "",
    "+--------------------------------+",
    "|  OS01 Init v1.0 (PID 1)        |",
    "+--------------------------------+",
    "",
    "init: running as PID 1",
    "init: phase SYSINIT",
    "init: entering supervision loop",
    "",
    "BusyBox v1.36.1 built-in shell (ash)",
    "# ",
]

# The old kpanic rendering of the fatal path is GONE with the unified
# Fail-Closed policy: a kernel panic line is never acceptable evidence.
BOOT1_PANIC = "kernel panic - not syncing: BOOT-1: AP boot failed, cpu=1 stage=online"


def normal_stream(cpus: int, *, with_pid1: bool = True,
                  with_ready: bool = True, complete: bool = True) -> str:
    lines = list(BOOT_NOISE)
    if with_ready:
        lines += [ap_boot_line(c) for c in range(1, cpus)]
    if complete:
        lines.append(complete_line(cpus))
    if with_pid1:
        lines += PID1_BLOCK
    return "\n".join(lines) + "\n"


class CheckEvidenceNormal(unittest.TestCase):
    """normal: production ready/complete markers, PID 1, prompt."""

    def test_normal_single_cpu_passes(self) -> None:
        ok, errs = bl.check_evidence(normal_stream(1), "normal", 1)
        self.assertTrue(ok, errs)
        self.assertEqual(errs, [])

    def test_normal_multi_cpu_passes(self) -> None:
        for cpus in (2, 4, 8):
            with self.subTest(cpus=cpus):
                ok, errs = bl.check_evidence(normal_stream(cpus), "normal", cpus)
                self.assertTrue(ok, errs)

    def test_missing_ready_line_fails(self) -> None:
        text = normal_stream(2).replace(ap_boot_line(1), "")
        ok, errs = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_duplicate_ready_line_fails(self) -> None:
        text = normal_stream(2) + ap_boot_line(1) + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_wrong_ready_cpu_fails(self) -> None:
        # cpus=2: a ready cpu=2 line is beyond the live set.
        text = normal_stream(2) + ap_boot_line(2) + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_ready_out_of_boot_order_fails(self) -> None:
        text = normal_stream(4).replace(ap_boot_line(1) + "\n", "")
        text = text.replace(complete_line(4),
                            ap_boot_line(1) + "\n" + complete_line(4))
        ok, _ = bl.check_evidence(text, "normal", 4)
        self.assertFalse(ok)

    def test_truncated_ready_marker_fails(self) -> None:
        text = normal_stream(2).replace(
            ap_boot_line(1),
            ap_boot_line(1)[: -len("scheduler_ok=1")])
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_missing_complete_fails(self) -> None:
        text = normal_stream(2, complete=False)
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_duplicate_complete_fails(self) -> None:
        text = normal_stream(2) + complete_line(2) + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_complete_before_ready_fails(self) -> None:
        text = (complete_line(2) + "\n" + ap_boot_line(1) + "\n"
                + PID1_BLOCK_JOINED())
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_wrong_complete_counts_fail(self) -> None:
        for line in ("[boot-1] complete discovered=3 ready=2",
                     "[boot-1] complete discovered=2 ready=1"):
            with self.subTest(line=line):
                text = normal_stream(2).replace(complete_line(2), line)
                ok, _ = bl.check_evidence(text, "normal", 2)
                self.assertFalse(ok)

    def test_missing_pid1_fails(self) -> None:
        text = normal_stream(2, with_pid1=False)
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_unrelated_panic_fails(self) -> None:
        text = normal_stream(2) + "kernel panic - not syncing: VFS\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_boot1_fatal_marker_in_normal_fails(self) -> None:
        text = normal_stream(2) + fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_variant_identity_in_normal_fails(self) -> None:
        text = (variant_line("delay-online") + "\n" + normal_stream(2))
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_delay_marker_in_normal_fails(self) -> None:
        text = ("[boot-1] delay cpu=1 spins=100000\n" + normal_stream(2))
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bl.check_evidence(normal_stream(2), "no-such-case", 2)


def PID1_BLOCK_JOINED() -> str:
    return "\n".join(PID1_BLOCK)


class CheckEvidenceDelay(unittest.TestCase):
    """delay-online: identity + delay record + full normal evidence."""

    def _stream(self, cpus: int = 2) -> str:
        return (variant_line("delay-online") + "\n"
                + "[boot-1] delay cpu=1 spins=100000\n"
                + normal_stream(cpus))

    def test_delay_passes(self) -> None:
        for cpus in (2, 4):
            with self.subTest(cpus=cpus):
                ok, errs = bl.check_evidence(self._stream(cpus), "delay-online", cpus)
                self.assertTrue(ok, errs)

    def test_missing_variant_fails(self) -> None:
        text = self._stream().replace(variant_line("delay-online") + "\n", "")
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_missing_delay_record_fails(self) -> None:
        text = self._stream().replace(
            "[boot-1] delay cpu=1 spins=100000\n", "")
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_duplicate_delay_record_fails(self) -> None:
        text = self._stream() + "[boot-1] delay cpu=1 spins=100000\n"
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_wrong_spins_fails(self) -> None:
        text = self._stream().replace("spins=100000", "spins=99")
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_delay_with_fatal_fails(self) -> None:
        text = self._stream() + fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_wrong_variant_case_fails(self) -> None:
        text = self._stream().replace(
            variant_line("delay-online"), variant_line("no-online"))
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)


class CheckEvidenceFatal(unittest.TestCase):
    """no-online / no-scheduler: unique FATAL, no continuation."""

    def _stream(self, case: str, stage: str) -> str:
        return "\n".join([
            variant_line(case),
            *BOOT_NOISE,
            fatal_line(1, stage),
            boot3_line(stage),
        ]) + "\n"

    def test_fatal_cases_pass(self) -> None:
        ok, errs = bl.check_evidence(self._stream("no-online", "online"),
                                     "no-online", 2)
        self.assertTrue(ok, errs)
        ok, errs = bl.check_evidence(self._stream("no-scheduler", "scheduler"),
                                     "no-scheduler", 2)
        self.assertTrue(ok, errs)

    def test_every_stage_is_accepted_evidence(self) -> None:
        # The unified enum: prepare / activate / online / scheduler /
        # invariant must all be parseable FATAL evidence.  The runner
        # maps a CASE to exactly one stage (no-online→online,
        # no-scheduler→scheduler), so the non-runner stages are judged
        # at the regex level and the runner stages end-to-end.
        for stage, rc in (("prepare", -12), ("activate", -19),
                          ("online", -110), ("scheduler", -110),
                          ("invariant", -5)):
            with self.subTest(stage=stage):
                line = fatal_line(1, stage)
                self.assertRegex(line + "\n",
                                 re.compile("^" + bl._FATAL_TEXT + "$",
                                            re.MULTILINE))
                b3 = boot3_line(stage, rc=rc)
                self.assertRegex(b3 + "\n",
                                 re.compile("^" + bl._BOOT3_TEXT + "$",
                                            re.MULTILINE))
                if stage == "online" or stage == "scheduler":
                    text = "\n".join([
                        variant_line("no-online" if stage == "online"
                                     else "no-scheduler"),
                        *BOOT_NOISE,
                        line,
                        b3,
                    ]) + "\n"
                    ok, errs = bl.check_evidence(text, "no-online" if
                                                 stage == "online"
                                                 else "no-scheduler", 2)
                    self.assertTrue(ok, errs)

    def test_missing_boot3_stop_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            boot3_line("online") + "\n", "")
        ok, errs = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)
        self.assertTrue(any("boot-3" in e for e in errs))

    def test_wrong_boot3_component_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            boot3_line("online"), boot3_line("scheduler"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_wrong_boot3_cpu_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            boot3_line("online"), boot3_line("online", cpu=2))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_boot3_before_fatal_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            fatal_line(1, "online") + "\n" + boot3_line("online"),
            boot3_line("online") + "\n" + fatal_line(1, "online"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_broken_fatal_case_evidence_fails(self) -> None:
        """Every broken fatal-case evidence must be rejected.

        One subTest per broken shape:

        * the old fatal rendering is no longer allowed ANYWHERE: the
          unified path stops via boot_failure_stop without a panic;
        * a shell prompt follows the fatal;
        * the no-scheduler case is judged with the no-online expectation;
        * another panic follows the fatal.
        """
        cases = [
            ("kpanic-line-in-fatal-case", "no-online", "online", "no-online",
             BOOT1_PANIC + "\n"),
            ("shell-prompt-after-fatal", "no-online", "online", "no-online",
             "# \n"),
            ("wrong-case-evidence", "no-scheduler", "scheduler", "no-online",
             ""),
            ("other-panic-in-fatal-case", "no-online", "online", "no-online",
             "kernel panic: VFS bad\n"),
        ]
        for name, stream_case, stage, judged_case, suffix in cases:
            with self.subTest(case=name):
                text = self._stream(stream_case, stage) + suffix
                ok, _ = bl.check_evidence(text, judged_case, 2)
                self.assertFalse(ok)

    def test_missing_fatal_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            fatal_line(1, "online") + "\n", "")
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_duplicate_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_wrong_fatal_cpu_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            fatal_line(1, "online"), fatal_line(2, "online"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_wrong_fatal_stage_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            fatal_line(1, "online"), fatal_line(1, "scheduler"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_truncated_fatal_marker_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            fatal_line(1, "online"), fatal_line(1, "online")[: -2])
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_ready_after_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + ap_boot_line(1) + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_second_cpu_started_after_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + ap_boot_line(2) + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_complete_after_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + complete_line(2) + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_pid1_after_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + "\n".join(PID1_BLOCK) + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)


# ── Process-boundary tests (FakeSession) ────────────────────────────





_ELF_MARKERS = {
    "normal": b"OS01 kernel",
    "delay-online": b"[boot-1] variant=boot-lifecycle-delay-online",
    "no-online": b"[boot-1] variant=boot-lifecycle-no-online",
    "no-scheduler": b"[boot-1] variant=boot-lifecycle-no-scheduler",
}




class RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """The runner owns the stop, observes >= 1 s after a fatal, and
    archives raw output + result; weak evidence never passes.

    The shared contract lives in RunCaseProcessBoundaryMixin; this class
    supplies the BOOT-1 cases, streams and ELF markers, plus the two
    fields BOOT-1 records and the other runners do not.
    """

    RUNNER = bl
    ELF_MARKERS = _ELF_MARKERS
    TMP_PREFIX = "boot1-test-"
    FATAL_CASE = "no-online"
    FATAL_CPUS = 2

    def normal_case_stream(self, cpus: int) -> str:
        return normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return self._fatal_stream("no-online", "online")

    def _fatal_stream(self, case: str, stage: str) -> str:
        return "\n".join([variant_line(case), *BOOT_NOISE,
                          fatal_line(1, stage), boot3_line(stage)]) + "\n"

    # ── BOOT-1 records two fields the shared contract does not require ──
    def assert_normal_archived(self, session, args) -> None:
        metadata = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(metadata["result"], "PASS")

    def assert_self_exit_rejected(self, session) -> None:
        self.assertFalse(session.stopped_by_runner)

    def assert_fatal_archived(self, session, args, metadata) -> None:
        self.assertTrue((Path(args.log_dir) / "stderr.log").is_file())
        self.assertEqual(metadata["cpus"], 2)



# ── Build contract ──────────────────────────────────────────────────

def _read(catalog_rel: str) -> str:
    """读生成的目录元数据（不是生产源码）。"""
    return (_ROOT / catalog_rel).read_text()


# 注入宏：正常构建一个都不许有，注入构建必须正好带一个。
INJECTION_MACROS = (
    "X86_SMP_BOOT_TEST_DELAY_ONLINE",
    "X86_SMP_BOOT_TEST_NO_ONLINE",
    "X86_SMP_BOOT_TEST_NO_SCHEDULER",
)

# 注入构建留在产物里的标记（正常构建一个都不许有）。
INJECTION_MARKERS = (
    b"[boot-1] variant=",
    b"[boot-1] delay cpu=1 spins=100000",
    b"boot-lifecycle-delay-online",
    b"boot-lifecycle-no-online",
    b"boot-lifecycle-no-scheduler",
)

# 与 BOOT-1 变体互斥的构建开关。
EXCLUSIVE_VARS = (
    "KERNEL_SELFTEST",
    "OS01_SYSTEST",
    "OS01_NETTEST",
    "KERNEL_CANARY_SELFTEST",
    "KERNEL_TEST_FORCE_NO_RNDRRS",
    "FB_RESOLUTION_TEST",
    "CAPACITY_TEST",
    "ARCH6_FSSTRESS_TEST",
)


def _root_make(*flags, target="print-run-paths", profile="x86_64-clang"):
    """对根 make 做 -n 干跑（不执行任何构建动作）。"""
    return subprocess.run(
        ["make", "-n", "--no-print-directory", f"PROFILE={profile}",
         *flags, target],
        cwd=_ROOT, capture_output=True, text=True, timeout=300)


def _extra_cflags(proc) -> set:
    """干跑输出里子 make 收到的 KERNEL_EXTRA_CFLAGS 集合。"""
    return {match.group(1)
            for match in re.finditer(r'KERNEL_EXTRA_CFLAGS="([^"]*)"',
                                     proc.stdout)}


def _make_var(name: str, *flags, profile="x86_64-clang") -> str:
    """求值根 make 的某个变量（只打印，不构建）。"""
    proc = subprocess.run(
        ["make", "--no-print-directory", f"PROFILE={profile}",
         "--eval", "print-%: ; @echo $($*)", f"print-{name}", *flags],
        cwd=_ROOT, capture_output=True, text=True, timeout=300)
    return proc.stdout.strip()


class BuildContractStatic(unittest.TestCase):
    """构建接线：由**求值后的构建**证明，而不是读构建脚本文本。

    * 选择器合法性与互斥 → 真的跑一次 make（干跑），看它接受还是拒绝；
    * 宏的下传 → 干跑输出里子 make 实际收到的 KERNEL_EXTRA_CFLAGS；
    * 变体名 → 干跑输出的镜像路径；
    * 注入隔离 → 同一份构建旗标下的**差分编译**（正常构建 vs 注入构建）；
    * CI 排期 → 工作流 YAML 的结构化解析。
    """

    def test_project_mk_validates_selector(self) -> None:
        """选择器必须被校验：只接受那四个取值，且宏真的下传。"""
        for case in ("none", "delay-online", "no-online", "no-scheduler"):
            with self.subTest(case=case):
                proc = _root_make(f"X86_SMP_BOOT_TEST={case}")
                self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        # 非法取值必须在解析期被拒绝。
        bad = _root_make("X86_SMP_BOOT_TEST=bogus")
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", bad.stderr)
        # 宏必须经由 KERNEL_EXTRA_CFLAGS 这条受控子 make 通道下传。
        flags = _extra_cflags(_root_make("X86_SMP_BOOT_TEST=delay-online",
                                         target="kernel.bin"))
        self.assertTrue(flags, "干跑必须显示子 make 收到的 KERNEL_EXTRA_CFLAGS")
        self.assertTrue(any("-DX86_SMP_BOOT_TEST_DELAY_ONLINE=1" in f
                            for f in flags), flags)
        # 正常构建一个注入宏都不许有。
        normal = _extra_cflags(_root_make(target="kernel.bin"))
        for macro in INJECTION_MACROS:
            self.assertFalse(any(macro in f for f in normal), macro)

    def test_project_mk_combination_rejections(self) -> None:
        """每一个互斥组合都必须在解析期被拒绝。"""
        for var in EXCLUSIVE_VARS:
            with self.subTest(var=var):
                proc = _root_make("X86_SMP_BOOT_TEST=delay-online",
                                  f"{var}=1")
                self.assertNotEqual(proc.returncode, 0, var)
                self.assertIn("cannot be combined", proc.stderr)

    def test_image_variant_slug(self) -> None:
        """镜像变体名必须真的出现在产物路径里。"""
        proc = _root_make("X86_SMP_BOOT_TEST=delay-online")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("boot-lifecycle-delay-online", proc.stdout)

    def test_x86_profile_kernel_variant_slug(self) -> None:
        """profile 必须从**生效的宏**推导变体名。"""
        proc = _root_make("X86_SMP_BOOT_TEST=no-online")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("boot-lifecycle-no-online", proc.stdout)
        # 直接用 KERNEL_EXTRA_CFLAGS 选择也必须解析出同一个变体。
        proc = _root_make(
            "KERNEL_EXTRA_CFLAGS=-DX86_SMP_BOOT_TEST_NO_ONLINE=1")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("boot-lifecycle-no-online", proc.stdout)

    def test_aarch64_profile_rejects_selector(self) -> None:
        """aarch64 profile 必须拒绝 x86-only 的选择器。"""
        proc = _root_make("X86_SMP_BOOT_TEST=delay-online",
                          profile="aarch64-clang")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", proc.stderr)
        self.assertIn("x86-only", proc.stderr)

    def _compile_smp(self, extra=()):
        """用生产旗标编译 x86 的 smp.c，返回目标文件（或 None）。"""
        out_dir = Path(tempfile.mkdtemp(prefix="boot1-probe-"))
        unit_rel = "kernel/arch/x86_64/smp/smp.c"
        obj = kbp.compile_probe("x86_64-clang", unit_rel, out_dir,
                                extra_flags=extra)
        if obj is None:
            # 没有构建好的 sysroot 时改用 libc 的规范头文件树：内核读
            # 的本来就是同一份 libc 头文件。
            obj = kbp.compile_probe(
                "x86_64-clang", unit_rel, out_dir, extra_flags=extra,
                replace=((f"{_ROOT}/build/x86_64-clang/sysroot/usr/include",
                          f"{_ROOT}/libc/include"),))
        return obj

    def test_normal_kernel_has_no_injection_compiled_in(self) -> None:
        """正常构建不得带任何注入；注入构建必须带上。

        差分编译探针：同一份生产旗标，只换注入宏，产物里必须出现对应
        的标记串——这比在源码里找宏名强得多（它证明标记真的进了产物）。
        """
        normal = self._compile_smp()
        if normal is None:
            self.skipTest("x86 内核编译探针不可用（工具链或 libc 头文件缺失）")
        blob = normal.read_bytes()
        for marker in INJECTION_MARKERS:
            with self.subTest(marker=marker.decode()):
                self.assertNotIn(marker, blob,
                                 "正常构建的产物里不得出现注入标记")
        cases = (
            ("X86_SMP_BOOT_TEST_DELAY_ONLINE",
             b"[boot-1] delay cpu=1 spins=100000",
             b"boot-lifecycle-delay-online"),
            ("X86_SMP_BOOT_TEST_NO_ONLINE", b"[boot-1] variant=",
             b"boot-lifecycle-no-online"),
            ("X86_SMP_BOOT_TEST_NO_SCHEDULER", b"[boot-1] variant=",
             b"boot-lifecycle-no-scheduler"),
        )
        for macro, marker, slug in cases:
            with self.subTest(macro=macro):
                obj = self._compile_smp(extra=(f"-D{macro}=1",))
                self.assertIsNotNone(obj, f"{macro} 的差分编译必须成功")
                injected = obj.read_bytes()
                self.assertIn(marker, injected)
                self.assertIn(slug, injected)

    def test_normal_kernel_elf_has_no_injection_marker(self) -> None:
        """正常构建的内核 ELF 里不得出现注入标记或注入符号。"""
        elf = _ROOT / "build/x86_64-clang/kernel/kernel.elf"
        if not elf.is_file():
            self.skipTest("正常构建的 kernel.elf 不存在（尚未构建）")
        blob = elf.read_bytes()
        for marker in INJECTION_MARKERS:
            with self.subTest(marker=marker.decode()):
                self.assertNotIn(marker, blob)
        proc = subprocess.run(["llvm-nm", str(elf)], capture_output=True,
                              text=True, timeout=300)
        self.assertEqual(proc.returncode, 0, proc.stderr[-300:])
        self.assertNotIn("boot1_fault", proc.stdout)

    def test_run_mk_registers_suite(self) -> None:
        """suite 必须登记在派发表里，并且真的会被派发。"""
        suites = _make_var("TEST_QEMU_DELEGATED_SUITES").split()
        self.assertIn("boot-lifecycle", suites)
        # 派发入口必须由同一个变量驱动：干跑一次 test-qemu。
        proc = _root_make("test-qemu", "SUITE=boot-lifecycle",
                          target="test-qemu")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("SUITE=boot-lifecycle", proc.stdout)

    def test_catalog_entry_registered(self) -> None:
        """suite 必须登记在生成的派发目录里（生成物 = 目录元数据）。"""
        text = _read("mk/generated/test-dispatch.mk")
        self.assertRegex(text, r"(?m)^boot-lifecycle\tx86_64-clang\tx86-qemu\t",
                         "boot-lifecycle must be in the suite catalog")

    def test_suite_catalog_test_expects_entry(self) -> None:
        """suite 目录校验必须真的认得这个条目（跑它，而不是读它的源码）。"""
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", "qemutests.test_suite_catalog"],
            cwd=_ROOT, capture_output=True, text=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stderr[-2000:])

    def test_scenarios_registered(self) -> None:
        data = json.loads((_ROOT / "config/test-scenarios.json").read_text())
        ids = {s["id"] for s in data["scenarios"]}
        for behavior in ("normal", "delay-online", "fatal"):
            self.assertTrue(
                any(f"smp.boot1.{behavior}" in i for i in ids),
                f"missing scenario for {behavior}")

    def test_ci_nightly_runs_full_matrix(self) -> None:
        """夜间 CI 必须跑这个 suite，且整个矩阵要有足够的时间预算。"""
        text = (_ROOT / ".github/workflows/ci.yml").read_text()
        try:
            import yaml
        except ImportError:
            yaml = None
        if yaml is not None:
            workflow = yaml.safe_load(text)
            job = workflow["jobs"]["full-matrix-x86"]
            self.assertGreaterEqual(job.get("timeout-minutes", 0), 20)
            runs = [step.get("run", "") for step in job.get("steps", [])]
            self.assertTrue(any("SUITE=boot-lifecycle" in run for run in runs),
                            "夜间 full-matrix-x86 必须跑 boot-lifecycle")
            return
        # 没有 PyYAML 时退回对 CI 配置的结构断言（CI 配置不是生产源码）。
        self.assertIn("SUITE=boot-lifecycle", text)
        self.assertRegex(text, r"timeout-minutes:\s*([2-9]\d|[1-9]\d{2,})")


class BuildContractMake(unittest.TestCase):
    """Real parse-time rejections (fire before any toolchain probe)."""

    def _make(self, *flags: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", *flags, "print-run-paths"],
            cwd=_ROOT, capture_output=True, text=True, timeout=120)

    def test_invalid_selector_rejected(self) -> None:
        p = self._make("X86_SMP_BOOT_TEST=bogus")
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", p.stderr)

    def test_aarch64_rejects_selector(self) -> None:
        p = self._make("PROFILE=aarch64-clang", "X86_SMP_BOOT_TEST=delay-online")
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", p.stderr)

    def test_variant_combinations_rejected(self) -> None:
        """Every invalid X86_SMP_BOOT_TEST combination must fail the build.

        One subTest per combination:

        * the variant combined with KERNEL_SELFTEST=1;
        * the variant combined with OS01_SYSTEST=1;
        * the variant combined with CAPACITY_TEST=1.
        """
        cases = [
            ("selftest-combination",
             ("X86_SMP_BOOT_TEST=delay-online", "KERNEL_SELFTEST=1")),
            ("systest-combination",
             ("X86_SMP_BOOT_TEST=no-online", "OS01_SYSTEST=1")),
            ("capacity-combination",
             ("X86_SMP_BOOT_TEST=delay-online", "CAPACITY_TEST=1")),
        ]
        for name, flags in cases:
            with self.subTest(case=name):
                p = self._make(*flags)
                self.assertNotEqual(p.returncode, 0)


if __name__ == "__main__":
    unittest.main()
