#!/usr/bin/env python3
"""End-to-end QEMU runner for OS01 PCI MSI / MSI-X (xHCI) verification."""

from __future__ import annotations

import argparse
import sys
import tempfile
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.harness.process import ProcessSession  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader  # noqa: E402
from qemutests.harness.qemu_cmd import build_qemu_aarch64, build_qemu_x86  # noqa: E402

REQUIRED_MARKERS = (
    "[PCI-MSI-TEST] START",
    "[PCI-MSI-TEST] xhci cap",
    "[PCI-MSI-TEST] vec ",
    "[PCI-MSI-TEST] xhci irq=",
    "[PCI-MSI-TEST] ALL PASS",
)

FATAL_MARKERS = (
    "Kernel panic",
    "PANIC",
    "Oops:",
    "Assertion failed",
    "unhandled exception",
    "SyncFault",
    "[PCI-MSI-TEST] FAIL",
)


def build_qemu_cmd(args: argparse.Namespace, *, testchan_log: str | None = None,
                   pvpanic: bool = False) -> list[str]:
    extra = ["-device", "nec-usb-xhci,id=xhci,msi=on,msix=on", "-no-reboot", "-no-shutdown"]
    if args.arch == "x86_64":
        return build_qemu_x86(
            qemu=args.qemu,
            firmware=args.firmware,
            image=args.image,
            smp=args.smp,
            memory=args.memory,
            serial="stdio",
            testchan_log=testchan_log,
            pvpanic=pvpanic,
            extra=extra,
        )
    if args.arch == "aarch64":
        cmd = build_qemu_aarch64(
            qemu=args.qemu,
            firmware=args.firmware,
            image=args.image,
            cpus=args.smp,
            dtb=None,
            memory=args.memory,
            testchan_log=testchan_log,
            pvpanic=pvpanic,
            extra=extra,
        )
        # Override default gic-version=2 when caller requests GICv3.
        for i, tok in enumerate(cmd):
            if tok == "virt,gic-version=2,acpi=off":
                cmd[i] = f"virt,gic-version={args.gic_version},acpi=off"
                break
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
    with tempfile.TemporaryDirectory(prefix="os01-pci-msi-") as tmp:
        sess = ProcessSession(cmd, Path(tmp), timeout_s)
        try:
            sess.start()
            sess.wait_for(
                lambda text: (
                    "[PCI-MSI-TEST] ALL PASS" in text
                    or ("[PCI-MSI-TEST] FAIL" in text and "\n" in text[text.find("[PCI-MSI-TEST] FAIL"):])
                )
            )
            return sess.text, sess.timed_out
        finally:
            sess.stop()
            sess.close()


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
