#!/usr/bin/env python3
# @os01-test
# id: x86_64-acpi-e2e
# layer: qemu_e2e
# subsystem: drivers
# timing: strict
# tier: nightly
# scenarios: acpi.x86_64.e2e
"""End-to-end QEMU x86_64 q35 SMP=2 verification for OS01 uACPI 7.0.0 (AML-2).

Boots an OS01 x86_64 UEFI disk image on QEMU ``q35`` with 2 vCPUs and OVMF,
and verifies:
  1. Full uACPI 7.0.0 namespace load & initialization completes without lockdep
     or kernel panic diagnostics.
  2. ACPI ``_PRT`` routing summary is logged by ``acpi_core.c``.
  3. Optional ``--poweroff`` check sends ``poweroff`` over serial once the
     shell prompt is ready and asserts clean ACPI ``_S5`` VM exit (exit code 0).
"""

from __future__ import annotations

import argparse
import os
import select
import shutil
import subprocess
import sys
import time
from pathlib import Path

REQUIRED_MARKERS = (
    "acpi: uACPI namespace initialized",
    "acpi: _PRT summary routed=",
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


def build_qemu_cmd(args: argparse.Namespace) -> list[str]:
    return [
        args.qemu,
        "-M", "q35",
        "-smp", str(args.smp),
        "-m", str(args.memory),
        "-display", "none",
        "-serial", "stdio",
        "-monitor", "none",
        "-no-reboot",
        "-snapshot",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}",
        "-drive", f"file={args.image},format=raw,if=none,id=disk",
        "-device", "ahci,id=ahci",
        "-device", "ide-hd,drive=disk,bus=ahci.0",
        "-object", "rng-random,filename=/dev/urandom,id=rng0",
        "-device", "virtio-rng-pci,rng=rng0",
    ]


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


def run_e2e(args: argparse.Namespace) -> int:
    cmd = build_qemu_cmd(args)
    print(f"[x86_64-acpi-e2e] launching: {' '.join(cmd)}")

    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    assert proc.stdout is not None
    fd = proc.stdout.fileno()
    os.set_blocking(fd, False)

    buf = bytearray()
    deadline = time.monotonic() + float(args.timeout)
    poweroff_sent = False
    boot_ok = False

    try:
        while time.monotonic() < deadline:
            rlist, _, _ = select.select([fd], [], [], 0.25)
            if rlist:
                try:
                    chunk = os.read(fd, 4096)
                except BlockingIOError:
                    chunk = b""
                if chunk:
                    buf.extend(chunk)
                    text = buf.decode("utf-8", errors="replace").replace("\r", "")
                    if all(m in text for m in REQUIRED_MARKERS):
                        boot_ok = True
                        if not args.poweroff:
                            break
                        shell_ready = any(m in text for m in SHELL_READY_MARKERS)
                        if shell_ready and not poweroff_sent and proc.stdin is not None:
                            try:
                                proc.stdin.write(b"poweroff\n")
                                proc.stdin.flush()
                                poweroff_sent = True
                            except OSError:
                                pass
            if proc.poll() is not None:
                break
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()

    transcript = buf.decode("utf-8", errors="replace")
    if args.log_file:
        out_path = Path(args.log_file)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(transcript, encoding="utf-8")

    errors = check_transcript(transcript)
    if args.poweroff and boot_ok and proc.returncode != 0:
        errors.append(f"expected clean _S5 exit code 0, got {proc.returncode}")

    if errors:
        print("[x86_64-acpi-e2e] FAIL:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print("[x86_64-acpi-e2e] PASS")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OS01 x86_64 q35 uACPI 7.0.0 E2E test")
    parser.add_argument("--qemu", default=shutil.which("qemu-system-x86_64") or "qemu-system-x86_64")
    parser.add_argument("--firmware", default=default_ovmf_path())
    parser.add_argument("--image", required=True)
    parser.add_argument("--smp", type=int, default=2)
    parser.add_argument("--memory", type=int, default=512)
    parser.add_argument("--timeout", type=float, default=60.0)
    parser.add_argument("--poweroff", action="store_true", help="Also verify clean _S5 poweroff")
    parser.add_argument("--log-file", default="")
    args = parser.parse_args(argv)

    for label, path in (("firmware", args.firmware), ("image", args.image)):
        if not Path(path).is_file():
            print(f"ERROR: {label} not found: {path}", file=sys.stderr)
            return 2

    return run_e2e(args)


if __name__ == "__main__":
    raise SystemExit(main())
