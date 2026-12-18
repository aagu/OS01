#!/usr/bin/env python3
"""x86_64 in-kernel selftest runner (MachineSession + @OS01EV v=2 + pvpanic).

Drives ``test-kernel-selftest`` via ``MachineSession`` (QMP + ``isa-debugcon``
testchan + ``pvpanic`` + automatic ``forensics.json`` on failure) and gates
solely on the CRC-verified ``@OS01EV v=2`` event stream plus a post-completion
1-second panic observation window.

Exit codes:
    0 — PASS (v2 END observed, all required/intr-dispatch cases passed, no panic)
    1 — FAIL or TIMEOUT
    2 — ERROR (missing firmware/image, QEMU launch failure)
"""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "kernel_selftest",
    "layer": "qemu_e2e",
    "subsystem": "selftest",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["selftest.boot", "selftest.intr_dispatch"],
    "entrypoint": "test-kernel-selftest",
}

import argparse
import os
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Callable, List, Optional

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

try:  # noqa: E402
    from qemutests.harness.machine import MachineProfile, MachineSession
except ImportError:  # pragma: no cover
    MachineProfile = None  # type: ignore[assignment]
    MachineSession = None  # type: ignore[assignment]

try:  # noqa: E402
    from qemutests.harness.result import RunArchive, RunReport
except ImportError:  # pragma: no cover
    RunArchive = None  # type: ignore[assignment]
    RunReport = None  # type: ignore[assignment]

from qemutests.harness.observe import panic_in as _panic_in  # noqa: E402

SUITE = "kernel-selftest"
OBSERVE_SECONDS = 1.0


