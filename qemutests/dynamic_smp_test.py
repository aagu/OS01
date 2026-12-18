"""x86_64 dynamic-SMP (P4 Task 12) QEMU acceptance.

``SUITE=dynamic-smp`` boots the KERNEL_SELFTEST variant (so the guest
publishes the protocol-v1 ``[TEST]`` trace) and runs it with the
``QEMU_SMP_MATRIX`` CPU counts.  This module owns the suite's semantic
gate:

  * ``[boot-1] complete discovered=<N> ready=<N>`` — the unified SMP
    orchestrator confirmed the COMPLETE admitted topology, including the
    last CPU (bit N-1; for N > 64 this is the P4 high-bit case);
  * a well-formed, fully-passing protocol-v1 kernel-selftest trace
    (``qemutests.check_kernel_selftest.v1_failures``);
  * for CPU counts above the historical 8-core gate, the explicit
    last-CPU evidence rows required by spec §4.1: the resched SGI handler
    executing on CPU N-1, the TLB shootdown target ACK advancing, and the
    full ``/proc/stat`` snapshot ending at ``cpuN-1:``;
  * no panic in the post-completion observation window.

The user-task row (spec §4.1 item 5) lives on the product-image suite
``dynamic-smp-product`` (``qemutests/run_test.py``), because the
KERNEL_SELFTEST variant compiles with OS01_HAS_USERSPACE=0.
"""

from __future__ import annotations

import re

from qemutests.check_kernel_selftest import v1_failures


def parse_dynamic_smp_rows(text: str, cpus: int) -> tuple[bool, list[str]]:
    """Validate the spec §4.1 rows 1-3 for ``cpus`` (>8 only).

    Returns ``(ok, errors)``.  The rows are emitted by the guest late
    case ``dynamic_smp_last_cpu``; each must appear exactly once with the
    LAST admitted CPU (``cpus - 1``) as its target.  At ``cpus <= 8`` the
    case is not registered and the rows are not required.
    """
    text = text.replace("\r", "")
    errors: list[str] = []
    if cpus <= 8:
        return True, errors

    last = cpus - 1
    expected_bit64 = 1 if cpus > 64 else 0

    handshake = re.findall(
        rf"^\[dynamic-smp\] handshake cpus={cpus} last={last} "
        rf"bit_last=1 bit64={expected_bit64}$", text, re.MULTILINE)
    if len(handshake) != 1:
        errors.append(
            f"expected exactly one handshake row (cpus={cpus} last={last} "
            f"bit_last=1 bit64={expected_bit64}), found {len(handshake)}")

    resched = re.findall(
        r"^\[dynamic-smp\] resched cpus=(\d+) target=(\d+) handler=1 "
        r"task_cpu=(\d+)$", text, re.MULTILINE)
    if len(resched) != 1:
        errors.append(
            f"expected exactly one last-CPU resched row, found {len(resched)}")
    elif tuple(int(v) for v in resched[0]) != (cpus, last, last):
        errors.append(
            f"resched row {resched[0]} != cpus={cpus} target={last} "
            f"task_cpu={last}")

    tlb = re.findall(
        r"^\[dynamic-smp\] tlb cpus=(\d+) target=(\d+) selected=1 "
        r"advanced=(\d+) returned=1$", text, re.MULTILINE)
    if len(tlb) != 1:
        errors.append(
            f"expected exactly one last-CPU TLB row, found {len(tlb)}")
    else:
        c, target, advanced = (int(v) for v in tlb[0])
        if c != cpus or target != last:
            errors.append(
                f"tlb row cpus/target {c}/{target} != {cpus}/{last}")
        if advanced < 1:
            errors.append("tlb row reports no ACK generation advancement")

    procstat = re.findall(
        r"^\[dynamic-smp\] procstat cpus=(\d+) last=(\d+) lines=(\d+) "
        r"last_line=cpu(\d+):$", text, re.MULTILINE)
    if len(procstat) != 1:
        errors.append(
            f"expected exactly one /proc/stat row, found {len(procstat)}")
    else:
        c, l, lines, last_line = (int(v) for v in procstat[0])
        if (c, l, lines, last_line) != (cpus, last, cpus, last):
            errors.append(
                f"/proc/stat row {procstat[0]} != cpus={cpus} last={last} "
                f"lines={cpus} last_line={last}")

    return not errors, errors


