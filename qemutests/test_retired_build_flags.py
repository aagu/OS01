#!/usr/bin/env python3
"""Guard: retired single-fault compile-time macros must not return."""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

TEST_MANIFEST = {
    "id": "test_retired_build_flags",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.build_contract.unit"],
}

# Single-fault compile-time macros that have been retired in favor of
# KTEST_FAILPOINT() + opt/os01/test runtime configuration.
RETIRED_MACROS: tuple[str, ...] = (
    "AARCH64_M1_TEST",
    "AARCH64_M1_SPARSE",
    "AARCH64_EARLY_ARENA_EXHAUST",
    "AARCH64_M1_TABLE_EXHAUST",
    "AARCH64_M1_AP_BAD_ROOT",
    "BOOT_CONTRACT_CASE_REVERSE",
    "BOOT_CONTRACT_CASE_MISSING",
    "BOOT_CONTRACT_CASE_CYCLE",
    "X86_BOOT_IRQ_TIME_RTC_TIMEOUT",
    "X86_BOOT_IRQ_TIME_FORCE_RTC",
    "X86_BOOT_IRQ_TIME_BSP_LAPIC_FAIL",
    "X86_BOOT_IRQ_TIME_UNSAFE_OPEN",
    "X86_SMP_BOOT_TEST_DELAY_ONLINE",
    "X86_SMP_BOOT_TEST_NO_ONLINE",
    "X86_SMP_BOOT_TEST_NO_SCHEDULER",
    "AARCH64_SYNC_FAULT_TEST",
    "AARCH64_SMP_TEST_NO_ACK_CPU",
    "AARCH64_SCHED_FAULT_SP_TOP",
    "AARCH64_SCHED_FAULT_SP_LOW",
    "AARCH64_SCHED_FAULT_PC_LOW",
    "AARCH64_SCHED_FAULT_PC_DATA",
    "AARCH64_EXCEPTION_TRACE_TEST",
    "AARCH64_EXCEPTION_TRACE_READ",
    "AARCH64_EXCEPTION_TRACE_BAD_FP",
    "AARCH64_EXCEPTION_TRACE_TASK",
    "AARCH64_SERROR_TEST",
    "AARCH64_SERROR_TEST_ORIGIN_EL1T",
    "AARCH64_SERROR_TEST_ORIGIN_EL1H",
    "AARCH64_SERROR_TEST_ORIGIN_EL0T",
    "X86_INTR_FAULT_TEST_BP",
    "X86_INTR_FAULT_TEST_NMI",
    "X86_INTR_FAULT_TEST_TRACE_READ",
    "X86_INTR_FAULT_TEST_TRACE_BAD_FP",
    "BOOT_SERVICES_TEST_OVERLAP",
    "DRIVER_MODEL_FAULT_NAME",
    "TERM_PRESENT_TEST",
    "ARCH6_FSSTRESS_TEST",
)

GUARD_BLOCK_RE = re.compile(
    r"#\s*BEGIN\s+RETIRED_FLAGS_GUARD.*?#\s*END\s+RETIRED_FLAGS_GUARD",
    re.DOTALL,
)


def _scan_files() -> list[Path]:
    files: list[Path] = [ROOT / "Makefile"]
    files.extend(sorted((ROOT / "mk").rglob("*.mk")))
    files.extend(sorted((ROOT / "config").rglob("*.mk")))
    files.extend(sorted((ROOT / "kernel").rglob("*.c")))
    files.extend(sorted((ROOT / "kernel").rglob("*.h")))
    files.append(ROOT / "kernel" / "Makefile")
    files.append(ROOT / "qemutests" / "suites.py")
    files.append(ROOT / ".github" / "workflows" / "ci.yml")
    return [p for p in files if p.is_file()]


def _strip_guard_blocks(text: str) -> str:
    return GUARD_BLOCK_RE.sub("", text)


class RetiredBuildFlagsTests(unittest.TestCase):
    def test_retired_macros_do_not_reappear(self) -> None:
        if not RETIRED_MACROS:
            return
        pat = re.compile(r"\b(" + "|".join(re.escape(m) for m in RETIRED_MACROS) + r")\b")
        hits: list[str] = []
        for path in _scan_files():
            text = _strip_guard_blocks(path.read_text(encoding="utf-8", errors="replace"))
            for lineno, line in enumerate(text.splitlines(), 1):
                m = pat.search(line)
                if m:
                    rel = path.relative_to(ROOT).as_posix()
                    hits.append(f"{rel}:{lineno}: retired macro {m.group(1)}")
        self.assertEqual(
            hits,
            [],
            "Retired single-fault macros reappeared:\n" + "\n".join(hits),
        )


if __name__ == "__main__":
    unittest.main()
