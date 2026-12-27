#!/usr/bin/env python3
"""Dual-arch offline QEMU E2E runner for POSIX job control (/bin/os01-sh over PTY).

Boots an OS01_TESTD=1 disk image with no network device (-net none), injects
an ephemeral ``/etc/test.plan`` running ``/bin/test_job_control_pty`` via
``MachineSession``, and gates on the CRC-verified ``@OS01EV v=2`` stream.
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
import time
from pathlib import Path
from typing import Callable, Optional

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402

DEFAULT_TIMEOUT_SECONDS = 120.0
JOB_CONTROL_PLAN = (
    "suite=job_control\n"
    "step id=job_control_pty timeout=60 cmd=/bin/test_job_control_pty\n"
)


def _default_firmware(arch: str) -> str:
    if arch == "aarch64":
        candidates = (
            "/usr/share/AAVMF/AAVMF_CODE.fd",
            "/usr/share/qemu-efi-aarch64/QEMU_EFI.fd",
            "/usr/share/OVMF/aarch64/QEMU_EFI.fd",
        )
    else:
        candidates = (
            "/usr/share/OVMF/OVMF_CODE.fd",
            "/usr/share/OVMF/OVMF_CODE_4M.fd",
            "/usr/share/OVMF/x64/OVMF_CODE.4m.fd",
            "/usr/share/ovmf/OVMF.fd",
        )
    for path in candidates:
        if Path(path).is_file():
            return path
    return candidates[0]


def _prepare_aarch64_firmware(firmware: str, work_dir: Path) -> str:
    fw_path = Path(firmware)
    if fw_path.is_file():
        padded = work_dir / "QEMU_EFI.fd"
        padded.write_bytes(fw_path.read_bytes())
        if fw_path.stat().st_size < 64 * 1024 * 1024:
            with padded.open("r+b") as fh:
                fh.truncate(64 * 1024 * 1024)
        return str(padded)
    return firmware


def run_e2e(
    *,
    arch: str,
    image: str,
    firmware: str,
    qemu: str | None,
    cpus: int,
    timeout: float,
    session_factory: Optional[Callable] = None,
) -> tuple[bool, str]:
    factory = session_factory or MachineSession
    with tempfile.TemporaryDirectory(prefix=f"job-control-{arch}-") as tmp:
        work_dir = Path(tmp)
        dtb: str | None = None
        fw = firmware
        if arch == "aarch64":
            qemu_bin = qemu or "qemu-system-aarch64"
            fw = _prepare_aarch64_firmware(firmware, work_dir)
            dtb = generate_diagnostic_dtb(qemu_bin, str(work_dir), cpus=cpus, gic_version=2)
        else:
            qemu_bin = qemu or "qemu-system-x86_64"

        profile = MachineProfile(
            arch=arch,
            firmware=fw,
            image=image,
            cpus=cpus,
            memory="512",
            snapshot=True,
            pvpanic=True,
            dtb=dtb,
            qemu_bin=qemu_bin,
            plan_text=JOB_CONTROL_PLAN,
            extra_qemu_args=["-net", "none"],
        )
        sess = factory(profile, run_dir=work_dir / "run")
        try:
            sess.start()
            end_ev = sess.wait_for_event("end", timeout=float(timeout))
            res = sess.finish_testchan()
            if end_ev is None or not res.ended:
                msg = (
                    f"Timed out waiting for testd v2 END event "
                    f"(passed={res.passed}, failed={res.failed})"
                )
                sess.capture_failure(msg)
                return False, msg
            if not res.ok or "job_control_pty" not in res.passed:
                errs = "; ".join(f"{e.kind}:{e.detail}" for e in res.errors)
                msg = (
                    f"test_job_control_pty v2 failure (failure_class={res.failure_class}, "
                    f"failed={res.failed}, errors={errs})"
                )
                sess.capture_failure(msg)
                return False, msg
            return True, "test_job_control_pty: PASS (@OS01EV v=2)"
        finally:
            sess.stop()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Run offline POSIX job control PTY E2E test in QEMU (aarch64 or x86_64)."
    )
    parser.add_argument("--arch", choices=("aarch64", "x86_64"), required=True)
    parser.add_argument("--image", required=True, help="Path to OS01_TESTD=1 disk image")
    parser.add_argument("--firmware", default="", help="Path to UEFI firmware")
    parser.add_argument("--qemu", default="", help="QEMU binary override")
    parser.add_argument("--cpus", type=int, default=2)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    parser.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR", ""))
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE", "default"))
    args = parser.parse_args(argv)

    started = time.monotonic()
    firmware = args.firmware or _default_firmware(args.arch)
    ok, msg = run_e2e(
        arch=args.arch,
        image=args.image,
        firmware=firmware,
        qemu=args.qemu or None,
        cpus=args.cpus,
        timeout=args.timeout,
    )
    if args.build_dir:
        try:
            from qemutests.boot_suite import write_suite_report
            from qemutests.harness.result import RunArchive

            suite_name = f"job-control-e2e-{args.arch}"
            archive = RunArchive.create(Path(args.build_dir), suite_name)
            write_suite_report(
                archive,
                suite=suite_name,
                argv=sys.argv,
                profile=args.profile,
                session=None,
                started_monotonic=started,
                status="PASS" if ok else "FAIL",
                runner_exit_code=0 if ok else 1,
                errors=[] if ok else [msg],
                cpu=args.cpus,
                memory_mib=512,
                firmware=firmware,
                image=args.image,
                failure_class=None if ok else "job_control_e2e_fail",
                proto_version=2,
                warn_only=True,
            )
        except Exception as exc:  # noqa: BLE001
            print(
                f"[job-control-e2e:{args.arch}] warning: failed to write RunReport: {exc}",
                file=sys.stderr,
            )
    if ok:
        print(f"[job-control-e2e:{args.arch}] PASS: {msg}")
        return 0
    print(f"[job-control-e2e:{args.arch}] FAIL: {msg}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