def parse_user_task_evidence(text: str, cpus: int) -> tuple[bool, list[str]]:
    """Validate the spec §4.1 item 5 product-image user-task row.

    Requires the bounded-batch summary and at least one child user task
    whose own ``/proc/self/status`` CPU field is the LAST admitted CPU and
    which performed a real user-memory access plus an mmap/mprotect/
    munmap address-space modification.  Startup-only / shell-prompt-only
    output cannot satisfy this.
    """
    text = text.replace("\r", "")
    errors: list[str] = []
    last = max(0, cpus - 1)

    procstat = re.findall(
        r"^\[dynamic-smp\] user-procstat cpus=(\d+) last=(\d+) "
        r"last_line=cpu(\d+): result=PASS$", text, re.MULTILINE)
    if len(procstat) != 1:
        errors.append(
            "expected exactly one user-procstat row, "
            f"found {len(procstat)}")
    elif tuple(int(v) for v in procstat[0]) != (cpus, last, last):
        errors.append(
            f"user-procstat row {procstat[0]} != cpus={cpus} last={last}")

    tasks = re.findall(
        r"^\[dynamic-smp\] user-task cpus=(\d+) last=(\d+) status_cpu=(\d+) "
        r"mem_read=1 mem_write=1 mmap=1 mprotect=1 munmap=1 result=PASS$",
        text, re.MULTILINE)
    matched = [t for t in tasks
               if tuple(int(v) for v in t) == (cpus, last, last)]
    if not matched:
        errors.append(
            f"expected one user-task row on the last CPU (cpus={cpus} "
            f"last={last}), found {len(tasks)} task row(s)")

    summary = re.findall(
        r"^\[dynamic-smp\] user-task-summary cpus=(\d+) last=(\d+) "
        r"batch=(\d+) hits=(\d+) failed=(\d+) result=PASS$",
        text, re.MULTILINE)
    if len(summary) != 1:
        errors.append(
            f"expected exactly one user-task-summary row, found {len(summary)}")
    else:
        c, l, batch, hits, failed = (int(v) for v in summary[0])
        if c != cpus or l != last:
            errors.append(
                f"user-task-summary cpus/last {c}/{l} != {cpus}/{last}")
        if batch < 1:
            errors.append("user-task-summary reports an empty batch")
        if hits < 1:
            errors.append("user-task-summary reports no last-CPU hit")
        if failed != 0:
            errors.append(
                f"user-task-summary reports {failed} failing child task(s)")

    return not errors, errors


def test_dynamic_smp(tester) -> bool:
    cpus = max(1, int(getattr(tester, "_effective_smp", "1") or 1))
    tester.start_qemu()
    boot = tester.read_until(
        re.compile(rf"\[boot-1\] complete discovered={cpus} ready={cpus}"),
        timeout=tester.timeout,
    )
    if not boot:
        print(f"FAIL: SMP did not confirm the complete {cpus}-CPU topology")
        return False

    end = tester.read_until(
        re.compile(r"\[TEST\] END suite=kernel-selftest"), timeout=tester.timeout
    )
    if not end:
        print("FAIL: kernel-selftest protocol did not complete")
        return False

    # read_until() returns a Match for a compiled pattern; the protocol
    # parser needs the accumulated serial transcript itself.
    text = tester._read_available().decode("utf-8", errors="replace")
    errors = v1_failures(text)
    if errors:
        for error in errors:
            print(f"FAIL: kernel-selftest: {error}")
        return False

    rows_ok, row_errors = parse_dynamic_smp_rows(text, cpus)
    if not rows_ok:
        for error in row_errors:
            print(f"FAIL: dynamic-smp evidence: {error}")
        return False

    from qemutests.harness.observe import panic_window
    if panic_window(tester.process, 1.0):
        print("FAIL: kernel panic in 1-second observation window")
        return False

    print(f"PASS: dynamic-smp cpus={cpus} complete kselftest trace")
    return True
