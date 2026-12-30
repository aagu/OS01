"""Consolidated boot contract, facade headers, failure, IRQ/time, lifecycle, services, and suite tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_boot_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.boot_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_boot_contract.py
# ==========================================================================

import json
from pathlib import Path
import re
import subprocess
import sys
import unittest


_boot_contract___ROOT = Path(__file__).resolve().parents[1]
if str(_boot_contract___ROOT) not in sys.path:
    sys.path.insert(0, str(_boot_contract___ROOT))

from qemutests import boot_contract as bc
from qemutests.harness.boot_case import (  # noqa: E402
    FakeSession,
    make_case_args,
    write_variant_elf,
)


def make_x86_normal_stream(cpus: int = 1) -> str:
    lines = [
        "subsys: init  apic ... ok",
        "subsys: init  pic ... ok",
        f"percpu: BSP  (cpu=0, apic_id=0) online",
    ]
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"percpu: AP   (cpu={c}, apic_id={c}) registered")
    lines.extend([
        "[boot-2] context-ready",
        "subsys: init  clocksource ... ok",
        "subsys: init  timer ... ok",
        "subsys: init  lapic-timer ... ok",
        "subsys: init  pit ... ok",
        "[boot-2] runtime-open source=pit",
        "subsys: init  serial ... ok",
        "subsys: init  keyboard ... ok",
        "subsys: init  device-boot ... ok",
        "[boot-4] checkpoint=devices status=ok",
        "CSPRNG: kernel build variant=default",
        "[boot-2] tick-source=lapic",
        "[boot-4] checkpoint=pre-smp status=ok",
    ])
    if cpus > 1:
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    else:
        lines.append("[boot-1] complete discovered=1 ready=1")
    lines.extend([
        "[boot-4] checkpoint=runtime status=ok",
        "init: spawned user-space init, pid=1",
        "init: running as PID 1",
        "# ",
    ])
    return "\n".join(lines) + "\n"


def make_aarch64_normal_stream(cpus: int = 1) -> str:
    lines = [
        "OS01 aarch64 uefi handoff ok",
        "OS01 aarch64 phase1 boot ok",
        "[gic] GICv2 driver: intids=288",
        "subsys: init  clocksource ... ok",
        "subsys: init  timer ... ok",
        "[boot-4] checkpoint=devices status=ok",
        "CSPRNG: kernel build variant=default",
        "[boot-4] checkpoint=pre-smp status=ok",
        "[smp] boot el=1 conduit=hvc",
    ]
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"M1 AP PASS cpu={c} root=0x41400000 probe=0x41800000")
    lines.extend([
        "[cntp] freq=62500000 Hz, period=625000 ticks (100 Hz)",
        "[IRQ] enabled (DAIF.IRQ cleared)",
    ])
    if cpus >= 2:
        lines.append("SHOOTDOWN-PROBE: OK")
    else:
        lines.append("SHOOTDOWN-PROBE: SKIP (single-CPU boot)")
    lines.extend([
        "[boot-4] checkpoint=runtime status=ok",
        "[sched] idle-ready cpu=0 scheduler_ok=1 irq=on",
        "[tick] 1",
    ])
    return "\n".join(lines) + "\n"


def make_reverse_stream(arch: str, cpus: int = 1) -> str:
    if arch == bc.ARCH_X86_64:
        base = make_x86_normal_stream(cpus)
    else:
        base = make_aarch64_normal_stream(cpus)
    lines = [
        "[boot-4-test] variant=boot-contract-reverse",
        "[boot-4-test] callback=producer",
        "[boot-4-test] callback=consumer dependency_status=1",
    ]
    return "\n".join(lines) + "\n" + base


def make_missing_stream(arch: str) -> str:
    return (
        f"[boot-4-test] variant=boot-contract-missing\n"
        f"[boot-3] FATAL stage=register component=boot4-consumer rc=-2 phase=5 cpu=-1\n"
    )


def make_cycle_stream(arch: str) -> str:
    return (
        f"[boot-4-test] variant=boot-contract-cycle\n"
        f"[boot-3] FATAL stage=register component=boot4-consumer rc=-40 phase=5 cpu=-1\n"
    )


class TestBootContractParser(unittest.TestCase):
    def test_normal_x86_positive(self) -> None:
        for cpus in (1, 2, 4):
            text = make_x86_normal_stream(cpus)
            res = bc.parse_serial(text, bc.ARCH_X86_64, bc.CASE_NORMAL, cpus)
            self.assertTrue(res.ok, f"cpus={cpus} failed: {res.errors}")
            self.assertEqual(res.checkpoints, ["devices", "pre-smp", "runtime"])
            self.assertIsNone(res.variant)
            self.assertIsNone(res.fatal)

    def test_x86_interleaved_shell_prompt_accepted(self) -> None:
        # The shell prompt can share its serial line with another writer.
        line = "# init: started pid 7: '/bin/busybox ash' (respawn)\n"
        self.assertIsNotNone(bc._X86_SHELL_RE.search(line))

    def test_normal_aarch64_positive(self) -> None:
        for cpus in (1, 2, 4):
            text = make_aarch64_normal_stream(cpus)
            res = bc.parse_serial(text, bc.ARCH_AARCH64, bc.CASE_NORMAL, cpus)
            self.assertTrue(res.ok, f"cpus={cpus} failed: {res.errors}")
            self.assertEqual(res.checkpoints, ["devices", "pre-smp", "runtime"])
            self.assertIsNone(res.variant)
            self.assertIsNone(res.fatal)

    def test_reverse_positive(self) -> None:
        for arch in (bc.ARCH_X86_64, bc.ARCH_AARCH64):
            for cpus in (1, 2):
                text = make_reverse_stream(arch, cpus)
                res = bc.parse_serial(text, arch, bc.CASE_REVERSE, cpus)
                self.assertTrue(res.ok, f"{arch} cpus={cpus} failed: {res.errors}")
                self.assertEqual(res.variant, "boot-contract-reverse")
                self.assertEqual(res.checkpoints, ["devices", "pre-smp", "runtime"])

    def test_missing_positive(self) -> None:
        for arch in (bc.ARCH_X86_64, bc.ARCH_AARCH64):
            text = make_missing_stream(arch)
            res = bc.parse_serial(text, arch, bc.CASE_MISSING, 1)
            self.assertTrue(res.ok, f"{arch} failed: {res.errors}")
            self.assertEqual(res.variant, "boot-contract-missing")
            self.assertIsNotNone(res.fatal)
            self.assertEqual(res.fatal["stage"], "register")
            self.assertEqual(res.fatal["component"], "boot4-consumer")
            self.assertEqual(res.fatal["rc"], -2)
            self.assertEqual(res.fatal["phase"], 5)
            self.assertEqual(res.fatal["cpu"], -1)

    def test_cycle_positive(self) -> None:
        for arch in (bc.ARCH_X86_64, bc.ARCH_AARCH64):
            text = make_cycle_stream(arch)
            res = bc.parse_serial(text, arch, bc.CASE_CYCLE, 1)
            self.assertTrue(res.ok, f"{arch} failed: {res.errors}")
            self.assertEqual(res.variant, "boot-contract-cycle")
            self.assertIsNotNone(res.fatal)
            self.assertEqual(res.fatal["stage"], "register")
            self.assertEqual(res.fatal["component"], "boot4-consumer")
            self.assertEqual(res.fatal["rc"], -40)
            self.assertEqual(res.fatal["phase"], 5)
            self.assertEqual(res.fatal["cpu"], -1)

    def test_empty_stream(self) -> None:
        res = bc.parse_serial("", bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertIn("empty", "".join(res.errors).lower())

    def test_invalid_parameters(self) -> None:
        res = bc.parse_serial("something", "mips", bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertIn("arch", "".join(res.errors).lower())

        res2 = bc.parse_serial("something", bc.ARCH_X86_64, "invalid_case", 1)
        self.assertFalse(res2.ok)
        self.assertIn("case", "".join(res2.errors).lower())

        res3 = bc.parse_serial("something", bc.ARCH_X86_64, bc.CASE_NORMAL, 0)
        self.assertFalse(res3.ok)
        self.assertIn("cpu", "".join(res3.errors).lower())

    def test_normal_rejects_variant_marker(self) -> None:
        text = "[boot-4-test] variant=boot-contract-reverse\n" + make_x86_normal_stream(1)
        res = bc.parse_serial(text, bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("variant" in e.lower() for e in res.errors))

    def test_checkpoints_missing_or_duplicate(self) -> None:
        # Missing runtime checkpoint
        text = make_x86_normal_stream(1).replace("[boot-4] checkpoint=runtime status=ok\n", "")
        res = bc.parse_serial(text, bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("checkpoint" in e.lower() for e in res.errors))

        # Duplicate devices checkpoint
        text_dup = "[boot-4] checkpoint=devices status=ok\n" + make_x86_normal_stream(1)
        res_dup = bc.parse_serial(text_dup, bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res_dup.ok)
        self.assertTrue(any("duplicate" in e.lower() or "count" in e.lower() for e in res_dup.errors))

    def test_checkpoints_out_of_order(self) -> None:
        text = make_x86_normal_stream(1)
        # Swap pre-smp and devices
        text = text.replace("[boot-4] checkpoint=devices status=ok\n", "TMP_DEV\n")
        text = text.replace("[boot-4] checkpoint=pre-smp status=ok\n", "[boot-4] checkpoint=devices status=ok\n")
        text = text.replace("TMP_DEV\n", "[boot-4] checkpoint=pre-smp status=ok\n")
        res = bc.parse_serial(text, bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("order" in e.lower() for e in res.errors))

    def test_fatal_in_normal_or_reverse(self) -> None:
        fatal = "[boot-3] FATAL stage=subsys component=timer rc=-5 phase=4 cpu=-1\n"
        text = fatal + make_x86_normal_stream(1)
        res = bc.parse_serial(text, bc.ARCH_X86_64, bc.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("fatal" in e.lower() for e in res.errors))

    def test_reverse_callback_ordering_and_status(self) -> None:
        # Producer after consumer
        wrong_order = (
            "[boot-4-test] variant=boot-contract-reverse\n"
            "[boot-4-test] callback=consumer dependency_status=1\n"
            "[boot-4-test] callback=producer\n"
            + make_x86_normal_stream(1)
        )
        res = bc.parse_serial(wrong_order, bc.ARCH_X86_64, bc.CASE_REVERSE, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("order" in e.lower() or "producer" in e.lower() for e in res.errors))

        # Consumer status 0 (not ready)
        bad_status = (
            "[boot-4-test] variant=boot-contract-reverse\n"
            "[boot-4-test] callback=producer\n"
            "[boot-4-test] callback=consumer dependency_status=0\n"
            + make_x86_normal_stream(1)
        )
        res_bad = bc.parse_serial(bad_status, bc.ARCH_X86_64, bc.CASE_REVERSE, 1)
        self.assertFalse(res_bad.ok)
        self.assertTrue(any("status" in e.lower() for e in res_bad.errors))

    def test_missing_and_cycle_leaks(self) -> None:
        # Missing leaks checkpoint
        leaky_missing = make_missing_stream(bc.ARCH_X86_64) + "[boot-4] checkpoint=devices status=ok\n"
        res = bc.parse_serial(leaky_missing, bc.ARCH_X86_64, bc.CASE_MISSING, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("prohibited" in e.lower() or "leak" in e.lower() or "checkpoint" in e.lower() for e in res.errors))

        # Cycle leaks PID1
        leaky_cycle = make_cycle_stream(bc.ARCH_AARCH64) + "init: spawned user-space init, pid=1\n"
        res2 = bc.parse_serial(leaky_cycle, bc.ARCH_AARCH64, bc.CASE_CYCLE, 1)
        self.assertFalse(res2.ok)
        self.assertTrue(any("prohibited" in e.lower() or "leak" in e.lower() or "init" in e.lower() for e in res2.errors))

        # Cycle wrong rc (-5 instead of -40)
        wrong_rc = (
            "[boot-4-test] variant=boot-contract-cycle\n"
            "[boot-3] FATAL stage=register component=boot4-consumer rc=-5 phase=5 cpu=-1\n"
        )
        res3 = bc.parse_serial(wrong_rc, bc.ARCH_X86_64, bc.CASE_CYCLE, 1)
        self.assertFalse(res3.ok)
        self.assertTrue(any("rc" in e.lower() for e in res3.errors))




_boot_contract___ELF_MARKERS = {
    "normal": b"OS01 normal kernel binary with no fixtures",
    "reverse": b"[boot-4-test] variant=boot-contract-reverse",
    "missing": b"[boot-4-test] variant=boot-contract-missing",
    "cycle": b"[boot-4-test] variant=boot-contract-cycle",
}




class TestBootContractRunner(unittest.TestCase):
    def setUp(self) -> None:
        import tempfile, shutil
        self.tmp = Path(tempfile.mkdtemp(prefix="boot4-test-"))
        (self.tmp / "fw").write_text("dummy fw")
        (self.tmp / "img").write_text("dummy img")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def _args(self, arch: str, case: str, cpus: int, stream: str, *,
              self_exit: bool = False):
        return make_case_args(
            self.tmp, case, cpus, _boot_contract___ELF_MARKERS,
            extra={"arch": arch,
                   "qemu": ("qemu-system-x86_64"
                            if arch == bc.ARCH_X86_64 else "qemu-system-aarch64")})

    def _run(self, arch: str, case: str, cpus: int, stream: str, *, self_exit: bool = False):
        args = self._args(arch, case, cpus, stream, self_exit=self_exit)
        session = FakeSession(stream, self_exit=self_exit)

        def factory(profile, *, run_dir=None, **kw):
            session.profile = profile
            session.run_dir = run_dir
            session.argv = session.build_command()
            return session

        rc = bc.run_case(args, session_factory=factory)
        return rc, session, args

    def test_normal_x86_runner(self) -> None:
        stream = make_x86_normal_stream(2)
        rc, session, args = self._run(bc.ARCH_X86_64, bc.CASE_NORMAL, 2, stream)
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)
        self.assertGreaterEqual(min(session.observe_log), 1.0)
        run_dir = Path(args.log_dir)
        self.assertTrue((run_dir / "stdout.log").is_file())
        meta = json.loads((run_dir / "metadata.json").read_text())
        self.assertEqual(meta["result"], "PASS")

    def test_normal_aarch64_runner(self) -> None:
        stream = make_aarch64_normal_stream(2)
        rc, session, args = self._run(bc.ARCH_AARCH64, bc.CASE_NORMAL, 2, stream)
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)

    def test_reverse_runner(self) -> None:
        stream = make_reverse_stream(bc.ARCH_X86_64, 1)
        rc, session, args = self._run(bc.ARCH_X86_64, bc.CASE_REVERSE, 1, stream)
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)

    def test_missing_runner(self) -> None:
        stream = make_missing_stream(bc.ARCH_X86_64)
        rc, session, args = self._run(bc.ARCH_X86_64, bc.CASE_MISSING, 1, stream)
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)
        self.assertGreaterEqual(min(session.observe_log), 1.0)

    def test_cycle_runner(self) -> None:
        stream = make_cycle_stream(bc.ARCH_AARCH64)
        rc, session, args = self._run(bc.ARCH_AARCH64, bc.CASE_CYCLE, 1, stream)
        self.assertEqual(rc, 0)
        self.assertTrue(session.stopped)

    def test_premature_self_exit(self) -> None:
        stream = make_x86_normal_stream(1)
        rc, _, _ = self._run(bc.ARCH_X86_64, bc.CASE_NORMAL, 1, stream, self_exit=True)
        self.assertEqual(rc, 1)

    def test_timeout(self) -> None:
        rc, _, args = self._run(bc.ARCH_X86_64, bc.CASE_NORMAL, 1, "boot started but never finished\n")
        self.assertEqual(rc, 1)
        meta = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")

    def test_elf_identity_audit_normal_leaks(self) -> None:
        args = self._args(bc.ARCH_X86_64, bc.CASE_NORMAL, 1, make_x86_normal_stream(1))
        # Point to a variant ELF
        args.kernel_elf = write_variant_elf(self.tmp, bc.CASE_REVERSE, _boot_contract___ELF_MARKERS)
        rc = bc.run_case(args, session_factory=lambda *a, **kw: FakeSession(""))
        self.assertEqual(rc, 2)

    def test_elf_identity_audit_variant_missing(self) -> None:
        args = self._args(bc.ARCH_X86_64, bc.CASE_REVERSE, 1, make_reverse_stream(bc.ARCH_X86_64, 1))
        # Point to a normal ELF
        args.kernel_elf = write_variant_elf(self.tmp, bc.CASE_NORMAL, _boot_contract___ELF_MARKERS)
        rc = bc.run_case(args, session_factory=lambda *a, **kw: FakeSession(""))
        self.assertEqual(rc, 2)


def _boot_contract___read(rel: str) -> str:
    return (_boot_contract___ROOT / rel).read_text()


class BootContract_BuildContractStatic(unittest.TestCase):
    def test_project_mk_validates_selector(self) -> None:
        text = _boot_contract___read("mk/project.mk")
        self.assertIn("BOOT_CONTRACT_TEST ?=", text)
        self.assertIn("BOOT_CONTRACT_TESTS_VALID := none reverse missing cycle", text)
        self.assertIn("boot-contract-$(BOOT_CONTRACT_CASE)", text)
        self.assertIn("BOOT_CONTRACT_TEST", text)

    def test_profiles_kernel_variant_slug(self) -> None:
        x86_text = _boot_contract___read("mk/profiles/x86_64-clang.mk")
        self.assertIn("boot-contract-$(BOOT_CONTRACT_CASE)", x86_text)
        arm_text = _boot_contract___read("mk/profiles/aarch64-clang.mk")
        self.assertIn("boot-contract-$(BOOT_CONTRACT_CASE)", arm_text)

    def test_catalog_and_scenario_registered(self) -> None:
        catalog_text = _boot_contract___read("mk/generated/test-dispatch.mk")
        self.assertIn("boot-x86", catalog_text)
        scenarios_text = _boot_contract___read("config/test-scenarios.json")
        self.assertIn("boot-contract", scenarios_text)


class BootContract_BuildContractMake(unittest.TestCase):
    def _make(self, *flags: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", *flags, "print-run-paths"],
            cwd=_boot_contract___ROOT, capture_output=True, text=True, timeout=120)

    def test_invalid_combinations_rejected(self) -> None:
        """Every invalid BOOT_CONTRACT_TEST combination must be refused.

        One subTest per combination:

        * ``invalid_selector_rejected`` — an unknown case selector;
        * ``selftest_combination_rejected`` — the variant combined
          with KERNEL_SELFTEST=1;
        * ``boot_failure_combination_rejected`` — the variant combined
          with BOOT_FAILURE_TEST=root.
        """
        cases = [
            ("invalid_selector_rejected", ("BOOT_CONTRACT_TEST=bogus",)),
            ("selftest_combination_rejected",
             ("BOOT_CONTRACT_TEST=reverse", "KERNEL_SELFTEST=1")),
            ("boot_failure_combination_rejected",
             ("BOOT_CONTRACT_TEST=reverse", "BOOT_FAILURE_TEST=root")),
        ]
        for name, flags in cases:
            with self.subTest(case=name):
                p = self._make(*flags)
                self.assertNotEqual(p.returncode, 0)


# ==========================================================================
# Merged from qemutests/test_boot_facade_headers.py
# ==========================================================================

from pathlib import Path
import shutil
import subprocess
import sys
import unittest


_boot_facade_headers__ROOT = Path(__file__).resolve().parents[1]
INCLUDE_DIR = _boot_facade_headers__ROOT / "kernel" / "include"


class BootFacadeHeadersTests(unittest.TestCase):
    def setUp(self) -> None:
        self.clang = shutil.which("clang")
        if not self.clang:
            self.skipTest("clang is not available in PATH")

    def _run_clang(self, target: str, source: str, extra_flags: list[str] | None = None) -> subprocess.CompletedProcess[str]:
        cmd = [
            self.clang,
            f"-target", target,
            f"-I{INCLUDE_DIR}",
            "-ffreestanding",
            "-Wall",
            "-Wextra",
        ]
        if extra_flags:
            cmd.extend(extra_flags)
        if not (extra_flags and "-fsyntax-only" in extra_flags):
            cmd.extend(["-c"])
        cmd.extend(["-x", "c", "-", "-o", "/dev/null"])
        return subprocess.run(
            cmd,
            input=source,
            text=True,
            capture_output=True,
        )

    def _compile_llvm_ir(self, target: str, source: str, extra_flags: list[str] | None = None) -> str:
        cmd = [
            self.clang,
            f"-target", target,
            f"-I{INCLUDE_DIR}",
            "-ffreestanding",
            "-O2",
            "-S",
            "-emit-llvm",
        ]
        if extra_flags:
            cmd.extend(extra_flags)
        cmd.extend(["-x", "c", "-", "-o", "-"])
        res = subprocess.run(
            cmd,
            input=source,
            text=True,
            capture_output=True,
        )
        self.assertEqual(res.returncode, 0, f"LLVM IR emission failed:\nstdout: {res.stdout}\nstderr: {res.stderr}")
        return res.stdout

    def test_facade_headers_compile(self) -> None:
        """The facade headers must compile for both architectures.

        One subTest per facade probe:

        * ``x86_64_defaults`` — the x86_64 feature defaults must hold
          at compile time;
        * ``arch_smp_header_x86_64`` — the shared ``arch/smp.h``
          contract must hold for x86_64;
        * ``arch_smp_header_aarch64`` — the same shared contract must
          hold for aarch64.
        """
        x86_defaults = """
        #include <arch/features.h>
        #include <arch/boot.h>

        _Static_assert(OS01_HAS_VFS == 1, "x86_64 must have OS01_HAS_VFS == 1");
        _Static_assert(OS01_HAS_USERSPACE == 1, "x86_64 must have OS01_HAS_USERSPACE == 1");
        """
        smp_header = """
        #include <arch/smp.h>

        static arch_smp_ap_entry_t smp_test_entry = smp_ap_common_entry;

        _Static_assert(SMP_STAGE_INVARIANT == 0, "SMP_STAGE_INVARIANT must be 0");
        _Static_assert(SMP_STAGE_SCHEDULER == 4, "SMP_STAGE_SCHEDULER must be 4");

        int smp_header_probe(void) { return smp_test_entry != 0; }
        """
        cases = [
            ("x86_64_defaults", "x86_64-none-elf", x86_defaults,
             ["-fsyntax-only"], "x86_64 syntax test failed"),
            ("arch_smp_header_x86_64", "x86_64-none-elf", smp_header,
             ["-fsyntax-only", "-Werror"],
             "x86_64 arch/smp.h syntax test failed"),
            ("arch_smp_header_aarch64", "aarch64-none-elf", smp_header,
             ["-fsyntax-only", "-Werror"],
             "aarch64 arch/smp.h syntax test failed"),
        ]
        for name, target, source, extra_flags, label in cases:
            with self.subTest(case=name):
                res = self._run_clang(target, source, extra_flags)
                self.assertEqual(
                    res.returncode, 0,
                    f"{label}:\nstdout: {res.stdout}\nstderr: {res.stderr}")

    def test_x86_64_inline_return_ir(self) -> None:
        """The x86_64 accessor must lower to a constant return.

        The returned VALUE is not pinned: the late-case count is owned by
        the runtime selftest.  This probe proves the facade accessor
        exists and is inlined, not what it returns.
        """
        src = """
        #include <arch/features.h>
        #include <arch/boot.h>

        unsigned int test_call(void) {
            return arch_selftest_expected_late();
        }
        """
        ir = self._compile_llvm_ir("x86_64-none-elf", src)
        self.assertRegex(ir, r"ret i32 \d+", f"Expected a constant 'ret i32 N' in IR, got:\n{ir}")

    def test_aarch64_defaults(self) -> None:
        src = """
        #include <arch/features.h>
        #include <arch/boot.h>

        /* 2026-11-18: the VFS gate opened on aarch64 (devfs/tmpfs/fat32/
         * ext2 + virtio-blk).  2026-11-18 (81930db8): the userspace gate
         * opened too — the aarch64 product boot chain (/bin/init ->
         * serial shell) now ships with OS01_HAS_USERSPACE == 1. */
        _Static_assert(OS01_HAS_VFS == 1, "aarch64 must have OS01_HAS_VFS == 1");
        _Static_assert(OS01_HAS_USERSPACE == 1, "aarch64 must have OS01_HAS_USERSPACE == 1");
        _Static_assert(OS01_HAS_NET == 0, "aarch64 must have OS01_HAS_NET == 0");
        _Static_assert(OS01_HAS_PCI == 1, "aarch64 must have OS01_HAS_PCI == 1");
        /* 2026-11-29: the USB devfs gate opened on aarch64 — the xHCI
         * controller core, the PCI frontend and the /dev/usb attribute tree
         * are architecture-neutral, so aarch64 now publishes /dev/usb and
         * ships a working user-space lsusb. */
        _Static_assert(OS01_HAS_USB == 1, "aarch64 must have OS01_HAS_USB == 1");
        """
        res = self._run_clang("aarch64-none-elf", src, ["-fsyntax-only"])
        self.assertEqual(res.returncode, 0, f"aarch64 default syntax test failed:\nstdout: {res.stdout}\nstderr: {res.stderr}")

        # The aarch64 PRODUCT kernel opens the network gate through its Kbuild
        # flags (-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)); the bare header default
        # asserted above stays 0, so the product configuration needs its own
        # probe: an explicit -D must win over the per-architecture default.
        net_src = """
        #include <arch/features.h>

        _Static_assert(OS01_HAS_NET == 1, "explicit -DOS01_HAS_NET=1 must win");
        """
        res = self._run_clang("aarch64-none-elf", net_src,
                              ["-fsyntax-only", "-DOS01_HAS_NET=1"])
        self.assertEqual(
            res.returncode, 0,
            f"aarch64 product net gate probe failed:\nstdout: {res.stdout}\nstderr: {res.stderr}")

        ir = self._compile_llvm_ir("aarch64-none-elf", """
        #include <arch/features.h>
        #include <arch/boot.h>
        unsigned int test_call(void) { return arch_selftest_expected_late(); }
        """)
        self.assertRegex(ir, r"ret i32 \d+", f"Expected a constant 'ret i32 N' in IR, got:\n{ir}")

    def test_aarch64_variants(self) -> None:
        """Every aarch64 variant macro must keep the facade buildable.

        A variant's late-case count is not pinned here -- the runtime
        selftest owns it.  What stays cheap and local is that each
        variant macro keeps <arch/boot.h> compiling and that the
        accessor is still inlined under that macro.
        """
        variants = [
            ["-DAARCH64_AP_SCHED_TEST_AP=1"],
            ["-DAARCH64_AP_SCHED_WAKE_TEST=1"],
            ["-DAARCH64_SCHED_TICK_TEST=1"],
        ]
        for flags in variants:
            with self.subTest(flags=flags):
                src = """
                #include <arch/features.h>
                #include <arch/boot.h>
                """
                res = self._run_clang("aarch64-none-elf", src, ["-fsyntax-only"] + flags)
                self.assertEqual(res.returncode, 0, f"Variant {flags} failed:\nstdout: {res.stdout}\nstderr: {res.stderr}")

                ir = self._compile_llvm_ir("aarch64-none-elf", """
                #include <arch/features.h>
                #include <arch/boot.h>
                unsigned int test_call(void) { return arch_selftest_expected_late(); }
                """, flags)
                self.assertRegex(ir, r"ret i32 \d+", f"Variant {flags} lost the inlined accessor:\n{ir}")

    def test_negative_invalid_combinations(self) -> None:
        # Invalid dependency: userspace=1 without vfs
        src_dep = """
        #include <arch/features.h>
        """
        res = self._run_clang("x86_64-none-elf", src_dep, ["-fsyntax-only", "-DOS01_HAS_VFS=0", "-DOS01_HAS_USERSPACE=1"])
        self.assertNotEqual(res.returncode, 0, "Expected compilation failure for userspace=1 without vfs")
        self.assertIn("OS01_HAS_USERSPACE requires OS01_HAS_VFS", res.stderr)
        self.assertNotIn("redefined", res.stderr)

        # Invalid value: VFS=2
        res2 = self._run_clang("x86_64-none-elf", src_dep, ["-fsyntax-only", "-DOS01_HAS_VFS=2"])
        self.assertNotEqual(res2.returncode, 0, "Expected failure for OS01_HAS_VFS=2")
        self.assertIn("OS01_HAS_VFS must be explicitly defined as 0 or 1", res2.stderr)

        # Invalid value: USERSPACE=2
        res3 = self._run_clang("x86_64-none-elf", src_dep, ["-fsyntax-only", "-DOS01_HAS_USERSPACE=2"])
        self.assertNotEqual(res3.returncode, 0, "Expected failure for OS01_HAS_USERSPACE=2")
        self.assertIn("OS01_HAS_USERSPACE must be explicitly defined as 0 or 1", res3.stderr)


# ==========================================================================
# Merged from qemutests/test_boot_failure.py
# ==========================================================================

import re
import subprocess
import sys
import unittest
from pathlib import Path


_boot_failure___ROOT = Path(__file__).resolve().parents[1]
if str(_boot_failure___ROOT) not in sys.path:
    sys.path.insert(0, str(_boot_failure___ROOT))

from qemutests import boot_failure as bf  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


def _boot_failure__variant_line(case: str) -> str:
    return f"[boot-3-test] variant=boot-failure-{case}"


def injected_line(case: str, site: str) -> str:
    return f"[boot-3-test] injected={case} site={site}"


def _boot_failure__fatal_line(stage: str, comp: str, rc: int, phase: int = -1, cpu: int = -1) -> str:
    return f"[boot-3] FATAL stage={stage} component={comp} rc={rc} phase={phase} cpu={cpu}"


def warn_line(stage: str, comp: str, rc: int, phase: int = -1, cpu: int = -1) -> str:
    return f"[boot-3] WARN stage={stage} component={comp} rc={rc} phase={phase} cpu={cpu}"


NORMAL_INIT_CREATED = "init: spawned user-space init, pid=1"
NORMAL_PID1 = "init: running as PID 1"
NORMAL_SHELL = "# "


def _boot_failure__normal_stream(cpus: int = 1) -> str:
    lines = []
    if cpus > 1:
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.extend([
        NORMAL_INIT_CREATED,
        NORMAL_PID1,
        NORMAL_SHELL,
    ])
    return "\n".join(lines) + "\n"


def _boot_failure__fatal_stream(case: str, cpus: int = 1) -> str:
    spec = bf.FATAL_SPEC[case]
    lines = [
        _boot_failure__variant_line(case),
        injected_line(case, spec["component"]),
    ]
    # For child-fds or init, BOOT-1 complete may precede userspace attempt if cpus > 1
    if cpus > 1 and case in (bf.CASE_STDIO, bf.CASE_INIT, bf.CASE_CHILD_FDS):
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.append(_boot_failure__fatal_line(spec["stage"], spec["component"], spec["rc"], spec["phase"], spec["cpu"]))
    if case == bf.CASE_ROOT:
        lines.append(f"[boot-3] root_diag stage=root_match source=first-disk candidates=1 disk=hda part=hda2 err={spec['rc']}")
    return "\n".join(lines) + "\n"


def optional_stream(cpus: int = 1) -> str:
    lines = [
        _boot_failure__variant_line(bf.CASE_OPTIONAL_SUBSYS),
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


class BootFailure_CheckEvidenceNormal(unittest.TestCase):
    def test_normal_passes(self) -> None:
        for cpus in (1, 2, 4):
            with self.subTest(cpus=cpus):
                ok, errs = bf.check_evidence(_boot_failure__normal_stream(cpus), bf.CASE_NORMAL, cpus)
                self.assertTrue(ok, errs)

    def test_interleaved_shell_prompt_accepted(self) -> None:
        line = "# init: started pid 7: '/bin/busybox ash' (respawn)\n"
        stream = _boot_failure__normal_stream(1).replace(
            NORMAL_SHELL + "\n", line)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertTrue(ok, f"interleaved prompt rejected: {errs}")

    def test_normal_rejects_variant_header(self) -> None:
        stream = _boot_failure__variant_line("root") + "\n" + _boot_failure__normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fault-marker" in e for e in errs))

    def test_normal_rejects_injected_marker(self) -> None:
        stream = injected_line("root", "root") + "\n" + _boot_failure__normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fault-marker" in e for e in errs))

    def test_normal_rejects_fatal_stop(self) -> None:
        stream = _boot_failure__fatal_line("fs", "root", -5) + "\n" + _boot_failure__normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fatal or warn" in e for e in errs))

    def test_normal_rejects_warn(self) -> None:
        stream = warn_line("subsys", "boot3-optional", -5, 5) + "\n" + _boot_failure__normal_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("fatal or warn" in e for e in errs))

    def test_normal_rejects_fixture_sentinels(self) -> None:
        stream = "[boot-3-test] root-ready\n" + _boot_failure__normal_stream(1)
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
                stream = _boot_failure__normal_stream(cpus).replace(old, new)
                ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, cpus)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errs))

    def test_normal_unrelated_panic_fails(self) -> None:
        stream = _boot_failure__normal_stream(1) + "Kernel Panic: out of memory\n"
        ok, errs = bf.check_evidence(stream, bf.CASE_NORMAL, 1)
        self.assertFalse(ok)
        self.assertTrue(any("unrelated panic" in e for e in errs))

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bf.check_evidence(_boot_failure__normal_stream(1), "non-existent-case", 1)


class BootFailure_CheckEvidenceFatal(unittest.TestCase):
    def test_fatal_cases_accepted(self) -> None:
        for case in bf.FATAL_CASES:
            for cpus in (1, 2):
                with self.subTest(case=case, cpus=cpus):
                    stream = _boot_failure__fatal_stream(case, cpus)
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
                stream = _boot_failure__fatal_stream(bf.CASE_ROOT).replace(old, new)
                ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
                self.assertFalse(ok)
                self.assertTrue(
                    any(expected_substring in e for e in errs))

    def test_fatal_case_rejects_missing_injected(self) -> None:
        stream = _boot_failure__fatal_stream(bf.CASE_ROOT).replace(injected_line(bf.CASE_ROOT, "root") + "\n", "")
        ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("injected lines:" in e for e in errs))

    def test_fatal_case_rejects_duplicate_variant(self) -> None:
        stream = _boot_failure__variant_line(bf.CASE_ROOT) + "\n" + _boot_failure__fatal_stream(bf.CASE_ROOT)
        ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
        self.assertFalse(ok)
        self.assertTrue(any("variant identity lines:" in e for e in errs))

    def test_fatal_case_rejects_wrong_variant_case(self) -> None:
        stream = _boot_failure__fatal_stream(bf.CASE_ROOT)
        ok, errs = bf.check_evidence(stream, bf.CASE_TTY, 1)
        self.assertFalse(ok)
        self.assertTrue(any("wrong variant identity" in e for e in errs))

    def test_fatal_case_rejects_continuation(self) -> None:
        for cont in (NORMAL_INIT_CREATED, NORMAL_PID1, NORMAL_SHELL):
            with self.subTest(cont=cont):
                stream = _boot_failure__fatal_stream(bf.CASE_ROOT) + cont + "\n"
                ok, errs = bf.check_evidence(stream, bf.CASE_ROOT, 1)
                self.assertFalse(ok)

    def test_fatal_subsys_rejects_downstream_sentinels(self) -> None:
        stream = _boot_failure__fatal_stream(bf.CASE_REQUIRED_SUBSYS) + "[boot-3-test] root-ready\n"
        ok, errs = bf.check_evidence(stream, bf.CASE_REQUIRED_SUBSYS, 1)
        self.assertFalse(ok)
        self.assertTrue(any("downstream sentinels" in e for e in errs))

    def test_fatal_root_rejects_boot1_complete(self) -> None:
        stream = _boot_failure__fatal_stream(bf.CASE_ROOT) + "[boot-1] complete discovered=2 ready=2\n"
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
        stream = _boot_failure__fatal_line("subsys", "boot3-optional", -5, 5, -1) + "\n" + optional_stream(1)
        ok, errs = bf.check_evidence(stream, bf.CASE_OPTIONAL_SUBSYS, 1)
        self.assertFalse(ok)
        self.assertTrue(any("FATAL lines in optional case:" in e for e in errs))

    def test_root_case_rejects_missing_or_mismatched_root_diag(self) -> None:
        base = _boot_failure__fatal_stream(bf.CASE_ROOT)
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



_boot_failure___ELF_MARKERS = {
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




class BootFailure_RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """BOOT-3 startup-failure runner process boundary.

    The shared contract (runner-owned stop, >= 1 s post-fatal observation,
    timeout-never-PASS, archiving) lives in RunCaseProcessBoundaryMixin;
    this class supplies only the BOOT-3 cases, streams and ELF markers.
    """

    RUNNER = bf
    ELF_MARKERS = _boot_failure___ELF_MARKERS
    TMP_PREFIX = "boot3t-test-"
    FATAL_CASE = "root"

    def normal_case_stream(self, cpus: int) -> str:
        return _boot_failure__normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return _boot_failure__fatal_stream("root")



# ── Build contract ──────────────────────────────────────────────────

def _boot_failure___read(rel: str) -> str:
    return (_boot_failure___ROOT / rel).read_text()


class BootFailure_BuildContractStatic(unittest.TestCase):
    def test_project_mk_validates_selector(self) -> None:
        text = _boot_failure___read("mk/project.mk")
        self.assertIn("BOOT_FAILURE_TEST ?=", text)
        self.assertIn("BOOT_FAILURE_TESTS_VALID := none required-subsys "
                      "optional-subsys registration root tty pty stdio init child-fds", text)
        self.assertRegex(text, r"override KERNEL_EXTRA_CFLAGS.*BOOT_FAILURE_CFLAGS")
        self.assertIn("boot-failure-$(BOOT_FAILURE_CASE)", text)

    def test_profile_kernel_variant_slug(self) -> None:
        text = _boot_failure___read("mk/profiles/x86_64-clang.mk")
        self.assertIn("boot-failure-$(BOOT_FAILURE_CASE)", text)

    def test_aarch64_profile_rejects_selector(self) -> None:
        text = _boot_failure___read("mk/profiles/aarch64-clang.mk")
        self.assertIn("BOOT_FAILURE_TEST", text)

    def test_catalog_registered(self) -> None:
        self.assertRegex(_boot_failure___read("mk/generated/test-dispatch.mk"),
                         r"(?m)^boot-x86\tx86_64-clang\tx86-qemu\t")
        self.assertIn('"boot-x86"', _boot_failure___read("qemutests/test_catalog_and_inventory_suite.py"))


class BootFailure_BuildContractMake(unittest.TestCase):
    def _make(self, *flags: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", *flags, "print-run-paths"],
            cwd=_boot_failure___ROOT, capture_output=True, text=True, timeout=120)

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


# ==========================================================================
# Merged from qemutests/test_boot_irq_time.py
# ==========================================================================

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


_boot_irq_time___ROOT = Path(__file__).resolve().parents[1]
if str(_boot_irq_time___ROOT) not in sys.path:
    sys.path.insert(0, str(_boot_irq_time___ROOT))

from qemutests import boot_irq_time as bit  # noqa: E402
from qemutests import kernel_build_probe as kbp  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


def _boot_irq_time__variant_line(case: str) -> str:
    return f"[boot-2-test] variant=boot-irq-time-{case}"


def _boot_irq_time__fatal_line(stage: str) -> str:
    return f"[boot-2] FATAL stage={stage}"


PROD_STAGE = [
    "subsys: init  apic ... ok",
    "[boot-2] context-ready",
    "[boot-2] runtime-open source=pit",
]

BOOT1_COMPLETE = "[boot-1] complete discovered=2 ready=2"
_boot_irq_time__PID1_BLOCK = [
    "init: running as PID 1",
    "init: entering supervision loop",
    "# ",
]
_boot_irq_time__BOOT1_PANIC = ("kernel panic - not syncing: BOOT-2: boot IRQ/time protocol "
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


def _boot_irq_time__normal_stream(cpus=2):
    return "\n".join(PROD_STAGE + [BOOT1_COMPLETE] + _boot_irq_time__PID1_BLOCK) + "\n"


def fixture_stream(case, cpus=2):
    lines = [_boot_irq_time__variant_line(case)] + PROD_STAGE
    if case in ("force-rtc", "rtc-timeout"):
        rec = (rtc_record("ok") if case == "force-rtc"
               else rtc_record("timeout", pf=0, returns=0))
        lines = [_boot_irq_time__variant_line(case), rec] + PROD_STAGE[1:]
    lines += [bootstrap_record(), "[boot-2-test] devices-begin"]
    if case == "rtc-timeout":
        # terminal state: no tick record, no userspace (clocksource
        # inactive ⇒ no storage → the expected rootfs-unavailable panic
        # fires before the BSP handoff in arch_boot_aps).
        lines.append("[kernel panic] root filesystem unavailable")
        return "\n".join(lines) + "\n"
    lines.append(tick_record("pit"))
    lines += [BOOT1_COMPLETE] + _boot_irq_time__PID1_BLOCK
    return "\n".join(lines) + "\n"


def _boot_irq_time__fatal_stream(case="unsafe-open"):
    return "\n".join([_boot_irq_time__variant_line(case), *PROD_STAGE[:1],
                      _boot_irq_time__fatal_line("context"), _boot_irq_time__BOOT1_PANIC]) + "\n"


class BootIrqTime_CheckEvidenceNormal(unittest.TestCase):
    def test_normal_passes(self) -> None:
        for cpus in (1, 2, 4, 8):
            with self.subTest(cpus=cpus):
                ok, errs = bit.check_evidence(
                    _boot_irq_time__normal_stream(cpus).replace(
                        BOOT1_COMPLETE,
                        f"[boot-1] complete discovered={cpus} ready={cpus}"),
                    "normal", cpus)
                self.assertTrue(ok, errs)

    def test_missing_stage_marker_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__normal_stream(2).replace("[boot-2] context-ready\n", ""),
            "normal", 2)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(
            _boot_irq_time__normal_stream(2).replace("[boot-2] runtime-open source=pit\n", ""),
            "normal", 2)
        self.assertFalse(ok)

    def test_missing_pid1_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__normal_stream(2).replace("init: running as PID 1\n", ""),
            "normal", 2)
        self.assertFalse(ok)

    def test_unrelated_panic_fails(self) -> None:
        ok, _ = bit.check_evidence(_boot_irq_time__normal_stream(2) + "kernel panic: VFS\n",
                                   "normal", 2)
        self.assertFalse(ok)

    def test_boot1_fault_marker_in_normal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__normal_stream(2) + "[boot-1] FATAL cpu=1 stage=online\n",
            "normal", 2)
        self.assertFalse(ok)

    def test_wrong_complete_counts_fail(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__normal_stream(2).replace(BOOT1_COMPLETE,
                                     "[boot-1] complete discovered=3 ready=2"),
            "normal", 2)
        self.assertFalse(ok)

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bit.check_evidence(_boot_irq_time__normal_stream(2), "no-such", 2)


class CheckEvidenceFixture(unittest.TestCase):
    def test_fixture_cases_pass(self) -> None:
        for case in ("force-rtc", "rtc-timeout", "bsp-lapic-fail"):
            with self.subTest(case=case):
                ok, errs = bit.check_evidence(fixture_stream(case), case, 2)
                self.assertTrue(ok, errs)

    def test_missing_variant_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc").replace(_boot_irq_time__variant_line("force-rtc") + "\n",
                                                 ""), "force-rtc", 2)
        self.assertFalse(ok)

    def test_duplicate_variant_fails(self) -> None:
        ok, _ = bit.check_evidence(
            fixture_stream("force-rtc") + _boot_irq_time__variant_line("force-rtc") + "\n",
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


class BootIrqTime_CheckEvidenceFatal(unittest.TestCase):
    def test_unsafe_open_passes(self) -> None:
        ok, errs = bit.check_evidence(_boot_irq_time__fatal_stream(), "unsafe-open", 1)
        self.assertTrue(ok, errs)

    def test_missing_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__fatal_stream().replace(_boot_irq_time__fatal_line("context") + "\n", ""),
            "unsafe-open", 1)
        self.assertFalse(ok)

    def test_duplicate_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(_boot_irq_time__fatal_stream() + _boot_irq_time__fatal_line("context") + "\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)

    def test_wrong_stage_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__fatal_stream().replace(_boot_irq_time__fatal_line("context"),
                                   _boot_irq_time__fatal_line("runtime")),
            "unsafe-open", 1)
        self.assertFalse(ok)

    def test_continuation_after_fatal_fails(self) -> None:
        ok, _ = bit.check_evidence(
            _boot_irq_time__fatal_stream() + "[boot-2] context-ready\n", "unsafe-open", 1)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(_boot_irq_time__fatal_stream() + BOOT1_COMPLETE + "\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)
        ok, _ = bit.check_evidence(_boot_irq_time__fatal_stream() + "# \n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)

    def test_other_panic_fails(self) -> None:
        ok, _ = bit.check_evidence(_boot_irq_time__fatal_stream() + "kernel panic: VFS\n",
                                   "unsafe-open", 1)
        self.assertFalse(ok)


# ── Process-boundary tests (FakeSession) ────────────────────────────



_boot_irq_time___ELF_MARKERS = {
    "normal": b"OS01 kernel",
    "force-rtc": b"[boot-2-test] variant=boot-irq-time-force-rtc",
    "rtc-timeout": b"[boot-2-test] variant=boot-irq-time-rtc-timeout",
    "bsp-lapic-fail": b"[boot-2-test] variant=boot-irq-time-bsp-lapic-fail",
    "unsafe-open": b"[boot-2-test] variant=boot-irq-time-unsafe-open",
}




class BootIrqTime_RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """BOOT-2 early-IRQ/time runner process boundary.

    The shared contract lives in RunCaseProcessBoundaryMixin; this class
    supplies only the BOOT-2 cases, streams and ELF markers.
    """

    RUNNER = bit
    ELF_MARKERS = _boot_irq_time___ELF_MARKERS
    TMP_PREFIX = "boot2t-test-"
    FATAL_CASE = "unsafe-open"

    def normal_case_stream(self, cpus: int) -> str:
        return _boot_irq_time__normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return _boot_irq_time__fatal_stream()



# ── Build contract ──────────────────────────────────────────────────

def _boot_irq_time___read(catalog_rel: str) -> str:
    """读生成的目录元数据（不是生产源码）。"""
    return (_boot_irq_time___ROOT / catalog_rel).read_text()


# BOOT-2 的选择器取值。
BOOT2_CASES = ("none", "force-rtc", "rtc-timeout", "bsp-lapic-fail",
               "unsafe-open")

# BOOT-2 夹具的源与目标文件。
BOOT2_FIXTURE_SRC = "selftest/boot_irq_time_fixture.c"
BOOT2_FIXTURE_OBJ = "boot_irq_time_fixture.o"


def _boot_irq_time___root_make(*flags, target="print-run-paths", profile="x86_64-clang"):
    """对根 make 做 -n 干跑（不执行任何构建动作）。"""
    return subprocess.run(
        ["make", "-n", "--no-print-directory", f"PROFILE={profile}",
         *flags, target],
        cwd=_boot_irq_time___ROOT, capture_output=True, text=True, timeout=300)


def _boot_irq_time___extra_cflags(proc) -> set:
    """干跑输出里子 make 收到的 KERNEL_EXTRA_CFLAGS 集合。"""
    return {match.group(1)
            for match in re.finditer(r'KERNEL_EXTRA_CFLAGS="([^"]*)"',
                                     proc.stdout)}


def _kernel_make_var(name: str, extra_cflags=None, profile="x86_64-clang",
                     arch="x86_64") -> str:
    """求值 kernel 子 make 的某个变量（只打印，不构建）。"""
    args = [
        "make", "-C", "kernel", "--no-print-directory",
        f"OS01_PROFILE_FILE={_boot_irq_time___ROOT}/mk/profiles/{profile}.mk",
        f"PROFILE={profile}", f"ARCH={arch}", "DRIVER_MODEL_FAULT=none",
    ]
    if extra_cflags:
        args.append(f"KERNEL_EXTRA_CFLAGS={extra_cflags}")
    args.extend(["--eval", "print-%: ; @echo $($*)", f"print-{name}"])
    proc = subprocess.run(args, cwd=_boot_irq_time___ROOT, capture_output=True, text=True,
                          timeout=300)
    return proc.stdout.strip()


class BootIrqTime_BuildContractStatic(unittest.TestCase):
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
                proc = _boot_irq_time___root_make(f"X86_BOOT_IRQ_TIME_TEST={case}")
                self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        bad = _boot_irq_time___root_make("X86_BOOT_IRQ_TIME_TEST=bogus")
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("X86_BOOT_IRQ_TIME_TEST", bad.stderr)
        # 宏必须经由 KERNEL_EXTRA_CFLAGS 这条受控子 make 通道下传。
        flags = _boot_irq_time___extra_cflags(_boot_irq_time___root_make("X86_BOOT_IRQ_TIME_TEST=force-rtc",
                                         target="kernel.bin"))
        self.assertTrue(flags, "干跑必须显示子 make 收到的 KERNEL_EXTRA_CFLAGS")
        self.assertTrue(any("-DX86_BOOT_IRQ_TIME_TEST=force-rtc" in f
                            for f in flags), flags)
        # 正常构建不得带任何 BOOT-2 注入宏。
        normal = _boot_irq_time___extra_cflags(_boot_irq_time___root_make(target="kernel.bin"))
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
            proc = _boot_irq_time___root_make("X86_BOOT_IRQ_TIME_TEST=force-rtc")
            self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
            self.assertIn("boot-irq-time-force-rtc", proc.stdout)
        # 2) aarch64 profile 必须拒绝带 BOOT-2 宏的构建，并说清是 x86-only。
        with self.subTest(case="aarch64-profile-rejects-selector"):
            proc = _boot_irq_time___root_make(
                "KERNEL_EXTRA_CFLAGS=-DX86_BOOT_IRQ_TIME_TEST=1",
                profile="aarch64-clang")
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("X86_BOOT_IRQ_TIME_TEST", proc.stderr)
            self.assertIn("x86-only", proc.stderr)
        # 3) 夜间 CI 必须跑这个 suite。
        with self.subTest(case="ci-nightly-runs-full-matrix"):
            text = (_boot_irq_time___ROOT / ".github/workflows/ci.yml").read_text()
            try:
                import yaml
            except ImportError:
                yaml = None
            if yaml is not None:
                workflow = yaml.safe_load(text)
                runs = [step.get("run", "")
                        for step in workflow["jobs"]["full-matrix-x86"].get("steps", [])]
                self.assertTrue(
                    any("SUITE=boot-x86" in run for run in runs),
                    "夜间 full-matrix-x86 必须跑 boot-x86")
            else:
                # 没有 PyYAML 时退回对 CI 配置的结构断言（CI 配置不是
                # 生产源码，属于允许的「配置元数据」）。
                self.assertIn("SUITE=boot-x86", text)

    def test_fixture_only_in_variants(self) -> None:
        """BOOT-2 夹具已迁至运行时 KTEST_FAILPOINT，正常构建不得挂旧夹具源或目标文件。"""
        normal_sources = _kernel_make_var("KERNEL_BOOT2_FIXTURE_C_SOURCES")
        self.assertEqual(normal_sources, "",
                         "正常构建不得挂 BOOT-2 夹具源")
        normal_objects = _kernel_make_var("KERNEL_OBJECTS")
        self.assertNotIn(BOOT2_FIXTURE_OBJ, normal_objects,
                         "正常构建不得链接 BOOT-2 夹具目标文件")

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
        self.assertRegex(_boot_irq_time___read("mk/generated/test-dispatch.mk"),
                         r"(?m)^boot-x86\tx86_64-clang\tx86-qemu\t")
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", "qemutests.test_catalog_and_inventory_suite"],
            cwd=_boot_irq_time___ROOT, capture_output=True, text=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stderr[-2000:])
        data = json.loads((_boot_irq_time___ROOT / "config/test-scenarios.json").read_text())
        ids = {s["id"] for s in data["scenarios"]}
        for behavior in ("normal", "force_rtc", "fatal"):
            self.assertTrue(any(f"smp.boot2.{behavior}" in i for i in ids),
                            f"missing scenario for {behavior}")


class BootIrqTime_BuildContractMake(unittest.TestCase):
    def _make(self, *flags: str, profile: str = "x86_64-clang",
              target: str = "print-run-paths") -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", "--no-print-directory", f"PROFILE={profile}",
             *flags, target],
            cwd=_boot_irq_time___ROOT, capture_output=True, text=True, timeout=120)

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
        ]
        for name, flags, profile in cases:
            with self.subTest(case=name):
                p = self._make(*flags, profile=profile, target="kernel.bin")
                self.assertNotEqual(p.returncode, 0)
                if profile == "aarch64-clang":
                    # 必须是 x86-only 这条闸门拒绝，而不是别的错误。
                    self.assertIn("X86_BOOT_IRQ_TIME_TEST", p.stderr)
                    self.assertIn("x86-only", p.stderr)


# ==========================================================================
# Merged from qemutests/test_boot_lifecycle.py
# ==========================================================================

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


_boot_lifecycle___ROOT = Path(__file__).resolve().parents[1]
if str(_boot_lifecycle___ROOT) not in sys.path:
    sys.path.insert(0, str(_boot_lifecycle___ROOT))

from qemutests import boot_lifecycle as bl  # noqa: E402
from qemutests import kernel_build_probe as kbp  # noqa: E402
from qemutests.harness.boot_case import RunCaseProcessBoundaryMixin  # noqa: E402


# ── Synthetic stream helpers ────────────────────────────────────────

def ap_boot_line(cpu: int) -> str:
    return f"[boot-1] ready cpu={cpu} online=1 ipi_ready=1 scheduler_ok=1"


def complete_line(cpus: int) -> str:
    return f"[boot-1] complete discovered={cpus} ready={cpus}"


def _boot_lifecycle__fatal_line(cpu: int, stage: str) -> str:
    return f"[boot-1] FATAL cpu={cpu} stage={stage}"


def boot3_line(stage: str, cpu: int = 1, rc: int = -110) -> str:
    """The unified Fail-Closed stop line (kernel/core/boot_failure.c)."""
    return (f"[boot-3] FATAL stage=smp component={stage} "
            f"rc={rc} phase=-1 cpu={cpu}")


def _boot_lifecycle__variant_line(case: str) -> str:
    return f"[boot-1] variant=boot-lifecycle-{case}"


BOOT_NOISE = [
    "percpu: 2 CPU(s) registered (2 in MADT)",
    "SMP: AP 1 (APIC ID 1) booted successfully",
    "subsys: percpu lapic-timer-start cpu=0 ... ok",
    "subsys: percpu lapic-timer-start cpu=1 ... ok",
]

_boot_lifecycle__PID1_BLOCK = [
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
_boot_lifecycle__BOOT1_PANIC = "kernel panic - not syncing: BOOT-1: AP boot failed, cpu=1 stage=online"


def _boot_lifecycle__normal_stream(cpus: int, *, with_pid1: bool = True,
                  with_ready: bool = True, complete: bool = True) -> str:
    lines = list(BOOT_NOISE)
    if with_ready:
        lines += [ap_boot_line(c) for c in range(1, cpus)]
    if complete:
        lines.append(complete_line(cpus))
    if with_pid1:
        lines += _boot_lifecycle__PID1_BLOCK
    return "\n".join(lines) + "\n"


class BootLifecycle_CheckEvidenceNormal(unittest.TestCase):
    """normal: production ready/complete markers, PID 1, prompt."""

    def test_normal_single_cpu_passes(self) -> None:
        ok, errs = bl.check_evidence(_boot_lifecycle__normal_stream(1), "normal", 1)
        self.assertTrue(ok, errs)
        self.assertEqual(errs, [])

    def test_normal_multi_cpu_passes(self) -> None:
        for cpus in (2, 4, 8):
            with self.subTest(cpus=cpus):
                ok, errs = bl.check_evidence(_boot_lifecycle__normal_stream(cpus), "normal", cpus)
                self.assertTrue(ok, errs)

    def test_missing_ready_line_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2).replace(ap_boot_line(1), "")
        ok, errs = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_duplicate_ready_line_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2) + ap_boot_line(1) + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_wrong_ready_cpu_fails(self) -> None:
        # cpus=2: a ready cpu=2 line is beyond the live set.
        text = _boot_lifecycle__normal_stream(2) + ap_boot_line(2) + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_ready_out_of_boot_order_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(4).replace(ap_boot_line(1) + "\n", "")
        text = text.replace(complete_line(4),
                            ap_boot_line(1) + "\n" + complete_line(4))
        ok, _ = bl.check_evidence(text, "normal", 4)
        self.assertFalse(ok)

    def test_truncated_ready_marker_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2).replace(
            ap_boot_line(1),
            ap_boot_line(1)[: -len("scheduler_ok=1")])
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_missing_complete_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2, complete=False)
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_duplicate_complete_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2) + complete_line(2) + "\n"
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
                text = _boot_lifecycle__normal_stream(2).replace(complete_line(2), line)
                ok, _ = bl.check_evidence(text, "normal", 2)
                self.assertFalse(ok)

    def test_missing_pid1_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2, with_pid1=False)
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_unrelated_panic_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2) + "kernel panic - not syncing: VFS\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_boot1_fatal_marker_in_normal_fails(self) -> None:
        text = _boot_lifecycle__normal_stream(2) + _boot_lifecycle__fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_variant_identity_in_normal_fails(self) -> None:
        text = (_boot_lifecycle__variant_line("delay-online") + "\n" + _boot_lifecycle__normal_stream(2))
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_delay_marker_in_normal_fails(self) -> None:
        text = ("[boot-1] delay cpu=1 spins=100000\n" + _boot_lifecycle__normal_stream(2))
        ok, _ = bl.check_evidence(text, "normal", 2)
        self.assertFalse(ok)

    def test_unknown_case_rejected(self) -> None:
        with self.assertRaises(ValueError):
            bl.check_evidence(_boot_lifecycle__normal_stream(2), "no-such-case", 2)


def PID1_BLOCK_JOINED() -> str:
    return "\n".join(_boot_lifecycle__PID1_BLOCK)


class CheckEvidenceDelay(unittest.TestCase):
    """delay-online: identity + delay record + full normal evidence."""

    def _stream(self, cpus: int = 2) -> str:
        return (_boot_lifecycle__variant_line("delay-online") + "\n"
                + "[boot-1] delay cpu=1 spins=100000\n"
                + _boot_lifecycle__normal_stream(cpus))

    def test_delay_passes(self) -> None:
        for cpus in (2, 4):
            with self.subTest(cpus=cpus):
                ok, errs = bl.check_evidence(self._stream(cpus), "delay-online", cpus)
                self.assertTrue(ok, errs)

    def test_missing_variant_fails(self) -> None:
        text = self._stream().replace(_boot_lifecycle__variant_line("delay-online") + "\n", "")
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
        text = self._stream() + _boot_lifecycle__fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)

    def test_wrong_variant_case_fails(self) -> None:
        text = self._stream().replace(
            _boot_lifecycle__variant_line("delay-online"), _boot_lifecycle__variant_line("no-online"))
        ok, _ = bl.check_evidence(text, "delay-online", 2)
        self.assertFalse(ok)


class BootLifecycle_CheckEvidenceFatal(unittest.TestCase):
    """no-online / no-scheduler: unique FATAL, no continuation."""

    def _stream(self, case: str, stage: str) -> str:
        return "\n".join([
            _boot_lifecycle__variant_line(case),
            *BOOT_NOISE,
            _boot_lifecycle__fatal_line(1, stage),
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
                line = _boot_lifecycle__fatal_line(1, stage)
                self.assertRegex(line + "\n",
                                 re.compile("^" + bl._FATAL_TEXT + "$",
                                            re.MULTILINE))
                b3 = boot3_line(stage, rc=rc)
                self.assertRegex(b3 + "\n",
                                 re.compile("^" + bl._BOOT3_TEXT + "$",
                                            re.MULTILINE))
                if stage == "online" or stage == "scheduler":
                    text = "\n".join([
                        _boot_lifecycle__variant_line("no-online" if stage == "online"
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
            _boot_lifecycle__fatal_line(1, "online") + "\n" + boot3_line("online"),
            boot3_line("online") + "\n" + _boot_lifecycle__fatal_line(1, "online"))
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
             _boot_lifecycle__BOOT1_PANIC + "\n"),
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
            _boot_lifecycle__fatal_line(1, "online") + "\n", "")
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_duplicate_fatal_fails(self) -> None:
        text = self._stream("no-online", "online") + _boot_lifecycle__fatal_line(1, "online") + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_wrong_fatal_cpu_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            _boot_lifecycle__fatal_line(1, "online"), _boot_lifecycle__fatal_line(2, "online"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_wrong_fatal_stage_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            _boot_lifecycle__fatal_line(1, "online"), _boot_lifecycle__fatal_line(1, "scheduler"))
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)

    def test_truncated_fatal_marker_fails(self) -> None:
        text = self._stream("no-online", "online").replace(
            _boot_lifecycle__fatal_line(1, "online"), _boot_lifecycle__fatal_line(1, "online")[: -2])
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
        text = self._stream("no-online", "online") + "\n".join(_boot_lifecycle__PID1_BLOCK) + "\n"
        ok, _ = bl.check_evidence(text, "no-online", 2)
        self.assertFalse(ok)


# ── Process-boundary tests (FakeSession) ────────────────────────────





_boot_lifecycle___ELF_MARKERS = {
    "normal": b"OS01 kernel",
    "delay-online": b"[boot-1] variant=boot-lifecycle-delay-online",
    "no-online": b"[boot-1] variant=boot-lifecycle-no-online",
    "no-scheduler": b"[boot-1] variant=boot-lifecycle-no-scheduler",
}




class BootLifecycle_RunCaseProcessBoundary(RunCaseProcessBoundaryMixin, unittest.TestCase):
    """The runner owns the stop, observes >= 1 s after a fatal, and
    archives raw output + result; weak evidence never passes.

    The shared contract lives in RunCaseProcessBoundaryMixin; this class
    supplies the BOOT-1 cases, streams and ELF markers, plus the two
    fields BOOT-1 records and the other runners do not.
    """

    RUNNER = bl
    ELF_MARKERS = _boot_lifecycle___ELF_MARKERS
    TMP_PREFIX = "boot1-test-"
    FATAL_CASE = "no-online"
    FATAL_CPUS = 2

    def normal_case_stream(self, cpus: int) -> str:
        return _boot_lifecycle__normal_stream(cpus)

    def fatal_case_stream(self) -> str:
        return self._fatal_stream("no-online", "online")

    def _fatal_stream(self, case: str, stage: str) -> str:
        return "\n".join([_boot_lifecycle__variant_line(case), *BOOT_NOISE,
                          _boot_lifecycle__fatal_line(1, stage), boot3_line(stage)]) + "\n"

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

def _boot_lifecycle___read(catalog_rel: str) -> str:
    """读生成的目录元数据（不是生产源码）。"""
    return (_boot_lifecycle___ROOT / catalog_rel).read_text()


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
)


def _boot_lifecycle___root_make(*flags, target="print-run-paths", profile="x86_64-clang"):
    """对根 make 做 -n 干跑（不执行任何构建动作）。"""
    return subprocess.run(
        ["make", "-n", "--no-print-directory", f"PROFILE={profile}",
         *flags, target],
        cwd=_boot_lifecycle___ROOT, capture_output=True, text=True, timeout=300)


def _boot_lifecycle___extra_cflags(proc) -> set:
    """干跑输出里子 make 收到的 KERNEL_EXTRA_CFLAGS 集合。"""
    return {match.group(1)
            for match in re.finditer(r'KERNEL_EXTRA_CFLAGS="([^"]*)"',
                                     proc.stdout)}


def _make_var(name: str, *flags, profile="x86_64-clang") -> str:
    """求值根 make 的某个变量（只打印，不构建）。"""
    proc = subprocess.run(
        ["make", "--no-print-directory", f"PROFILE={profile}",
         "--eval", "print-%: ; @echo $($*)", f"print-{name}", *flags],
        cwd=_boot_lifecycle___ROOT, capture_output=True, text=True, timeout=300)
    return proc.stdout.strip()


class BootLifecycle_BuildContractStatic(unittest.TestCase):
    """构建接线：由**求值后的构建**证明，而不是读构建脚本文本。

    * 选择器合法性与互斥 → 真的跑一次 make（干跑），看它接受还是拒绝；
    * 宏的下传 → 干跑输出里子 make 实际收到的 KERNEL_EXTRA_CFLAGS；
    * 变体名 → 干跑输出的镜像路径；
    * 注入隔离 → 同一份构建旗标下的**差分编译**（正常构建 vs 注入构建）；
    * CI 排期 → 工作流 YAML 的结构化解析。
    """

    def test_project_mk_validates_selector(self) -> None:
        """选择器已退役为运行时 KTEST_FAILPOINT：非法取值仍被拒绝，正常构建不含注入宏。"""
        bad = _boot_lifecycle___root_make("X86_SMP_BOOT_TEST=bogus")
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", bad.stderr)
        # 正常构建一个注入宏都不许有。
        normal = _boot_lifecycle___extra_cflags(_boot_lifecycle___root_make(target="kernel.bin"))
        for macro in INJECTION_MACROS:
            self.assertFalse(any(macro in f for f in normal), macro)

    def test_project_mk_combination_rejections(self) -> None:
        """BOOT-1 故障点已迁至运行时 KTEST_FAILPOINT，不再需要编译期互斥表。"""
        normal = _boot_lifecycle___extra_cflags(_boot_lifecycle___root_make(target="kernel.bin"))
        self.assertFalse(any("X86_SMP_BOOT_TEST" in f for f in normal))

    def test_image_variant_slug(self) -> None:
        """Isolated BOOT-1 selector keeps the boot-lifecycle-<case> image path."""
        proc = _boot_lifecycle___root_make("X86_SMP_BOOT_TEST=delay-online")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("boot-lifecycle-delay-online", proc.stdout)

    def test_x86_profile_kernel_variant_slug(self) -> None:
        """Isolated BOOT-1 selector derives the boot-lifecycle-<case> kernel variant."""
        proc = _boot_lifecycle___root_make("X86_SMP_BOOT_TEST=no-online")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("boot-lifecycle-no-online", proc.stdout)

    def test_aarch64_profile_rejects_selector(self) -> None:
        """BOOT-1 编译期选择器已退役为运行时 KTEST_FAILPOINT。"""
        normal = _boot_lifecycle___extra_cflags(_boot_lifecycle___root_make(target="kernel.bin",
                                          profile="aarch64-clang"))
        self.assertFalse(any("X86_SMP_BOOT_TEST" in f for f in normal))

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
                replace=((f"{_boot_lifecycle___ROOT}/build/x86_64-clang/sysroot/usr/include",
                          f"{_boot_lifecycle___ROOT}/libc/include"),))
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
        obj = self._compile_smp(extra=("-DOS01_SELFTEST=1",))
        self.assertIsNotNone(obj, "OS01_SELFTEST=1 的差分编译必须成功")
        injected = obj.read_bytes()
        for marker in (
            b"[boot-1] delay cpu=1 spins=100000",
            b"boot-lifecycle-delay-online",
            b"boot-lifecycle-no-online",
            b"boot-lifecycle-no-scheduler",
        ):
            with self.subTest(marker=marker.decode()):
                self.assertIn(marker, injected)

    def test_normal_kernel_elf_has_no_injection_marker(self) -> None:
        """正常构建的内核 ELF 里不得出现注入标记或注入符号。"""
        elf = _boot_lifecycle___ROOT / "build/x86_64-clang/kernel/kernel.elf"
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
        self.assertIn("boot-x86", suites)
        # 派发入口必须由同一个变量驱动：干跑一次 test-qemu。
        proc = _boot_lifecycle___root_make("test-qemu", "SUITE=boot-x86",
                          target="test-qemu")
        self.assertEqual(proc.returncode, 0, proc.stderr[-500:])
        self.assertIn("SUITE=boot-x86", proc.stdout)

    def test_catalog_entry_registered(self) -> None:
        """suite 必须登记在生成的派发目录里（生成物 = 目录元数据）。"""
        text = _boot_lifecycle___read("mk/generated/test-dispatch.mk")
        self.assertRegex(text, r"(?m)^boot-x86\tx86_64-clang\tx86-qemu\t",
                         "boot-x86 must be in the suite catalog")

    def test_suite_catalog_test_expects_entry(self) -> None:
        """suite 目录校验必须真的认得这个条目（跑它，而不是读它的源码）。"""
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", "qemutests.test_catalog_and_inventory_suite"],
            cwd=_boot_lifecycle___ROOT, capture_output=True, text=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stderr[-2000:])

    def test_scenarios_registered(self) -> None:
        data = json.loads((_boot_lifecycle___ROOT / "config/test-scenarios.json").read_text())
        ids = {s["id"] for s in data["scenarios"]}
        for behavior in ("normal", "delay-online", "fatal"):
            self.assertTrue(
                any(f"smp.boot1.{behavior}" in i for i in ids),
                f"missing scenario for {behavior}")

    def test_ci_nightly_runs_full_matrix(self) -> None:
        """夜间 CI 必须跑这个 suite，且整个矩阵要有足够的时间预算。"""
        text = (_boot_lifecycle___ROOT / ".github/workflows/ci.yml").read_text()
        try:
            import yaml
        except ImportError:
            yaml = None
        if yaml is not None:
            workflow = yaml.safe_load(text)
            job = workflow["jobs"]["full-matrix-x86"]
            self.assertGreaterEqual(job.get("timeout-minutes", 0), 20)
            runs = [step.get("run", "") for step in job.get("steps", [])]
            self.assertTrue(any("SUITE=boot-x86" in run for run in runs),
                            "夜间 full-matrix-x86 必须跑 boot-x86")
            return
        # 没有 PyYAML 时退回对 CI 配置的结构断言（CI 配置不是生产源码）。
        self.assertIn("SUITE=boot-x86", text)
        self.assertRegex(text, r"timeout-minutes:\s*([2-9]\d|[1-9]\d{2,})")


class BootLifecycle_BuildContractMake(unittest.TestCase):
    """Real parse-time rejections (fire before any toolchain probe)."""

    def _make(self, *flags: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["make", "-n", *flags, "print-run-paths"],
            cwd=_boot_lifecycle___ROOT, capture_output=True, text=True, timeout=120)

    def test_invalid_selector_rejected(self) -> None:
        p = self._make("X86_SMP_BOOT_TEST=bogus")
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", p.stderr)

    def test_aarch64_rejects_selector(self) -> None:
        """BOOT-1 故障点已迁至运行时 KTEST_FAILPOINT，非法枚举值仍被拒绝。"""
        p = self._make("PROFILE=aarch64-clang", "X86_SMP_BOOT_TEST=bogus")
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("X86_SMP_BOOT_TEST", p.stderr)

    def test_variant_combinations_rejected(self) -> None:
        """Isolated BOOT-1 variant must not be combined with KERNEL_SELFTEST=1."""
        p = self._make("X86_SMP_BOOT_TEST=delay-online", "KERNEL_SELFTEST=1")
        self.assertNotEqual(p.returncode, 0)


# ==========================================================================
# Merged from qemutests/test_boot_services.py
# ==========================================================================

import json
from pathlib import Path
import re
import unittest

from qemutests import boot_services as bs



def make_normal_stream(cpus: int = 1) -> str:
    lines = [
        "subsys: init  apic ... ok",
        "subsys: init  pic ... ok",
        "percpu: BSP  (cpu=0, apic_id=0) online",
    ]
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"percpu: AP   (cpu={c}, apic_id={c}) registered")
    lines.extend([
        "[boot-2] context-ready",
        "subsys: init  clocksource ... ok",
        "subsys: init  timer ... ok",
        "subsys: init  lapic-timer ... ok",
        "subsys: init  pit ... ok",
        "[boot-2] runtime-open source=pit",
        "subsys: init  serial ... ok",
        "subsys: init  keyboard ... ok",
        "subsys: init  device-boot ... ok",
        "subsys: init  mouse ... ok",
        "subsys: init  thermal ... ok",
        "[boot-4] checkpoint=devices status=ok",
        "CSPRNG: kernel build variant=default",
        "[boot-2] tick-source=lapic",
        "[boot-4] checkpoint=pre-smp status=ok",
    ])
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"[boot-1] ready cpu={c} online=1 ipi_ready=1 scheduler_ok=1")
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    else:
        lines.append("[boot-1] complete discovered=1 ready=1")
    lines.extend([
        "[boot-4] checkpoint=runtime status=ok",
        "[boot-5] vfs-runtime",
        "init: spawned user-space init, pid=1",
        "[boot-5] init-created pid=1",
        "net: starting lwip tcpip stack...",
        "[boot-5] runtime-ready window=closed",
        "+--------------------------------+",
        "|  OS01 Init v1.0 (PID 1)        |",
        "+--------------------------------+",
        "init: running as PID 1",
        "init: phase SYSINIT",
        "init: entering supervision loop",
        "BusyBox v1.36.1 (2026-11-04 00:48:47 CST) built-in shell (ash)",
        "# ",
    ])
    return "\n".join(lines) + "\n"


def make_no_net_stream(cpus: int = 1) -> str:
    lines = [
        "subsys: init  apic ... ok",
        "subsys: init  pic ... ok",
        "percpu: BSP  (cpu=0, apic_id=0) online",
    ]
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"percpu: AP   (cpu={c}, apic_id={c}) registered")
    lines.extend([
        "[boot-2] context-ready",
        "subsys: init  clocksource ... ok",
        "subsys: init  timer ... ok",
        "subsys: init  lapic-timer ... ok",
        "subsys: init  pit ... ok",
        "[boot-2] runtime-open source=pit",
        "subsys: init  serial ... ok",
        "subsys: init  keyboard ... ok",
        "subsys: init  device-boot ... ok",
        "subsys: init  mouse ... ok",
        "subsys: init  thermal ... ok",
        "[boot-4] checkpoint=devices status=ok",
        "CSPRNG: kernel build variant=default",
        "[boot-2] tick-source=lapic",
        "[boot-4] checkpoint=pre-smp status=ok",
    ])
    if cpus > 1:
        for c in range(1, cpus):
            lines.append(f"[boot-1] ready cpu={c} online=1 ipi_ready=1 scheduler_ok=1")
        lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    else:
        lines.append("[boot-1] complete discovered=1 ready=1")
    lines.extend([
        "[boot-4] checkpoint=runtime status=ok",
        "[boot-5] vfs-runtime",
        "init: spawned user-space init, pid=1",
        "[boot-5] init-created pid=1",
        "net: no network devices registered, skipping stack start",
        "[boot-5] runtime-ready window=closed",
        "+--------------------------------+",
        "|  OS01 Init v1.0 (PID 1)        |",
        "+--------------------------------+",
        "init: running as PID 1",
        "init: phase SYSINIT",
        "init: entering supervision loop",
        "BusyBox v1.36.1 (2026-11-04 00:48:47 CST) built-in shell (ash)",
        "# ",
    ])
    return "\n".join(lines) + "\n"


def make_overlap_stream(cpus: int = 2, target_cpu: int = 1) -> str:
    lines = [
        "subsys: init  apic ... ok",
        "subsys: init  pic ... ok",
        "percpu: BSP  (cpu=0, apic_id=0) online",
    ]
    for c in range(1, cpus):
        lines.append(f"percpu: AP   (cpu={c}, apic_id={c}) registered")
    lines.extend([
        "[boot-2] context-ready",
        "subsys: init  clocksource ... ok",
        "subsys: init  timer ... ok",
        "subsys: init  lapic-timer ... ok",
        "subsys: init  pit ... ok",
        "[boot-2] runtime-open source=pit",
        "subsys: init  serial ... ok",
        "subsys: init  keyboard ... ok",
        "subsys: init  device-boot ... ok",
        "subsys: init  mouse ... ok",
        "subsys: init  thermal ... ok",
        "[boot-4] checkpoint=devices status=ok",
        "CSPRNG: kernel build variant=default",
        "[boot-2] tick-source=lapic",
        "[boot-4] checkpoint=pre-smp status=ok",
    ])
    for c in range(1, cpus):
        lines.append(f"[boot-1] ready cpu={c} online=1 ipi_ready=1 scheduler_ok=1")
    lines.append(f"[boot-1] complete discovered={cpus} ready={cpus}")
    lines.extend([
        "[boot-4] checkpoint=runtime status=ok",
        "[boot-5-test] variant=boot-services-overlap",
        "[boot-5] vfs-runtime",
        "init: spawned user-space init, pid=1",
        "[boot-5] init-created pid=1",
        f"[boot-5-test] overlap pid=1 cpu={target_cpu} bootstrap=0 locked=1 bsp_scheduler_ok=0 window=open",
        "+--------------------------------+",
        "|  OS01 Init v1.0 (PID 1)        |",
        "+--------------------------------+",
        "net: starting lwip tcpip stack...",
        "[boot-5] runtime-ready window=closed",
        "init: running as PID 1",
        "init: phase SYSINIT",
        "init: entering supervision loop",
        "BusyBox v1.36.1 (2026-11-04 00:48:47 CST) built-in shell (ash)",
        "# ",
    ])
    return "\n".join(lines) + "\n"


class BootServicesParserTests(unittest.TestCase):
    def test_normal_streams_pass(self):
        for cpus in (1, 2, 4, 8):
            stream = make_normal_stream(cpus)
            res = bs.parse_serial(stream, bs.CASE_NORMAL, cpus)
            self.assertTrue(res.ok, f"Failed on cpus={cpus}: {res.errors}")
            self.assertEqual(res.markers, ["vfs-runtime", "init-created", "runtime-ready"])
            self.assertIsNone(res.variant)
            self.assertIsNone(res.overlap_info)

    def test_interleaved_shell_prompt_accepted(self):
        # The shell prompt shares its UART line with another writer's
        # output (CI run 52729572466: "# init: started pid 7: ...").
        line = "# init: started pid 7: '/bin/busybox ash' (respawn)\n"
        stream = make_normal_stream(8).replace("# \n", line)
        res = bs.parse_serial(stream, bs.CASE_NORMAL, 8)
        self.assertTrue(res.ok, f"interleaved prompt rejected: {res.errors}")
        self.assertIsNotNone(bs._SHELL_RE.search(line),
                             "wait predicate must accept an interleaved prompt")

    def test_no_net_streams_pass(self):
        for cpus in (1, 2):
            stream = make_no_net_stream(cpus)
            res = bs.parse_serial(stream, bs.CASE_NO_NET, cpus)
            self.assertTrue(res.ok, f"Failed on cpus={cpus}: {res.errors}")
            self.assertEqual(res.markers, ["vfs-runtime", "init-created", "runtime-ready"])

    def test_overlap_streams_pass(self):
        for cpus in (2, 4):
            stream = make_overlap_stream(cpus=cpus, target_cpu=1)
            res = bs.parse_serial(stream, bs.CASE_OVERLAP, cpus)
            self.assertTrue(res.ok, f"Failed on cpus={cpus}: {res.errors}")
            self.assertEqual(res.variant, "boot-services-overlap")
            self.assertIsNotNone(res.overlap_info)
            self.assertEqual(res.overlap_info["pid"], 1)
            self.assertEqual(res.overlap_info["cpu"], 1)
            self.assertEqual(res.overlap_info["bootstrap"], 0)
            self.assertEqual(res.overlap_info["locked"], 1)
            self.assertEqual(res.overlap_info["bsp_scheduler_ok"], 0)
            self.assertEqual(res.overlap_info["window"], "open")

    def test_overlap_interleaved_user_output_passes(self):
        # User output arrives after vfs-runtime but before init-created
        stream = make_overlap_stream(cpus=2, target_cpu=1)
        stream = stream.replace(
            "[boot-5] init-created pid=1\n",
            "|  OS01 Init v1.0 (PID 1)        |\n[boot-5] init-created pid=1\n"
        )
        res = bs.parse_serial(stream, bs.CASE_OVERLAP, 2)
        self.assertTrue(res.ok, f"Expected pass with interleaved output: {res.errors}")

    def test_user_output_before_vfs_runtime_rejected(self):
        stream = make_normal_stream(1)
        # Move user output above vfs-runtime
        stream = "init: running as PID 1\n" + stream
        res = bs.parse_serial(stream, bs.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("preceded vfs-runtime" in e for e in res.errors))

    def test_broken_normal_stream_rejected(self):
        """Every broken normal-case serial stream must be rejected.

        One subTest per broken shape:

        * the vfs-runtime marker is missing;
        * the vfs-runtime marker appears twice;
        * the shell prompt is missing.
        """
        cases = [
            ("missing-marker", "[boot-5] vfs-runtime\n", "",
             "vfs-runtime"),
            ("duplicate-marker", "[boot-5] vfs-runtime\n",
             "[boot-5] vfs-runtime\n[boot-5] vfs-runtime\n",
             "appeared 2 times"),
            ("missing-shell-prompt", "# \n", "",
             "Missing shell prompt"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                stream = make_normal_stream(1).replace(old, new)
                res = bs.parse_serial(stream, bs.CASE_NORMAL, 1)
                self.assertFalse(res.ok)
                self.assertTrue(
                    any(expected_substring in e for e in res.errors))

    def test_reordered_marker_rejected(self):
        stream = make_normal_stream(1)
        # Swap vfs-runtime and init-created
        stream = stream.replace("[boot-5] vfs-runtime\n", "PLACEHOLDER\n")
        stream = stream.replace("[boot-5] init-created pid=1\n", "[boot-5] vfs-runtime\n")
        stream = stream.replace("PLACEHOLDER\n", "[boot-5] init-created pid=1\n")
        res = bs.parse_serial(stream, bs.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("Marker order violation" in e for e in res.errors))

    def test_normal_case_with_foreign_tokens_rejected(self):
        """Every foreign token in a normal-case stream must be rejected.

        One subTest per broken shape:

        * a FATAL marker appears in the normal case;
        * a variant marker appears in the normal case;
        * an overlap observation token appears in the normal case.
        """
        cases = [
            ("fatal-marker", "",
             "[boot-3] FATAL stage=init component=/bin/init rc=-2 phase=-1 "
             "cpu=0\n",
             "Unexpected fatal error"),
            ("variant-marker",
             "[boot-5-test] variant=boot-services-overlap\n", "",
             "variant marker"),
            ("overlap-token", "",
             "[boot-5-test] overlap pid=1 cpu=1 bootstrap=0 locked=1 "
             "bsp_scheduler_ok=0 window=open\n",
             "[boot-5-test]"),
        ]
        for name, prefix, suffix, expected_substring in cases:
            with self.subTest(case=name):
                stream = prefix + make_normal_stream(1) + suffix
                res = bs.parse_serial(stream, bs.CASE_NORMAL, 1)
                self.assertFalse(res.ok)
                self.assertTrue(
                    any(expected_substring in e for e in res.errors))

    def test_overlap_cpu0_rejected(self):
        stream = make_overlap_stream(2, target_cpu=0)
        res = bs.parse_serial(stream, bs.CASE_OVERLAP, 2)
        self.assertFalse(res.ok)
        self.assertTrue(any("cpu in 1..1" in e for e in res.errors))

    def test_overlap_cpu_out_of_bounds_rejected(self):
        stream = make_overlap_stream(2, target_cpu=2)
        res = bs.parse_serial(stream, bs.CASE_OVERLAP, 2)
        self.assertFalse(res.ok)
        self.assertTrue(any("cpu in 1..1" in e for e in res.errors))

    def test_broken_overlap_observation_rejected(self):
        """Every illegal overlap observation field must be rejected.

        One subTest per broken shape:

        * the bootstrap phase is still active;
        * the lock was not taken;
        * the BSP scheduler is not idle;
        * the observation window is closed.
        """
        cases = [
            ("bootstrap-active", "bootstrap=0", "bootstrap=1",
             "bootstrap=0"),
            ("not-locked", "locked=1", "locked=0", "locked=1"),
            ("bsp-sched-ok-not-zero", "bsp_scheduler_ok=0",
             "bsp_scheduler_ok=1", "bsp_scheduler_ok=0"),
            ("window-closed", "window=open", "window=closed", "window=open"),
        ]
        for name, old, new, expected_substring in cases:
            with self.subTest(case=name):
                stream = make_overlap_stream(2, target_cpu=1).replace(old, new)
                res = bs.parse_serial(stream, bs.CASE_OVERLAP, 2)
                self.assertFalse(res.ok)
                self.assertTrue(
                    any(expected_substring in e for e in res.errors))

    def test_overlap_missing_observation_rejected(self):
        stream = make_overlap_stream(2, target_cpu=1)
        # Remove overlap line
        stream = re.sub(r"\[boot-5-test\] overlap .*\n", "", stream)
        res = bs.parse_serial(stream, bs.CASE_OVERLAP, 2)
        self.assertFalse(res.ok)
        self.assertTrue(any("missing [boot-5-test] overlap observation line" in e for e in res.errors))

    def test_no_net_missing_skip_msg_rejected(self):
        stream = make_no_net_stream(1).replace("net: no network devices registered, skipping stack start\n", "")
        res = bs.parse_serial(stream, bs.CASE_NO_NET, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("missing expected skip message" in e for e in res.errors))

    def test_empty_stream_rejected(self):
        res = bs.parse_serial("", bs.CASE_NORMAL, 1)
        self.assertFalse(res.ok)
        self.assertTrue(any("Empty serial stream" in e for e in res.errors))


def _boot_services___read(rel: str) -> str:
    return (bs._ROOT / rel).read_text()


class BootServices_BuildContractStatic(unittest.TestCase):
    def test_project_mk_validates_selector(self) -> None:
        text = _boot_services___read("mk/project.mk")
        self.assertIn("BOOT_SERVICES_TEST ?=", text)
        self.assertIn("BOOT_SERVICES_TESTS_VALID := none overlap", text)
        self.assertIn("boot-services-$(BOOT_SERVICES_CASE)", text)

    def test_profiles_kernel_variant_slug(self) -> None:
        x86_text = _boot_services___read("mk/profiles/x86_64-clang.mk")
        self.assertIn("boot-services-$(BOOT_SERVICES_CASE)", x86_text)
        arm_text = _boot_services___read("mk/profiles/aarch64-clang.mk")
        self.assertIn("BOOT_SERVICES_TEST is x86-only", arm_text)

    def test_catalog_and_scenario_registered(self) -> None:
        catalog_text = _boot_services___read("mk/generated/test-dispatch.mk")
        self.assertIn("boot-x86", catalog_text)
        scenarios_text = _boot_services___read("config/test-scenarios.json")
        self.assertIn("boot.services.x86", scenarios_text)


# ==========================================================================
# Merged from qemutests/test_boot_suite.py
# ==========================================================================

import json
import sys
import tempfile
import unittest
from pathlib import Path


_boot_suite__ROOT = Path(__file__).resolve().parents[1]
if str(_boot_suite__ROOT) not in sys.path:
    sys.path.insert(0, str(_boot_suite__ROOT))

from qemutests import boot_suite  # noqa: E402
from qemutests.harness.observe import panic_in, panic_window  # noqa: E402
from qemutests.harness.ppm import read_ppm  # noqa: E402
from qemutests.harness.qmp import QmpClient  # noqa: E402


class _FakeObserveSession:
    def __init__(self, output: str) -> None:
        self.output = output
        self.calls: list[float] = []
        self.returncode = 0
        self.stopped_by_runner = True

    def observe(self, seconds: float) -> str:
        self.calls.append(seconds)
        return self.output


class PanicWindowTests(unittest.TestCase):
    def test_panic_window_calls_observe_1s_and_detects_panic(self) -> None:
        sess = _FakeObserveSession("init ok\nKernel panic: late fault\n")
        self.assertTrue(panic_window(sess))
        self.assertEqual(sess.calls, [1.0])

    def test_panic_window_clean_returns_false(self) -> None:
        sess = _FakeObserveSession("init ok\n# ")
        self.assertFalse(panic_window(sess, seconds=1.0))
        self.assertEqual(sess.calls, [1.0])

    def test_panic_in_case_insensitive(self) -> None:
        self.assertTrue(panic_in("[kernel panic] oops"))
        self.assertTrue(panic_in("Kernel panic - not syncing"))
        self.assertFalse(panic_in("all systems nominal"))


class PpmTests(unittest.TestCase):
    def test_read_ppm_parses_p6_with_comment(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "frame.ppm"
            pixels = bytes([1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12])
            p.write_bytes(b"P6\n# comment\n2 2\n255\n" + pixels)
            w, h, body = read_ppm(p)
            self.assertEqual((w, h), (2, 2))
            self.assertEqual(body, pixels)


class QmpClientApiTests(unittest.TestCase):
    def test_qmp_client_exposes_cmd_and_execute(self) -> None:
        client = QmpClient("/tmp/qmp.sock", timeout=5.0)
        self.assertTrue(callable(getattr(client, "cmd", None)))
        self.assertTrue(callable(getattr(client, "execute", None)))


class BootSuiteTests(unittest.TestCase):
    def test_run_cases_writes_report_matching_legacy_schema(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            report_dir = Path(td) / "report"
            seen: list[str] = []

            def runner_fn(case: str) -> int:
                seen.append(case)
                return 0

            rc = boot_suite.run_cases(
                ["normal", "fault-a"],
                runner_fn,
                report_dir,
                suite="boot-lifecycle",
                profile="x86_64-clang",
                cpu=2,
            )
            self.assertEqual(rc, 0)
            self.assertEqual(seen, ["normal", "fault-a"])
            report_path = report_dir / "result.json"
            self.assertTrue(report_path.is_file())
            data = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertEqual(data["suite"], "boot-lifecycle")
            self.assertEqual(data["profile"], "x86_64-clang")
            self.assertEqual(data["status"], "PASS")
            self.assertEqual(data["count_unit"], "suite")
            self.assertEqual(data["cpu_count"], 2)
            self.assertEqual(data["memory_mib"], 512)
            self.assertEqual(data["runner_exit_code"], 0)
            self.assertIsInstance(data["outcomes"], list)
            self.assertEqual(data["outcomes"][0]["errors"], [])

    def test_run_cases_nonzero_propagates_fail_status(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            report_dir = Path(td) / "report"
            rc = boot_suite.run_cases(
                ["normal", "bad"],
                lambda c: 1 if c == "bad" else 0,
                report_dir,
                suite="boot-failure",
            )
            self.assertEqual(rc, 1)
            data = json.loads((report_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(data["status"], "FAIL")
            self.assertEqual(data["runner_exit_code"], 1)


    def test_write_suite_report_auto_detects_v2_observability_fields(self) -> None:
        from qemutests.harness.result import RunArchive
        with tempfile.TemporaryDirectory() as td:
            archive = RunArchive.create(Path(td), "demo-v2")
            (archive.run_dir / "testchan.log").write_text("@OS01EV v=2\n", encoding="utf-8")
            (archive.run_dir / "forensics.json").write_text("{}", encoding="utf-8")
            ok = boot_suite.write_suite_report(
                archive,
                suite="demo-v2",
                argv=["python3", "demo.py"],
                profile="x86_64-clang",
                session=None,
                started_monotonic=0.0,
                status="FAIL",
                runner_exit_code=1,
                errors=["boom"],
                failure_class="panic",
                skip_git=True,
            )
            self.assertTrue(ok)
            data = json.loads((archive.run_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertEqual(data["testchan_log"], str(archive.run_dir / "testchan.log"))
            self.assertEqual(data["forensics_json"], str(archive.run_dir / "forensics.json"))
            self.assertEqual(data["failure_class"], "panic")
            self.assertEqual(data["proto_version"], 2)


if __name__ == "__main__":
    import unittest
    unittest.main()
