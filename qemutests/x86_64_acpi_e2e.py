#!/usr/bin/env python3
# @os01-test
# id: x86_64-acpi-e2e
# layer: qemu_e2e
# subsystem: drivers
# timing: strict
# tier: nightly
# scenarios: acpi.x86_64.e2e
"""End-to-end QEMU x86_64 q35 SMP=2 verification for OS01 uACPI 7.0.0 (AML-2..4).

Boots an OS01 x86_64 UEFI disk image on QEMU ``q35`` with 2 vCPUs and OVMF
via ``MachineSession``, and verifies:
  1. Full uACPI 7.0.0 namespace load & initialization completes without lockdep
     or kernel panic diagnostics.
  2. ACPI ``_PRT`` routing summary, shared SCI power button fixed event
     registration, and GPE finalization are logged.
  3. Optional ``--poweroff`` check sends ``poweroff`` over serial once the
     shell prompt is ready and asserts clean ACPI ``_S5`` VM exit (exit code 0).
  4. Optional ``--test-power-button`` check injects an ACPI power button SCI
     via QMP ``system_powerdown`` and asserts deferred ``_S5`` shutdown and
     clean VM exit (exit code 0).
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.boot_suite import write_suite_report
from qemutests.harness.result import RunArchive

SUITE = "x86_64-acpi-e2e"

REQUIRED_MARKERS = (
    "acpi: uACPI namespace initialized",
    "acpi: _PRT summary routed=",
    "acpi: power button fixed event installed",
    "acpi: GPE initialization finalized",
)

POWER_BUTTON_EVENT_MARKERS = (
    "acpi: power button event -> S5 poweroff",
    "acpi: entering S5 sleep state via uACPI",
)

SHELL_READY_MARKERS = (
    "Enter 'help' for a list of built-in commands.",
    "\n# ",
)

FATAL_MARKERS = (
    "Kernel panic",
    "PANIC",
    "LOCKDEP VIOLATION",
    "Assertion failed",
    "unhandled exception",
    "acpi: uacpi_initialize failed",
    "acpi: uacpi_namespace_load failed",
)


def default_ovmf_path() -> str:
    for candidate in (
        "/usr/share/OVMF/OVMF_CODE.fd",
        "/usr/share/OVMF/OVMF_CODE_4M.fd",
        "/usr/share/ovmf/OVMF.fd",
    ):
        if Path(candidate).is_file():
            return candidate
    return "/usr/share/OVMF/OVMF_CODE.fd"


def check_transcript(text: str, *, test_power_button: bool = False) -> list[str]:
    norm = text.replace("\r", "")
    errors: list[str] = []
    for bad in FATAL_MARKERS:
        if bad in norm:
            errors.append(f"fatal marker detected: {bad!r}")
    for marker in REQUIRED_MARKERS:
        if marker not in norm:
            errors.append(f"missing required marker: {marker!r}")
    if test_power_button:
        for marker in POWER_BUTTON_EVENT_MARKERS:
            if marker not in norm:
                errors.append(f"missing power-button marker: {marker!r}")
    return errors


def _build_profile(args: argparse.Namespace) -> MachineProfile:
    return MachineProfile(
        arch="x86_64",
        machine="q35",
        firmware=args.firmware,
        image=args.image,
        cpus=args.smp,
        memory=str(args.memory),
        snapshot=True,
        serial_stdin=True,
        no_shutdown=False,
        qemu_bin=args.qemu,
    )


def run_e2e(args: argparse.Namespace) -> int:
    build_dir = getattr(args, "build_dir", None) or os.environ.get("OS01_BUILD_DIR")
    profile_name = getattr(args, "profile", None) or os.environ.get("PROFILE") or "x86_64-clang"
    archive = RunArchive.create(build_dir, SUITE) if build_dir else None
    run_dir = archive.run_dir if archive is not None else None

    started = time.monotonic()
    profile = _build_profile(args)
    session = MachineSession(profile, run_dir=run_dir, timeout_s=float(args.timeout))
    print(f"[x86_64-acpi-e2e] launching: {' '.join(session.build_command())}")

    poweroff_sent = False
    qmp_powerdown_sent = False
    qmp_error: str | None = None
    boot_ok = False
    rc = 1
    status = "FAIL"
    errors: list[str] = []

    try:
        session.start()
        deadline = time.monotonic() + float(args.timeout)
        while time.monotonic() < deadline:
            text = session.text.replace("\r", "")
            if any(bad in text for bad in FATAL_MARKERS):
                break
            if all(m in text for m in REQUIRED_MARKERS):
                boot_ok = True
                if not args.poweroff and not args.test_power_button:
                    break
                shell_ready = any(m in text for m in SHELL_READY_MARKERS)
                if args.poweroff and shell_ready and not poweroff_sent:
                    session.send(b"poweroff\n")
                    poweroff_sent = True
                if args.test_power_button and shell_ready and not qmp_powerdown_sent:
                    if session.qmp is None:
                        qmp_error = "QMP socket not connected for system_powerdown"
                        break
                    try:
                        session.qmp.execute("system_powerdown")
                        qmp_powerdown_sent = True
                    except Exception as exc:  # noqa: BLE001
                        qmp_error = f"QMP system_powerdown error: {exc}"
                        break
            if session.proc is not None and session.proc.poll() is not None:
                session.returncode = session.proc.returncode
                break
            time.sleep(0.1)

        if (poweroff_sent or qmp_powerdown_sent) and session.returncode is None:
            rem = max(0.5, deadline - time.monotonic())
            session.wait_exit(timeout=min(10.0, rem))

        transcript = session.text
        if args.log_file:
            out_path = Path(args.log_file)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(transcript, encoding="utf-8")

        errors = check_transcript(transcript, test_power_button=args.test_power_button)
        if qmp_error:
            errors.append(qmp_error)
        if args.test_power_button and boot_ok and not qmp_powerdown_sent and not qmp_error:
            errors.append("shell never reached ready prompt to send QMP system_powerdown")
        if (args.poweroff or args.test_power_button) and boot_ok and session.returncode != 0:
            errors.append(f"expected clean _S5 exit code 0, got {session.returncode}")

        if errors:
            status = "TIMEOUT" if (not boot_ok and time.monotonic() >= deadline) else "FAIL"
            rc = 1
            print("[x86_64-acpi-e2e] FAIL:", file=sys.stderr)
            for err in errors:
                print(f"  - {err}", file=sys.stderr)
        else:
            status = "PASS"
            rc = 0
            print("[x86_64-acpi-e2e] PASS")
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
                firmware=args.firmware,
                image=args.image,
                errors=list(errors),
                proto_version=2,
            )
        session.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OS01 x86_64 q35 uACPI 7.0.0 E2E test")
    parser.add_argument("--qemu", default=shutil.which("qemu-system-x86_64") or "qemu-system-x86_64")
    parser.add_argument("--firmware", default=default_ovmf_path())
    parser.add_argument("--image", required=True)
    parser.add_argument("--smp", type=int, default=2)
    parser.add_argument("--memory", type=int, default=512)
    parser.add_argument("--timeout", type=float, default=60.0)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--poweroff", action="store_true", help="Also verify clean _S5 poweroff via serial")
    mode.add_argument(
        "--test-power-button",
        action="store_true",
        help="Inject ACPI power button SCI via QMP system_powerdown and verify deferred _S5 exit",
    )
    parser.add_argument("--log-file", default="")
    parser.add_argument("--build-dir", default=None)
    parser.add_argument("--profile", default="x86_64-clang")
    args = parser.parse_args(argv)

    for label, path in (("firmware", args.firmware), ("image", args.image)):
        if not Path(path).is_file():
            print(f"ERROR: {label} not found: {path}", file=sys.stderr)
            return 2

    return run_e2e(args)


if __name__ == "__main__":
    raise SystemExit(main())
