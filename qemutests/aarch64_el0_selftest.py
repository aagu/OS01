#!/usr/bin/env python3
"""Run OS01 AArch64 EL0 selftest suite (KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1)."""

import argparse
import re
import sys
import tempfile
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.harness.process import ProcessSession  # noqa: E402
from qemutests.harness.result import parse_v1  # noqa: E402

REQUIRED_CASES = (
    "aarch64_user_exec",
    "aarch64_user_vm",
    "aarch64_user_waitpid",
    "exec_retire",
)
END_RE = re.compile(r"\[TEST\] END suite=kernel-selftest [^\n]*\n")


def build_qemu_argv(qemu: str, firmware: str, image: str, dtb: str,
                    cpus: int = 2, memory_mb: int = 512) -> list[str]:
    return [
        qemu,
        "-M", "virt,gic-version=2,acpi=off",
        "-cpu", "cortex-a53",
        "-smp", str(cpus),
        "-m", str(memory_mb),
        "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
        "-drive", f"if=none,file={image},format=raw,readonly=on,id=disk",
        "-device", "virtio-blk-device,drive=disk",
        "-device", "virtio-rng-device",
        "-device", "ramfb",
        "-dtb", dtb,
        "-nographic",
        "-no-reboot",
    ]


def verify_el0_selftest_output(text: str, timed_out: bool = False) -> tuple[bool, str]:
    if timed_out:
        return False, "FAIL: aarch64 el0-selftest timed out waiting for [TEST] END"

    clean = text.replace("\r", "")
    res = parse_v1(clean, suite="kernel-selftest")
    if not res.ok:
        errs = "; ".join(res.errors) if res.errors else f"failed={res.failed}"
        return False, f"FAIL: aarch64 el0-selftest protocol/suite failure: {errs}"

    missing = [c for c in REQUIRED_CASES if c not in res.terminal_status]
    if missing:
        return False, f"FAIL: aarch64 el0-selftest missing required cases: {', '.join(missing)}"

    bad = [
        f"{c}={res.terminal_status[c]}"
        for c in REQUIRED_CASES
        if res.terminal_status[c] != "PASS"
    ]
    if bad:
        return False, f"FAIL: aarch64 el0-selftest non-PASS required cases: {', '.join(bad)}"

    return True, (
        f"PASS: aarch64 el0-selftest total={res.total} passed={res.passed} "
        f"failed={res.failed} skipped={res.skipped}"
    )


def run_el0_selftest(image: str, firmware: str, qemu: str = "qemu-system-aarch64",
                     timeout: float = 75.0,
                     session_cls=ProcessSession) -> tuple[bool, str]:
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        dtb = generate_diagnostic_dtb(qemu, str(tmp_path), ram_mib=512, cpus=2)
        argv = build_qemu_argv(qemu, firmware, image, dtb, cpus=2, memory_mb=512)
        sess = session_cls(argv, tmp_path, timeout)
        try:
            sess.start()
            sess.wait_for(lambda s: bool(END_RE.search(s.replace("\r", ""))))
        finally:
            sess.stop()
            sess.close()
        return verify_el0_selftest_output(sess.text, timed_out=sess.timed_out)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run OS01 aarch64 el0-selftest")
    ap.add_argument("--image", required=True)
    ap.add_argument("--firmware", required=True)
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("--timeout", type=float, default=75.0)
    args = ap.parse_args()

    ok, msg = run_el0_selftest(args.image, args.firmware, qemu=args.qemu,
                               timeout=args.timeout)
    print(msg, file=sys.stdout if ok else sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
