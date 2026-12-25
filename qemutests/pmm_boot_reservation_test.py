#!/usr/bin/env python3
"""Host regression for real PMM/slab initialization and physical-page ownership."""
TEST_MANIFEST = {
    "id": "pmm_boot_reservation_test",
    "layer": "static",
    "subsystem": "memory",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["audit.memory.pmm_boot_reservation"],
    "entrypoint": "test-pmm-boot-reservation",
}

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='os01-pmm-boot-', dir='/tmp') as td:
    binary = Path(td) / 'test'
    cmd = [os.environ.get('HOST_CC', 'clang'), '-O2', '-DNDEBUG', '-DTEST_ISOLATION_FORK=1',
           '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
           '-Ihosttests/mock/pmm_boot_include', '-Ihosttests/mock/pmm_include',
           '-Ikernel/include', '-Ishared/include', '-idirafter', 'libc/include',
           'hosttests/cases/test_pmm_boot_reservation.c', 'kernel/memory/pmm.c',
           'kernel/arch/x86_64/memory/pmm_reserve.c', 'kernel/memory/pmm_boot.c',
           'kernel/memory/slab.c',
           'libc/list/list.c', '-o', str(binary)]
    subprocess.run(cmd, cwd=ROOT, check=True)
    subprocess.run([str(binary)], cwd=ROOT, check=True)
