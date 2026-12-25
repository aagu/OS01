#!/usr/bin/env python3
"""Unit tests for ARCH-10 capacity, depfile, and engineering hygiene audit."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from qemutests import arch10_capacity_audit

TEST_MANIFEST = {
    "id": "test_arch10_capacity_audit",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.audit_runners.unit"],
}

ROOT = Path(__file__).resolve().parents[1]


class Arch10CapacityAuditTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="arch10-audit-")
        self.addCleanup(self.tmp.cleanup)
        self.test_root = Path(self.tmp.name)

    def test_config_limits_detection(self):
        """The compile probe must pin the capacity header, not its text."""
        # 1. Missing limits.h
        errs = arch10_capacity_audit.probe_capacity_limits(self.test_root)
        self.assertTrue(any("Missing required capacity config header" in e for e in errs))

        # 2. limits.h still defining the retired NR_CPUS macro: the probe
        #    TU carries the #error, so the diagnostic names the macro.
        limits_h = self.test_root / "kernel" / "include" / "config" / "limits.h"
        limits_h.parent.mkdir(parents=True, exist_ok=True)
        limits_h.write_text("#define NR_CPUS 4\n#define OS01_NOFILE_CAPACITY 64\n")
        errs = arch10_capacity_audit.probe_capacity_limits(self.test_root)
        self.assertTrue(any("NR_CPUS is retired" in e for e in errs))

        # 3. Non-integer C constructs: the header must preprocess as
        #    assembly, so a typedef breaks it.
        limits_h.write_text("#define OS01_NOFILE_CAPACITY 64\ntypedef int my_int;\n")
        errs = arch10_capacity_audit.probe_capacity_limits(self.test_root)
        self.assertTrue(any("pure integer config header" in e for e in errs))

        # 4. Missing OS01_NOFILE_CAPACITY: the static assert fires.
        limits_h.write_text("#define SOMETHING_ELSE 1\n")
        errs = arch10_capacity_audit.probe_capacity_limits(self.test_root)
        self.assertTrue(any("OS01_NOFILE_CAPACITY" in e for e in errs))

        # 5. Valid pure integer limits.h without NR_CPUS
        limits_h.write_text(
            "#ifndef _OS01_CONFIG_LIMITS_H\n"
            "#define _OS01_CONFIG_LIMITS_H\n"
            "#ifndef OS01_NOFILE_CAPACITY\n"
            "#define OS01_NOFILE_CAPACITY 64\n"
            "#endif\n"
            "#endif\n"
        )
        errs = arch10_capacity_audit.probe_capacity_limits(self.test_root)
        self.assertEqual(errs, [])

    def test_nr_cpus_retired(self):
        """Audit must reject any #define NR_CPUS in production or host mocks."""
        # Production definition
        prod_h = self.test_root / "kernel" / "include" / "arch" / "cpu.h"
        prod_h.parent.mkdir(parents=True, exist_ok=True)
        prod_h.write_text("#define NR_CPUS 8\n")

        # Assembly definition in the boot tree
        boot_s = self.test_root / "boot" / "aarch64" / "head.S"
        boot_s.parent.mkdir(parents=True, exist_ok=True)
        boot_s.write_text("#define NR_CPUS 8\n")

        # Mock definition (the old whitelist exception is gone)
        mock_h = self.test_root / "hosttests" / "mock" / "pmm_boot_include" / "percpu" / "percpu.h"
        mock_h.parent.mkdir(parents=True, exist_ok=True)
        mock_h.write_text("#define NR_CPUS 1\n")

        # Test-owned capacity names are fine
        test_h = self.test_root / "hosttests" / "mock" / "test_cpu_capacity.h"
        test_h.write_text("#define TEST_MAX_CPUS 128\n")

        errs = arch10_capacity_audit.check_nr_cpus_retired(self.test_root)
        self.assertTrue(any("kernel/include/arch/cpu.h" in e and "retired in production" in e for e in errs))
        self.assertTrue(any("boot/aarch64/head.S" in e and "retired in production" in e for e in errs))
        self.assertTrue(any("pmm_boot_include/percpu/percpu.h" in e and "retired" in e for e in errs))
        self.assertFalse(any("test_cpu_capacity.h" in e for e in errs))

        # Retired macro spelled in a comment/name is not a definition
        prod_h.write_text("/* the retired NR_CPUS macro is gone */\n")
        boot_s.write_text("/* capacity follows num_cpus */\n")
        mock_h.write_text("/* fixture uses TEST_MAX_CPUS */\n")
        errs = arch10_capacity_audit.check_nr_cpus_retired(self.test_root)
        self.assertEqual(errs, [])

    def test_gitignore_and_tracking(self):
        """Audit must reject blanket *.S in .gitignore and verify normal .S files are not ignored."""
        gitignore = self.test_root / ".gitignore"
        gitignore.write_text("*.S\n!kernel/arch/x86_64/thread_entry.S\n/build/\n")

        # Initialize git repo in test_root to test --no-index
        subprocess.run(["git", "init"], cwd=self.test_root, capture_output=True, check=True)
        head_s = self.test_root / "kernel" / "arch" / "x86_64" / "head.S"
        head_s.parent.mkdir(parents=True, exist_ok=True)
        head_s.write_text("// test head.S\n")

        errs = arch10_capacity_audit.check_gitignore_and_tracking(self.test_root)
        self.assertTrue(any("blanket '*.S' ignore pattern is forbidden" in e for e in errs))
        self.assertTrue(any("obsolete exception" in e for e in errs))
        self.assertTrue(any("Normal assembly source is unexpectedly ignored" in e for e in errs))

        # Fix .gitignore
        gitignore.write_text("/build/\n*.o\n*.bin\n")
        errs = arch10_capacity_audit.check_gitignore_and_tracking(self.test_root)
        self.assertEqual(errs, [])

    def test_source_tree_hygiene(self):
        """Audit must detect stray .o, .bin, .elf, .d in source directories."""
        stray_o = self.test_root / "kernel" / "fs" / "select.o"
        stray_o.parent.mkdir(parents=True, exist_ok=True)
        stray_o.write_bytes(b"\x7fELF")

        stray_bin = self.test_root / "kernel" / "kernel.bin"
        stray_bin.write_bytes(b"\x00" * 16)

        errs = arch10_capacity_audit.check_source_tree_hygiene(self.test_root)
        self.assertTrue(any("kernel/fs/select.o" in e for e in errs))
        self.assertTrue(any("kernel/kernel.bin" in e for e in errs))

        stray_o.unlink()
        stray_bin.unlink()
        errs = arch10_capacity_audit.check_source_tree_hygiene(self.test_root)
        self.assertEqual(errs, [])

    def test_kernel_assembly_depfile_is_consumed(self):
        """The behavioural probe must read the production assembly depfile.

        The old check read kernel/Makefile's ALL_DEPS text; the probe
        instead proves that the build consumes the assembly depfile, so
        it needs the recorded prerequisites of the real object.
        """
        # (1) Without a kernel build tree the probe cannot prove the
        #     contract, and that is not a violation: the static audit
        #     runs after the kernel build.
        self.assertEqual(
            arch10_capacity_audit.probe_kernel_incremental_deps(self.test_root),
            [])

        # (2) The depfile of an assembly object must record the header
        #     it consumes — that is the dependency the probe replays.
        build_root = (self.test_root
                      / arch10_capacity_audit.KERNEL_BUILD_SUBTREE)
        depfile = build_root / "arch" / "x86_64" / "trampoline.d"
        depfile.parent.mkdir(parents=True, exist_ok=True)
        depfile.write_text(
            "build/x86_64-clang/kernel/arch/x86_64/trampoline.o: "
            "kernel/arch/x86_64/trampoline.S "
            "kernel/include/arch/x86_64/regs.h kernel/include/stdio.h\n")
        probes = arch10_capacity_audit._assembly_depfile_probes(self.test_root)
        self.assertTrue(probes)
        obj, header = probes[0]
        self.assertTrue(str(obj).endswith("trampoline.o"))
        self.assertTrue(str(header).endswith("regs.h"))

    def test_current_repo_audit_integration(self):
        """Run audit CLI directly against the workspace (must exit 0 after NR_CPUS removal)."""
        res = subprocess.run(
            ["python3", str(ROOT / "qemutests" / "arch10_capacity_audit.py")],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, f"Audit unexpectedly failed on repository:\n{res.stderr}")
        self.assertIn("ARCH-10 capacity audit: PASS", res.stdout)


if __name__ == "__main__":
    unittest.main()
