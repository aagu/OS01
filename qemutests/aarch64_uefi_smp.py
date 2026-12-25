#!/usr/bin/env python3
"""Acceptance harness for the AArch64 UEFI PSCI SMP bring-up.

Task 10 of the lightweight test-framework plan moves the common
process/output/archive code onto ``MachineSession`` and
``RunArchive``/``RunReport`` (Task 4).  The suite-owned acceptance rules
(``passed`` / ``no_ack_fail_closed_passed`` / ``acceptance_evidence`` / the
diagnostic-DTB mechanism) are unchanged — only the process boundary and
the per-invocation evidence archive were replaced.

The normal SMP image does not publish the v1 ``[TEST]`` protocol. When the
explicit scheduler-selftest gate is enabled, the same runner also requires
the complete kernel-selftest protocol through its single END.
"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

# Running this file as a script (``python3 qemutests/aarch64_uefi_smp.py``)
# puts the *qemutests* directory on ``sys.path[0]`` — not the repo root — so
# ``import qemutests.*`` would fail.  Bootstrap the repo root explicitly
# (Ruling 7; same pattern as ``run_kernel_selftest.py``).
_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

try:  # noqa: E402 — path bootstrap must precede this import
    from qemutests.harness.machine import MachineProfile, MachineSession
except ImportError:  # pragma: no cover
    MachineProfile = None  # type: ignore[assignment]
    MachineSession = None  # type: ignore[assignment]

try:  # noqa: E402
    from qemutests.harness.result import RunArchive, RunReport
except ImportError:  # pragma: no cover
    RunArchive = None  # type: ignore[assignment]
    RunReport = None  # type: ignore[assignment]


# Suite id for the archive path and the RunReport.
SUITE = "aarch64-uefi-smp"

# Post-completion observation window (spec §5.3).
OBSERVE_SECONDS = 1.0


complete_log_for_4_cpus = """\
UEFI: booting OS01\n
UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872\n
[smp] topology requested=4 discovered=4\n
[smp] cpu=0 online\n
[smp] cpu=1 online\n
[smp] cpu=2 online\n
[smp] cpu=3 online\n
[smp] summary requested=4 online=4 status=PASS\n
[spinlock] cpu 0: done=1000000/1000000\n
[spinlock] cpu 1: done=1000000/1000000\n
[spinlock] cpu 2: done=1000000/1000000\n
[spinlock] cpu 3: done=1000000/1000000\n
[spinlock] total=4000000 (active_cpus=4 × 1000000, PASS)\n
[smp-test] no_ack_cpu=0\n
[tick] 1\n
[tick] 2\n
[tick] 3\n
"""

log_with_only_uefi_banner = "UEFI: booting OS01\n"
log_with_online4_but_no_done = "\n".join(
    line for line in complete_log_for_4_cpus.splitlines() if " done=1000000" not in line
)
log_with_degraded_and_ticks = complete_log_for_4_cpus.replace(
    "[smp] summary requested=4 online=4 status=PASS",
    "[smp] summary requested=4 online=1 status=DEGRADED",
)
log_with_duplicate_cpu_ack = complete_log_for_4_cpus.replace(
    "[spinlock] cpu 3: done=1000000/1000000", "[spinlock] cpu 2: done=1000000/1000000"
)
log_with_wrong_total = complete_log_for_4_cpus.replace(
    "total=4000000", "total=3999999"
)
log_with_missing_total = complete_log_for_4_cpus.replace(
    "[spinlock] total=4000000 (active_cpus=4 × 1000000, PASS)\n", ""
)
complete_degraded_log = """\
UEFI: booting OS01\n
UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872\n
[smp] topology requested=2 discovered=2\n
[smp] cpu=0 online\n
[smp] timeout cpu=1 reason=online-timeout\n
[smp-test] no_ack_cpu=1\n
[boot-1] FATAL cpu=1 stage=online\n
[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1\n
"""

current_degraded_log = """\
UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872
[smp] topology source=uefi-dtb cpus=2
[smp] boot el=1 conduit=smc
[smp-test] no_ack_cpu=1
[smp] cpu=0 online mpidr=0x0
[smp] cpu=1 reason=online-timeout
[smp] cpu=1 target_mpidr=0x1 rc=0
[boot-1] FATAL cpu=1 stage=online
[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1
"""

current_log_for_2_cpus = """\
UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872
UEFI-A64: pmm alloc smoke OK
UEFI-A64: pt map smoke OK
[smp] topology source=uefi-dtb cpus=2
[smp] cpu=0 online mpidr=0x0
[smp] cpu=1 online mpidr=0x1
[smp] requested=2 online=2 status=PASS
[spinlock] cpu=0 done=1000000
[spinlock] cpu=1 done=1000000
[spinlock] active=2 iterations=1000000 total=2000000 status=PASS
[smp-test] no_ack_cpu=0
[tick] 1
[tick] 2
[tick] 3
"""


def self_test() -> None:
    assert not passed(log_with_only_uefi_banner, cpus=4)
    assert not passed(log_with_online4_but_no_done, cpus=4)
    assert not passed(log_with_degraded_and_ticks, cpus=4)
    assert not passed(log_with_duplicate_cpu_ack, cpus=4)
    assert not passed(log_with_wrong_total, cpus=4)
    assert not passed(log_with_missing_total, cpus=4)
    assert passed(complete_log_for_4_cpus, cpus=4)
    assert passed(current_log_for_2_cpus, cpus=2)
    assert passed(current_log_for_2_cpus.replace("\n", "\n\r"), cpus=2)
    assert not passed(current_log_for_2_cpus.replace(
        "cpu=1 done=1000000", "cpu=0 done=1000000"), cpus=2)
    assert not passed(current_log_for_2_cpus.replace(
        "total=2000000", "total=1999999"), cpus=2)
    assert not passed(current_log_for_2_cpus + "[smp] cpu=1 online mpidr=0x1\n", cpus=2)
    assert not passed(current_log_for_2_cpus.replace(
        "requested=2 online=2", "requested=2 online=1"), cpus=2)
    assert not passed(current_log_for_2_cpus.replace("[spinlock] cpu=1 done=1000000\n", ""), cpus=2)
    assert not passed(current_log_for_2_cpus.replace("no_ack_cpu=0", "no_ack_cpu=01"), cpus=2)
    single = current_log_for_2_cpus.replace("cpus=2", "cpus=1").replace(
        "[smp] cpu=1 online mpidr=0x1\n", "").replace(
        "requested=2 online=2", "requested=1 online=1").replace(
        "[spinlock] cpu=1 done=1000000\n", "").replace(
        "active=2", "active=1").replace("total=2000000", "total=1000000")
    assert passed(single, cpus=1)
    assert not passed(single, cpus=2)
    # NO_ACK Fail-Closed evidence (spec 2026-11-19): the retired
    # DEGRADED shape is rejected; only the [boot-1] FATAL + [boot-3]
    # stop pair, with zero continuation markers, is accepted.
    assert no_ack_fail_closed_passed(complete_degraded_log)
    assert no_ack_fail_closed_passed(current_degraded_log)
    assert no_ack_fail_closed_passed(current_degraded_log.replace("\n", "\n\r"))
    assert no_ack_fail_closed_passed(current_degraded_log.rstrip("\n"))
    assert not no_ack_fail_closed_passed(
        complete_degraded_log + "[smp] FATAL: test failure\n")
    # Continuation markers must reject even when the fatal pair held.
    for extra in ("[spinlock] status=SKIP\n", "SHOOTDOWN-PROBE: OK\n",
                  "[tick] 1\n", "[boot-1] a64-no-ack cpu=1 online=1\n",
                  "[smp] requested=2 online=1 status=DEGRADED\n"):
        assert not no_ack_fail_closed_passed(current_degraded_log + extra), extra
    negative_args = argparse.Namespace(expect_no_ack=1, expect_selftest=False)
    # A serial drain may end exactly at the [boot-3] stop line, with or
    # without a trailing newline: both are accepted Fail-Closed
    # evidence.  Any continuation evidence (late ticks) REJECTS — the
    # stop is terminal and the guest stays silent.
    for suffix in ("", "\n"):
        assert acceptance_evidence(negative_args,
                                   current_degraded_log.rstrip("\n") + suffix, 2), suffix
    for suffix in ("\n[tick] 4\n", "\n[tick] 4\n[tick] 5\n"):
        assert not acceptance_evidence(negative_args,
                                       current_degraded_log.rstrip("\n") + suffix, 2), suffix
    assert acceptance_evidence(negative_args, current_degraded_log, 2)
    for old, new in (("no_ack_cpu=1", "no_ack_cpu=0"),
                     ("cpu=1 stage=online", "cpu=1 stage=scheduler"),
                     ("component=online", "component=scheduler"),
                     ("rc=-110", "rc=0"),
                     ("[boot-1] FATAL cpu=1 stage=online\n", ""),
                     ("[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1\n", "")):
        assert not no_ack_fail_closed_passed(current_degraded_log.replace(old, new)), old

    # RAM-summary evidence must be present, unique, and arithmetically
    # consistent across all four positive fixtures. The live QEMU virt
    # -m 512 layout under this firmware produces three 2 MiB-aligned
    # ranges totalling 236 pages = 494,927,872 bytes (236 * 2097152).
    RAM_LINE = "UEFI-A64: RAM ranges=3 pages2m=236 bytes=494927872"
    for label, fixture, predicate in (
        ("complete_log_for_4_cpus", complete_log_for_4_cpus,
         lambda text: passed(text, cpus=4)),
        ("complete_degraded_log", complete_degraded_log,
         no_ack_fail_closed_passed),
        ("current_log_for_2_cpus", current_log_for_2_cpus,
         lambda text: passed(text, cpus=2)),
        ("current_degraded_log", current_degraded_log,
         no_ack_fail_closed_passed),
    ):
        assert predicate(fixture), f"unmutated {label} must pass"
        # Mutation: remove the RAM line.
        assert not predicate(fixture.replace(RAM_LINE + "\n", "")), \
            f"{label}: removing RAM line must reject"
        # Mutation: duplicate the RAM line.
        assert not predicate(fixture + RAM_LINE + "\n"), \
            f"{label}: duplicating RAM line must reject"
        # Mutation: ranges=0 violates the 1..16 bound.
        assert not predicate(fixture.replace(
            "ranges=3", "ranges=0")), \
            f"{label}: ranges=0 must reject"
        # Mutation: non-decimal field; regex anchors reject any non-digit.
        assert not predicate(fixture.replace(
            "pages2m=236", "pages2m=12a")), \
            f"{label}: non-decimal pages2m must reject"
        # Mutation: bytes off by one breaks the arithmetical check.
        assert not predicate(fixture.replace(
            "bytes=494927872", "bytes=494927871")), \
            f"{label}: bytes != pages2m * 2097152 must reject"

    command_args = argparse.Namespace(
        qemu="qemu-system-aarch64", firmware="firmware.fd", image="disk.img", ram_mib=2048
    )
    command = qemu_command(command_args, 4, None)
    assert "if=none,file=disk.img,format=raw,readonly=on,id=disk" in command
    assert command[command.index("-m") + 1] == "2048"

    # expect_selftest: requires 'UEFI-A64: pmm alloc smoke OK' then
    # 'UEFI-A64: pt map smoke OK' between the RAM summary and the
    # topology line. The default (False) preserves the legacy behavior
    # of every existing fixture.
    selftest_log = current_log_for_2_cpus
    assert passed(selftest_log, cpus=2, expect_selftest=True), \
        "smoke lines between RAM and topology must pass with expect_selftest=True"
    # Explicit mutation: remove only the page-table smoke line; the
    # PMM line is still there. The current parser accepts this because
    # it only recognizes the PMM smoke line, so this fails before the
    # parser changes in Step 4.
    missing_pt = current_log_for_2_cpus.replace(
        "UEFI-A64: pt map smoke OK\n", "")
    assert passed(missing_pt, cpus=2, expect_selftest=True) is False, \
        "missing pt map smoke line must reject when expect_selftest=True"
    # Default-off: legacy fixture passes even without smoke lines.
    assert passed(current_log_for_2_cpus, cpus=2), \
        "expect_selftest default-off preserves legacy behavior"
    # Pt smoke line OUTSIDE the (RAM, topology) window: rejection must
    # fire from the between-window count check (between.count(...) != 1),
    # NOT from the full-log duplicate count. We remove the in-window pt
    # line and append a single pt line at the end of the log — `pt_total`
    # across the whole log is exactly 1, so the only path that can reject
    # is the window check.
    out_of_window = current_log_for_2_cpus.replace(
        "UEFI-A64: pt map smoke OK\n", "") + "UEFI-A64: pt map smoke OK\n"
    assert passed(out_of_window, cpus=2, expect_selftest=True) is False, \
        "pt smoke line outside the RAM/topology window must reject " \
        "(rejection must fire from window check, not duplicate count)"
    # Duplicate pt smoke line: still rejected (exactly-one enforcement).
    dup_pt = current_log_for_2_cpus + "UEFI-A64: pt map smoke OK\n"
    assert passed(dup_pt, cpus=2, expect_selftest=True) is False, \
        "duplicate pt smoke line must reject (exactly-one enforced)"
    # FAIL line anywhere: always rejected (kernel failure check).
    fail_pt = current_log_for_2_cpus.replace(
        "UEFI-A64: pt map smoke OK\n",
        "UEFI-A64: pt map smoke FAIL\n")
    assert passed(fail_pt, cpus=2, expect_selftest=True) is False, \
        "pt smoke FAIL line must always reject"
    # no_ack_fail_closed_passed ignores expect_selftest (signature only).
    assert no_ack_fail_closed_passed(current_degraded_log, expect_selftest=True), \
        "no_ack_fail_closed_passed ignores expect_selftest"

    # expect_slab (M2 Task 6): requires exactly one
    # '[selftest] slab: 16/16 PASS' marker anywhere in the log.
    slab_log = current_log_for_2_cpus + "[selftest] slab: 16/16 PASS\n"
    assert passed(slab_log, cpus=2, expect_slab=True), \
        "exactly-one slab 16/16 PASS marker must pass with expect_slab=True"
    assert passed(current_log_for_2_cpus, cpus=2, expect_slab=True) is False, \
        "missing slab 16/16 PASS marker must reject when expect_slab=True"
    slab_dup = current_log_for_2_cpus + "[selftest] slab: 16/16 PASS\n" \
        + "[selftest] slab: 16/16 PASS\n"
    assert passed(slab_dup, cpus=2, expect_slab=True) is False, \
        "duplicate slab 16/16 PASS marker must reject (exactly-one enforced)"
    assert passed(current_log_for_2_cpus, cpus=2), \
        "expect_slab default-off preserves legacy behavior"

    # expect_m3_selftest (M3.4 Task 22): requires exactly one
    # '[selftest] m3: N/N PASS' marker (parser captures the digit pair).
    # The kernel prints "[selftest] m3: 4/4 PASS" for the 4-section
    # M3 VMM coverage; the parser gates on the exact marker shape so
    # a partial run (e.g. "2/4 PASS (failed=2)") cannot slip through.
    m3_log = current_log_for_2_cpus + "[selftest] m3: 4/4 PASS\n"
    assert passed(m3_log, cpus=2, expect_m3_selftest=True), \
        "exactly-one m3 N/N PASS marker must pass with expect_m3_selftest=True"
    assert passed(current_log_for_2_cpus, cpus=2, expect_m3_selftest=True) is False, \
        "missing m3 PASS marker must reject when expect_m3_selftest=True"
    m3_dup = current_log_for_2_cpus + "[selftest] m3: 4/4 PASS\n" \
        + "[selftest] m3: 4/4 PASS\n"
    assert passed(m3_dup, cpus=2, expect_m3_selftest=True) is False, \
        "duplicate m3 PASS marker must reject (exactly-one enforced)"
    # Partial run (failed > 0) must reject — the kernel prints a
    # different shape ("4/4 PASS (failed=N)") when any section fails.
    m3_partial = current_log_for_2_cpus + "[selftest] m3: 3/4 PASS (failed=1)\n"
    assert passed(m3_partial, cpus=2, expect_m3_selftest=True) is False, \
        "partial-run 'N/M PASS (failed=...)' must reject (full-marker contract)"
    assert passed(current_log_for_2_cpus, cpus=2), \
        "expect_m3_selftest default-off preserves legacy behavior"

    # expect_m3mc_selftest (M3.6 Task 26): -smp 1 requires exactly one
    # SKIP line; -smp >= 2 requires exactly one full N/N PASS marker.
    mc_skip_log = single + "[selftest] m3mc: SKIP (single-CPU boot)\n"
    assert passed(mc_skip_log, cpus=1, expect_m3mc_selftest=True), \
        "exactly-one m3mc SKIP line must pass at cpus=1"
    assert passed(single, cpus=1, expect_m3mc_selftest=True) is False, \
        "missing m3mc SKIP line must reject at cpus=1"
    mc_skip = current_log_for_2_cpus + "[selftest] m3mc: SKIP (single-CPU boot)\n"
    assert passed(mc_skip, cpus=2, expect_m3mc_selftest=True) is False, \
        "m3mc SKIP line must reject at cpus>=2"
    mc_log = current_log_for_2_cpus + "[selftest] m3mc: 4/4 PASS\n"
    assert passed(mc_log, cpus=2, expect_m3mc_selftest=True), \
        "exactly-one m3mc N/N PASS marker must pass with expect_m3mc_selftest=True"
    assert passed(current_log_for_2_cpus, cpus=2, expect_m3mc_selftest=True) is False, \
        "missing m3mc marker must reject at cpus>=2"
    mc_dup = mc_log + "[selftest] m3mc: 4/4 PASS\n"
    assert passed(mc_dup, cpus=2, expect_m3mc_selftest=True) is False, \
        "duplicate m3mc PASS marker must reject (exactly-one enforced)"
    mc_partial = current_log_for_2_cpus + "[selftest] m3mc: 3/4 PASS\n"
    assert passed(mc_partial, cpus=2, expect_m3mc_selftest=True) is False, \
        "partial m3mc marker must reject when expect_m3mc_selftest=True"
    mc_skip_then_pass = mc_skip + "[selftest] m3mc: 4/4 PASS\n"
    assert passed(mc_skip_then_pass, cpus=2, expect_m3mc_selftest=True) is False, \
        "SKIP + PASS combination must reject (single occurrence enforced)"
    assert passed(current_log_for_2_cpus, cpus=2), \
        "expect_m3mc_selftest default-off preserves legacy behavior"

    early_ids = ["aarch64_pt_vmm", "section_smoke", "slab_16_caches",
                 "slab_alloc_free", "slab_many_sizes", "spinlock_basic"]
    vfs_case = "aarch64_vfs"
    late_cases = list(SCHEDULER_LATE_IDS) + [vfs_case]
    select_cases = early_ids + sorted(late_cases)
    all_cases = early_ids + late_cases
    protocol_lines = ["[TEST] START v=1 suite=kernel-selftest expected=16"]
    protocol_lines += [f"[TEST] SELECT {case} required=1" for case in select_cases]
    protocol_lines += [f"[TEST] BEGIN {case}" for case in all_cases]
    protocol_lines += [f"[TEST] PASS {case}" for case in all_cases]
    protocol_lines += ["[TEST] END suite=kernel-selftest total=16 passed=16 "
                       "failed=0 skipped=0"]
    scheduler_protocol = "\n".join(protocol_lines) + "\n"
    assert scheduler_selftest_evidence_ok(scheduler_protocol)
    assert not scheduler_selftest_evidence_ok(
        scheduler_protocol.replace("SELECT aarch64_sched_ap required=1\n", ""))
    assert not scheduler_selftest_evidence_ok(
        scheduler_protocol.replace("[TEST] PASS aarch64_sched_ap\n", ""))
    assert not scheduler_selftest_evidence_ok(
        scheduler_protocol + "[TEST] END suite=kernel-selftest total=16 "
        "passed=15 failed=0 skipped=0\n")

    # --expect-gic 断言（Task 2.1 + 3.1）：只用合成 log 测 gic_evidence_ok 解析
    # 行为。不再组合 GIC+IPI marker 调 passed(), 因为 kernel 现状不发 IPI marker
    # (Task 3.2 GREEN 才会发); 组合调用恒失败。每条 assertion 单独构造独立合成
    # log, 只让 gic_evidence_ok 看到它需要验的那一项。
    gic_markers = [
        "[gic] GICv2 driver: intids=96\n",
        "[gic] dispatch ready\n",
        "[gic-probe] save-restore OK\n",
        "[gic-probe] unexpected intid=40 survived\n",
    ]
    ipi_markers_cpus2 = [
        "[ipi] send sgi=0 filter=others\n",
        "[ipi] cpu=1 received=1\n",
        "[ipi] summary targets=1 received=1 status=PASS\n",
        "[ipi] bsp raw_iar=0x401\n",
    ]
    gic_log = current_log_for_2_cpus + "".join(gic_markers)
    gic_ipi_log_cpus2 = gic_log + "".join(ipi_markers_cpus2)
    gic_ipi_log_cpus1 = (current_log_for_2_cpus.replace("cpus=2", "cpus=1")
                         .replace("[smp] cpu=1 online mpidr=0x1\n", "")
                         .replace("requested=2 online=2", "requested=1 online=1")
                         .replace("[spinlock] cpu=1 done=1000000\n", "")
                         .replace("active=2", "active=1")
                         .replace("total=2000000", "total=1000000")
                         + "".join(gic_markers)
                         + "[ipi] send sgi=0 filter=others\n"
                         + "[ipi] summary targets=0 received=0 status=PASS\n")

    # 单 marker 缺失 → 拒（GIC + IPI 各自覆盖）
    for marker in gic_markers:
        assert not passed(current_log_for_2_cpus + marker, cpus=2, expect_gic=True), \
            f"missing other gic markers when {marker.strip()} present must reject"
    for marker in ipi_markers_cpus2:
        assert not passed(gic_log + marker, cpus=2, expect_gic=True), \
            f"missing other ipi markers when {marker.strip()} present must reject"

    # clobber FAIL / TIMEOUT 行 → 拒
    assert not passed(gic_log.replace("save-restore OK", "save-restore FAIL"),
                      cpus=2, expect_gic=True), "clobber FAIL must reject"
    assert not passed(gic_log.replace("intid=40 survived", "intid=40 TIMEOUT"),
                      cpus=2, expect_gic=True), "probe TIMEOUT must reject"

    # marker 重复 → 拒
    assert not passed(gic_log + "[gic] dispatch ready\n", cpus=2, expect_gic=True), \
        "duplicate gic marker must reject"
    assert not passed(gic_ipi_log_cpus2 + "[ipi] send sgi=0 filter=others\n",
                      cpus=2, expect_gic=True), "duplicate ipi send must reject"

    # 完整 GIC+IPI (cpus=2) → pass
    assert passed(gic_ipi_log_cpus2, cpus=2, expect_gic=True), \
        "all gic + ipi markers (2 cpus) must pass"
    # 完整 GIC+IPI (cpus=1, 无 per-cpu / 无 raw_iar) → pass
    assert passed(gic_ipi_log_cpus1, cpus=1, expect_gic=True), \
        "all gic + ipi markers (1 cpu, targets=0) must pass"

    # IPI 各 marker 单独破坏 → 拒
    assert not passed(gic_ipi_log_cpus2.replace("[ipi] send sgi=0 filter=others\n", ""),
                      cpus=2, expect_gic=True), "missing send must reject"
    assert not passed(gic_ipi_log_cpus2.replace("[ipi] cpu=1 received=1\n", ""),
                      cpus=2, expect_gic=True), "missing cpu=1 line must reject"
    assert not passed(gic_ipi_log_cpus2.replace(
        "[ipi] summary targets=1 received=1 status=PASS\n", ""),
                      cpus=2, expect_gic=True), "missing summary must reject"
    assert not passed(gic_ipi_log_cpus2.replace("[ipi] bsp raw_iar=0x401\n", ""),
                      cpus=2, expect_gic=True), "missing raw_iar (2 cpus) must reject"

    # IPI 数值/形态破坏 → 拒
    assert not passed(gic_ipi_log_cpus2.replace("cpu=1 received=1", "cpu=1 received=2"),
                      cpus=2, expect_gic=True), "received=2 must reject (storm)"
    assert not passed(gic_ipi_log_cpus2.replace("cpu=1 received=1", "cpu=1 received=0"),
                      cpus=2, expect_gic=True), "received=0 must reject (lost)"
    assert not passed(gic_ipi_log_cpus2.replace(
        "targets=1 received=1", "targets=1 received=0"),
                      cpus=2, expect_gic=True), "summary received mismatch must reject"
    assert not passed(gic_ipi_log_cpus2.replace(
        "targets=1 received=1", "targets=2 received=2"),
                      cpus=2, expect_gic=True), "summary over-count must reject"
    assert not passed(gic_ipi_log_cpus2.replace(
        "[ipi] bsp raw_iar=0x401\n", "[ipi] bsp raw_iar=0x402\n"),
                      cpus=2, expect_gic=True), "raw_iar wrong CPUID must reject"
    assert not passed(gic_ipi_log_cpus2 + "[ipi] cpu=2 received=1\n",
                      cpus=2, expect_gic=True), "extra cpu line for cpus=2 must reject"
    assert not passed(gic_ipi_log_cpus1 + "[ipi] bsp raw_iar=0x401\n",
                      cpus=1, expect_gic=True), "raw_iar present with 1 cpu must reject"
    assert not passed(gic_ipi_log_cpus1.replace(
        "targets=0 received=0", "targets=0 received=1"),
                      cpus=1, expect_gic=True), "summary 0/1 must reject (no targets)"

    # expect_gic 默认关闭保留 legacy 行为
    assert passed(gic_ipi_log_cpus2, cpus=2), \
        "expect_gic default-off keeps legacy behavior"

    # --expect-clk 断言（Timer Task 2.1）：用合成 log 测 clk_evidence_ok 解析行为。
    # kernel 现状不发 [clocksource] marker（Task 2.2 GREEN 才会发），所以默认 fixture
    # current_log_for_2_cpus 加 marker 后才能 pass。
    clk_markers = [
        "[clocksource] active=true\n",
        "[clocksource] freq=62500000\n",
        "[clocksource] mult=2147483648 shift=27\n",
    ]
    clk_log = current_log_for_2_cpus + "".join(clk_markers)

    # 完整三 marker → pass
    assert passed(clk_log, cpus=2, expect_clk=True), \
        "all clocksource markers must pass"

    # 单 marker 缺失 → 拒
    for marker in clk_markers:
        assert not passed(current_log_for_2_cpus + marker, cpus=2, expect_clk=True), \
            f"missing other clk markers when {marker.strip()} present must reject"

    # marker 重复 → 拒
    assert not passed(clk_log + "[clocksource] active=true\n", cpus=2, expect_clk=True), \
        "duplicate clocksource marker must reject"

    # clocksource FAIL 行 → 拒
    assert not passed(clk_log.replace("active=true", "active=FAIL"),
                      cpus=2, expect_clk=True), "clocksource FAIL must reject"

    # 非十进制 freq / mult / shift → 拒（regex 锚点只认 \d+）
    assert not passed(clk_log.replace("freq=62500000", "freq=62a"),
                      cpus=2, expect_clk=True), "non-decimal freq must reject"
    assert not passed(clk_log.replace("mult=2147483648", "mult=21x"),
                      cpus=2, expect_clk=True), "non-decimal mult must reject"
    assert not passed(clk_log.replace("shift=27", "shift=2x"),
                      cpus=2, expect_clk=True), "non-decimal shift must reject"

    # expect_clk 默认关闭保留 legacy 行为
    assert passed(clk_log, cpus=2), \
        "expect_clk default-off keeps legacy behavior"


def kernel_failure(text: str) -> bool:
    """Return true only for structured kernel failure diagnostics."""
    return bool(re.search(
        r"^\[(?:smp|spinlock)\][^\n]*\b(?:FATAL|PANIC|FAIL|DEGRADED)\b",
        text,
        re.MULTILINE,
    ))


def ram_summary_ok(text: str) -> bool:
    """Return True iff exactly one syntactically valid RAM summary
    line is present, with ranges in 1..16, pages2m > 0, and
    bytes == pages2m * 2097152."""
    text = text.replace("\r", "")
    lines = re.findall(
        r"^UEFI-A64: RAM ranges=(\d+) pages2m=(\d+) bytes=(\d+)$",
        text, re.MULTILINE,
    )
    if len(lines) != 1:
        return False
    ranges, pages2m, bytes_ = (int(x) for x in lines[0])
    return (1 <= ranges <= 16 and pages2m > 0
            and bytes_ == pages2m * 2097152)


def hard_kernel_failure(text: str) -> bool:
    return bool(re.search(
        r"^\[(?:smp|spinlock)\][^\n]*\b(?:FATAL|PANIC|FAIL)\b",
        text,
        re.MULTILINE,
    ))


def clk_evidence_ok(text: str) -> bool:
    """--expect-clk: Generic Timer 框架证据（Timer Task 2.1）。
    marker 恰一条（多打/漏打都拒）；clocksource FAIL 行出现即拒。"""
    text = text.replace("\r", "")
    if re.search(r"^\[clocksource\][^\n]*\bFAIL\b", text, re.MULTILINE):
        return False
    checks = [
        (r"^\[clocksource\] active=true$", 1),
        (r"^\[clocksource\] freq=\d+$", 1),
        (r"^\[clocksource\] mult=\d+ shift=\d+$", 1),
    ]
    for pattern, want in checks:
        found = re.findall(pattern, text, re.MULTILINE)
        if len(found) != want:
            print(f"FAIL: clk evidence {pattern!r} found {len(found)}, want {want}")
            return False
    return True


def gic_evidence_ok(text: str, cpus: int, gic_version: int = 2) -> bool:
    """--expect-gic: GICv2/v3 framework evidence (spec §3.4.3 / §7.2).
    Markers exactly once; clobber FAIL/TIMEOUT rejected; IPI
    per-cpu/summary/raw_iar checked against cpus.  On GICv3 the raw IAR
    is ICC_IAR1 (INTID only, no legacy CPUID bits) so the R1-9 reply is
    expected as 0x1 instead of 0x401."""
    text = text.replace("\r", "")
    if re.search(r"^\[gic-probe\][^\n]*\bFAIL\b", text, re.MULTILINE):
        return False
    if re.search(r"^\[gic-probe\][^\n]*TIMEOUT", text, re.MULTILINE):
        return False
    checks = [
        (r"^\[gic\] GICv[23] driver: intids=\d+$", 1),
        (r"^\[gic\] dispatch ready$", 1),
        (r"^\[gic-probe\] save-restore OK$", 1),
        (r"^\[gic-probe\] unexpected intid=40 survived$", 1),
        (r"^\[ipi\] send sgi=0 filter=others$", 1),
        (r"^\[ipi\] summary targets=(\d+) received=(\d+) status=PASS$", 1),
    ]
    for pattern, want in checks:
        found = re.findall(pattern, text, re.MULTILINE)
        if len(found) != want:
            print(f"FAIL: gic evidence {pattern!r} found {len(found)}, want {want}")
            return False
    # 每个非 BSP 核恰一行 received=1（cpus=1 时无此行）
    ipi_cpus = re.findall(r"^\[ipi\] cpu=(\d+) received=(\d+)$", text, re.MULTILINE)
    if len(ipi_cpus) != cpus - 1 or {int(c) for c, _ in ipi_cpus} != set(range(1, cpus)):
        print(f"FAIL: ipi per-cpu lines {ipi_cpus}, want cpus 1..{cpus - 1}")
        return False
    for _, k in ipi_cpus:
        if int(k) != 1:                        # 多发=风暴, 漏发=丢 IPI
            return False
    m = re.search(r"^\[ipi\] summary targets=(\d+) received=(\d+) status=PASS$",
                  text, re.MULTILINE)
    if not m or tuple(map(int, m.groups())) != (cpus - 1, cpus - 1):
        return False
    # R1-9 reply: GICv2 keeps the legacy CPUID-encoded raw IAR (0x401);
    # GICv3's ICC_IAR1 carries the bare INTID (0x1).  cpus==1 sends no
    # reply, so no line.
    expected_iar = "0x1" if gic_version == 3 else "0x401"
    raw_iar = re.findall(rf"^\[ipi\] bsp raw_iar={expected_iar}$", text,
                         re.MULTILINE)
    if len(raw_iar) != (1 if cpus >= 2 else 0):
        print(f"FAIL: ipi bsp raw_iar lines {len(raw_iar)}, cpus={cpus}, "
              f"gicv{gic_version}")
        return False
    return True


SCHEDULER_LATE_IDS = (
    "aarch64_sched_yield", "aarch64_sched_regs", "aarch64_sched_entry",
    "aarch64_sched_irq", "aarch64_sched_blocker", "aarch64_sched_reclaim",
    "aarch64_sched_idle", "aarch64_sched_timer", "aarch64_sched_ap",
)


# The aarch64 VFS-gate acceptance (2026-11-18) appends one late case
# after the nine frozen scheduler cases in the plain selftest manifest.
SELFTEST_VFS_LATE_IDS = ("aarch64_vfs",)


def scheduler_selftest_evidence_ok(text: str) -> bool:
    """Require the full 16-case P4+VFS-gate protocol and unique END."""
    text = text.replace("\r", "")
    starts = re.findall(r"^\[TEST\] START v=1 suite=kernel-selftest expected=(\d+)$",
                        text, re.MULTILINE)
    ends = re.findall(r"^\[TEST\] END suite=kernel-selftest total=(\d+) "
                      r"passed=(\d+) failed=(\d+) skipped=(\d+)$",
                      text, re.MULTILINE)
    if len(starts) != 1 or starts[0] != "16" or len(ends) != 1:
        print("FAIL: scheduler selftest requires one START(expected=16) and one END")
        return False
    selects = re.findall(r"^\[TEST\] SELECT ([^ ]+) required=1$", text,
                         re.MULTILINE)
    expected_late = list(SCHEDULER_LATE_IDS) + list(SELFTEST_VFS_LATE_IDS)
    expected_total = len(expected_late) + 6
    if len(selects) != expected_total or \
            selects[-len(expected_late):] != sorted(expected_late) or \
            len(set(selects)) != expected_total:
        print("FAIL: scheduler selftest SELECT set/order is incomplete or duplicated")
        return False
    begins = re.findall(r"^\[TEST\] BEGIN ([^ ]+)$", text, re.MULTILINE)
    passes = re.findall(r"^\[TEST\] PASS ([^ ]+)$", text, re.MULTILINE)
    failures = re.findall(r"^\[TEST\] FAIL ([^ ]+) reason=", text, re.MULTILINE)
    if len(begins) != expected_total or set(begins) != set(selects) or \
            begins[-len(expected_late):] != expected_late or \
            passes != begins or failures:
        print("FAIL: scheduler selftest cases did not each BEGIN/PASS exactly once")
        return False
    if tuple(map(int, ends[0])) != (16, 16, 0, 0):
        print(f"FAIL: scheduler selftest END totals are invalid: {ends[0]}")
        return False
    end_at = re.search(r"^\[TEST\] END suite=kernel-selftest", text, re.MULTILINE)
    if not end_at or max(text.find(f"[TEST] PASS {case}")
                         for case in expected_late) >= end_at.start():
        print("FAIL: scheduler selftest END precedes late PASS records")
        return False
    return True


def passed(text: str, cpus: int, expect_selftest: bool = False,
           expect_gic: bool = False, expect_clk: bool = False,
           expect_slab: bool = False,
           expect_m3_selftest: bool = False,
           expect_m3mc_selftest: bool = False,
           expect_scheduler_selftest: bool = False,
           gic_version: int = 2) -> bool:
    """Recognize a complete normal-mode SMP run without QEMU dependencies."""
    # PL011 currently emits LF+CR. Match lines consistently for saved logs
    # and live serial drains, while retaining the original fixture format.
    text = text.replace("\r", "")
    if not ram_summary_ok(text):
        return False
    if kernel_failure(text):
        return False
    # BOOT-1 Task 4: the no-ack runtime record is fault-image-only
    # evidence — a normal boot printing it is running the wrong image.
    if re.search(r"^\[boot-1\] a64-no-ack ", text, re.MULTILINE):
        return False
    if expect_scheduler_selftest and not scheduler_selftest_evidence_ok(text):
        return False
    if expect_gic and not gic_evidence_ok(text, cpus, gic_version):
        return False
    if expect_clk and not clk_evidence_ok(text):
        return False
    if expect_selftest:
        # Anchor on the specific topology line via re.search to avoid
        # false-positives on '[smp-test] FATAL' or other prefixes that
        # appear later in the log.
        topo_match = re.search(
            rf"^\[smp\] topology source=uefi-dtb cpus={cpus}$",
            text, re.MULTILINE,
        )
        ram_match = re.search(
            r"^UEFI-A64: RAM ranges=\d+ pages2m=\d+ bytes=\d+$",
            text, re.MULTILINE,
        )
        if not (topo_match and ram_match and ram_match.start() < topo_match.start()):
            print(f"FAIL: cannot anchor RAM summary and topology line for "
                  f"smoke check (text length {len(text)})")
            return False
        between = text[ram_match.end():topo_match.start()]
        # Require exactly one PMM and exactly one pt map smoke line
        # across the whole log, both inside the (RAM, topology) window,
        # in that order.
        pmm_total = len(re.findall(r"^UEFI-A64: pmm alloc smoke OK$",
                                   text, re.MULTILINE))
        pt_total = len(re.findall(r"^UEFI-A64: pt map smoke OK$",
                                  text, re.MULTILINE))
        if pmm_total != 1:
            print(f"FAIL: expected exactly one 'UEFI-A64: pmm alloc smoke OK' "
                  f"in the log, found {pmm_total} (text length {len(text)})")
            return False
        if pt_total != 1:
            print(f"FAIL: expected exactly one 'UEFI-A64: pt map smoke OK' "
                  f"in the log, found {pt_total} (text length {len(text)})")
            return False
        if between.count("UEFI-A64: pmm alloc smoke OK\n") != 1:
            print(f"FAIL: 'UEFI-A64: pmm alloc smoke OK' missing between "
                  f"RAM summary and topology line (text length {len(text)})")
            return False
        if between.count("UEFI-A64: pt map smoke OK\n") != 1:
            print(f"FAIL: 'UEFI-A64: pt map smoke OK' missing between "
                  f"RAM summary and topology line (text length {len(text)})")
            return False
        pmm_pos = between.find("UEFI-A64: pmm alloc smoke OK\n")
        pt_pos = between.find("UEFI-A64: pt map smoke OK\n")
        if pmm_pos > pt_pos:
            print(f"FAIL: 'UEFI-A64: pt map smoke OK' must follow the PMM "
                  f"smoke line (ordering enforced, text length {len(text)})")
            return False
        # A FAIL line anywhere in the run is fatal regardless of the
        # ordered PASS markers — kernel_failure() above already catches
        # the [smp]/[spinlock] FATAL form, so an exact 'pt map smoke FAIL'
        # outside the kernel_failure regex would otherwise be missed.
        if re.search(r"^UEFI-A64: pt map smoke FAIL$", text, re.MULTILINE):
            print(f"FAIL: 'UEFI-A64: pt map smoke FAIL' present in log "
                  f"(text length {len(text)})")
            return False
    if expect_slab:
        # M2 Task 6: the built-in selftest suite must actually run on the
        # aarch64 kernel and cover all 16 kmalloc caches — require the
        # exact final marker printed by kernel/selftest/test_slab_selftest.c
        # exactly once (it runs once per boot on the BSP).
        slab_lines = re.findall(r"^\[selftest\] slab: 16/16 PASS$",
                                text.replace("\r", ""), re.MULTILINE)
        if len(slab_lines) != 1:
            print(f"FAIL: expected exactly one '[selftest] slab: 16/16 PASS' "
                  f"in the log, found {len(slab_lines)}")
            return False
    if expect_m3_selftest:
        # M3.4 Task 22: the M3 VMM change primitive coverage on a
        # kernel-internal SCRATCH root must pass — require exactly one
        # '[selftest] m3: N/N PASS' marker (no '(failed=...)' suffix;
        # the partial-run shape is rejected by the line-end anchor).
        full_markers = re.findall(
            r"^\[selftest\] m3: (\d+)/(\d+) PASS$",
            text.replace("\r", ""), re.MULTILINE)
        if len(full_markers) != 1:
            print(f"FAIL: expected exactly one '[selftest] m3: N/N PASS' "
                  f"in the log, found {len(full_markers)}")
            return False
        # And the single full marker must report N == N (no failures).
        passed_count, total_count = full_markers[0]
        if passed_count != total_count:
            print(f"FAIL: m3 marker has passed != total: "
                  f"{passed_count}/{total_count}")
            return False
    if expect_m3mc_selftest:
        # M3.6 Task 26: the multi-core selftest must report. At -smp 1
        # there is no AP, so exactly one SKIP line is required; at
        # -smp >= 2 exactly one full '[selftest] m3mc: N/N PASS'
        # marker with N == N (partial/failed shapes are rejected by
        # the line-end anchor + the N == N check).
        text = text.replace("\r", "")
        skip_lines = re.findall(
            r"^\[selftest\] m3mc: SKIP \(single-CPU boot\)$",
            text, re.MULTILINE)
        full_markers = re.findall(
            r"^\[selftest\] m3mc: (\d+)/(\d+) PASS$",
            text, re.MULTILINE)
        if cpus < 2:
            if len(skip_lines) != 1 or full_markers:
                print(f"FAIL: -smp 1 must print exactly one m3mc SKIP "
                      f"line and no PASS marker (found {len(skip_lines)} "
                      f"SKIP, {len(full_markers)} PASS)")
                return False
        else:
            if skip_lines:
                print(f"FAIL: m3mc SKIP line must not appear at "
                      f"-smp >= 2 (found {len(skip_lines)})")
                return False
            if len(full_markers) != 1:
                print(f"FAIL: expected exactly one '[selftest] m3mc: "
                      f"N/N PASS' marker, found {len(full_markers)}")
                return False
            passed_count, total_count = full_markers[0]
            if passed_count != total_count or passed_count == "0":
                print(f"FAIL: m3mc marker has passed != total or zero "
                      f"sections: {passed_count}/{total_count}")
                return False
    topology = re.search(r"^\[smp\] topology\b[^\n]*\brequested=(\d+)\b[^\n]*\bdiscovered=(\d+)\b", text, re.MULTILINE)
    if topology:
        if tuple(map(int, topology.groups())) != (cpus, cpus):
            return False
    elif f"[smp] topology source=uefi-dtb cpus={cpus}\n" not in text:
        return False
    online = re.findall(r"^\[smp\] cpu=(\d+) online(?: mpidr=0x[0-9a-fA-F]+)?$", text, re.MULTILINE)
    if len(online) != cpus or {int(cpu) for cpu in online} != set(range(cpus)):
        return False
    summary = re.search(r"^\[smp\] (?:summary )?requested=(\d+) online=(\d+) status=PASS$", text, re.MULTILINE)
    if not summary or tuple(map(int, summary.groups())) != (cpus, cpus):
        return False
    # Spinlock budget follows the admitted topology: small (<= 8) boots
    # keep the historical 1M-per-core loop, larger boots use the
    # 1024-per-core baseline (spec §3.3.1).  Read the shared iteration
    # count from the summary instead of hard-coding it.
    current = re.search(
        r"^\[spinlock\] active=(\d+) iterations=(\d+) total=(\d+) status=PASS$",
        text, re.MULTILINE)
    legacy = re.search(
        r"^\[spinlock\] total=(\d+) \(active_cpus=(\d+) × (\d+), PASS\)$",
        text, re.MULTILINE)
    if current and tuple(map(int, current.groups()))[0] == cpus:
        iterations = int(current.group(2))
        total = int(current.group(3))
        if iterations <= 0 or total != cpus * iterations:
            return False
    elif legacy:
        iterations = int(legacy.group(3))
        total = int(legacy.group(1))
        if int(legacy.group(2)) != cpus or iterations <= 0 \
                or total != cpus * iterations:
            return False
    else:
        return False
    done = re.findall(
        rf"^\[spinlock\] cpu[ =](\d+):? done={iterations}(?:/{iterations})?$",
        text, re.MULTILINE)
    if len(done) != cpus or {int(cpu) for cpu in done} != set(range(cpus)):
        return False
    # High-core handshake row (emitted only above the historical 8-core
    # gate): the complete admitted topology, the last CPU bit, and (for
    # 65+ CPUs) the full-width bit 64.
    if cpus > 8:
        bit64 = 1 if cpus > 64 else 0
        handshake = re.search(
            rf"^\[dynamic-smp\] handshake cpus={cpus} last={cpus - 1} "
            rf"bit_last=1 bit64={bit64}$", text, re.MULTILINE)
        if not handshake:
            print(f"FAIL: missing dynamic-smp handshake for cpus={cpus}")
            return False
        # P4 Task 12b spec §4.1 rows 1-3: the same last-CPU resched/TLB/
        # procstat evidence the x86 dynamic-smp suite requires.
        from qemutests.dynamic_smp_test import parse_dynamic_smp_rows
        rows_ok, row_errors = parse_dynamic_smp_rows(text, cpus)
        if not rows_ok:
            for error in row_errors:
                print(f"FAIL: dynamic-smp evidence: {error}")
            return False
    if re.findall(r"^\[smp-test\] no_ack_cpu=([^\n]+)$", text, re.MULTILINE) != ["0"]:
        return False
    return len(re.findall(r"^\[tick\] \d+$", text, re.MULTILINE)) >= 3


def no_ack_fail_closed_passed(text: str, expect_selftest: bool = False) -> bool:
    """Recognize the NO_ACK fault's unified Fail-Closed stop (spec
    2026-11-19).

    CPU1 never ACKs its boot slot, so arch_smp_boot_aps returns
    -ETIMEDOUT with SMP_STAGE_ONLINE and the unified orchestrator stops
    for good through boot_failure_stop.  Required: exactly one
    ``[boot-1] FATAL cpu=1 stage=online`` followed by exactly one
    ``[boot-3] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1``.
    Forbidden: ANY continuation evidence — ``[spinlock]`` lines,
    ``SHOOTDOWN-PROBE`` lines, ``[tick]`` lines, the retired
    ``[boot-1] a64-no-ack`` runtime-qualification record, or a
    ``[smp] requested=`` PASS summary.  The old DEGRADED shape
    (``status=DEGRADED`` summary, spinlock SKIP) is gone.

    ``expect_selftest`` is accepted for signature symmetry and ignored.
    """
    text = text.replace("\r", "")
    if not ram_summary_ok(text):
        return False
    if hard_kernel_failure(text):
        return False

    fatal = list(re.finditer(r"^\[boot-1\] FATAL cpu=1 stage=online$", text,
                             re.MULTILINE))
    if len(fatal) != 1:
        return False
    boot3 = list(re.finditer(
        r"^\[boot-3\] FATAL stage=smp component=online rc=-110 phase=-1 cpu=1$",
        text, re.MULTILINE))
    if len(boot3) != 1:
        return False
    if boot3[0].start() < fatal[0].start():
        return False
    if not re.search(r"^\[smp-test\] no_ack_cpu=1$", text, re.MULTILINE):
        return False
    # No continuation marker may exist anywhere in the observation
    # window: the Fail-Closed stop is terminal and silent afterwards.
    forbidden = (
        r"^\[spinlock\]",
        r"^SHOOTDOWN-PROBE",
        r"^\[tick\]",
        r"^\[boot-1\] a64-no-ack ",
        r"^\[smp\] requested=",
        r"^\[smp\] (?:summary )?requested=\d+ online=\d+ status=DEGRADED",
    )
    for pattern in forbidden:
        if re.search(pattern, text, re.MULTILINE):
            return False
    return True


# Retired name kept as an alias for the transition: no caller remains in
# the tree, but grep-audits reference the historical degraded shape.
degraded_passed = no_ack_fail_closed_passed


def lma_layout_evidence_ok(text: str, base: int, cpus: int,
                           ram_mib: int = 512) -> bool:
    """Positive lma-layout acceptance (LMA Task 5).

    ``base`` is the configured boot block base (never a hardcoded
    address): the kernel-side layout evidence must carry the ACTUAL
    entry (base + 0x80000) and a valid dynamically allocated context
    outside B, the M0 boot map selftest must pass, the full M1 evidence
    (zones, coverage, prune, AP) must hold, and NO M1 ZONE may intersect
    the boot block B = [base, base + 16 MiB).
    """
    text = text.replace("\r", "")
    entry = base + 0x80000
    layout = re.findall(
        r"^UEFI-A64: layout entry=((?:0x)?[0-9a-f]+) context=((?:0x)?[0-9a-f]+)(?:\s+size=\d+)?$",
        text, re.MULTILINE)
    if len(layout) != 1:
        return False
    observed_entry = int(layout[0][0], 16)
    observed_context = int(layout[0][1], 16)
    if observed_entry != entry:
        return False
    if observed_context == 0 or (observed_context & 7) != 0:
        return False
    if observed_context >= 0x80000000:
        return False
    if base <= observed_context < base + 0x1000000:
        return False
    if not re.search(r"^UEFI-A64: boot map selftest OK$", text, re.MULTILINE):
        return False
    try:
        from aarch64_m1_evidence import m1_evidence_ok
    except ImportError:
        from qemutests.aarch64_m1_evidence import m1_evidence_ok
    if not m1_evidence_ok(text, cpus=cpus, selftest=True, ram_mib=ram_mib,
                          variant="normal"):
        return False
    # The m1 evidence validates the prune probe against the DEFAULT B
    # window; this boot's actual boot block is `base`, so re-check the
    # parsed probe PA against it.
    for line in re.findall(r"^M1 PRUNE PASS pa=(0x[0-9a-f]+) before=valid after=fault$",
                           text, re.MULTILINE):
        pa = int(line, 16)
        if base <= pa < base + 0x1000000:
            return False
    for line in re.findall(
            r"^M1 ZONE id=\d+ start=(0x[0-9a-f]+) end=(0x[0-9a-f]+) frames=\d+$",
            text, re.MULTILINE):
        start = int(line[0], 16)
        end = int(line[1], 16)
        if start < base + 0x1000000 and end > base:
            return False
    return True


def shell_boot_evidence_ok(text: str, cpus: int) -> bool:
    """Product-image envelope (M1 RAM matrix normal leg): the stock
    (non-selftest) kernel boots under the given RAM window, the boot
    checkpoints pass, no kernel failure line appears, init reaches its
    supervision loop and the console shell prompt is up.  The product
    kernel prints no [smp]/[selftest] evidence, so the SMP smoke
    envelope in passed() cannot apply."""
    del cpus  # no per-CPU selftest evidence on a product image
    text = text.replace("\r", "")
    if not ram_summary_ok(text):
        return False
    if kernel_failure(text):
        return False
    if re.search(r"^\[boot-\d+\] FATAL\b", text, re.MULTILINE):
        return False
    if not re.search(r"^\[boot-4\] checkpoint=runtime status=ok$",
                     text, re.MULTILINE):
        return False
    if not re.search(r"^init: entering supervision loop$", text, re.MULTILINE):
        return False
    if not re.search(r"^# ", text, re.MULTILINE):
        return False
    return True


def lma_mismatch_evidence_ok(text: str) -> bool:
    """Negative lma-layout acceptance (default loader + relocated ELF).

    Accepts ONLY the dedicated entry-mismatch diagnostic plus the
    generic loader failure, with NO kernel takeover evidence anywhere
    in the observation window: a silent timeout or a kernel that
    started anyway is a failure.
    """
    text = text.replace("\r", "")
    # The firmware retries Boot0002 after the load failure, so the
    # dedicated diagnostic legitimately repeats across attempts: require
    # at least one, and still no kernel takeover anywhere.
    if len(re.findall(r"^UEFI-A64: kernel entry mismatch$",
                      text, re.MULTILINE)) < 1:
        return False
    if "UEFI: kernel load failed" not in text:
        return False
    takeover_markers = (
        "UEFI-A64: layout entry=",
        "UEFI-A64: boot map selftest",
        "UEFI-A64: RAM ranges=",
        "UEFI-A64: pmm alloc smoke",
        "[smp]",
        "M1 ",
        "[selftest]",
        "[spinlock]",
    )
    return not any(marker in text for marker in takeover_markers)


def acceptance_evidence(args: argparse.Namespace, text: str, cpus: int) -> bool:
    expect_selftest = getattr(args, "expect_selftest", False)
    expect_gic = getattr(args, "expect_gic", False)
    expect_clk = getattr(args, "expect_clk", False)
    if getattr(args, "expect_lma_mismatch", False):
        return lma_mismatch_evidence_ok(text)
    lma_base = getattr(args, "expect_lma_base", None)
    if lma_base is not None:
        # Positive lma-layout: the existing M1/SMP evidence stack stays
        # enabled (full selftest + M1), plus the layout-specific proof.
        return (passed(text, cpus, expect_selftest=True, expect_gic=True,
                       expect_clk=True, expect_slab=True,
                       expect_m3_selftest=True,
                       expect_m3mc_selftest=cpus > 1,
                       expect_scheduler_selftest=True)
                and lma_layout_evidence_ok(text, lma_base, cpus,
                                           getattr(args, "ram_mib", 512)))
    if args.expect_no_ack is not None:
        return no_ack_fail_closed_passed(text, expect_selftest=expect_selftest)
    if getattr(args, "expect_shell", False):
        return shell_boot_evidence_ok(text, cpus)
    if getattr(args, "expect_m1", False):
        try:
            from aarch64_m1_evidence import m1_evidence_ok
        except ImportError:
            from qemutests.aarch64_m1_evidence import m1_evidence_ok
        return m1_evidence_ok(
            text, cpus=cpus, selftest=expect_selftest,
            ram_mib=getattr(args, "ram_mib", 512),
            variant=getattr(args, "m1_variant", "normal"),
        )
    return passed(text, cpus, expect_selftest=expect_selftest,
                  expect_gic=expect_gic, expect_clk=expect_clk,
                  expect_slab=getattr(args, "expect_slab_selftest", False),
                  expect_m3_selftest=getattr(args, "expect_m3_selftest", False),
                  expect_m3mc_selftest=getattr(args, "expect_m3mc_selftest", False),
                  expect_scheduler_selftest=getattr(args, "expect_scheduler_selftest", False),
                  gic_version=getattr(args, "gic_version", 2))


def qemu_command(args: argparse.Namespace, cpus: int, diagnostic_dtb: str | None) -> list[str]:
    gic_version = getattr(args, "gic_version", 2)
    # Product-image --expect-shell boots init -> /bin/ospkg recover, which
    # acquires a lock on rootfs; readonly=on breaks the lock write with IOERR.
    expect_shell = getattr(args, "expect_shell", False)
    disk_ro = "" if expect_shell else ",readonly=on"
    command = [
        args.qemu, "-M", f"virt,gic-version={gic_version},acpi=off",
        "-cpu", "cortex-a53", "-smp", str(cpus),
        "-m", str(getattr(args, "ram_mib", 512)), "-drive", f"if=pflash,format=raw,file={args.firmware}",
        "-drive", f"if=none,file={args.image},format=raw{disk_ro},id=disk",
        "-device", "virtio-blk-device,drive=disk",
        # EFI_RNG_PROTOCOL source (edk2 VirtioRngDxe): without it the
        # firmware hands the kernel no boot entropy, the CSPRNG stays
        # fail-closed and every user program aborts on its zero canary
        # (BOOT-1 lesson: QEMU needs virtio-rng).
        "-device", "virtio-rng-device",
        "-serial", "stdio", "-display", "none",
        "-no-reboot", "-no-shutdown",
    ]
    if expect_shell:
        command.append("-snapshot")
    if diagnostic_dtb:
        command.extend(["-dtb", diagnostic_dtb])
    fw_cfg_test = getattr(args, "fw_cfg_test", None)
    if fw_cfg_test:
        command.extend(["-fw_cfg", f"name=opt/os01/test,string={fw_cfg_test}"])
    return command


from qemutests.boot_suite import (
    file_sha256,
    file_sha256 as _sha256_path,
    git_revision as _git_revision,
)


def _write_suite_report(archive, *, argv, profile, cpu, memory_mib,
                        firmware, image, started_monotonic, status,
                        runner_exit_code, session, errors, extra=None) -> None:
    """Persist a suite-unit RunReport; best-effort (never raises)."""
    from qemutests.boot_suite import write_suite_report
    write_suite_report(
        archive,
        suite=SUITE,
        argv=argv,
        profile=profile,
        session=session,
        started_monotonic=started_monotonic,
        status=status,
        runner_exit_code=runner_exit_code,
        errors=errors,
        cpu=int(cpu),
        memory_mib=int(memory_mib or 0),
        firmware=firmware,
        image=image,
        extra=extra,
        warn_only=True,
    )


def generate_diagnostic_dtb(qemu: str, log_dir: str, cpus: int, ram_mib: int = 512,
                            gic_version: int = 2, extra_qemu_args=()) -> str:
    """Materialize a packed QEMU-generated virt DTB into the run log dir.

    Some prebuilt UEFI firmwares do not expose the device tree through the EFI
    configuration table. The kernel then cannot boot beyond `[dtb] FATAL:
    UEFI handoff has no DTB`. Passing a QEMU-emitted DTB via `-dtb` (with
    `acpi=off`) is the documented diagnostic workaround; this helper produces
    such a file on demand so the matrix harness remains runnable on those
    firmwares.

    The DTB carries the visible CPU count: with `acpi=off` the kernel reads
    `/cpus` directly from the blob, so `-smp N` only succeeds when the DTB
    was generated for the same N. Each matrix run therefore materializes its
    own DTB in a per-case log dir. The sparse QEMU dumpdtb output is repacked
    via `dtc` (its raw form is ~1 MiB of zero padding; a few KiB is what
    UEFI actually consumes).
    """
    case_dir = os.path.join(
        log_dir, f"dtb-ram-{ram_mib}-cpus-{cpus}-gicv{gic_version}")
    Path(case_dir).mkdir(parents=True, exist_ok=True)
    sparse = os.path.join(case_dir, "qemu-virt.dtb.sparse")
    packed = os.path.join(case_dir, "qemu-virt.dtb")
    completed = subprocess.run(
        [qemu, "-M", f"virt,gic-version={gic_version}", "-cpu", "cortex-a53",
         "-smp", str(cpus), "-machine", f"dumpdtb={sparse}",
         "-display", "none", "-m", str(ram_mib), *list(extra_qemu_args)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
    )
    if completed.returncode != 0 or not os.path.exists(sparse):
        raise RuntimeError(
            f"failed to generate diagnostic DTB via '{qemu} -machine dumpdtb='"
        )
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", packed, sparse],
                   check=True)
    os.unlink(sparse)
    return packed


def run_case(args: argparse.Namespace, cpus: int, iteration: int, *,
             session_factory=None, build_dir=None, profile="default") -> int:
    """Run one QEMU case through ``MachineSession`` + ``RunArchive``.

    Only the common process/output/archive code is delegated: the
    acceptance decision still comes from ``acceptance_evidence`` (suite
    owned).  When ``build_dir`` is given, each case gets its own
    ``RunArchive`` directory and a suite-unit ``result.json``.

    Returns the plan's direct-runner exit code: 0 (PASS), 1 (FAIL /
    TIMEOUT) or 2 (configuration / environment ERROR).  The archived
    ``status`` is always the same classification as the returned code.
    """
    started = time.monotonic()

    diagnostic_dtb = None
    if getattr(args, "diagnostic_dtb", None):
        diagnostic_dtb = generate_diagnostic_dtb(
            args.qemu, args.log_dir, cpus, getattr(args, "ram_mib", 512),
            getattr(args, "gic_version", 2))

    archive = None
    if build_dir and RunArchive is not None:
        archive = RunArchive.create(Path(build_dir), SUITE)
        run_dir = archive.run_dir
    else:
        run_dir = Path(args.log_dir) / f"cpus-{cpus}-run-{iteration}"
    run_dir.mkdir(parents=True, exist_ok=True)

    command = qemu_command(args, cpus, diagnostic_dtb)
    metadata_path = run_dir / "metadata.json"
    metadata = {
        "command": command, "cpus": cpus, "ram_mib": getattr(args, "ram_mib", 512),
        "run": iteration,
        "expected_no_ack_cpu": args.expect_no_ack or 0,
        "firmware": str(Path(args.firmware).resolve()),
        "firmware_sha256": file_sha256(args.firmware),
        "image": str(Path(args.image).resolve()),
        "image_sha256": file_sha256(args.image),
        "diagnostic_dtb": diagnostic_dtb,
    }
    if diagnostic_dtb:
        metadata["diagnostic_dtb_sha256"] = file_sha256(diagnostic_dtb)
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n")

    if session_factory is None and (MachineSession is None or MachineProfile is None):
        # Environment ERROR: ``MachineSession`` could not be imported.  The
        # archive directory was already created above, so write the ERROR
        # report here too — otherwise it is left orphaned without a
        # ``result.json``.
        print(json.dumps({"event": "spawn-error", "cpus": cpus,
                          "run": iteration,
                          "error": "MachineSession is unavailable"}))
        _write_suite_report(
            archive, argv=command, profile=profile, cpu=cpus,
            memory_mib=getattr(args, "ram_mib", 512), firmware=args.firmware,
            image=args.image, started_monotonic=started, status="ERROR",
            runner_exit_code=2, session=None,
            errors=["spawn error: MachineSession is unavailable"])
        return 2

    session = None
    try:
        if session_factory is not None:
            session = session_factory(argv=command, run_dir=run_dir,
                                      timeout_s=args.timeout)
        else:
            prof = MachineProfile(
                arch="aarch64",
                firmware=str(args.firmware),
                image=str(args.image),
                cpus=cpus,
                memory=getattr(args, "ram_mib", 512),
                gic_version=getattr(args, "gic_version", 2),
                qemu_bin=getattr(args, "qemu", None),
            )
            session = MachineSession(prof, run_dir=run_dir,
                                     timeout_s=args.timeout,
                                     argv_override=command)
        session.start()
        # Wait for the suite-owned acceptance evidence, then observe a
        # short window for a late kernel failure before stopping QEMU
        # (spec §5.3) — the runner owns termination, QEMU runs forever
        # under ``-no-shutdown``.
        session.wait_for(lambda text: acceptance_evidence(args, text, cpus))
        session.observe(OBSERVE_SECONDS)
        session.stop()
        session.close()
    except Exception as error:  # noqa: BLE001 — a launch/OS error is ERROR
        if session is not None:
            try:
                session.close()
            except Exception:
                pass
        print(json.dumps({"event": "spawn-error", "cpus": cpus,
                          "run": iteration, "error": str(error)}))
        _write_suite_report(
            archive, argv=command, profile=profile, cpu=cpus,
            memory_mib=getattr(args, "ram_mib", 512), firmware=args.firmware,
            image=args.image, started_monotonic=started, status="ERROR",
            runner_exit_code=2, session=session,
            errors=[f"spawn error: {error}"])
        return 2

    text = session.text
    timed_out = session.timed_out
    complete = not timed_out
    accepted = acceptance_evidence(args, text, cpus)
    result = accepted and not timed_out
    metadata.update({
        "compiled_no_ack_cpu": [int(value) for value in re.findall(
            r"^\[smp-test\] no_ack_cpu=(\d+)$", text.replace("\r", ""), re.MULTILINE)],
        "elapsed_seconds": time.monotonic() - started,
        "timeout": timed_out, "complete": complete,
        "returncode": session.returncode,
        "result": "PASS" if result else "FAIL",
    })
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n")

    errors = []
    if timed_out:
        errors.append("timeout before acceptance evidence")
    elif not accepted:
        errors.append("acceptance evidence not satisfied")
    _write_suite_report(
        archive, argv=command, profile=profile, cpu=cpus,
        memory_mib=getattr(args, "ram_mib", 512), firmware=args.firmware,
        image=args.image, started_monotonic=started,
        status="PASS" if result else "FAIL",
        runner_exit_code=0 if result else 1, session=session, errors=errors,
        extra={"timeout": timed_out, "complete": complete})

    print(json.dumps({
        "event": "case", "cpus": cpus, "run": iteration,
        "result": "PASS" if result else "FAIL",
        "timeout": timed_out, "complete": complete,
        "returncode": session.returncode,
        "stdout": str(run_dir / "stdout.log"),
        "stderr": str(run_dir / "stderr.log"),
    }))
    return 0 if result else 1


def _aggregate_exit_codes(codes: list[int]) -> int:
    """Fold per-case exit codes into the runner's own exit code.

    0 when every case passed; 2 when any case hit a configuration /
    environment ERROR; otherwise 1 (the FAIL/TIMEOUT slot)."""
    if all(code == 0 for code in codes):
        return 0
    if any(code == 2 for code in codes):
        return 2
    return 1


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--cpus", nargs="+", type=int, default=[1, 2, 4])
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--timeout", type=float, default=90)
    parser.add_argument("--ram-mib", type=int, default=512,
                        help="QEMU RAM size in MiB (default: 512)")
    parser.add_argument("--gic-version", type=int, choices=(2, 3), default=2,
                        help="QEMU virt GIC version used for the machine and "
                             "the diagnostic DTB (default: 2)")
    parser.add_argument("--firmware")
    parser.add_argument("--image")
    parser.add_argument("--qemu")
    parser.add_argument("--log-dir")
    parser.add_argument("--expect-no-ack", type=int, metavar="CPU_ID")
    parser.add_argument("--expect-selftest", action="store_true",
                        help="Require 'UEFI-A64: pmm alloc smoke OK' log line "
                             "between RAM summary and topology line")
    parser.add_argument("--expect-slab-selftest", action="store_true",
                        help="Require exactly one '[selftest] slab: 16/16 "
                             "PASS' marker from the built-in kernel selftest "
                             "suite (M2 Task 6)")
    parser.add_argument("--expect-m3-selftest", action="store_true",
                        help="Require exactly one '[selftest] m3: N/N PASS' "
                             "marker from the aarch64 M3 VMM coverage "
                             "selftest (M3.4 Task 22)")
    parser.add_argument("--expect-m3mc-selftest", action="store_true",
                        help="Require the '[selftest] m3mc' marker from the "
                             "aarch64 multi-core M3 selftest (M3.6 Task 26): "
                             "exactly one SKIP line at -smp 1, exactly one "
                             "N/N PASS marker at -smp >= 2")
    parser.add_argument("--expect-scheduler-selftest", action="store_true",
                        help="Require all 14 protocol-v1 kernel selftest cases, "
                             "including the nine ordered AArch64 scheduler late "
                             "cases, to PASS before exactly one END")
    parser.add_argument("--expect-gic", action="store_true",
                        help="Require GICv2 framework markers: driver init, "
                             "dispatch ready, save-restore probe OK, "
                             "unexpected-intid survival")
    parser.add_argument("--expect-clk", action="store_true",
                        help="Require clocksource markers: active=true, mult=..., "
                             "shift=...")
    parser.add_argument("--expect-m1", action="store_true",
                        help="Require strict M1 runtime direct-map evidence")
    parser.add_argument("--expect-shell", action="store_true",
                        help="Product-image envelope: boot checkpoints pass, "
                        "init reaches its supervision loop, shell prompt up")
    parser.add_argument("--expect-lma-base", metavar="BASE", default=None,
                        help="Positive lma-layout acceptance (LMA Task 5): "
                             "require the kernel-side layout evidence for the "
                             "configured boot block base (entry = BASE+0x80000, "
                             "context dynamically allocated outside B), the boot-map selftest, "
                             "and the existing M1/SMP evidence. Mutually "
                             "exclusive with --expect-lma-mismatch.")
    parser.add_argument("--expect-lma-mismatch", action="store_true",
                        help="Negative lma-layout acceptance: require the "
                             "dedicated 'UEFI-A64: kernel entry mismatch' "
                             "diagnostic and 'UEFI: kernel load failed' with "
                             "no kernel takeover evidence. Mutually exclusive "
                             "with --expect-lma-base.")
    parser.add_argument("--m1-variant", choices=("normal", "sparse"), default="normal",
                        help="M1 acceptance variant (default: normal)")
    parser.add_argument("--fw-cfg-test", default=None,
                        help="optional opt/os01/test fw_cfg string passed to guest")
    parser.add_argument("--diagnostic-dtb", metavar="PATH_OR_AUTO",
                        help="firmware does not expose DTB via EFI config table: "
                             "use acpi=off and a QEMU-generated DTB. Pass an explicit "
                             "PATH to a prebuilt DTB or 'auto' to materialize one "
                             "into the run log dir. One --cpus value matching the DTB.")
    parser.add_argument("--build-dir", default=None,
                        help="build dir for the per-case run archive "
                             "(build/<profile>/logs/tests/<suite>/...), "
                             "supplied by Make")
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE",
                                                             "default"),
                        help="profile name recorded in the report")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("aarch64_uefi_smp: self-test passed")
        return 0
    if not all((args.firmware, args.image, args.qemu, args.log_dir)):
        parser.error("--firmware, --image, --qemu, and --log-dir are required outside --self-test")
    if any(cpus < 1 for cpus in args.cpus) or args.repeat < 1 or args.timeout <= 0 or args.ram_mib < 1:
        parser.error("--cpus, --repeat, and --ram-mib must be positive; --timeout must be greater than zero")
    if args.expect_no_ack is not None and (args.cpus != [2] or args.repeat != 1 or args.expect_no_ack != 1):
        parser.error("--expect-no-ack only accepts CPU_ID=1 with --cpus 2 --repeat 1")
    if args.expect_lma_base is not None and args.expect_lma_mismatch:
        parser.error("--expect-lma-base and --expect-lma-mismatch are mutually exclusive")
    if args.expect_lma_base is not None:
        try:
            args.expect_lma_base = int(str(args.expect_lma_base), 0)
        except ValueError:
            parser.error("--expect-lma-base must be a decimal or 0x hex integer")
        if args.expect_lma_base < 0 or args.expect_lma_base % 0x200000 != 0:
            parser.error("--expect-lma-base must be a non-negative 2 MiB aligned base")
    if args.expect_lma_mismatch and args.expect_no_ack is not None:
        parser.error("--expect-lma-mismatch cannot be combined with --expect-no-ack")
    if args.diagnostic_dtb and args.diagnostic_dtb != "auto" and len(args.cpus) != 1:
        parser.error("--diagnostic-dtb requires one --cpus value matching the DTB")
    Path(args.log_dir).mkdir(parents=True, exist_ok=True)
    outcomes = [run_case(args, cpus, iteration,
                         build_dir=args.build_dir, profile=args.profile)
                for cpus in args.cpus for iteration in range(1, args.repeat + 1)]
    return _aggregate_exit_codes(outcomes)


if __name__ == "__main__":
    sys.exit(main())
