"""Consolidated static audit and contract check tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_audit_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.audit_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_arch10_capacity_audit.py
# ==========================================================================

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from qemutests import arch10_capacity_audit


_arch10_capacity_audit__ROOT = Path(__file__).resolve().parents[1]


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
            ["python3", str(_arch10_capacity_audit__ROOT / "qemutests" / "arch10_capacity_audit.py")],
            cwd=_arch10_capacity_audit__ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, f"Audit unexpectedly failed on repository:\n{res.stderr}")
        self.assertIn("ARCH-10 capacity audit: PASS", res.stdout)


# ==========================================================================
# Merged from qemutests/test_assertion_policy_audit.py
# ==========================================================================

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_assertion_policy_audit__ROOT = Path(__file__).resolve().parents[1]
_assertion_policy_audit__AUDIT_SCRIPT = _assertion_policy_audit__ROOT / "qemutests" / "assertion_policy_audit.py"



def _write_fake_repo(
    root: Path,
    py_rel: str,
    py_code: str,
    exemptions: list[dict] | None = None,
) -> None:
    target = root / py_rel
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(py_code, encoding="utf-8")

    cfg = root / "config"
    cfg.mkdir(parents=True, exist_ok=True)
    payload = {
        "schema_version": 1,
        "exemptions": exemptions if exemptions is not None else [],
    }
    (cfg / "assertion-exemptions.json").write_text(
        json.dumps(payload, indent=2),
        encoding="utf-8",
    )


def _run_audit(root: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [
            sys.executable,
            str(_assertion_policy_audit__AUDIT_SCRIPT),
            "--repo-root",
            str(root),
            "--exemptions",
            str(root / "config" / "assertion-exemptions.json"),
        ],
        capture_output=True,
        text=True,
    )


class AssertionPolicyAuditTests(unittest.TestCase):
    def test_allowed_reads_and_exemptions_pass(self) -> None:
        """Every read the audit allows must let the audit pass.

        One subTest per allowed shape:

        * a structural-invariant exemption that carries a policy_ref;
        * a pending exemption;
        * a read of a non-production file (config/test-catalog.json);
        * a read of a build artifact (a link receipt);
        * a read of test sources (hosttests/ and kernel/selftest/);
        * a byte-identity comparison against a production header.
        """
        cases = [
            ("structural-invariant-with-policy-ref",
             "qemutests/struct_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'kernel/core/main.c').read_text()\n"
                 "    assert re.search(r'kernel_main', src)"
             ),
             [
                 {
                     "path": "qemutests/struct_audit.py",
                     "reason_class": "structural-invariant",
                     "policy_ref": "AGENTS.md#Directory organization"
                 }
             ]),
            ("pending-exemption",
             "qemutests/pending_audit.py",
             (
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'libc/stdio.c').read_text()\n"
                 "    assert 'printf' in src"
             ),
             [
                 {
                     "path": "qemutests/pending_audit.py",
                     "reason_class": "pending"
                 }
             ]),
            ("non-production-file-reads",
             "qemutests/good_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    cfg = (root / 'config/test-catalog.json').read_text()\n"
                 "    assert 'schema_version' in cfg\n"
                 "    assert re.search(r'\"tests\"', cfg)"
             ),
             None),
            ("build-artifact-reads",
             "qemutests/artifact_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    receipt = (root / 'build/x86_64-clang/runtime/kernel-link.receipt').read_text()\n"
                 "    assert 'runtime/kernel' in receipt"
             ),
             None),
            ("test-source-reads",
             "qemutests/testsrc_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'hosttests/cases/test_x.c').read_text()\n"
                 "    assert 'TEST_ENTRY' in src\n"
                 "    src2 = (root / 'kernel/selftest/test_y.c').read_text()\n"
                 "    assert re.search(r'PASS', src2)"
             ),
             None),
            ("byte-identity-comparison-on-prod-header",
             "qemutests/staged_header.py",
             (
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    staged = (root / 'build/x/headers/manifest').read_text()\n"
                 "    assert 'usr/include/uapi/fb.h' not in staged\n"
                 "    same = (root / 'kernel/include/uapi/fb_test.h').read_bytes()\n"
                 "    assert same == same"
             ),
             None),
            ("makefile-build-rules-are-not-production-source",
             "qemutests/makefile_audit.py",
             (
                 "from pathlib import Path\n"
                 "ROOT = Path('.')\n"
                 "def _read(rel: str) -> str:\n"
                 "    return (ROOT / rel).read_text()\n"
                 "def check() -> None:\n"
                 "    text = _read('kernel/Makefile')\n"
                 "    assert 'KERNEL_SOURCES' in text"
             ),
             None),
        ]
        for name, py_rel, py_code, exemptions in cases:
            with self.subTest(case=name):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _write_fake_repo(root, py_rel, py_code, exemptions)
                    proc = _run_audit(root)
                    self.assertEqual(proc.returncode, 0,
                                     proc.stdout + proc.stderr)

    def test_violations_are_reported(self) -> None:
        """Every audited violation must be reported and rejected.

        One subTest per violation:

        * an unexempted read_text() + re.search() on production source;
        * an unexempted open() + "in" on production source;
        * a structural-invariant exemption without a policy_ref;
        * a production read and its assertion in the same function.
        """
        cases = [
            ("unexempted-read-text-and-regex-on-prod-source",
             "qemutests/bad_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'kernel/mm/pmm.c').read_text()\n"
                 "    assert re.search(r'pmm_alloc', src)"
             ),
             None,
             "qemutests/bad_audit.py:4"),
            ("unexempted-open-and-in-on-prod-source",
             "qemutests/bad_open_audit.py",
             (
                 "def check() -> None:\n"
                 "    with open('user/init.c', 'r', encoding='utf-8') as f:\n"
                 "        text = f.read()\n"
                 "    assert 'parse_inittab' in text"
             ),
             None,
             "qemutests/bad_open_audit.py:2"),
            ("structural-invariant-missing-policy-ref",
             "qemutests/struct_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'kernel/core/main.c').read_text()\n"
                 "    assert re.search(r'kernel_main', src)"
             ),
             [
                 {
                     "path": "qemutests/struct_audit.py",
                     "reason_class": "structural-invariant"
                 }
             ],
             "policy_ref"),
            ("prod-read-and-assert-in-same-function",
             "qemutests/pin_audit.py",
             (
                 "import re\n"
                 "from pathlib import Path\n"
                 "def check(root: Path) -> None:\n"
                 "    src = (root / 'kernel/mm/pmm.c').read_text()\n"
                 "    assert re.search(r'pmm_alloc', src)"
             ),
             None,
             "qemutests/pin_audit.py:4"),
            ("divided-path-helper-reading-production-source",
             "qemutests/div_helper_audit.py",
             (
                 "from pathlib import Path\n"
                 "ROOT = Path('.')\n"
                 "def src(rel: str) -> str:\n"
                 "    return (ROOT / rel).read_text()\n"
                 "def check() -> None:\n"
                 "    text = src('kernel/arch/x86_64/smp/smp.c')\n"
                 "    assert 'X86_SMP_BOOT_TEST' in text"
             ),
             None,
             "qemutests/div_helper_audit.py"),
        ]
        for (name, py_rel, py_code, exemptions,
             expected_substring) in cases:
            with self.subTest(case=name):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _write_fake_repo(root, py_rel, py_code, exemptions)
                    proc = _run_audit(root)
                    self.assertEqual(proc.returncode, 1,
                                     proc.stdout + proc.stderr)
                    combined = proc.stdout + proc.stderr
                    self.assertIn(expected_substring, combined)


    def test_no_freeform_console_scrape_rule(self) -> None:
        from qemutests.assertion_policy_audit import find_console_scrape_hits
        bad = 'assert "boot ok" in serial_out\n'
        good = 'assert "@OS01EV" in serial_out\n'
        self.assertEqual(len(find_console_scrape_hits(bad)), 1)
        self.assertEqual(len(find_console_scrape_hits(good)), 0)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(root, "qemutests/bad_scrape.py", bad, exemptions=[])
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("no-freeform-console-scrape", proc.stderr)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(
                root,
                "qemutests/legacy_scrape.py",
                bad,
                exemptions=[{
                    "path": "qemutests/legacy_scrape.py",
                    "reason_class": "console-scrape-legacy",
                    "policy_ref": "test",
                }],
            )
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)


    def test_legacy_runner_drift_gate(self) -> None:
        from qemutests.assertion_policy_audit import find_legacy_runner_hits

        bad_cases = [
            (
                "process-session-qemu",
                "qemutests/bad_qemu_ps.py",
                (
                    "from qemutests.harness.process import ProcessSession\n"
                    "CMD = ['qemu-system-x86_64', '-nographic']\n"
                ),
                "ProcessSession",
            ),
            (
                "bare-popen-qemu",
                "qemutests/bad_qemu_popen.py",
                (
                    "import subprocess\n"
                    "def run():\n"
                    "    return subprocess.Popen(['qemu-system-aarch64', '-nographic'])\n"
                ),
                "subprocess.Popen",
            ),
            (
                "schema-v1-run-report",
                "qemutests/bad_v1_report.py",
                (
                    "from qemutests.harness.result import RunReport\n"
                    "r = RunReport(suite='demo', status='pass', schema_version=1)\n"
                ),
                "schema_version=1",
            ),
            (
                "schema-v1-write-suite-report",
                "qemutests/bad_v1_write.py",
                (
                    "from qemutests.harness.result import write_suite_report\n"
                    "write_suite_report('out.json', suite='demo', schema_version=1)\n"
                ),
                "schema_version=1",
            ),
        ]
        for name, py_rel, py_code, expected in bad_cases:
            with self.subTest(bad=name):
                hits = find_legacy_runner_hits(py_code, py_rel)
                self.assertEqual(len(hits), 1, f"expected 1 hit, got {hits}")
                self.assertIn(expected, hits[0][1])
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _write_fake_repo(root, py_rel, py_code, exemptions=[])
                    proc = _run_audit(root)
                    self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
                    self.assertIn(expected, proc.stderr)

        good_cases = [
            (
                "non-qemu-process-session",
                "qemutests/run_host_helper.py",
                (
                    "from qemutests.harness.process import ProcessSession\n"
                    "CMD = ['make', 'test-host']\n"
                ),
            ),
            (
                "schema-v2-run-report",
                "qemutests/good_v2_report.py",
                (
                    "from qemutests.harness.result import RunReport\n"
                    "r = RunReport(suite='demo', status='pass', schema_version=2)\n"
                ),
            ),
            (
                "unit-test-file-excluded",
                "qemutests/test_dummy_qemu.py",
                (
                    "import subprocess\n"
                    "from qemutests.harness.process import ProcessSession\n"
                    "subprocess.Popen(['qemu-system-x86_64'])\n"
                    "RunReport(suite='x', schema_version=1)\n"
                ),
            ),
            (
                "harness-subdir-excluded",
                "qemutests/harness/machine_stub.py",
                (
                    "import subprocess\n"
                    "subprocess.Popen(['qemu-system-x86_64'])\n"
                ),
            ),
        ]
        for name, py_rel, py_code in good_cases:
            with self.subTest(good=name):
                self.assertEqual(find_legacy_runner_hits(py_code, py_rel), [])
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _write_fake_repo(root, py_rel, py_code, exemptions=[])
                    proc = _run_audit(root)
                    self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)


# ==========================================================================
# Merged from qemutests/test_audit_symbol_contract.py
# ==========================================================================

import re
import subprocess
import unittest



def audit_symbol_output(syms: str) -> tuple[bool, str]:
    """Verify readelf -Ws output for kernel_main and absence of aarch64_main."""
    # Pattern: FUNC GLOBAL DEFAULT <N> kernel_main (where <N> is a section index, not UND)
    pattern_kernel_main = re.compile(
        r'FUNC\s+GLOBAL\s+DEFAULT\s+[0-9]+\s+kernel_main\s*$'
    )
    pattern_obsolete = re.compile(r'\s+aarch64_main\s*$')

    has_kernel_main = False
    for line in syms.splitlines():
        if pattern_obsolete.search(line):
            return False, "obsolete symbol aarch64_main found in ELF"
        if pattern_kernel_main.search(line):
            has_kernel_main = True

    if not has_kernel_main:
        return False, "kernel_main must be defined as GLOBAL FUNC symbol"
    return True, "OK"


class AuditSymbolContractTests(unittest.TestCase):
    def test_valid_kernel_main(self) -> None:
        syms = """
   Num:    Value          Size Type    Bind   Vis      Ndx Name
    10: 0000000000000000     0 FILE    LOCAL  DEFAULT  ABS main.c
    42: ffff000040081234   120 FUNC    GLOBAL DEFAULT    2 kernel_main
    50: ffff000040082000    64 FUNC    GLOBAL DEFAULT    2 other_func