def _sha256_path(path: Optional[Path]) -> Optional[str]:
    if path is None:
        return None
    try:
        import hashlib
        h = hashlib.sha256()
        with open(path, "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 20), b""):
                h.update(chunk)
        return h.hexdigest()
    except OSError:
        return None


def _memory_mib(memory: str) -> int:
    s = str(memory).strip().upper()
    try:
        if s.endswith("G"):
            return int(s[:-1]) * 1024
        if s.endswith("M"):
            return int(s[:-1])
        return int(s)
    except ValueError:
        return 0


def _git_revision() -> "tuple[str, bool]":
    rev, dirty = "unknown", False
    try:
        r = subprocess.run(
            ["git", "rev-parse", "HEAD"],
            cwd=str(_ROOT), capture_output=True, text=True, timeout=5,
        )
        if r.returncode == 0 and r.stdout.strip():
            rev = r.stdout.strip()
        d = subprocess.run(
            ["git", "status", "--porcelain"],
            cwd=str(_ROOT), capture_output=True, text=True, timeout=5,
        )
        if d.returncode == 0:
            dirty = bool(d.stdout.strip())
    except (OSError, subprocess.TimeoutExpired):
        pass
    return rev, dirty


def _write_report(
    archive,
    *,
    argv: List[str],
    profile: str,
    cpu: int,
    memory: str,
    firmware: str,
    image: str,
    started_monotonic: float,
    errors: List[str],
    status: str,
    runner_exit_code: int,
    child_exit_code: Optional[int],
    stopped_by_runner: bool,
    declared_ids=None,
    observed_ids=None,
    case_outcomes=None,
) -> None:
    if archive is None or RunReport is None:
        return
    try:
        rev, dirty = _git_revision()
        img_path = Path(image) if image else None
        duration_s = max(0.0, time.monotonic() - started_monotonic)
        report = RunReport(
            schema_version=1,
            run_id=archive.run_dir.name,
            git_revision=rev,
            git_dirty=dirty,
            profile=profile,
            suite=SUITE,
            request=None,
            declared_ids=declared_ids,
            observed_ids=observed_ids,
            argv=list(argv),
            cpu_count=int(cpu),
            memory_mib=_memory_mib(memory),
            tool_versions={},
            firmware_path=firmware or None,
            firmware_sha256_before=None,
            firmware_sha256_after=None,
            image_path=str(img_path) if img_path else None,
            image_sha256_before=None,
            image_sha256_after=_sha256_path(img_path),
            utc_started_at=datetime.now(timezone.utc).isoformat(),
            duration_s=duration_s,
            runner_exit_code=runner_exit_code,
            child_exit_code=child_exit_code,
            stopped_by_runner=stopped_by_runner,
            status=status,
            count_unit=("case" if declared_ids is not None else "suite"),
            outcomes=[{"errors": list(errors),
                       "cases": dict(case_outcomes or {})}],
            stdout_log=str(archive.run_dir / "serial.log"),
            stderr_log=str(archive.run_dir / "qemu.log"),
        )
        archive.write(report)
    except Exception as exc:  # noqa: BLE001
        print(f"[run_kernel_selftest] warning: failed to write RunReport: {exc}",
              file=sys.stderr)


def run_kernel_selftest(
    *,
    qemu: str,
    firmware: str,
    image: str,
    cpu: int,
    memory: str = "512M",
    timeout_s: float = 75.0,
    build_dir: Optional[str] = None,
    profile: str = "default",
    session_factory: Optional[Callable] = None,
    run_dir: Optional[Path] = None,
    observe_s: float = OBSERVE_SECONDS,
) -> int:
    """Boot the selftest image via MachineSession, gate on @OS01EV v=2, archive the run."""
    factory = session_factory or MachineSession
    if factory is None or MachineProfile is None:
        print("ERROR: MachineSession is unavailable", file=sys.stderr)
        return 2

    archive = None
    if build_dir and RunArchive is not None:
        archive = RunArchive.create(build_dir=Path(build_dir), suite=SUITE)
        run_dir = archive.run_dir
    elif run_dir is None:
        run_dir = Path(tempfile.mkdtemp(prefix="os01-selftest-"))

    started_monotonic = time.monotonic()
    mp = MachineProfile(
        arch="x86_64",
        firmware=firmware,
        image=image,
        cpus=cpu,
        memory=memory,
        snapshot=True,
        pvpanic=True,
        qemu_bin=qemu,
        extra_qemu_args=["-no-reboot", "-no-shutdown"],
    )
    ms = factory(mp, run_dir=run_dir)
    argv = ms.build_command()
    stopped_by_runner = False
    child_rc = None

    try:
        ms.start()
        end_ev = ms.wait_for_event("end", timeout=float(timeout_s))
        if observe_s > 0:
            time.sleep(observe_s)
        panicked = False
        if ms.qmp is not None:
            for qev in ms.qmp.poll_events(timeout=0.05):
                if qev.get("event") == "GUEST_PANICKED":
                    panicked = True
                    break
        if ms.serial_log.exists():
            tail_text = ms.serial_log.read_text(encoding="utf-8", errors="replace")
            if _panic_in(tail_text):
                panicked = True
        res = ms.finish_testchan()
        errors: List[str] = []
        if end_ev is None or not res.ended:
            errors.append("kernel selftest v2: missing END event")
        if res.failure_class:
            errors.append(f"kernel selftest v2: failure_class={res.failure_class}")
        for perr in res.errors:
            errors.append(f"kernel selftest v2: {perr.kind}: {perr.detail}")
        for fid in res.failed:
            errors.append(f"kernel selftest: case {fid} FAIL")
        if not res.passed:
            errors.append("kernel selftest: no PASS records observed (at least one PASS required)")
        passed_set = set(res.passed)
        for req_id in ("uaccess", "msr_safe", "x86_intr"):
            if req_id not in passed_set:
                errors.append(f"kernel selftest: intr-dispatch evidence: case {req_id} not passed")
        if panicked:
            errors.append("kernel panic detected via pvpanic/serial")
        if errors:
            ms.capture_failure("; ".join(errors[:3]))
        stopped_by_runner = ms.proc is not None and ms.proc.poll() is None
        child_rc = ms.proc.poll() if ms.proc is not None else None
        ms.stop()
    except KeyboardInterrupt:
        ms.capture_failure("interrupted")
        ms.stop()
        _write_report(
            archive, argv=argv, profile=profile, cpu=cpu, memory=memory,
            firmware=firmware, image=image,
            started_monotonic=started_monotonic,
            errors=["interrupted (Ctrl-C)"], status="ERROR",
            runner_exit_code=130, child_exit_code=None, stopped_by_runner=True,
        )
        return 130
    except Exception as exc:  # noqa: BLE001
        ms.capture_failure(f"runner_error:{exc}")
        ms.stop()
        print(f"ERROR: kernel selftest could not run: {exc}", file=sys.stderr)
        _write_report(
            archive, argv=argv, profile=profile, cpu=cpu, memory=memory,
            firmware=firmware, image=image,
            started_monotonic=started_monotonic,
            errors=[f"runner error: {exc}"], status="ERROR",
            runner_exit_code=2, child_exit_code=None, stopped_by_runner=False,
        )
        return 2

    ok = not errors
    status = "PASS" if ok else "FAIL"
    declared_ids = set(res.selected_required | res.selected_optional)
    observed_ids = set(res.passed) | set(res.failed) | set(res.skipped)
    case_outcomes = {cid: "PASS" for cid in res.passed}
    for cid in res.failed:
        case_outcomes[cid] = "FAIL"
    for cid in res.skipped:
        case_outcomes[cid] = "SKIP"

    for error in errors:
        print(f"ERROR: kernel selftest: {error}", file=sys.stderr)

    _write_report(
        archive, argv=argv, profile=profile, cpu=cpu, memory=memory,
        firmware=firmware, image=image, started_monotonic=started_monotonic,
        errors=errors, status=status, runner_exit_code=(0 if ok else 1),
        child_exit_code=child_rc, stopped_by_runner=stopped_by_runner,
        declared_ids=declared_ids, observed_ids=observed_ids,
        case_outcomes=case_outcomes,
    )
    if ok:
        print("PASS: kernel selftest completed (MachineSession + @OS01EV v=2)")
    return 0 if ok else 1


def _validate_paths(firmware: str, image: str) -> Optional[str]:
    if not firmware or not os.path.isfile(firmware):
        return f"firmware is not a readable file: {firmware!r}"
    if not image or not os.path.isfile(image):
        return f"image is not a readable file: {image!r}"
    return None


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Run the OS01 in-kernel selftest image under QEMU.",
    )
    parser.add_argument("--firmware", required=True,
                        help="path to the OVMF firmware file")
    parser.add_argument("--image", required=True,
                        help="path to the selftest disk image")
    parser.add_argument("--qemu", default="qemu-system-x86_64",
                        help="QEMU binary to invoke")
    parser.add_argument("--cpu", type=int, default=1,
                        help="effective QEMU CPU count (-smp)")
    parser.add_argument("--memory", default="512M",
                        help="QEMU memory size (e.g. 512M)")
    parser.add_argument("--timeout", type=float, default=75.0,
                        help="single monotonic budget in seconds")
    parser.add_argument("--build-dir", default=None,
                        help="build dir for the run archive (optional)")
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE",
                                                             "default"),
                        help="profile name recorded in the report")
    args = parser.parse_args(argv)

    bad = _validate_paths(args.firmware, args.image)
    if bad is not None:
        print(f"ERROR: kernel selftest {bad}", file=sys.stderr)
        return 2
    if args.cpu < 1:
        print(f"ERROR: --cpu must be >= 1, got {args.cpu}", file=sys.stderr)
        return 2

    return run_kernel_selftest(
        qemu=args.qemu,
        firmware=args.firmware,
        image=args.image,
        cpu=args.cpu,
        memory=args.memory,
        timeout_s=args.timeout,
        build_dir=args.build_dir,
        profile=args.profile,
    )


if __name__ == "__main__":
    sys.exit(main())
