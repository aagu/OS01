#!/usr/bin/env python3
"""Run OS01 AArch64 EL0 selftest suite via MachineSession + @OS01EV v=2."""

from __future__ import annotations

import argparse
import sys
import os
import tempfile
import time
from pathlib import Path
from typing import Callable, Optional

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.proto_v2 import TestChanResult  # noqa: E402

REQUIRED_CASES = (
    "aarch64_user_exec",
    "aarch64_user_vm",
    "aarch64_user_waitpid",
    "exec_retire",
)


def verify_el0_v2_result(res: TestChanResult, *, timed_out: bool = False) -> tuple[bool, str]:
    if timed_out or not res.ended:
        return False, "FAIL: aarch64 el0-selftest timed out waiting for v2 END event"

    if not res.ok:
        if res.errors:
            errs = "; ".join(f"{e.kind}:{e.detail}" for e in res.errors)
        elif res.failure_class:
            errs = f"failure_class={res.failure_class}"
        else:
            errs = f"failed={res.failed}"
        return False, f"FAIL: aarch64 el0-selftest v2 failure: {errs}"

    passed_set = set(res.passed)
    failed_set = set(res.failed)
    missing = [c for c in REQUIRED_CASES if c not in passed_set and c not in failed_set]
    if missing:
        return False, f"FAIL: aarch64 el0-selftest missing required cases: {', '.join(missing)}"

    bad = [f"{c}=FAIL" for c in REQUIRED_CASES if c in failed_set]
    if bad:
        return False, f"FAIL: aarch64 el0-selftest non-PASS required cases: {', '.join(bad)}"

    total = len(res.passed) + len(res.failed) + len(res.skipped)
    return True, (
        f"PASS: aarch64 el0-selftest total={total} passed={len(res.passed)} "
        f"failed={len(res.failed)} skipped={len(res.skipped)}"
    )


def run_el0_selftest(
    image: str,
    firmware: str,
    qemu: str = "qemu-system-aarch64",
    timeout: float = 75.0,
    session_factory: Optional[Callable] = None,
) -> tuple[bool, str]:
    factory = session_factory or MachineSession
    with tempfile.TemporaryDirectory(prefix="os01-a64-el0-") as tmp:
        tmp_path = Path(tmp)
        dtb = generate_diagnostic_dtb(qemu, str(tmp_path), ram_mib=512, cpus=2)
        profile = MachineProfile(
            arch="aarch64",
            firmware=firmware,
            image=image,
            cpus=2,
            memory="512",
            snapshot=False,
            pvpanic=True,
            dtb=dtb,
            qemu_bin=qemu,
        )
        sess = factory(profile, run_dir=tmp_path)
        try:
            sess.start()
            end_ev = sess.wait_for_event("end", timeout=float(timeout))
            res = sess.finish_testchan()
            ok, msg = verify_el0_v2_result(res, timed_out=(end_ev is None))
            if not ok:
                sess.capture_failure(msg)
            return ok, msg
        finally:
            sess.stop()


def main(argv: Optional[list[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Run OS01 aarch64 el0-selftest")
    ap.add_argument("--image", required=True)
    ap.add_argument("--firmware", required=True)
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("--timeout", type=float, default=75.0)
    ap.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR", ""))
    ap.add_argument("--profile", default=os.environ.get("OS01_PROFILE", "aarch64-clang"))
    args = ap.parse_args(argv)

    started = time.monotonic()
    ok, msg = run_el0_selftest(args.image, args.firmware, qemu=args.qemu,
                               timeout=args.timeout)
    if args.build_dir:
        try:
            from qemutests.boot_suite import write_suite_report
            from qemutests.harness.result import RunArchive
            archive = RunArchive.create(Path(args.build_dir), "aarch64-el0-selftest")
            write_suite_report(
                archive,
                suite="aarch64-el0-selftest",
                argv=sys.argv,
                profile=args.profile,
                session=None,
                started_monotonic=started,
                status="PASS" if ok else "FAIL",
                runner_exit_code=0 if ok else 1,
                errors=[] if ok else [msg],
                cpu=2,
                memory_mib=512,
                firmware=args.firmware,
                image=args.image,
                failure_class=None if ok else "el0_selftest_fail",
                proto_version=2,
                warn_only=True,
            )
        except Exception as exc:  # noqa: BLE001
            print(f"[aarch64-el0-selftest] warning: failed to write RunReport: {exc}", file=sys.stderr)
    print(msg, file=sys.stdout if ok else sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