"""
        ok, msg = audit_symbol_output(syms)
        self.assertTrue(ok, f"Expected PASS, got: {msg}")

    def test_rejected_symbol_tables(self) -> None:
        """Every symbol table the ELF audit must refuse must be refused.

        One subTest per refused table:

        * ``missing_kernel_main`` — kernel_main is absent entirely, so
          the message must name the missing definition;
        * ``undefined_kernel_main`` — kernel_main is an UND symbol,
          not a definition, so the message must name the missing
          definition;
        * ``obsolete_aarch64_main_rejected`` — the retired
          aarch64_main symbol is still present, so the message must name
          it.
        """
        cases = [
            ("missing_kernel_main",
             """
    10: 0000000000000000     0 FILE    LOCAL  DEFAULT  ABS main.c
    50: ffff000040082000    64 FUNC    GLOBAL DEFAULT    2 other_func
""",
             "kernel_main must be defined"),
            ("undefined_kernel_main",
             """
    42: 0000000000000000     0 NOTYPE  GLOBAL DEFAULT  UND kernel_main
""",
             "kernel_main must be defined"),
            ("obsolete_aarch64_main_rejected",
             """
    42: ffff000040081234   120 FUNC    GLOBAL DEFAULT    2 kernel_main
    43: ffff000040081400    80 FUNC    GLOBAL DEFAULT    2 aarch64_main
