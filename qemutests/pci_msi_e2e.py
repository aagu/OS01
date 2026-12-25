#!/usr/bin/env python3
"""End-to-end QEMU runner for OS01 PCI MSI / MSI-X (xHCI) verification.

Boots the PCI MSI selftest image via ``MachineSession`` (with ``pvpanic`` and
``@OS01EV v=2`` testchan verification) on x86_64 or aarch64 (GICv2m / GICv3 ITS).
"""

from __future__ import annotations

import argparse
import sys
import os
import tempfile
import time
from pathlib import Path
from typing import Callable

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402

REQUIRED_MARKERS = (
    "[PCI-MSI-TEST] probing xHCI ",
    "[PCI-MSI-TEST] MSIX_DELIVERY PASS",
    "[PCI-MSI-TEST] MSIX_MASK PASS",
    "[PCI-MSI-TEST] MSI_DELIVERY PASS",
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


def build_profile(args: argparse.Namespace) -> MachineProfile:
    if args.arch not in ("x86_64", "aarch64"):
        raise ValueError(f"unsupported arch: {args.arch}")
    return MachineProfile(
        arch=args.arch,
        firmware=args.firmware,
        image=args.image,
        cpus=args.smp,
        memory=args.memory,
        snapshot=True,
        pvpanic=True,
        gic_version=getattr(args, "gic_version", 2),
        qemu_bin=args.qemu,
        extra_qemu_args=[
            "-device", "nec-usb-xhci,id=xhci,msi=on,msix=on",
            "-no-reboot",
            "-no-shutdown",
        ],
    )


def build_qemu_cmd(args: argparse.Namespace, *, run_dir: Path | None = None) -> list[str]:
    return MachineSession(build_profile(args), run_dir=run_dir).build_command()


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


def _done_predicate(text: str) -> bool:
    if "[PCI-MSI-TEST] ALL PASS" in text:
        return True
    if "[PCI-MSI-TEST] FAIL" in text and "\n" in text[text.find("[PCI-MSI-TEST] FAIL"):]:
        return True
    return False


def run_qemu(
    args: argparse.Namespace,
    *,
    run_dir: Path | None = None,
    session_factory: Callable | None = None,
) -> tuple[str, bool, list[str]]:
    factory = session_factory or MachineSession
    profile = build_profile(args)
    if run_dir is not None:
        run_dir.mkdir(parents=True, exist_ok=True)
        return _run_in_dir(profile, args, run_dir, factory)
    with tempfile.TemporaryDirectory(prefix="os01-pci-msi-") as tmp:
        return _run_in_dir(profile, args, Path(tmp), factory)


def _run_in_dir(
    profile: MachineProfile,
    args: argparse.Namespace,
    run_dir: Path,
    factory: Callable,
) -> tuple[str, bool, list[str]]:
    sess = factory(profile, run_dir=run_dir)
    v2_errors: list[str] = []
    try:
        sess.start()
        transcript, timed_out = sess.wait_serial(_done_predicate, timeout=float(args.timeout))
        v2_res = sess.finish_testchan()
        for perr in v2_res.errors:
            v2_errors.append(f"testchan v2 {perr.kind}: {perr.detail}")
        if v2_res.failure_class:
            v2_errors.append(f"testchan v2 failure_class={v2_res.failure_class}")
        if timed_out or v2_errors or check_transcript(transcript, arch=args.arch, gic_version=args.gic_version):
            sess.capture_failure("pci_msi_e2e_failure")
        return transcript, timed_out, v2_errors
    finally:
        sess.stop()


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
    parser.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR", ""))
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE", "default"))
    args = parser.parse_args(argv)
    started = time.monotonic()

    for label, path in (("firmware", args.firmware), ("image", args.image)):
        if not Path(path).is_file():
            print(f"ERROR: {label} not found: {path}", file=sys.stderr)
            return 2

    run_dir = (Path(args.log_dir) / f"pci-msi-{args.arch}-run") if args.log_dir else None
    print(f"[pci-msi-e2e] arch={args.arch} smp={args.smp} timeout={args.timeout}s")
    transcript, timed_out, v2_errors = run_qemu(args, run_dir=run_dir)

    if args.log_dir:
        log_dir = Path(args.log_dir)
        log_dir.mkdir(parents=True, exist_ok=True)
        (log_dir / f"pci-msi-{args.arch}.serial.log").write_text(
            transcript, encoding="utf-8"
        )

    errors = check_transcript(transcript, arch=args.arch, gic_version=args.gic_version)
    errors.extend(v2_errors)
    if timed_out and not errors:
        errors.append(f"timed out after {args.timeout}s")

    if args.build_dir:
        try:
            from qemutests.boot_suite import write_suite_report
            from qemutests.harness.result import RunArchive
            suite_name = f"pci-msi-e2e-{args.arch}"
            archive = RunArchive.create(Path(args.build_dir), suite_name)
            write_suite_report(
                archive,
                suite=suite_name,
                argv=sys.argv,
                profile=args.profile,
                session=None,
                started_monotonic=started,
                status="PASS" if not errors else "FAIL",
                runner_exit_code=0 if not errors else 1,
                errors=list(errors),
                cpu=args.smp,
                memory_mib=args.memory,
                firmware=args.firmware,
                image=args.image,
                failure_class=None if not errors else "pci_msi_e2e_fail",
                proto_version=2,
                warn_only=True,
            )
        except Exception as exc:  # noqa: BLE001
            print(f"[pci-msi-e2e] warning: failed to write RunReport: {exc}", file=sys.stderr)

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
