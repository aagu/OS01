#!/usr/bin/env python3
"""Contract tests for the BOOT-2 early-IRQ/time fault matrix.

Same three families as the BOOT-1 module (plan Task 4 Step 1):

1. parser behaviour — synthetic streams drive the pure ``check_evidence``
   (every positive shape and the named negatives: missing/duplicate/
   truncated/wrong-CPU-case markers, wrong case, post-fatal continuation,
   unrelated panic, non-PF RTC records, insufficient returns);
2. process boundary — a FakeSession proves runner-owned stop, >= 1 s
   post-fatal observation, timeout-never-PASS and archiving;
3. build contract — static make wiring scans plus REAL parse-time make
   rejections (invalid selector, aarch64 refusal, combination refusals).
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
    "id": "test_boot_irq_time",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import boot_irq_time as bit  # noqa: E402
from qemutests import kernel_build_probe as kbp  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


def variant_line(case: str) -> str:
    return f"[boot-2-test] variant=boot-irq-time-{case}"


def fatal_line(stage: str) -> str:
    return f"[boot-2] FATAL stage={stage}"


PROD_STAGE = [
    "subsys: init  apic ... ok",
    "[boot-2] context-ready",
    "[boot-2] runtime-open source=pit",
]

BOOT1_COMPLETE = "[boot-1] complete discovered=2 ready=2"
PID1_BLOCK = [
    "init: running as PID 1",
    "init: entering supervision loop",
    "# ",
]
BOOT1_PANIC = ("kernel panic - not syncing: BOOT-2: boot IRQ/time protocol "
               "violation, stage=context")


def rtc_record(result="ok", pf=256, returns=256, delta=0, unexpected=0):
    return (f"[boot-2-test] rtc result={result} pf={pf} returns={returns} "
            f"if=0 jiffies_delta={delta} unexpected={unexpected}")


def bootstrap_record(count=5, returns=5, delta=7):
    return (f"[boot-2-test] bootstrap source=pit count={count} "
            f"returns={returns} jiffies_delta={delta}")


def tick_record(source="pit", count=5, returns=5, delta=7):
    return (f"[boot-2-test] tick source={source} count={count} "
            f"returns={returns} jiffies_delta={delta}")


def normal_stream(cpus=2):
    return "\n".join(PROD_STAGE + [BOOT1_COMPLETE] + PID1_BLOCK) + "\n"


def fixture_stream(case, cpus=2):
    lines = [variant_line(case)] + PROD_STAGE
    if case in ("force-rtc", "rtc-timeout"):
        rec = (rtc_record("ok") if case == "force-rtc"
               else rtc_record("timeout", pf=0, returns=0))
        lines = [variant_line(case), rec] + PROD_STAGE[1:]
    lines += [bootstrap_record(), "[boot-2-test] devices-begin"]
    if case == "rtc-timeout":
        # terminal state: no tick record, no userspace (clocksource
        # inactive ⇒ no storage → the expected rootfs-unavailable panic
        # fires before the BSP handoff in arch_boot_aps).
        lines.append("[kernel panic] root filesystem unavailable")
        return "\n".join(lines) + "\n"
    lines.append(tick_record("pit"))
    lines += [BOOT1_COMPLETE] + PID1_BLOCK
    return "\n".join(lines) + "\n"


def fatal_stream(case="unsafe-open"):
    return "\n".join([variant_line(case), *PROD_STAGE[:1],
                      fatal_line("context"), BOOT1_PANIC]) + "\n"


class CheckEvidenceNormal(unittest.TestCase):
    def test_normal_passes(self) -> None:
        for cpus in (1, 2, 4, 8):
            with self.subTest(cpus=cpus):
                ok, errs = bit.check_evidence(
                    normal_stream(cpus).replace(
                        BOOT1_COMPLETE,
                        f"[boot-1] complete discovered={cpus} ready={cpus}"),
                    "normal", cpus)
                self.assertTrue(ok, errs)

    def test_missing_stage_marker_fails(self) -> None:
        ok, _ = bit.check_evidence(
            normal_stream(2).replace("[boot-2] context-ready\n", ""),
            "normal", 2)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(
            normal_stream(2).replace("[boot-2] runtime-open source=pit\n", ""),
            "normal", 2)
        self.assertFalse(ok)

    def test_missing_pid1_fails(self) -> None:
        ok, _ = bit.check_evidence(
            normal_stream(2).replace("init: running as PID 1\n", ""),
            "normal", 2)
        self.assertFalse(ok)

    def test_unrelated_panic_fails(self) -> None:
        ok, _ = bit.check_evidence(normal_stream(2) + "kernel panic: VFS\n",
                                   "normal", 2)
        self.assertFalse(ok)

    def test_boot1_fault_marker_in_normal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            normal_stream(2) + "[boot-1] FATAL cpu=1 stage=online\n",
            "normal", 2)
        self.assertFalse(ok)

    def test_wrong_complete_counts_fail(self) -> None:
        ok, _ = bit.check_evidence(
            normal_stream(2).replace(BOOT1_COMPLETE,
                                     "[boot-1] complete discovered=3 ready=2"),
            "normal", 2)
        self.assertFalse(ok)

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bit.check_evidence(normal_stream(2), "no-such", 2)


class CheckEvidenceFixture(unittest.TestCase):
    def test_fixture_cases_pass(self) -> None:
        for case in ("force-rtc", "rtc-timeout", "bsp-lapic-fail"):
            with self.subTest(case=case):
                ok, errs = bit.check_evidence(fixture_stream(case), case, 2)
                self.assertTrue(ok, errs)

    def test_missing_variant_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc").replace(variant_line("force-rtc") + "\n",
                                                 ""), "force-rtc", 2)
        self.assertFalse(ok)

    def test_duplicate_variant_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc") + variant_line("force-rtc") + "\n",
            "force-rtc", 2)
        self.assertFalse(ok)

    def test_wrong_variant_case_fails(self) -> None:
        ok, _ = bit.check_evidence(fixture_stream("force-rtc"),
                                   "rtc-timeout", 2)
        self.assertFalse(ok)

    def test_rtc_record_violations_rejected(self) -> None:
        """Every illegal RTC record shape must be rejected.

        One subTest per broken shape:

        * the force-RTC fixture does not run on a 256-page frame;
        * the RTC window advances the jiffies counter;
        * a non-PF RTC record counts returns.
        """
        cases = [
            ("force-rtc-requires-256-pf",
             rtc_record("ok"), rtc_record("ok", pf=200), "force-rtc", 2),
            ("rtc-window-jiffies-must-not-advance",
             rtc_record("ok"), rtc_record("ok", delta=5), "force-rtc", 2),
            ("non-pf-rtc-counting-rejected",
             rtc_record("ok"), rtc_record("ok", pf=10, returns=10),
             "force-rtc", 2),
        ]
        for name, old, new, case, cpus in cases:
            with self.subTest(case=name):
                ok, _ = bit.check_evidence(
                    fixture_stream(case).replace(old, new), case, cpus)
                self.assertFalse(ok)

    def test_bsp_lapic_fail_may_carry_rtc_record(self) -> None:
        # bsp-lapic-fail doesn't bypass CPUID; if CPUID fails the RTC
        # transaction runs and its record is legal evidence.
        ok, errs = bit.check_evidence(
            fixture_stream("bsp-lapic-fail").replace(
                bootstrap_record(),
                rtc_record("ok") + "\n" + bootstrap_record()),
            "bsp-lapic-fail", 2)
        self.assertTrue(ok, errs)

    def test_rtc_timeout_shape(self) -> None:
        ok, errs = bit.check_evidence(fixture_stream("rtc-timeout"),
                                      "rtc-timeout", 1)
        self.assertTrue(ok, errs)
        ok, _ = bit.check_evidence(
            fixture_stream("rtc-timeout").replace(
                rtc_record("timeout", pf=0, returns=0),
                rtc_record("ok")), "rtc-timeout", 1)
        self.assertFalse(ok)

    def test_rtc_timeout_must_not_reach_userspace(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("rtc-timeout").replace(
                "[kernel panic] root filesystem unavailable\n",
                "init: running as PID 1\n"), "rtc-timeout", 1)
        self.assertFalse(ok)

    def test_rtc_timeout_requires_rootfs_terminal_line(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("rtc-timeout").replace(
                "[kernel panic] root filesystem unavailable\n", ""),
            "rtc-timeout", 1)
        self.assertFalse(ok)

    def test_insufficient_returns_rejected(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc").replace(bootstrap_record(),
                                                bootstrap_record(returns=1)),
            "force-rtc", 2)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc").replace(tick_record("pit"),
                                                tick_record("pit", count=2)),
            "force-rtc", 2)
        self.assertFalse(ok)

    def test_bsp_lapic_fail_must_tick_via_pit(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("bsp-lapic-fail").replace(tick_record("pit"),
                                                     tick_record("lapic")),
            "bsp-lapic-fail", 2)
        self.assertFalse(ok)

    def test_truncated_record_rejected(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc").replace(
                bootstrap_record(),
                bootstrap_record()[: -len("jiffies_delta=7")]),
            "force-rtc", 2)
        self.assertFalse(ok)

    def test_ordering_violation_rejected(self) -> None:
        # Move the bootstrap record AFTER devices-begin: bootstrap must
        # precede the devices-begin line (plan: bootstrap is phase-5-前
        # evidence; the parser pins the order).
        stream = fixture_stream("force-rtc").replace(
            bootstrap_record() + "\n", "")
        stream = stream.replace(
            "[boot-2-test] devices-begin\n",
            "[boot-2-test] devices-begin\n" + bootstrap_record() + "\n")
        ok, _ = bit.check_evidence(stream, "force-rtc", 2)
        self.assertFalse(ok)


class CheckEvidenceFatal(unittest.TestCase):
    def test_unsafe_open_passes(self) -> None:
        ok, errs = bit.check_evidence(fatal_stream(), "unsafe-open", 1)
        self.assertTrue(ok, errs)

    def test_missing_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fatal_stream().replace(fatal_line("context") + "\n", ""),
            "unsafe-open", 1)
        self.assertFalse(ok)

    def test_duplicate_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(fatal_stream() + fatal_line("context") + "\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)

    def test_wrong_stage_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fatal_stream().replace(fatal_line("context"),
                                   fatal_line("runtime")),
            "unsafe-open", 1)
        self.assertFalse(ok)

    def test_continuation_after_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fatal_stream() + "[boot-2] context-ready\n", "unsafe-open", 1)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(fatal_stream() + BOOT1_COMPLETE + "\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(fatal_stream() + "# \n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)

    def test_other_panic_fails(self) -> None:
        ok, _ = bit.check_evidence(fatal_stream() + "kernel panic: VFS\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)


# ── Process-boundary tests (FakeSession) ────────────────────────────



_ELF_MARKERS = {
    "normal": b"OS01 kernel",
    "force-rtc": b"[boot-2-test] variant=boot-irq-time-force-rtc",
    "rtc-timeout": b"[boot-2-test] variant=boot-irq-time-rtc-timeout",
    "bsp-lapic-fail": b"[boot-2-test] variant=boot-irq-time-bsp-lapic-fail",
    "unsafe-open": b"[boot-2-test] variant=boot-irq-time-unsafe-open",
}




class RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """BOOT-2 early-IRQ/time runner process boundary.

    The shared contract lives in RunCaseProcessBoundaryMixin; this class
    supplies only the BOOT-2 cases, streams and ELF markers.
    """

    RUNNER = bit
    ELF_MARKERS = _ELF_MARKERS
    TMP_PREFIX = "boot2t-test-"
    FATAL_CASE = "unsafe-open"

    def normal_case_stream(self, cpus: int) -> str:
        return normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return fatal_stream()



# ── Build contract ──────────────────────────────────────────────────

def _read(catalog_rel: str) -> str:
    """读生成的目录元数据（不是生产源码）。"""
    return (_ROOT / catalog_rel).read_text()


# BOOT-2 的选择器取值。
BOOT2_CASES = ("none", "force-rtc", "rtc-timeout", "bsp-lapic-fail",
               "unsafe-open")

# BOOT-2 夹具的源与目标文件。
BOOT2_FIXTURE_SRC = "selftest/boot_irq_time_fixture.c"
BOOT2_FIXTURE_OBJ = "boot_irq_time_fixture.o"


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


def _kernel_make_var(name: str, extra_cflags=None, profile="x86_64-clang",
                     arch="x86_64") -> str:
    """求值 kernel 子 make 的某个变量（只打印，不构建）。"""
    args = [
        "make", "-C", "kernel", "--no-print-directory",
        f"OS01_PROFILE_FILE={_ROOT}/mk/profiles/{profile}.mk",
        f"PROFILE={profile}", f"ARCH={arch}", "DRIVER_MODEL_FAULT=none",
    ]
    if extra_cflags:
        args.append(f"KERNEL_EXTRA_CFLAGS={extra_cflags}")
    args.extend(["--eval", "print-%: ; @echo $($*)", f"print-{name}"])
    proc = subprocess.run(args, cwd=_ROOT, capture_output=True, text=True,
                          timeout=300)
    return proc.stdout.strip()


class BuildContractStatic(unittest.TestCase):
    """BOOT-2 构建接线：由**求值后的构建**与**编译产物**证明。

    * 选择器合法性与下传 → 真的跑一次 make（干跑）；
    * 变体名 → 干跑输出的镜像路径；
    * 夹具隔离 → kernel 子 make 求值出来的构建图；
    * 汇编测试尾巴 → 同一份旗标的**差分汇编**；
    * CI 排期 → 工作流 YAML 的结构化解析。
    """

    def test_project_mk_validates_selector(self) -> None:
        """选择器必须被校验，并且宏真的下传。"""
        for case in BOOT2_CASES:
            with self.subTest(case=case):
                proc = _root_make(f"X86_BOOT_IRQ_TIME_TEST={case}")
                self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        bad = _root_make("X86_BOOT_IRQ_TIME_TEST=bogus")
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("X86_BOOT_IRQ_TIME_TEST", bad.stderr)
        # 宏必须经由 KERNEL_EXTRA_CFLAGS 这条受控子 make 通道下传。
        flags = _extra_cflags(_root_make("X86_BOOT_IRQ_TIME_TEST=force-rtc",
                                         target="kernel.bin"))
        self.assertTrue(flags, "干跑必须显示子 make 收到的 KERNEL_EXTRA_CFLAGS")
        self.assertTrue(any("-DX86_BOOT_IRQ_TIME_TEST=force-rtc" in f
                            for f in flags), flags)
        # 正常构建不得带任何 BOOT-2 注入宏。
        normal = _extra_cflags(_root_make(target="kernel.bin"))
        self.assertFalse(any("X86_BOOT_IRQ_TIME_TEST" in f for f in normal),
                         normal)

    def test_build_contract_files_pin_the_variant(self) -> None:
        """变体名、aarch64 拒绝与 CI 排期：由构建与工作流结构证明。

        One subTest per contract:

        * the x86_64 profile owns the boot-irq-time kernel variant slug;
        * the aarch64 profile rejects the x86-only BOOT-2 macro;
        * the CI nightly workflow runs the boot-irq-time suite.
        """
        # 1) profile 必须从生效的宏推导出变体名。
        with self.subTest(case="profile-kernel-variant-slug"):
            proc = _root_make("X86_BOOT_IRQ_TIME_TEST=force-rtc")
            self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
            self.assertIn("boot-irq-time-force-rtc", proc.stdout)
        # 2) aarch64 profile 必须拒绝带 BOOT-2 宏的构建，并说清是 x86-only。
        with self.subTest(case="aarch64-profile-rejects-selector"):
            proc = _root_make(
                "KERNEL_EXTRA_CFLAGS=-DX86_BOOT_IRQ_TIME_TEST=1",
                profile="aarch64-clang")
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("X86_BOOT_IRQ_TIME_TEST", proc.stderr)
            self.assertIn("x86-only", proc.stderr)
        # 3) 夜间 CI 必须跑这个 suite。
        with self.subTest(case="ci-nightly-runs-full-matrix"):
            text = (_ROOT / ".github/workflows/ci.yml").read_text()
            try:
                import yaml
            except ImportError:
                yaml = None
            if yaml is not None:
                workflow = yaml.safe_load(text)
                runs = [step.get("run", "")
                        for step in workflow["jobs"]["full-matrix-x86"].get("steps", [])]
                self.assertTrue(
                    any("SUITE=boot-irq-time" in run for run in runs),
                    "夜间 full-matrix-x86 必须跑 boot-irq-time")
            else:
                # 没有 PyYAML 时退回对 CI 配置的结构断言（CI 配置不是
                # 生产源码，属于允许的「配置元数据」）。
                self.assertIn("SUITE=boot-irq-time", text)

    def test_fixture_only_in_variants(self) -> None:
        """BOOT-2 夹具只能出现在夹具变体里（由构建图证明）。

        正常构建既不挂夹具源、也不把夹具目标文件链进内核；夹具变体
        两者都必须有。
        """
        normal_sources = _kernel_make_var("KERNEL_BOOT2_FIXTURE_C_SOURCES")
        self.assertEqual(normal_sources, "",
                         "正常构建不得挂 BOOT-2 夹具源")
        normal_objects = _kernel_make_var("KERNEL_OBJECTS")
        self.assertNotIn(BOOT2_FIXTURE_OBJ, normal_objects,
                         "正常构建不得链接 BOOT-2 夹具目标文件")
        fixture_sources = _kernel_make_var(
            "KERNEL_BOOT2_FIXTURE_C_SOURCES",
            extra_cflags="-DX86_BOOT_IRQ_TIME_TEST=force-rtc")
        self.assertIn(BOOT2_FIXTURE_SRC, fixture_sources)
        fixture_objects = _kernel_make_var(
            "KERNEL_OBJECTS",
            extra_cflags="-DX86_BOOT_IRQ_TIME_TEST=force-rtc")
        self.assertIn(BOOT2_FIXTURE_OBJ, fixture_objects)

    def test_entry_s_test_tail_gated(self) -> None:
        """entry.S 的测试尾巴必须由编译宏守住（差分汇编探针）。

        正常构建里不得有 boot2_test_restore；夹具构建里必须有，而且它
        必须真的调用 boot2_test_irq_return。
        """
        out_dir = Path(tempfile.mkdtemp(prefix="boot2-entry-"))
        unit_rel = "kernel/arch/x86_64/intr/entry.S"
        normal = kbp.compile_probe("x86_64-clang", unit_rel, out_dir)
        self.assertIsNotNone(normal, "entry.S 必须能用生产旗标汇编")
        normal_facts = kbp.ObjectFacts(normal)
        self.assertFalse(normal_facts.has_function("boot2_test_restore"),
                         "正常构建不得包含 BOOT-2 测试尾巴")
        fixture = kbp.compile_probe("x86_64-clang", unit_rel, out_dir,
                                    extra_flags=("-DX86_BOOT_IRQ_TIME_TEST=1",))
        self.assertIsNotNone(fixture, "夹具构建必须能用生产旗标汇编")
        fixture_facts = kbp.ObjectFacts(fixture)
        self.assertTrue(fixture_facts.has_function("boot2_test_restore"),
                        "夹具构建必须包含 BOOT-2 测试尾巴")
        self.assertTrue(
            fixture_facts.has_call("boot2_test_restore",
                                   "boot2_test_irq_return"),
            "测试尾巴必须调用 boot2_test_irq_return")

    def test_catalog_and_scenarios_registered(self) -> None:
        self.assertRegex(_read("mk/generated/test-dispatch.mk"),
                         r"(?m)^boot-irq-time\tx86_64-clang\tx86-qemu\t")
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", "qemutests.test_suite_catalog"],
            cwd=_ROOT, capture_output=True, text=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stderr[-2000:])
        data = json.loads((_ROOT / "config/test-scenarios.json").read_text())
        ids = {s["id"] for s in data["scenarios"]}
        for behavior in ("normal", "force_rtc", "fatal"):
            self.assertTrue(any(f"smp.boot2.{behavior}" in i for i in ids),
                            f"missing scenario for {behavior}")


class BuildContractMake(unittest.TestCase):
    def _make(self, *flags: str, profile: str = "x86_64-clang",
              target: str = "print-run-paths") -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", "--no-print-directory", f"PROFILE={profile}",
             *flags, target],
            cwd=_ROOT, capture_output=True, text=True, timeout=120)

    def test_invalid_selector_combinations_rejected(self) -> None:
        """Every invalid X86_BOOT_IRQ_TIME_TEST combination must fail.

        One subTest per combination:

        * an invalid case selector;
        * the aarch64 profile, which does not support the variant;
        * the variant combined with KERNEL_SELFTEST=1;
        * the variant combined with the boot-1 SMP matrix.
        """
        cases = [
            ("invalid-selector", ("X86_BOOT_IRQ_TIME_TEST=bogus",), "x86_64-clang"),
            # The aarch64 profile must reject the x86-only BOOT-2 selector.
            # The target has to be one the aarch64 profile can actually
            # reach ("print-run-paths" is not), otherwise the case would
            # pass for an unrelated capability error.
            ("aarch64-rejects-selector",
             ("X86_BOOT_IRQ_TIME_TEST=force-rtc",), "aarch64-clang"),
            ("selftest-combination",
             ("X86_BOOT_IRQ_TIME_TEST=force-rtc", "KERNEL_SELFTEST=1"),
             "x86_64-clang"),
            ("boot1-matrix-combination",
             ("X86_BOOT_IRQ_TIME_TEST=force-rtc",
              "X86_SMP_BOOT_TEST=delay-online"), "x86_64-clang"),
        ]
        for name, flags, profile in cases:
            with self.subTest(case=name):
                p = self._make(*flags, profile=profile, target="kernel.bin")
                self.assertNotEqual(p.returncode, 0)
                if profile == "aarch64-clang":
                    # 必须是 x86-only 这条闸门拒绝，而不是别的错误。
                    self.assertIn("X86_BOOT_IRQ_TIME_TEST", p.stderr)
                    self.assertIn("x86-only", p.stderr)


if __name__ == "__main__":
    unittest.main()
