#!/usr/bin/env python3
"""Cross-architecture compile and probe tests for arch/features.h and arch/boot.h.

The late-case count (ARCH_SELFTEST_EXPECTED_LATE) is deliberately NOT
pinned here.  It is a runtime contract: selftest_begin_run() compares the
declared count against the number of registered late cases and fails the
run when they disagree (kernel/selftest/result.c).  A hand-written copy
of that number in this file would only be a second source of truth, and
it drifts every time a selftest case is added -- it already had, which
is why this module used to fail against a correct kernel header.

What this module proves is the part that is cheap and local: the facade
headers compile for both architectures and for every variant macro, the
feature defaults hold, the inline accessor is really inlined, and the
invalid combinations still fail loudly.
"""

from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import sys
import unittest

TEST_MANIFEST = {
    "id": "test_boot_facade_headers",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.boot_runners.unit"],
}

ROOT = Path(__file__).resolve().parents[1]
INCLUDE_DIR = ROOT / "kernel" / "include"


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



if __name__ == "__main__":
    unittest.main()
