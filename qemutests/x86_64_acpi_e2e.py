#!/usr/bin/env python3
# @os01-test
# id: x86_64-acpi-e2e
# layer: qemu_e2e
# subsystem: drivers
# timing: strict
# tier: nightly
# scenarios: acpi.x86_64.e2e
"""End-to-end QEMU x86_64 q35 SMP=2 verification for OS01 uACPI 7.0.0 (AML-2..4).

Boots an OS01 x86_64 UEFI disk image on QEMU ``q35`` with 2 vCPUs and OVMF,
and verifies:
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
import json
import os
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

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


def build_qemu_cmd(args: argparse.Namespace, qmp_sock: Path | None = None) -> list[str]:
    cmd = [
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
    if qmp_sock is not None:
        cmd.extend(["-qmp", f"unix:{qmp_sock},server,nowait"])
    return cmd


def _qmp_read_reply(reader) -> dict:
    """Read QMP JSON lines, skipping asynchronous event notifications."""
    for _ in range(32):
        line = reader.readline()
        if not line:
            raise RuntimeError("QMP closed before command reply")
        msg = json.loads(line)
        if "return" in msg or "error" in msg:
            return msg
    raise RuntimeError("QMP did not return a command reply")


def send_qmp_system_powerdown(qmp_sock: Path, timeout: float = 5.0) -> None:
    """Connect to QEMU QMP Unix socket and trigger ACPI power button SCI."""
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(timeout)
    try:
        sock.connect(str(qmp_sock))
        reader = sock.makefile("r", encoding="utf-8", errors="replace")

        # 1. Read QMP greeting banner
        greeting = reader.readline()
        if not greeting:
            raise RuntimeError("QMP closed before greeting")

        # 2. Negotiate capabilities
        sock.sendall((json.dumps({"execute": "qmp_capabilities"}) + "\n").encode("utf-8"))
        cap_resp = _qmp_read_reply(reader)
        if "return" not in cap_resp:
            raise RuntimeError(f"QMP qmp_capabilities failed: {cap_resp!r}")

        # 3. Inject ACPI power button event
        sock.sendall((json.dumps({"execute": "system_powerdown"}) + "\n").encode("utf-8"))
        pd_resp = _qmp_read_reply(reader)
        if "return" not in pd_resp:
            raise RuntimeError(f"QMP system_powerdown failed: {pd_resp!r}")
    finally:
        sock.close()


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


def run_e2e(args: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory(prefix="os01-acpi-qmp-") as tmpdir:
        qmp_sock = Path(tmpdir) / "qmp.sock" if args.test_power_button else None
        cmd = build_qemu_cmd(args, qmp_sock=qmp_sock)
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
        qmp_powerdown_sent = False
        qmp_error: str | None = None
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
                            if not args.poweroff and not args.test_power_button:
                                break
                            shell_ready = any(m in text for m in SHELL_READY_MARKERS)
                            if args.poweroff and shell_ready and not poweroff_sent and proc.stdin is not None:
                                try:
                                    proc.stdin.write(b"poweroff\n")
                                    proc.stdin.flush()
                                    poweroff_sent = True
                                except OSError:
                                    pass
                            if args.test_power_button and shell_ready and not qmp_powerdown_sent and qmp_sock is not None:
                                try:
                                    send_qmp_system_powerdown(qmp_sock)
                                    qmp_powerdown_sent = True
                                except Exception as exc:  # noqa: BLE001
                                    qmp_error = f"QMP system_powerdown error: {exc}"
                                    break
                if proc.poll() is not None:
                    # Drain any remaining bytes from stdout before exiting loop.
                    while True:
                        try:
                            tail = os.read(fd, 4096)
                        except BlockingIOError:
                            break
                        if not tail:
                            break
                        buf.extend(tail)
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

    errors = check_transcript(transcript, test_power_button=args.test_power_button)
    if qmp_error:
        errors.append(qmp_error)
    if args.test_power_button and boot_ok and not qmp_powerdown_sent and not qmp_error:
        errors.append("shell never reached ready prompt to send QMP system_powerdown")
    if (args.poweroff or args.test_power_button) and boot_ok and proc.returncode != 0:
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
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--poweroff", action="store_true", help="Also verify clean _S5 poweroff via serial")
    mode.add_argument(
        "--test-power-button",
        action="store_true",
        help="Inject ACPI power button SCI via QMP system_powerdown and verify deferred _S5 exit",
    )
    parser.add_argument("--log-file", default="")
    args = parser.parse_args(argv)

    for label, path in (("firmware", args.firmware), ("image", args.image)):
        if not Path(path).is_file():
            print(f"ERROR: {label} not found: {path}", file=sys.stderr)
            return 2

    return run_e2e(args)


if __name__ == "__main__":
    raise SystemExit(main())
