#!/usr/bin/env python3
"""Acceptance runner for the ARCH-10 capacity test variant (MachineSession + @OS01EV v=2)."""

from __future__ import annotations

import argparse
import hashlib
import sys
import os
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Dict, List, Optional

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.proto_v2 import TestChanResult  # noqa: E402

REQUIRED_CASES = ("poll32", "poll64", "limit", "block12", "devfs40")


@dataclass
class CapacityResult:
    passed: bool = False
    poll32_passed: bool = False
    poll64_passed: bool = False
    limit_passed: bool = False
    block12_passed: bool = False
    devfs40_passed: bool = False
    errors: List[str] = field(default_factory=list)


def evaluate_capacity_v2(res: TestChanResult, *, timed_out: bool = False) -> CapacityResult:
    out = CapacityResult()
    if timed_out or not res.ended:
        out.errors.append("Timed out waiting for v2 END event")
    if res.failure_class:
        out.errors.append(f"v2 failure_class={res.failure_class}")
    for perr in res.errors:
        out.errors.append(f"v2 {perr.kind}: {perr.detail}")
    passed_set = set(res.passed)
    out.poll32_passed = "poll32" in passed_set
    out.poll64_passed = "poll64" in passed_set
    out.limit_passed = "limit" in passed_set
    out.block12_passed = "block12" in passed_set
    out.devfs40_passed = "devfs40" in passed_set
    for cid in REQUIRED_CASES:
        if cid not in passed_set:
            out.errors.append(f"Missing required v2 pass event: {cid}")
    out.passed = not out.errors and res.ok
    return out


def arch10_capacity_variant_paths(root: Path, profile: str = "x86_64-clang") -> Dict[str, Path]:
    build_dir = root / "build" / profile
    variant = "arch10-capacity"
    return {
        "kernel_build": build_dir / "kernel" / variant,
        "kernel_artifact": build_dir / "artifacts" / "kernel" / variant / "kernel.bin",
        "user_build": build_dir / "user" / variant,
        "user_artifact_dir": build_dir / "artifacts" / "user" / variant,
        "image_dir": build_dir / "image" / variant,
        "disk_img": build_dir / "image" / variant / "disk.img",
        "inittab": root / "config" / "inittab.arch10-capacity",
    }


def run_arch10_capacity(
    image_path: str,
    firmware_path: str,
    normal_image_path: Optional[str] = None,
    smp: int = 1,
    timeout: int = 120,
    session_factory: Optional[Callable] = None,
) -> CapacityResult:
    image_p = Path(image_path).resolve()
    fw_p = Path(firmware_path).resolve()

    if not image_p.exists():
        res = CapacityResult()
        res.errors.append(f"Image not found: {image_p}")
        return res
    if not fw_p.exists():
        res = CapacityResult()
        res.errors.append(f"Firmware not found: {fw_p}")
        return res

    normal_hash_before = None
    if normal_image_path:
        norm_p = Path(normal_image_path)
        if norm_p.exists():
            normal_hash_before = hashlib.sha256(norm_p.read_bytes()).hexdigest()

    factory = session_factory or MachineSession
    with tempfile.TemporaryDirectory(prefix="os01-cap-") as tmp:
        run_dir = Path(tmp)
        profile = MachineProfile(
            arch="x86_64",
            firmware=str(fw_p),
            image=str(image_p),
            cpus=smp,
            memory="512",
            snapshot=True,
            pvpanic=True,
            extra_qemu_args=["-no-reboot", "-no-shutdown"],
        )
        sess = factory(profile, run_dir=run_dir)
        try:
            sess.start()
            end_ev = sess.wait_for_event("end", timeout=float(timeout))
            v2_res = sess.finish_testchan()
            result = evaluate_capacity_v2(v2_res, timed_out=(end_ev is None))
            if not result.passed:
                sess.capture_failure("; ".join(result.errors[:3]))
        except Exception as exc:
            sess.capture_failure(f"runner_error:{exc}")
            result = CapacityResult()
            result.errors.append(f"QEMU execution error: {exc}")
        finally:
            sess.stop()

    if normal_image_path and normal_hash_before:
        norm_p = Path(normal_image_path)
        if norm_p.exists():
            normal_hash_after = hashlib.sha256(norm_p.read_bytes()).hexdigest()
            if normal_hash_after != normal_hash_before:
                result.passed = False
                result.errors.append("Normal image was modified by test variant run!")

    return result


def test_arch10_capacity(tester) -> bool:
    """Entry point for qemutests/run_test.py dispatch."""
    image = getattr(tester, "disk_img", None)
    firmware = getattr(tester, "firmware", None)
    # TestRunner leaves ``smp`` as None unless the suite passed an explicit
    # SMP= override; the resolved value (kwarg > QEMU_SMP > default) lives
    # in ``_effective_smp`` and is validated at module load.
    smp = getattr(tester, "smp", None)
    if smp is None:
        smp = getattr(tester, "_effective_smp", 1)
    smp = int(smp)

    if not image or not firmware:
        print("[arch10-capacity] ERROR: missing disk_img or firmware in tester", file=sys.stderr)
        return False

    print(f"[arch10-capacity] Running MachineSession v2 test (SMP={smp}, image={image})...")
    res = run_arch10_capacity(
        image_path=str(image),
        firmware_path=str(firmware),
        smp=smp,
        timeout=int(getattr(tester, "timeout", 120)),
    )
    if res.passed:
        print("[arch10-capacity] All v2 assertions passed: PASS")
        return True
    print(f"[arch10-capacity] FAIL: {res.errors}", file=sys.stderr)
    return False


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="ARCH-10 capacity QEMU acceptance runner")
    parser.add_argument("--image", required=True, help="Path to disk.img")
    parser.add_argument("--firmware", required=True, help="Path to OVMF.fd")
    parser.add_argument("--smp", type=int, default=1, help="SMP core count")
    parser.add_argument("--timeout", type=int, default=120, help="Timeout in seconds")
    parser.add_argument("--normal-image", default=None, help="Path to normal disk.img for isolation check")
    parser.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR", ""))
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE", "x86_64-clang"))

    args = parser.parse_args(argv)
    started = time.monotonic()
    res = run_arch10_capacity(
        image_path=args.image,
        firmware_path=args.firmware,
        normal_image_path=args.normal_image,
        smp=args.smp,
        timeout=args.timeout,
    )
    if args.build_dir:
        try:
            from qemutests.boot_suite import write_suite_report
            from qemutests.harness.result import RunArchive
            archive = RunArchive.create(Path(args.build_dir), "arch10-capacity")
            write_suite_report(
                archive,
                suite="arch10-capacity",
                argv=sys.argv,
                profile=args.profile,
                session=None,
                started_monotonic=started,
                status="PASS" if res.passed else "FAIL",
                runner_exit_code=0 if res.passed else 1,
                errors=list(res.errors),
                cpu=args.smp,
                memory_mib=512,
                firmware=args.firmware,
                image=args.image,
                failure_class=None if res.passed else "arch10_capacity_fail",
                proto_version=2,
                warn_only=True,
            )
        except Exception as exc:  # noqa: BLE001
            print(f"[arch10-capacity] warning: failed to write RunReport: {exc}", file=sys.stderr)
    if res.passed:
        print("[arch10-capacity] PASS")
        return 0
    for err in res.errors:
        print(f"ERROR: {err}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
