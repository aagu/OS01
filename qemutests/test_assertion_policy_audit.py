#!/usr/bin/env python3
"""Tests for assertion_policy_audit.py (assertion layering lint + exemption registry)."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
AUDIT_SCRIPT = ROOT / "qemutests" / "assertion_policy_audit.py"

TEST_MANIFEST = {
    "id": "test_assertion_policy_audit",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.audit_runners.unit"],
}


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
            str(AUDIT_SCRIPT),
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


if __name__ == "__main__":
    unittest.main()
