#!/usr/bin/env python3
"""Unit tests for qemutests/mm_header_boundary.py flag plumbing.

mm-boundary review parked ④: the previous ``--cc-flags`` optional with
``nargs="*"`` + ``parse_known_args`` only worked because every compiler
flag happened to be a dash-prefixed single token — argparse shunted
such tokens to ``unknown`` in order, but a flag that did not look like
an option (a plain word, a path) or one that abbreviated a known
option name was eaten or reordered.  The audit now takes every flag
AFTER ``--`` as a REMAINDER positional and passes them to the compiler
verbatim and in order; these tests pin exactly that.
"""

from __future__ import annotations

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

WORKTREE_ROOT = Path(__file__).resolve().parents[1]
SCRIPT = WORKTREE_ROOT / "qemutests" / "mm_header_boundary.py"

# A stub compiler: appends one JSON line per invocation —
#   {"cwd": <cwd>, "argv": [...]}
# — to the file named by $MMHB_STUB_LOG, then exits with
# $MMHB_STUB_RC (default 0) so the positive probes compile.
STUB_COMPILER = r"""
import json, os, subprocess, sys

with open(os.environ["MMHB_STUB_LOG"], "a", encoding="utf-8") as log:
    log.write(json.dumps({
        "cwd": os.getcwd(),
        "argv": sys.argv[1:],
    }) + "\n")
sys.exit(int(os.environ.get("MMHB_STUB_RC", "0")))
"""


def run_audit(*, root: Path, tmp: Path, cmd: list[str]):
    """Run the boundary audit with a stub compiler command after --.

    Returns (proc, calls): the audit process and one parsed JSON line
    per compiler invocation (cwd + argv)."""
    stub = tmp / "stub_compiler.py"
    stub.write_text(STUB_COMPILER, encoding="utf-8")
    log = tmp / "compiler_calls.jsonl"
    if log.exists():
        log.unlink()
    env = {
        "PATH": "/usr/bin:/bin",
        "MMHB_STUB_LOG": str(log),
    }
    proc = subprocess.run(
        ["python3", str(SCRIPT),
         "--arch", "x86_64",
         "--out-dir", str(tmp / "out"),
         "--repo-root", str(root),
         "--", "python3", str(stub), *cmd],
        cwd=str(root / "kernel") if (root / "kernel").is_dir() else str(root),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    calls = []
    if log.exists():
        for line in log.read_text(encoding="utf-8").splitlines():
            if line.strip():
                calls.append(json.loads(line))
    return proc, calls


class FlagPlumbingTests(unittest.TestCase):
    """The compiler command after ``--`` reaches the compiler verbatim
    and in order — including multi-token compilers and option-lookalike
    flags (EFFECTIVE_CC is `clang --target=... -ffreestanding ...`)."""

    def test_multitoken_command_and_lookalikes_pass_verbatim(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cmd = [
                "clang", "--target=x86_64-unknown-none",
                "-ffreestanding", "-fno-builtin",
                "-Iinclude", "-DFOO=1",
                "plain-word", "relative/path.h",
                "--arch", "--comp",   # option-lookalikes must NOT be eaten
            ]
            proc, calls = run_audit(
                root=WORKTREE_ROOT, tmp=tmp, cmd=cmd)
            self.assertGreater(len(calls), 0, proc.stdout)
            for call in calls:
                # The audit appends its own `-c <tu> -o <obj>` suffix;
                # the caller's command must be the verbatim prefix.
                self.assertEqual(
                    cmd, call["argv"][:len(cmd)],
                    f"command mutated: {call['argv']}")

    def test_legacy_cc_flags_option_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            proc = subprocess.run(
                ["python3", str(SCRIPT),
                 "--arch", "x86_64",
                 "--out-dir", str(tmp / "out"),
                 "--cc-flags", "-Iinclude",
                 "--", "clang"],
                cwd=str(WORKTREE_ROOT / "kernel"),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=60,
            )
            self.assertNotEqual(
                proc.returncode, 0,
                "the removed --cc-flags/--compiler options must be "
                "rejected loudly")

    def test_probe_tus_still_compile_with_real_flags(self) -> None:
        """The audit still PASSES against the real worktree kernel
        flags (positive probes compile, forbidden-name probes fail to
        define, undeclared-symbol probes fail to compile)."""
        proc = subprocess.run(
            ["make", "PROFILE=x86_64-clang", "test-static",
             "CASE=mm-header-boundary"],
            cwd=str(WORKTREE_ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=300,
        )
        self.assertEqual(
            proc.returncode, 0,
            "mm-header-boundary failed against the real configuration:\n"
            + proc.stdout.decode(errors="replace")[-2000:])


TEST_MANIFEST = {
    "id": "test_mm_header_boundary",
    "layer": "harness",
    "subsystem": "memory",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.build_contract.unit"],
}

if __name__ == "__main__":
    unittest.main()