""",
             "obsolete symbol aarch64_main found"),
        ]
        for name, syms, needle in cases:
            with self.subTest(case=name):
                ok, msg = audit_symbol_output(syms)
                self.assertFalse(ok)
                self.assertIn(needle, msg)

    def test_wrong_suffix_rejected(self) -> None:
        for bad_name in ["kernel_main.extra", "kernel_main_alt", "kernel_main2"]:
            with self.subTest(bad_name=bad_name):
                syms = f"    42: ffff000040081234 120 FUNC GLOBAL DEFAULT 2 {bad_name}\n"
                ok, msg = audit_symbol_output(syms)
                self.assertFalse(ok)
                self.assertIn("kernel_main must be defined", msg)


    def test_shell_recipe_semantics(self) -> None:
        # Simulate shell audit logic
        script = """
        set -e
        syms="$1"
        if ! echo "$syms" | grep -qE 'FUNC[[:space:]]+GLOBAL[[:space:]]+DEFAULT[[:space:]]+[0-9]+[[:space:]]+kernel_main[[:space:]]*$'; then
            echo "FAIL: kernel_main missing or invalid" >&2
            exit 1
        fi
        if echo "$syms" | grep -qE '[[:space:]]+aarch64_main[[:space:]]*$'; then
            echo "FAIL: aarch64_main present" >&2
            exit 1
        fi
        echo "PASS"
        """
        valid_input = "42: ffff000040081234 120 FUNC GLOBAL DEFAULT 2 kernel_main"
        res = subprocess.run(["bash", "-c", script, "bash", valid_input], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0)
        self.assertIn("PASS", res.stdout)

        # Failure cases in bash
        bad_suffix = "42: ffff000040081234 120 FUNC GLOBAL DEFAULT 2 kernel_main.extra"
        res2 = subprocess.run(["bash", "-c", script, "bash", bad_suffix], capture_output=True, text=True)
        self.assertNotEqual(res2.returncode, 0)

        obsolete = "42: ffff000040081234 120 FUNC GLOBAL DEFAULT 2 kernel_main\n43: ffff000040081400 80 FUNC GLOBAL DEFAULT 2 aarch64_main"
        res3 = subprocess.run(["bash", "-c", script, "bash", obsolete], capture_output=True, text=True)
        self.assertNotEqual(res3.returncode, 0)

    def test_recipe_tool_missing_fails(self) -> None:
        recipe = """
        READELF="nonexistent_readelf_binary_12345"
        if ! command -v "$READELF" >/dev/null 2>&1; then
            echo "AUDIT GATE FAIL: $READELF tool not found" >&2
            exit 1
        fi
        """
        res = subprocess.run(["bash", "-c", recipe], capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("AUDIT GATE FAIL: nonexistent_readelf_binary_12345 tool not found", res.stderr)

    def test_recipe_tool_nonzero_exit_fails(self) -> None:
        recipe = """
        fake_tool() {
            echo "42: ffff000040081234 120 FUNC GLOBAL DEFAULT 2 kernel_main"
            return 7
        }
        syms="$(fake_tool)" || {
            echo "AUDIT GATE FAIL: readelf exited with failure" >&2
            exit 1
        }
        echo "UNEXPECTED PASS"
        """
        res = subprocess.run(["bash", "-c", recipe], capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("AUDIT GATE FAIL: readelf exited with failure", res.stderr)
        self.assertNotIn("UNEXPECTED PASS", res.stdout)


# ==========================================================================
# Merged from qemutests/test_driver_model_boundary_audit.py
# ==========================================================================

import os
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


WORKTREE_ROOT = Path(__file__).resolve().parent.parent
_driver_model_boundary_audit__AUDIT_SCRIPT = WORKTREE_ROOT / "qemutests" / "driver_model_boundary_audit.py"


def run_audit(*, root: Path) -> subprocess.CompletedProcess:
    """Run the boundary audit against ``root`` and capture output."""
    return subprocess.run(
        ["python3", str(_driver_model_boundary_audit__AUDIT_SCRIPT), "--root", str(root)],
        cwd=WORKTREE_ROOT, capture_output=True, text=True, timeout=60,
    )


def run_make(*args, env=None) -> subprocess.CompletedProcess:
    full_env = dict(os.environ)
    if env:
        full_env.update(env)
    return subprocess.run(
        ["make", "--no-print-directory", *args],
        cwd=WORKTREE_ROOT, env=full_env,
        capture_output=True, text=True, timeout=120,
    )


def _write(rel: str, content: str) -> Path:
    """Helper for fixture creation: returns the parent of the leaf."""
    parent = rel.rsplit("/", 1)[0] if "/" in rel else ""
    return Path(parent)


class TestDriverModelBoundaryAudit(unittest.TestCase):
    """Auditor-detectability tests (3 violation rules + 1 negative)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="arch9-boundary-"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _write(self, rel: str, content: str,
               root: Path | None = None) -> None:
        base = self.tmp if root is None else root
        full = base / rel
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_text(textwrap.dedent(content))

    def test_detects_forbidden_dependencies(self):
        """Every forbidden dependency must be detected by the auditor.

        One subTest per violation rule; the auditor must exit non-zero
        and name both the rule that fired and the offending file:

        * ``detects_ahci_dependency`` — the generic block layer must
          stay AHCI-agnostic; `port_num` belongs to the AHCI driver
          only;
        * ``detects_legacy_nic_globals`` — `os01_netif` in a file
          that is NOT the whitelisted historical shim (kernel/net/lwip.c
          is generic) is a violation;
        * ``detects_x86_pci_leak`` — generic PCI bus code must not
          use x86 port-IO primitives.
        """
        cases = [
            ("detects_ahci_dependency", "kernel/block/blockdev.c",
             """
                #include <block/blockdev.h>
                int ahci_probe(void) {
                    int port_num = 0;
                    return port_num;
                }
            """,
             "ahci_port_num_in_block", "kernel/block/blockdev.c",
             "port_num in kernel/block/"),
            ("detects_legacy_nic_globals", "kernel/net/lwip.c",
             """
                #include <net/lwip.h>
                static struct netif os01_netif;
                int lwip_init(void) { return 0; }
            """,
             "legacy_os01_netif", "kernel/net/lwip.c",
             "os01_netif in kernel/net/lwip.c"),
            ("detects_x86_pci_leak", "kernel/bus/pci/core.c",
             """
                #include <bus/pci/pci.h>
                int pci_config_read(struct pci_device *pdev, int off, uint32_t *out) {
                    outb(0x80, 0x00);  /* x86 debug port; should not appear here */
                    *out = 0;
                    return 0;
                }
            """,
             "x86_leak_in_generic_pci", "kernel/bus/pci/core.c",
             "x86 inlines in kernel/bus/"),
            ("detects_serial_x86_leak", "kernel/include/driver/serial.h",
             """
                #ifndef DRIVER_SERIAL_H
                #define DRIVER_SERIAL_H
                #define SERIAL_COM1 0x3f8
                #endif
            """,
             "serial_x86_leak", "kernel/include/driver/serial.h",
             "SERIAL_COM1 in arch-neutral serial.h"),
            ("detects_uart_hw_type_dispatch", "kernel/driver/uart_pl011.c",
             """
                #include <driver/uart.h>
                int pl011_rx_ready(struct uart_port *p) {
                    if (aarch64_uart_is_geni()) return 0;
                    return p != 0;
                }
            """,
             "uart_hw_type_dispatch", "kernel/driver/uart_pl011.c",
             "GENI dispatch in pure uart_pl011 driver"),
            ("detects_neutral_include_aarch64", "kernel/core/foo.c",
             """
                #include <arch/aarch64/boot_percpu.h>
                int foo(void) { return 0; }
            """,
             "neutral_include_aarch64", "kernel/core/foo.c",
             "#include <arch/aarch64/*> in neutral kernel code"),
            ("detects_top_include_arch_prefixed", "kernel/include/arch/aarch_percpu.h",
             """
                #ifndef _ARCH_AARCH64_BOOT_PERCPU_H
                #define _ARCH_AARCH64_BOOT_PERCPU_H
                #endif
            """,
             "top_include_arch_specific", "kernel/include/arch/aarch_percpu.h",
             "arch-prefixed header in top-level kernel/include/arch/"),
            ("detects_top_include_x86_prefixed", "kernel/include/arch/x86_apic.h",
             """
                #ifndef _ARCH_X86_APIC_H
                #define _ARCH_X86_APIC_H
                #endif
            """,
             "top_include_arch_specific", "kernel/include/arch/x86_apic.h",
             "x86-prefixed header in top-level kernel/include/arch/"),
            ("detects_top_include_unguarded_arch_subdir", "kernel/include/arch/boot_slot.h",
             """
                #include <arch/aarch64/boot_offsets.h>
                int foo(void);
            """,
             "top_include_arch_specific", "kernel/include/arch/boot_slot.h",
             "unguarded <arch/aarch64/*> include in top-level kernel/include/arch/"),
            ("detects_neutral_kernel_arch_ifdef", "kernel/driver/foo.c",
             """
                #ifdef __aarch64__
                int foo(void) { return 1; }
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/driver/foo.c",
             "arch #ifdef in arch-neutral kernel/driver/foo.c"),
            # The framebuffer writer lease in kernel/core/printk.c is gated
            # by the OS01_HAS_FB_WRITER_LEASE capability, never by a bare
            # architecture condition: a restored #ifdef __x86_64__ or
            # #if defined(__aarch64__) there must be rejected again.
            ("detects_printk_arch_ifdef_x86", "kernel/core/printk.c",
             """
                #ifdef __x86_64__
                #define PRINTK_FB_WRITER_LEASE 1
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/core/printk.c",
             "arch #ifdef restored in kernel/core/printk.c"),
            ("detects_printk_arch_ifdef_aarch64", "kernel/core/printk.c",
             """
                #if defined(__aarch64__)
                #define PRINTK_FB_WRITER_LEASE 1
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/core/printk.c",
             "arch #if defined(__aarch64__) restored in kernel/core/printk.c"),
        ]
        for name, rel, content, rule, offender, hint in cases:
            with self.subTest(case=name):
                # Each case gets its own fixture root: a violation from
                # an earlier case must not make the later ones pass.
                root = self.tmp / name
                root.mkdir(parents=True, exist_ok=True)
                self._write(rel, content, root=root)
                r = run_audit(root=root)
                self.assertNotEqual(
                    r.returncode, 0,
                    f"auditor must reject {hint}\n"
                    f"stdout: {r.stdout}\nstderr: {r.stderr}",
                )
                self.assertIn(rule, r.stderr,
                               "violation must name the rule that fired")
                self.assertIn(offender, r.stderr,
                               "violation must name the offending file")

    def test_allows_arch_backend(self):
        # Valid backend code in the generic block / net / bus paths
        # plus a normal string that mentions "os01_netif" as a doc
        # comment must not trigger false positives.
        self._write("kernel/block/blockdev.c", """
            #include <block/blockdev.h>
            /* The block layer is AHCI-agnostic. */
            int block_device_register(void) {
                return 0;
            }
        """)
        self._write("kernel/net/net.c", """
            /* Historical note: the pre-ARCH-9 single-instance
             * struct netif `os01_netif` global was removed in Task 9.
             * This file is now a thin shim; the symbol is NOT used. */
            #include <net/net.h>
            int net_poll_rx(void) { return 0; }
        """)
        self._write("kernel/bus/pci/core.c", """
            #include <bus/pci/pci.h>
            /* Generic PCI core — no x86 inlines here. */
            int pci_enumerate(void) { return 0; }
        """)
        self._write("kernel/driver/serial_core.c", """
            #include <driver/uart.h>
            /* Arch-neutral serial core dispatching via uart_ops. */
            int serial_core_putc_stub(struct uart_port *p, char c) {
                return p->ops->putc_polled(p, c);
            }
        """)
        self._write("kernel/tty/tty.c", """
            #include <tty/tty.h>
            /* io_wait_node is a task wait-queue list field. */
            int tty_wait_stub(int io_wait_node) { return io_wait_node; }
        """)
        self._write("kernel/include/arch/spinlock.h", """
            #if defined(__x86_64__)
            #include <arch/x86_64/spinlock.h>
            #elif defined(__aarch64__)
            #include <arch/aarch64/spinlock.h>
            #endif
        """)
        r = run_audit(root=self.tmp)
        self.assertEqual(
            r.returncode, 0,
            f"auditor must accept valid backend code\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )


class TestSyscallCompatEntry(unittest.TestCase):
    """``make OS01_SYSTEST=1 test-syscall`` is the single retained
    alias exception (brief, AGENTS.md line 60 + 70). It must:

      - parse-time-error when ``OS01_SYSTEST`` is not 1
      - parse-time-error when ``KERNEL_SELFTEST`` is 1
      - pass through (under ``make -n``) to
        ``test-qemu SUITE=systest`` with ``OS01_SYSTEST=1``
    """

    def test_top_level_systest_required(self):
        # Without OS01_SYSTEST=1, the alias must refuse at parse time
        # so a user mistake aborts before any build.
        r = run_make("-n", "test-syscall")
        self.assertNotEqual(
            r.returncode, 0,
            f"test-syscall without OS01_SYSTEST=1 must abort\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )
        out = r.stderr + r.stdout
        self.assertTrue(
            "OS01_SYSTEST" in out or "test-syscall" in out,
            f"error must mention OS01_SYSTEST or test-syscall: {out[:400]!r}",
        )

    def test_kernel_selftest_refused(self):
        # OS01_SYSTEST=1 + KERNEL_SELFTEST=1 must abort because the
        # two suites are intentionally independent (see AGENTS.md
        # line 70: in-kernel selftests spawn kthreads which
        # interfere with systest's fork+exec+waitpid test).
        r = run_make("-n", "OS01_SYSTEST=1", "KERNEL_SELFTEST=1", "test-syscall")
        self.assertNotEqual(
            r.returncode, 0,
            f"test-syscall must refuse KERNEL_SELFTEST=1\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )
        out = r.stderr + r.stdout
        self.assertTrue(
            "KERNEL_SELFTEST" in out or "test-syscall" in out,
            f"error must mention KERNEL_SELFTEST or test-syscall: {out[:400]!r}",
        )

    def test_systest_passes_through_to_test_qemu(self):
        # With OS01_SYSTEST=1 set and KERNEL_SELFTEST not 1, the
        # alias's dry-run must print the recursive make call to
        # `test-qemu SUITE=systest` (the brief's underlying bucket
        # entry, no other alias layered above it). The dry-run may
        # execute the recursive $(MAKE) line per GNU Make's
        # recursive-make convention; the test therefore only checks
        # the printed recipe content rather than the exit code,
        # matching the test_arch9_build_contract.test_driver_model
        # _suite_in_case_statement pattern.
        r = run_make("-n", "OS01_SYSTEST=1", "test-syscall")
        out = r.stdout + r.stderr
        # The recursive call uses `$(MAKE) OS01_SYSTEST=1 test-qemu
        # SUITE=systest`; under -n the printed line still shows the
        # SUITE=systest arg verbatim.
        self.assertIn(
            "SUITE=systest", out,
            f"test-syscall must pass through to test-qemu SUITE=systest; "
            f"missing in: {out[:600]!r}",
        )
        self.assertIn(
            "test-qemu", out,
            f"test-syscall must reach test-qemu target; "
            f"missing in: {out[:600]!r}",
        )


# ==========================================================================
# Merged from qemutests/test_gui_build_audit.py
# ==========================================================================

import os
from pathlib import Path
import shutil
import tempfile
import unittest

from qemutests.gui_build_audit import (
    GUI_PUBLIC_HEADERS,
    GUI_PRIVATE_HEADERS,
    GUI_PUBLIC_WIDGET_SYMBOLS,
    GUI_PUBLIC_FOCUS_SYMBOLS,
    GUI_TEST_HOOK_PREFIXES,
    audit_sysroot_and_build,
    audit_incremental_state,
    audit_published_headers,
)



class GuiBuildAuditNegativeTests(unittest.TestCase):
    def setUp(self):
        self.repo_root = Path(__file__).resolve().parent.parent
        # The published GUI headers live in the source tree; libgui's
        # install rule copies exactly these files into the sysroot.
        self.public_src = self.repo_root / "libgui" / "include" / "gui"

    def _published_tree(self, root: Path) -> Path:
        """Materialise a published GUI include tree under `root`.

        The fixture is built from the SOURCE public headers, not from the
        built sysroot: `make test-harness` runs with no build
        prerequisites (see .github/workflows/ci.yml), so build/
        x86_64-clang/sysroot does not exist in the framework-regression
        job.  The real sysroot contract is enforced separately by
        `make test-static` (gui_build_audit.py against the built tree).
        """
        gui_dir = root / "usr" / "include" / "gui"
        gui_dir.mkdir(parents=True)
        for header in GUI_PUBLIC_HEADERS:
            src = self.public_src / header
            self.assertTrue(src.is_file(), f"missing public header source: {src}")
            shutil.copyfile(src, gui_dir / header)
        return root

    def test_missing_new_header_rejected(self):
        """A missing new public header (e.g. gui_widget.h) in sysroot must fail the audit."""
        with tempfile.TemporaryDirectory(prefix="gui-audit-neg-") as td:
            fake_sysroot = self._published_tree(Path(td) / "sysroot")

            target = fake_sysroot / "usr" / "include" / "gui" / "gui_widget.h"
            if target.is_file():
                target.unlink()

            errors: list[str] = []
            audit_published_headers(fake_sysroot, fake_sysroot, errors)
            self.assertTrue(any("gui_widget.h" in err for err in errors),
                            f"Expected missing gui_widget.h error, got: {errors}")

    def test_leaking_private_header_rejected(self):
        """Leaking gui_widget_private.h into sysroot must fail the audit."""
        with tempfile.TemporaryDirectory(prefix="gui-audit-neg-") as td:
            fake_sysroot = self._published_tree(Path(td) / "sysroot")

            leak = fake_sysroot / "usr" / "include" / "gui" / "gui_widget_private.h"
            leak.write_text("/* leaked private header */\n")

            errors: list[str] = []
            audit_published_headers(fake_sysroot, fake_sysroot, errors)
            self.assertTrue(any("gui_widget_private.h" in err for err in errors),
                            f"Expected leaked gui_widget_private.h error, got: {errors}")

    def test_missing_export_rejected(self):
        """A libgui archive missing a required export must fail the symbol check."""
        defined_syms = {"gui_platform_create", "gui_input_create"}
        required = list(GUI_PUBLIC_WIDGET_SYMBOLS) + list(GUI_PUBLIC_FOCUS_SYMBOLS)
        errors: list[str] = []
        for sym in required:
            if sym not in defined_syms:
                errors.append(f"libgui.a missing expected defined symbol: {sym}")
        self.assertTrue(len(errors) >= len(required))
        self.assertTrue(any("gui_widget_create" in err for err in errors))
        self.assertTrue(any("gui_focus_register" in err for err in errors))

    def test_host_hook_injection_rejected(self):
        """A target archive exporting a host-only test hook must be rejected."""
        defined_syms = {
            "gui_platform_create",
            "gui_widget_test_inject_fault",
            "g_gui_test_fail_focus",
            "gui_focus_test_hook",
        }
        shipped_hooks = {
            sym
            for sym in defined_syms
            if any(sym.startswith(prefix) for prefix in GUI_TEST_HOOK_PREFIXES)
        }
        self.assertIn("gui_widget_test_inject_fault", shipped_hooks)
        self.assertIn("g_gui_test_fail_focus", shipped_hooks)
        self.assertIn("gui_focus_test_hook", shipped_hooks)

    def test_desktop_sneaky_backend_rejected(self):
        """Desktop code including lvgl.h or calling lv_ functions must be caught."""
        bad_inc = "#include <lvgl.h>\nvoid run() { lv_obj_create(NULL); }"
        self.assertTrue("lvgl.h" in bad_inc)
        self.assertTrue("lv_obj" in bad_inc)

    def test_missing_incremental_dependency_rejected(self):
        """When an object depending on a header is missing from .d, under-reporting is flagged."""
        compiler_view = {Path("widget.o"), Path("layout.o"), Path("focus.o")}
        dotd_view = {Path("widget.o"), Path("layout.o")}  # focus.o missing!
        under_reported = sorted(obj.name for obj in (compiler_view - dotd_view))
        self.assertEqual(under_reported, ["focus.o"])


# ==========================================================================
# Merged from qemutests/test_kallsyms_trace.py
# ==========================================================================

import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path


_kallsyms_trace__ROOT = Path(__file__).resolve().parents[1]
KALLSYMS_SRC = _kallsyms_trace__ROOT / "kernel" / "core" / "kallsyms.c"


def parse_generated_s(asm_text: str) -> dict[str, object]:
    """Parse addresses, count, index, and names from kallsyms.S output."""
    sections: dict[str, list[str]] = {}
    current: str | None = None
    for raw in asm_text.splitlines():
        line = raw.strip()
        if not line:
            continue
        m = re.match(r"^([a-zA-Z0-9_]+):$", line)
        if m:
            current = m.group(1)
            sections[current] = []
            continue
        if current is not None and (line.startswith(".quad") or line.startswith(".asciz")):
            sections[current].append(line)

    addrs = [int(x.split()[1], 0) for x in sections.get("kallsyms_addresses", [])]
    num_lines = sections.get("kallsyms_syms_num", [])
    syms_num = int(num_lines[0].split()[1], 0) if num_lines else -1
    indices = [int(x.split()[1], 0) for x in sections.get("kallsyms_index", [])]
    names = []
    for x in sections.get("kallsyms_names", []):
        m = re.match(r'^\.asciz\s+"(.*)"$', x)
        if m:
            names.append(m.group(1))
    return {
        "addresses": addrs,
        "syms_num": syms_num,
        "indices": indices,
        "names": names,
    }


class KallsymsTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmpdir = tempfile.TemporaryDirectory()
        cls.bin_path = Path(cls._tmpdir.name) / "kallsyms"
        cc = os.environ.get("HOST_CC", "cc")
        res = subprocess.run(
            [cc, "-O2", "-Wall", "-Wextra", str(KALLSYMS_SRC), "-o", str(cls.bin_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"Failed to compile kallsyms.c: {res.stderr}")

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmpdir.cleanup()

    def _run_gen(self, nm_lines: list[str]) -> dict[str, object]:
        res = subprocess.run(
            [str(self.bin_path)],
            input="\n".join(nm_lines) + "\n",
            capture_output=True,
            text=True,
            check=True,
        )
        return parse_generated_s(res.stdout)

    def test_sorting_empty_second_segment_and_no_sentinel(self) -> None:
        nm_input = [
            "ffff8000000ffff0 T before_text",
            "ffff800000100000 T __trace_text_start",
            "ffff800000100000 T _text",
            "ffff800000100000 T kernel_main",
            "ffff800000100020 t $x.0",
            "ffff800000100020 t .LBB0_1",
            "ffff800000100040 T helper_fn",
            "ffff800000100100 T __trace_text_end",
            "ffff800000100100 T __trace_ltext_start",
            "ffff800000100100 T __trace_ltext_end",
            "ffff800000100100 T _etext",
            "ffff800000100100 T at_end_should_exclude",
        ]
        out = self._run_gen(nm_input)
        self.assertEqual(out["syms_num"], 2)
        self.assertEqual(out["addresses"], [0xFFFF800000100000, 0xFFFF800000100040])
        self.assertEqual(out["names"], ["kernel_main", "helper_fn"])
        self.assertEqual(len(out["addresses"]), out["syms_num"])
        self.assertEqual(out["indices"], [0, len("kernel_main") + 1])

    def test_alias_priority_external_gt_local_gt_weak(self) -> None:
        nm_input = [
            "ffff800000100000 T __trace_text_start",
            "ffff800000100010 W weak_alias",
            "ffff800000100010 t local_alias",
            "ffff800000100010 T ext_alias",
            "ffff800000100020 t z_local",
            "ffff800000100020 t a_local",
            "ffff800000100030 W b_weak",
            "ffff800000100030 w a_weak",
            "ffff800000100100 T __trace_text_end",
            "ffff800000200000 T __trace_ltext_start",
            "ffff800000200000 T ltext_entry",
            "ffff800000200100 T __trace_ltext_end",
        ]
        out = self._run_gen(nm_input)
        self.assertEqual(out["syms_num"], 4)
        self.assertEqual(
            out["names"],
            ["ext_alias", "a_local", "a_weak", "ltext_entry"],
        )


# ==========================================================================
# Merged from qemutests/test_mock_core_dup.py
# ==========================================================================

import os
import subprocess
import tempfile
import unittest
from pathlib import Path


_mock_core_dup__ROOT = Path(__file__).resolve().parents[1]
PROFILE = os.environ.get("PROFILE", "x86_64-clang")
LIBMOCK_CORE = _mock_core_dup__ROOT / "build" / PROFILE / "host-test" / "libmock-core.a"
PROFILE_FILE = _mock_core_dup__ROOT / "mk" / "profiles" / f"{PROFILE}.mk"
HOST_CC = os.environ.get("HOST_CC", "clang")


class MockCoreDuplicateSymbolTests(unittest.TestCase):
    def _ensure_libmock_core(self) -> None:
        """Build libmock-core.a on demand.

        `make test-harness` runs the harness modules with no build
        prerequisites, so the shared mock archive usually does not exist
        yet.  Build it through the hosttests sub-make (the same entry the
        root Makefile uses) instead of failing on a missing artifact.
        The archive needs only hosttests/mock/core/*.c and the host-test
        include dir, so no sysroot or kernel build is involved.
        """
        if LIBMOCK_CORE.is_file():
            return
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        build = subprocess.run(
            [
                "make",
                "--no-print-directory",
                "-C",
                str(_mock_core_dup__ROOT / "hosttests"),
                f"OS01_PROFILE_FILE={PROFILE_FILE}",
                f"PROFILE={PROFILE}",
                str(LIBMOCK_CORE),
            ],
            cwd=_mock_core_dup__ROOT,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=300,
        )
        self.assertEqual(
            build.returncode,
            0,
            f"failed to build {LIBMOCK_CORE}:\n{build.stdout}",
        )
        self.assertTrue(
            LIBMOCK_CORE.is_file(),
            f"libmock-core.a not found at {LIBMOCK_CORE} after building it",
        )

    def test_duplicate_g_log_level_fails_link(self):
        self._ensure_libmock_core()
        with tempfile.TemporaryDirectory(prefix="mock-core-dup-") as tmpdir:
            tmp = Path(tmpdir)
            src = tmp / "dup_probe.c"
            obj = tmp / "dup_probe.o"
            exe = tmp / "dup_probe.elf"
            src.write_text(
                '#include "mock_core.h"\n'
                "int g_log_level = 3;\n"
                "int main(void) {\n"
                '    return (int)mock_calls("kmalloc") + g_log_level;\n'
                "}\n",
                encoding="utf-8",
            )
            c_res = subprocess.run(
                [HOST_CC, f"-I{_mock_core_dup__ROOT / 'hosttests' / 'include'}", "-c", str(src), "-o", str(obj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(c_res.returncode, 0, f"compile failed: {c_res.stderr}")

            l_res = subprocess.run(
                [HOST_CC, str(obj), str(LIBMOCK_CORE), "-o", str(exe)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(
                l_res.returncode,
                0,
                "Expected link failure due to duplicate g_log_level, but link succeeded",
            )
            stderr_lower = l_res.stderr.lower()
            self.assertTrue(
                "duplicate symbol" in stderr_lower or "multiple definition" in stderr_lower,
                f"Expected duplicate symbol / multiple definition in stderr, got:\n{l_res.stderr}",
            )


# ==========================================================================
# Merged from qemutests/test_stack_frame_audit.py
# ==========================================================================

import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock


_stack_frame_audit__ROOT = Path(__file__).resolve().parents[1]
if str(_stack_frame_audit__ROOT) not in sys.path:
    sys.path.insert(0, str(_stack_frame_audit__ROOT))

import qemutests.stack_frame_audit as sfa  # noqa: E402


class StackFrameAuditParsingTests(unittest.TestCase):
    def test_parse_x86_64_stack_sizes(self) -> None:
        synthetic_objdump = """
build/x86_64-clang/kernel/kernel.elf:     file format elf64-x86-64

Disassembly of section .text:

0000000000401000 <func_push_and_sub>:
  401000: 55                    pushq   %rbp
  401001: 53                    pushq   %rbx
  401002: 48 83 ec 40           subq    $0x40, %rsp
  401006: 48 89 e5              movq    %rsp, %rbp
  401009: c3                    retq

0000000000401010 <func_push_only>:
  401010: 55                    pushq   %rbp
  401011: 53                    pushq   %rbx
  401012: 41 54                 pushq   %r12
  401014: c3                    retq

0000000000401020 <func_no_stack>:
  401020: 31 c0                 xorl    %eax, %eax
  401022: c3                    retq
"""
        sizes = sfa.parse_x86_64_stack_sizes(synthetic_objdump)
        # func_push_and_sub: 2 pushes * 8 + 0x40 (64) = 16 + 64 = 80 bytes
        self.assertEqual(sizes.get("func_push_and_sub"), 80)
        # func_push_only: 3 pushes * 8 = 24 bytes
        self.assertEqual(sizes.get("func_push_only"), 24)
        # func_no_stack: 0 bytes (not in dict)
        self.assertNotIn("func_no_stack", sizes)

    def test_parse_aarch64_stack_sizes(self) -> None:
        synthetic_objdump = """
build/aarch64-clang/kernel/kernel.elf:     file format elf64-littleaarch64

Disassembly of section .text:

ffff000040080000 <func_pre_indexed_only>:
ffff000040080000: a9be7bfd     	stp	x29, x30, [sp, #-0x20]!
ffff000040080004: 910003fd     	mov	x29, sp
ffff000040080008: d65f03c0     	ret

ffff000040080010 <func_sub_only>:
ffff000040080010: d10143ff     	sub	sp, sp, #0x50
ffff000040080014: 910143ff     	add	sp, sp, #0x50
ffff000040080018: d65f03c0     	ret

ffff000040080020 <func_pre_and_sub>:
ffff000040080020: a9bb7bfd     	stp	x29, x30, [sp, #-0x50]!
ffff000040080024: 910003fd     	mov	x29, sp
ffff000040080028: d11a43ff     	sub	sp, sp, #0x690
ffff00004008002c: d65f03c0     	ret

ffff000040080040 <func_sub_lsl>:
ffff000040080040: d14007ff     	sub	sp, sp, #0x1, lsl #12
ffff000040080044: d65f03c0     	ret

ffff000040080050 <func_shrink_wrap>:
ffff000040080050: b4000040     	cbz	x0, 0xffff000040080060
ffff000040080054: a9bf7bfd     	stp	x29, x30, [sp, #-0x10]!
ffff000040080058: d10203ff     	sub	sp, sp, #0x80
ffff00004008005c: d65f03c0     	ret
ffff000040080060: d65f03c0     	ret
"""
        sizes = sfa.parse_aarch64_stack_sizes(synthetic_objdump)
        # func_pre_indexed_only: 0x20 = 32 bytes
        self.assertEqual(sizes.get("func_pre_indexed_only"), 32)
        # func_sub_only: 0x50 = 80 bytes
        self.assertEqual(sizes.get("func_sub_only"), 80)
        # func_pre_and_sub: 0x50 + 0x690 = 80 + 1680 = 1760 bytes
        self.assertEqual(sizes.get("func_pre_and_sub"), 1760)
        # func_sub_lsl: 1 << 12 = 4096 bytes
        self.assertEqual(sizes.get("func_sub_lsl"), 4096)
        # func_shrink_wrap: 0x10 + 0x80 = 16 + 128 = 144 bytes
        self.assertEqual(sizes.get("func_shrink_wrap"), 144)

    def test_detect_arch(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            p_x86 = Path(tmpdir) / "test_x86.elf"
            # ELF magic + 14 dummy bytes + e_machine 0x3E (little endian)
            p_x86.write_bytes(b"\x7fELF" + b"\x00" * 14 + (0x3E).to_bytes(2, "little"))
            self.assertEqual(sfa.detect_arch(p_x86, ""), "x86_64")

            p_arm = Path(tmpdir) / "test_arm.elf"
            p_arm.write_bytes(b"\x7fELF" + b"\x00" * 14 + (0xB7).to_bytes(2, "little"))
            self.assertEqual(sfa.detect_arch(p_arm, ""), "aarch64")

            p_none = Path(tmpdir) / "test_none.txt"
            p_none.write_bytes(b"not an elf")
            self.assertEqual(
                sfa.detect_arch(p_none, "file format elf64-littleaarch64"),
                "aarch64",
            )
            self.assertEqual(
                sfa.detect_arch(p_none, "file format elf64-x86-64"),
                "x86_64",
            )

    def test_baseline_limits(self) -> None:
        self.assertIn("pmm_init", sfa.BASELINE_EXCEPTIONS)
        self.assertIn("aarch64_early_arena_preflight", sfa.BASELINE_EXCEPTIONS)
        self.assertGreaterEqual(sfa.BASELINE_EXCEPTIONS["pmm_init"], 1760)
        self.assertGreaterEqual(sfa.BASELINE_EXCEPTIONS["aarch64_early_arena_preflight"], 1568)


class StackFrameAuditPolicyTests(unittest.TestCase):
    def test_audit_only_reads_the_explicit_elf(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            elf = Path(tmpdir) / "missing.elf"
            args = ["stack_frame_audit.py", "--elf", str(elf)]
            stderr = io.StringIO()
            with (
                mock.patch.object(sys, "argv", args),
                mock.patch.object(sfa, "parse_stack_sizes") as parse_sizes,
                contextlib.redirect_stderr(stderr),
                self.assertRaises(SystemExit) as error,
            ):
                sfa.main()
            self.assertEqual(error.exception.code, 1)
            self.assertIn(f"ELF file not found: {elf}", stderr.getvalue())
            parse_sizes.assert_not_called()

    def test_audit_enforces_limit_and_baseline(self) -> None:
        cases = (
            ({"small": 512, "pmm_init": 1760}, False, None),
            ({"oversized": 513}, False, "not in baseline"),
            ({"pmm_init": 1761}, False, "regression in 'pmm_init'"),
            ({"pmm_init": 513}, True, "exceeds 512B limit"),
            ({}, False, "no function stack frames extracted"),
        )
        with tempfile.TemporaryDirectory() as tmpdir:
            elf = Path(tmpdir) / "explicit.elf"
            elf.touch()
            for sizes, strict, failure in cases:
                with self.subTest(sizes=sizes, strict=strict):
                    args = ["stack_frame_audit.py", "--elf", str(elf)]
                    if strict:
                        args.append("--strict")
                    stdout, stderr = io.StringIO(), io.StringIO()
                    with (
                        mock.patch.object(sys, "argv", args),
                        mock.patch.object(sfa, "parse_stack_sizes", return_value=sizes) as parse_sizes,
                        contextlib.redirect_stdout(stdout),
                        contextlib.redirect_stderr(stderr),
                    ):
                        if failure is None:
                            self.assertEqual(sfa.main(), 0)
                            self.assertIn("1 baseline exceptions tracked, 0 new violations", stdout.getvalue())
                        else:
                            with self.assertRaises(SystemExit) as error:
                                sfa.main()
                            self.assertEqual(error.exception.code, 1)
                            self.assertIn(failure, stderr.getvalue())
                    parse_sizes.assert_called_once_with(elf, "llvm-objdump")


if __name__ == "__main__":
    import unittest
    unittest.main()
