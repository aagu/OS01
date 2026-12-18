#!/usr/bin/env python3
"""Dual-architecture QEMU E2E runner for OS01 PCI MSI / MSI-X selftest.

Boots OS01 built with ``OS01_PCI_MSI_SELFTEST=1`` under QEMU with an attached
``qemu-xhci`` PCIe controller (which exposes both MSI-X and MSI capabilities)
and validates the in-kernel selftest markers over serial:

  - ``[PCI-MSI-TEST] MSIX_DELIVERY PASS``
  - ``[PCI-MSI-TEST] MSIX_MASK PASS``
  - ``[PCI-MSI-TEST] MSI_DELIVERY PASS``
  - ``[PCI-MSI-TEST] ALL PASS``

Supported architectures:
  - ``x86_64``:  ``qemu-system-x86_64 -M q35`` (LAPIC MSI/MSI-X)
  - ``aarch64``: ``qemu-system-aarch64 -M virt,gic-version=2`` (GICv2m MSI/MSI-X)
"""

from __future__ import annotations

import argparse
import os
import select
import subprocess
import sys
import time
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.harness.proto_v2 import TestChanReader  # noqa: E402

REQUIRED_MARKERS = (
    "[PCI-MSI-TEST] MSIX_DELIVERY PASS",
    "[PCI-MSI-TEST] MSIX_MASK PASS",
    "[PCI-MSI-TEST] MSI_DELIVERY PASS",
    "[PCI-MSI-TEST] ALL PASS",
)

FATAL_MARKERS = (
    "[PCI-MSI-TEST] FAIL",
    "PANIC",
    "FATAL",
    "UNHANDLED",
    "DOUBLE FAULT",
    "PAGE FAULT",
    "GENERAL PROTECTION",
    "vmm_gate_violation",
)


def build_qemu_cmd(args: argparse.Namespace, *, testchan_log: str | None = None,
                   pvpanic: bool = False) -> list[str]:
    if args.arch == "x86_64":
        cmd = [
            args.qemu,
            "-M", "q35",
            "-smp", str(args.smp),
            "-m", str(args.memory),
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}",
            "-drive", f"if=none,file={args.image},format=raw,id=disk",
            "-device", "ahci,id=ahci",
            "-device", "ide-hd,drive=disk,bus=ahci.0",
            "-device", "nec-usb-xhci,id=xhci,msi=on,msix=on",
            "-serial", "stdio",
            "-display", "none",
            "-no-reboot",
            "-no-shutdown",
        ]
        if testchan_log:
            cmd.extend([
                "-chardev", f"file,id=os01test,path={testchan_log}",
                "-device", "isa-debugcon,iobase=0xe9,chardev=os01test",
            ])
        if pvpanic:
            cmd.extend(["-device", "pvpanic"])
        return cmd
    if args.arch == "aarch64":
        cmd = [
            args.qemu,
            "-M", f"virt,gic-version={args.gic_version},acpi=off",
            "-cpu", "cortex-a53",
            "-smp", str(args.smp),
            "-m", str(args.memory),
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}",
            "-drive", f"if=none,file={args.image},format=raw,readonly=on,id=disk",
            "-device", "virtio-blk-device,drive=disk",
            "-device", "nec-usb-xhci,id=xhci,msi=on,msix=on",
            "-serial", "stdio",
            "-display", "none",
            "-no-reboot",
            "-no-shutdown",
        ]
        if testchan_log:
            cmd.extend([
                "-chardev", f"file,id=os01test,path={testchan_log}",
                "-device", "virtio-serial-device",
                "-device", "virtconsole,chardev=os01test",
            ])
        return cmd
    raise ValueError(f"unsupported arch: {args.arch}")


def check_transcript(text: str, *, arch: str = "", gic_version: int = 2) -> list[str]:
    norm = text.replace("\r", "")
    errors: list[str] = []
    for bad in FATAL_MARKERS:
        if bad in norm:
            errors.append(f"fatal marker detected: {bad!r}")
    last_pos = -1
    for marker in REQUIRED_MARKERS:
        pos = norm.find(marker)
        if pos < 0:
            errors.append(f"missing required marker: {marker!r}")
        elif pos < last_pos:
            errors.append(f"marker out of order: {marker!r}")
        else:
            last_pos = pos
    if arch == "aarch64" and gic_version == 3 and "[gicv3-its] ready:" not in norm:
        errors.append("missing required marker for GICv3 ITS: '[gicv3-its] ready:'")
    return errors


