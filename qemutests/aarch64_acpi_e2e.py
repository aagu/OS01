#!/usr/bin/env python3
# @os01-test
# id: aarch64-acpi-e2e
# layer: qemu_e2e
# subsystem: drivers
# timing: strict
# tier: nightly
# scenarios: acpi.aarch64.e2e
"""End-to-end QEMU aarch64 virt,acpi=on SMP=2 verification for OS01 uACPI 7.0.0 (AML-3).

Boots an OS01 aarch64 UEFI disk image on QEMU ``-M virt,acpi=on,gic-version=3``
with 2 vCPUs and 64 MiB padded AAVMF/QEMU_EFI.fd via ``MachineSession``, and verifies:
  1. UEFI ``acpi_early.c`` packs FACP + DSDT + SSDTs (``aml=1``).
  2. Kernel initializes uACPI 7.0.0 in ``HW_REDUCED_ACPI`` mode without
     synchronous exceptions, lockdep violations, or kernel panics.
  3. ACPI ``_PRT`` PCIe routing and ``_CRS`` resource summaries are logged.
  4. ``/proc/cpufreq`` is readable at the shell prompt, reports
     ``Version: 1`` with ``state=unsupported reason=backend_unavailable``
     (fail-closed on QEMU virt), and ``ls -l`` size >= bytes read.
  5. Optional ``--poweroff`` check sends ``poweroff`` over serial once the
     shell prompt is ready and asserts clean PSCI SYSTEM_OFF VM exit.
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.boot_suite import write_suite_report
from qemutests.harness.result import RunArchive
from qemutests.procfs_cpufreq import (
    END_MARKER as CPUFREQ_END_MARKER,
    SHELL_DUMP_CMD as CPUFREQ_DUMP_CMD,
    validate_cpufreq_dump,
)

SUITE = "aarch64-acpi-e2e"

REQUIRED_MARKERS = (
    "aml=1",
    "acpi: uACPI HW_REDUCED_ACPI namespace initialized",
    "acpi: _PRT summary routed=",
    "acpi: _CRS summary devices=",
)

SHELL_READY_MARKERS = (
    "Enter 'help' for a list of built-in commands.",
    "\n# ",
)

FATAL_MARKERS = (
    "Kernel panic",
    "PANIC",
    "[lockdep] VIOLATION",
    "[kernel panic] ",
    "Assertion failed",
    "unhandled exception",
    "Synchronous Exception",
    "ESR_EL1=",
    "acpi: uacpi_initialize failed",
    "acpi: uacpi_namespace_load failed",
)


def default_firmware_path() -> str:
    for candidate in (
        "build/aarch64-clang/firmware/QEMU_EFI.fd",
        "/usr/share/qemu-efi-aarch64/QEMU_EFI.fd",
        "/usr/share/AAVMF/AAVMF_CODE.fd",
    ):
        if Path(candidate).is_file():
            return candidate
    return "build/aarch64-clang/firmware/QEMU_EFI.fd"


def ensure_padded_pflash(fw_path: str, tmpdir: str) -> str:
    p = Path(fw_path)
    if p.is_file() and p.stat().st_size == 64 * 1024 * 1024:
        return fw_path
    padded = Path(tmpdir) / "QEMU_EFI_64m.fd"
    shutil.copyfile(p, padded)
    with open(padded, "r+b") as f:
        f.truncate(64 * 1024 * 1024)
    return str(padded)


def check_transcript(text: str) -> list[str]:
    norm = text.replace("\r", "")
    errors: list[str] = []
    for bad in FATAL_MARKERS:
        if bad in norm:
            errors.append(f"fatal marker detected: {bad!r}")
    for marker in REQUIRED_MARKERS:
        if marker not in norm:
            errors.append(f"missing required marker: {marker!r}")
    return errors


def _build_profile(args: argparse.Namespace, fw_path: str) -> MachineProfile:
    return MachineProfile(
        arch="aarch64",
        machine=f"virt,acpi=on,gic-version={args.gic_version}",
        firmware=fw_path,
        image=args.image,
        cpus=args.smp,
        memory=str(args.memory),
        snapshot=True,
        serial_stdin=True,
        no_shutdown=False,
        modern_virtio_mmio=True,
        pci_rng=False,
        gic_version=int(args.gic_version),
        qemu_bin=args.qemu,
    )


def run_e2e(args: argparse.Namespace) -> int:
    build_dir = getattr(args, "build_dir", None) or os.environ.get("OS01_BUILD_DIR")
    profile_name = getattr(args, "profile", None) or os.environ.get("PROFILE") or "aarch64-clang"
    archive = RunArchive.create(build_dir, SUITE) if build_dir else None
    run_dir = archive.run_dir if archive is not None else None

    started = time.monotonic()
    poweroff_sent = False
    cpufreq_sent = False
    cpufreq_done = False
    boot_ok = False
    rc = 1
    status = "FAIL"
    errors: list[str] = []

    with tempfile.TemporaryDirectory(prefix="os01-a64-acpi-") as tmpdir:
        fw_path = ensure_padded_pflash(args.firmware, tmpdir)
        profile = _build_profile(args, fw_path)
        session = MachineSession(profile, run_dir=run_dir, timeout_s=float(args.timeout))
        print(f"[aarch64-acpi-e2e] launching: {' '.join(session.build_command())}")

        try:
            session.start()
            deadline = time.monotonic() + float(args.timeout)
            while time.monotonic() < deadline:
                text = session.text.replace("\r", "")
                if any(bad in text for bad in FATAL_MARKERS):
                    break
                if all(m in text for m in REQUIRED_MARKERS):
                    boot_ok = True
                    if not cpufreq_sent and any(m in text for m in SHELL_READY_MARKERS):
                        session.send((CPUFREQ_DUMP_CMD + "\n").encode("utf-8"))
                        cpufreq_sent = True
                    if CPUFREQ_END_MARKER in text:
                        cpufreq_done = True
                    if cpufreq_done:
                        if not args.poweroff:
                            break
                        if not poweroff_sent and any(m in text for m in SHELL_READY_MARKERS):
                            session.send(b"poweroff\n")
                            poweroff_sent = True
                if session.proc is not None and session.proc.poll() is not None:
                    session.returncode = session.proc.returncode
                    break
                time.sleep(0.1)

            if poweroff_sent and session.returncode is None:
                rem = max(0.5, deadline - time.monotonic())
                session.wait_exit(timeout=min(10.0, rem))

            text = session.text
            if args.log_file:
                out_path = Path(args.log_file)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(text, encoding="utf-8")

            errors = check_transcript(text)
            if not cpufreq_sent:
                errors.append("shell prompt never appeared for /proc/cpufreq check")
            elif not cpufreq_done:
                errors.append("/proc/cpufreq snapshot not captured before timeout")
            errors.extend(validate_cpufreq_dump(
                text,
                expected_state="unsupported",
                expected_reason="backend_unavailable",
                expected_source="none",
                expected_cpc_space="none",
            ))
            if args.poweroff:
                if not poweroff_sent:
                    errors.append("shell prompt never appeared for poweroff check")
                elif session.returncode != 0:
                    errors.append(f"poweroff exited with code {session.returncode} (expected 0)")

            if errors or not boot_ok:
                status = "TIMEOUT" if (not boot_ok and time.monotonic() >= deadline) else "FAIL"
                rc = 1
                for err in errors:
                    print(f"[aarch64-acpi-e2e] FAIL: {err}", file=sys.stderr)
                tail = "\n".join(text.replace("\r", "").splitlines()[-40:])
                print(f"[aarch64-acpi-e2e] serial tail:\n{tail}", file=sys.stderr)
            else:
                status = "PASS"
                rc = 0
                print("[aarch64-acpi-e2e] PASS: UEFI aml=1, HW_REDUCED_ACPI namespace, "
                      "_PRT/_CRS, and /proc/cpufreq verified")
            return rc
        finally:
            session.stop()
            if archive is not None:
                write_suite_report(
                    archive,
                    suite=SUITE,
                    argv=session.argv or sys.argv,
                    profile=profile_name,
                    session=session,
                    started_monotonic=started,
                    status=status,
                    runner_exit_code=rc,
                    cpu=int(args.smp),
                    memory_mib=int(args.memory),
                    firmware=fw_path,
                    image=args.image,
                    errors=list(errors),
                proto_version=2,
                )
            session.close()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--qemu", default=shutil.which("qemu-system-aarch64") or "qemu-system-aarch64")
    ap.add_argument("--firmware", default=default_firmware_path())
    ap.add_argument("--image", default="build/aarch64-clang/image/disk.img")
    ap.add_argument("--gic-version", default="3")
    ap.add_argument("--smp", type=int, default=2)
    ap.add_argument("--memory", type=int, default=512)
    ap.add_argument("--timeout", type=int, default=60)
    ap.add_argument("--poweroff", action="store_true",
                    help="Also send 'poweroff' at the shell prompt and verify clean VM exit")
    ap.add_argument("--log-file", default="")
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--profile", default="aarch64-clang")
    args = ap.parse_args(argv)

    if not Path(args.firmware).is_file():
        print(f"[aarch64-acpi-e2e] FAIL: firmware not found: {args.firmware}", file=sys.stderr)
        return 2
    if not Path(args.image).is_file():
        print(f"[aarch64-acpi-e2e] FAIL: disk image not found: {args.image}", file=sys.stderr)
        return 2

    return run_e2e(args)


if __name__ == "__main__":
    raise SystemExit(main())