def run_qemu(cmd: list[str], timeout_s: float) -> tuple[str, bool]:
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    assert proc.stdout is not None
    fd = proc.stdout.fileno()
    os.set_blocking(fd, False)

    chunks: list[bytes] = []
    deadline = time.monotonic() + timeout_s
    timed_out = False
    done_early = False

    try:
        while True:
            now = time.monotonic()
            if now >= deadline:
                timed_out = True
                break
            wait = min(0.25, max(0.01, deadline - now))
            ready, _, _ = select.select([fd], [], [], wait)
            if ready:
                try:
                    data = os.read(fd, 4096)
                except BlockingIOError:
                    data = b""
                if data:
                    chunks.append(data)
                    text = b"".join(chunks).decode("utf-8", errors="replace")
                    if "[PCI-MSI-TEST] ALL PASS" in text:
                        done_early = True
                        break
                    if "[PCI-MSI-TEST] FAIL" in text and "\n" in text[text.find("[PCI-MSI-TEST] FAIL"):]:
                        done_early = True
                        break
                elif proc.poll() is not None:
                    break
            elif proc.poll() is not None:
                # Drain any final buffered bytes.
                try:
                    tail = os.read(fd, 65536)
                    if tail:
                        chunks.append(tail)
                except BlockingIOError:
                    pass
                break
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3.0)
        proc.stdout.close()

    transcript = b"".join(chunks).decode("utf-8", errors="replace")
    return transcript, timed_out and not done_early


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OS01 PCI MSI/MSI-X QEMU E2E test")
    parser.add_argument("--arch", choices=("x86_64", "aarch64"), required=True)
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--gic-version", type=int, choices=(2, 3), default=2)
    parser.add_argument("--smp", type=int, default=2)
    parser.add_argument("--memory", type=int, default=512)
    parser.add_argument("--timeout", type=float, default=90.0)
    parser.add_argument("--log-dir", default="")
    args = parser.parse_args(argv)

    for label, path in (("firmware", args.firmware), ("image", args.image)):
        if not Path(path).is_file():
            print(f"ERROR: {label} not found: {path}", file=sys.stderr)
            return 2

    testchan_log = (Path(args.log_dir) / f"pci-msi-{args.arch}.testchan.log") if args.log_dir else None
    cmd = build_qemu_cmd(
        args,
        testchan_log=(str(testchan_log) if testchan_log else None),
        pvpanic=True,
    )
    print(f"[pci-msi-e2e] arch={args.arch} smp={args.smp} timeout={args.timeout}s")
    transcript, timed_out = run_qemu(cmd, args.timeout)

    if args.log_dir:
        log_dir = Path(args.log_dir)
        log_dir.mkdir(parents=True, exist_ok=True)
        (log_dir / f"pci-msi-{args.arch}.serial.log").write_text(
            transcript, encoding="utf-8"
        )

    errors = check_transcript(transcript, arch=args.arch, gic_version=args.gic_version)
    if testchan_log is not None and testchan_log.exists():
        v2_res = TestChanReader(testchan_log).finish()
        for perr in v2_res.errors:
            errors.append(f"testchan v2 {perr.kind}: {perr.detail}")
        if v2_res.failure_class:
            errors.append(f"testchan v2 failure_class={v2_res.failure_class}")
    if timed_out and not errors:
        errors.append(f"timed out after {args.timeout}s")

    if errors:
        print(f"[pci-msi-e2e] FAIL ({args.arch}):", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        lines = transcript.replace("\r", "").splitlines()
        tail = lines[-120:] if len(lines) > 120 else lines
        print("--- serial tail ---", file=sys.stderr)
        for line in tail:
            print(line, file=sys.stderr)
        print("--- end serial tail ---", file=sys.stderr)
        return 1

    print(f"[pci-msi-e2e] PASS ({args.arch}): all MSI-X & MSI markers verified")
    for line in transcript.replace("\r", "").splitlines():
        if "[PCI-MSI-TEST]" in line or "gicv2m" in line.lower() or "msi" in line.lower():
            print(f"  {line}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
