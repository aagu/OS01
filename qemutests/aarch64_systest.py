#!/usr/bin/env python3
"""Run OS01 systest E2E suite on aarch64 QEMU virt (single-CPU or SMP matrix)."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable, Optional

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

try:
    from qemutests.harness.machine import MachineProfile, MachineSession
    from qemutests.harness.proto_v2 import TestChanReader
except ImportError:  # pragma: no cover
    MachineProfile = None  # type: ignore[assignment]
    MachineSession = None  # type: ignore[assignment]
    TestChanReader = None  # type: ignore[assignment]

try:
    from qemutests.harness.qemu_cmd import build_qemu_aarch64
    from qemutests.harness.result import RunArchive, RunReport
except Exception:  # pragma: no cover - fallback when run standalone without harness
    build_qemu_aarch64 = None  # type: ignore[assignment]
    RunArchive = None  # type: ignore[assignment]
    RunReport = None  # type: ignore[assignment]

SUITE = "aarch64-systest"

REQUIRED_CASES: tuple[str, ...] = (
    "exec_replace",
    "exit_waitpid",
    "orphan_reparent",
    "user_vm_mapping_policy",
    "user_vm_shared_independent",
    "user_stack_bounds_cow",
    "user_stack_exec_payload",
    "exec_interp",
    "exec_dyn_link",
    "exec_dyn_libc",
    "exec_dyn_hole",
    "exec_date_dyn",
    "exec_dyn_link_missing",
    "exec_dyn_link_baddyn",
    "exec_dyn_m1",
    "exec_dyn_m2",
    "exec_dyn_m3",
    "exec_dyn_m4",
    "poll",
    "kqueue",
    "select_basic",
    "select_timeout",
    "select_multifd",
    "pledge_path_open",
)

_END_RE = re.compile(
    r"\[TEST\] END suite=systest total=(\d+) passed=(\d+) failed=(\d+) skipped=(\d+)"
)
_PASS_ID_RE = re.compile(r"^\[TEST\] PASS ([A-Za-z0-9_.-]+)\b", re.MULTILINE)
_BEGIN_ID_RE = re.compile(r"^\[TEST\] BEGIN ([A-Za-z0-9_.-]+)\b", re.MULTILINE)

# The per-leg budget is a FAILURE-DETECTION ceiling, not a runtime cost:
# the leg ends as soon as the guest prints the [TEST] END summary, so a
# generous ceiling only delays the detection of a real hang.  It has to
# cover the WHOLE suite, because the suite is what runs inside one
# budget.  Measured per-leg wall time for the 149-case aarch64 suite:
# ~81 s on a fast workstation, ~89 s on a normal CI runner (CI run
# 48724664563) and ~147 s on a loaded CI runner (CI run 48804020413).
# The old 150 s ceiling left ~1.02x headroom on the loaded runner, so
# the 2-CPU leg was killed at 148/149 cases and reported as
# "did not emit [TEST] END summary" — a runner-speed artifact, not a
# guest failure.  300 s keeps ~2x headroom over the slowest observed
# leg while still bounding a real hang.
DEFAULT_TIMEOUT_S = 300

# The protocol's historical terminal event is "end"; systest emits the
# suite-level lifecycle name "suite_end".  Both mean the guest is done, so
# the runner must stop QEMU immediately instead of burning the whole
# failure-detection budget.
TERMINAL_EVENT_TYPES = frozenset({"end", "suite_end"})


def is_terminal_event(payload: dict[str, Any]) -> bool:
    """Return True when a testchan payload closes the suite."""
    return (payload.get("ev") or payload.get("type")) in TERMINAL_EVENT_TYPES


from qemutests.boot_suite import (
    file_sha256 as _sha256_file,
    git_revision as _git_revision,
)


def build_qemu_cmd(
    *,
    qemu: str,
    cpus: int,
    memory: int,
    firmware: str,
    image: str,
    dtb_path: str,
    gic_version: int = 2,
    testchan_log: str | None = None,
    pvpanic: bool = False,
    qmp_socket: str | None = None,
) -> list[str]:
    if build_qemu_aarch64 is not None:
        return build_qemu_aarch64(
            firmware=firmware,
            image=image,
            cpus=cpus,
            dtb=dtb_path,
            snapshot=True,
            memory=memory,
            qemu=qemu,
            qmp_socket=qmp_socket,
            testchan_log=testchan_log,
            pvpanic=pvpanic,
            modern_virtio_mmio=True,
            gic_version=gic_version,
            extra=["-device", "ramfb"],
        )
    return [
        qemu,
        "-M", f"virt,gic-version={gic_version},acpi=off",
        "-cpu", "cortex-a53",
        "-smp", str(cpus),
        "-m", str(memory),
        "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
        "-global", "virtio-mmio.force-legacy=false",
        "-drive", f"if=none,file={image},format=raw,snapshot=on,id=disk",
        "-device", "virtio-blk-device,drive=disk",
        "-device", "virtio-rng-device",
        "-device", "ramfb",
        "-dtb", dtb_path,
        "-nographic",
        "-no-reboot",
    ]


def parse_systest_output(
    text: str,
    required_cases: tuple[str, ...] = REQUIRED_CASES,
) -> dict[str, Any]:
    """Validate systest serial output against protocol summary and required cases."""
    normalized = text.replace("\r", "")
    errors: list[str] = []
    fail_lines = [
        line
        for line in normalized.splitlines()
        if "[TEST] FAIL" in line or "[FAIL]" in line
    ]
    observed_pass_ids = sorted(set(_PASS_ID_RE.findall(normalized)))
    begin_ids = _BEGIN_ID_RE.findall(normalized)
    last_case = begin_ids[-1] if begin_ids else None

    m = _END_RE.search(normalized)
    if not m:
        errors.append("did not emit [TEST] END summary")
        return {
            "ok": False,
            "total": None,
            "passed": None,
            "failed": None,
            "skipped": None,
            "observed_pass_ids": observed_pass_ids,
            "fail_lines": fail_lines,
            "errors": errors,
            "last_case": last_case,
        }

    total, passed, failed, skipped = (int(x) for x in m.groups())
    if failed != 0:
        errors.append(
            f"nonzero failed count (total={total} passed={passed} failed={failed} skipped={skipped})"
        )
    if passed <= 0:
        errors.append("no passing cases reported")

    observed_set = set(observed_pass_ids)
    for required_case in required_cases:
        if required_case not in observed_set:
            errors.append(f"missing explicit [TEST] PASS {required_case}")

    return {
        "ok": not errors,
        "total": total,
        "passed": passed,
        "failed": failed,
        "skipped": skipped,
        "observed_pass_ids": observed_pass_ids,
        "fail_lines": fail_lines,
        "errors": errors,
        "last_case": last_case,
    }


_LAST_TESTCHAN_BYTES: Optional[bytes] = None
_LAST_FORENSICS: Optional[dict[str, Any]] = None
_LAST_PANIC_EVENT: Optional[dict[str, Any]] = None


def _execute_qemu_boot(
    *,
    qemu: str,
    cpus: int,
    memory: int,
    firmware: str,
    image: str,
    timeout: int,
    gic_version: int = 2,
) -> tuple[str, list[str], Optional[int], bool]:
    """Run one headless aarch64 QEMU virt boot via MachineSession and return serial text + metadata."""
    global _LAST_TESTCHAN_BYTES, _LAST_FORENSICS, _LAST_PANIC_EVENT
    _LAST_TESTCHAN_BYTES = None
    _LAST_FORENSICS = None
    _LAST_PANIC_EVENT = None
    with tempfile.TemporaryDirectory() as tmp:
        sparse = os.path.join(tmp, "virt.dtb.sparse")
        packed = os.path.join(tmp, "virt.dtb")
        subprocess.run(
            [
                qemu,
                "-M", f"virt,gic-version={gic_version}",
                "-cpu", "cortex-a53",
                "-smp", str(cpus),
                "-m", str(memory),
                "-machine", f"dumpdtb={sparse}",
                "-display", "none",
            ],
            check=True,
        )
        subprocess.run(
            ["dtc", "-I", "dtb", "-O", "dtb", "-o", packed, sparse],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        profile = MachineProfile(
            arch="aarch64",
            firmware=firmware,
            image=image,
            cpus=cpus,
            memory=memory,
            snapshot=True,
            pvpanic=True,
            modern_virtio_mmio=True,
            dtb=packed,
            qemu_bin=qemu,
            gic_version=gic_version,
            serial_stdin=True,
            extra_qemu_args=["-device", "ramfb"],
        )
        session = MachineSession(profile, run_dir=tmp)
        cmd = session.build_command()
        session.start()

        cow_sent = 0
        completed = False
        panicked = False
        stopped_by_runner = False
        deadline = time.monotonic() + timeout
        try:
            while time.monotonic() < deadline:
                serial_text = session.read_serial()
                while cow_sent < 4 and f"[COW TTY READY {cow_sent}]" in serial_text:
                    time.sleep(0.05)
                    try:
                        session.write_serial(b"COW!")
                    except OSError:
                        break
                    cow_sent += 1
                if session.qmp is not None:
                    for qev in session.qmp.poll_events():
                        if qev.get("event") == "GUEST_PANICKED":
                            _LAST_PANIC_EVENT = qev
                            _LAST_FORENSICS = session.capture_failure("guest_panicked", panic_event=qev)
                            panicked = True
                            stopped_by_runner = True
                            break
                    if panicked:
                        break
                for ev in session.reader.poll():
                    if is_terminal_event(ev.payload):
                        completed = True
                        stopped_by_runner = True
                        break
                if completed:
                    break
                if re.search(r"\[TEST\] END suite=systest [^\r\n]*\r?\n", serial_text):
                    completed = True
                    stopped_by_runner = True
                    break
                if session.proc is not None and session.proc.poll() is not None:
                    break
                time.sleep(0.1)

            if not completed and not panicked:
                reason = "timeout" if time.monotonic() >= deadline else "premature_exit"
                _LAST_FORENSICS = session.capture_failure(reason)
        finally:
            session.stop()

        final_text = session.read_serial()
        if session.testchan_log.exists():
            _LAST_TESTCHAN_BYTES = session.testchan_log.read_bytes()
        child_rc = session.returncode
        stopped_by_runner = stopped_by_runner or session.stopped_by_runner

    return final_text, cmd, child_rc, stopped_by_runner


def _write_archive(
    *,
    build_dir: str,
    profile: str,
    cpus: int,
    memory: int,
    firmware: str,
    image: str,
    cmd: list[str],
    serial_text: str,
    parsed: dict[str, Any],
    started_mono: float,
    utc_started_at: str,
    runner_exit_code: int,
    child_exit_code: Optional[int],
    stopped_by_runner: bool,
) -> Optional[Path]:
    if RunArchive is None or RunReport is None:
        return None
    try:
        archive = RunArchive.create(Path(build_dir), SUITE)
        stdout_path = archive.run_dir / "stdout.log"
        stderr_path = archive.run_dir / "stderr.log"
        stdout_path.write_text(serial_text, encoding="utf-8", errors="replace")
        testchan_path: Optional[str] = None
        if _LAST_TESTCHAN_BYTES:
            tc_file = archive.run_dir / "testchan.log"
            tc_file.write_bytes(_LAST_TESTCHAN_BYTES)
            testchan_path = str(tc_file)
        forensics_path: Optional[str] = None
        if _LAST_FORENSICS is not None:
            import json as _json
            for_file = archive.run_dir / "forensics.json"
            for_file.write_text(
                _json.dumps(_LAST_FORENSICS, indent=2, sort_keys=True),
                encoding="utf-8",
            )
            forensics_path = str(for_file)
        stderr_lines = list(parsed["fail_lines"]) + list(parsed["errors"])
        stderr_path.write_text(
            ("\n".join(stderr_lines) + "\n") if stderr_lines else "",
            encoding="utf-8",
        )
        rev, dirty = _git_revision()
        report = RunReport(
            schema_version=2,
            run_id=archive.run_dir.name,
            git_revision=rev,
            git_dirty=dirty,
            profile=profile,
            suite=SUITE,
            request=f"cpus={cpus}",
            declared_ids=set(REQUIRED_CASES),
            observed_ids=set(parsed["observed_pass_ids"]),
            argv=list(cmd),
            cpu_count=int(cpus),
            memory_mib=int(memory),
            tool_versions={},
            firmware_path=str(firmware),
            firmware_sha256_before=None,
            firmware_sha256_after=_sha256_file(firmware),
            image_path=str(image),
            image_sha256_before=None,
            image_sha256_after=_sha256_file(image),
            utc_started_at=utc_started_at,
            duration_s=max(0.0, time.monotonic() - started_mono),
            runner_exit_code=runner_exit_code,
            child_exit_code=child_exit_code,
            stopped_by_runner=stopped_by_runner,
            status="PASS" if parsed["ok"] else "FAIL",
            count_unit="case",
            outcomes=[
                {
                    "cpus": int(cpus),
                    "total": parsed["total"],
                    "passed": parsed["passed"],
                    "failed": parsed["failed"],
                    "skipped": parsed["skipped"],
                    "errors": list(parsed["errors"]),
                }
            ],
            stdout_log=str(stdout_path),
            stderr_log=str(stderr_path),
            testchan_log=testchan_path,
            forensics_json=forensics_path,
            failure_class=(None if parsed["ok"] else "systest_fail"),
            proto_version=(2 if testchan_path is not None else 1),
        )
        archive.write(report)
        return archive.run_dir
    except Exception as exc:  # evidence must never mask the test outcome
        print(f"[{SUITE}] warning: failed to write RunReport: {exc}", file=sys.stderr)
        return None


def run_once(
    *,
    image: str,
    firmware: str,
    qemu: str,
    cpus: int,
    memory: int,
    timeout: int,
    build_dir: Optional[str] = None,
    profile: str = "aarch64-clang",
    gic_version: int = 2,
    runner_fn: Optional[Callable[..., tuple[str, list[str], Optional[int], bool]]] = None,
) -> tuple[int, dict[str, Any]]:
    started_mono = time.monotonic()
    utc_started_at = datetime.now(timezone.utc).isoformat()
    fn = runner_fn or _execute_qemu_boot
    call_kwargs = dict(
        qemu=qemu,
        cpus=cpus,
        memory=memory,
        firmware=firmware,
        image=image,
        timeout=timeout,
    )
    if runner_fn is None:
        call_kwargs["gic_version"] = gic_version
    text, cmd, child_rc, stopped_by_runner = fn(**call_kwargs)
    parsed = parse_systest_output(text)
    if runner_fn is None and _LAST_PANIC_EVENT is not None:
        parsed["errors"].append(f"guest panicked (QMP GUEST_PANICKED): {_LAST_PANIC_EVENT}")
        parsed["ok"] = False
    if runner_fn is None and _LAST_TESTCHAN_BYTES and TestChanReader is not None:
        from qemutests.harness.proto_v2 import parse_testchan_bytes
        v2_res = parse_testchan_bytes(_LAST_TESTCHAN_BYTES)
        if v2_res.errors:
            parsed["errors"].extend(f"testchan v2 {e.kind}: {e.detail}" for e in v2_res.errors)
            parsed["ok"] = False
        if v2_res.failure_class:
            parsed["errors"].append(f"testchan v2 failure_class={v2_res.failure_class}")
            parsed["ok"] = False
        if v2_res.failed:
            parsed["errors"].append(f"testchan v2 failed cases: {v2_res.failed}")
            parsed["ok"] = False
    rc = 0 if parsed["ok"] else 1

    if build_dir:
        _write_archive(
            build_dir=build_dir,
            profile=profile,
            cpus=cpus,
            memory=memory,
            firmware=firmware,
            image=image,
            cmd=cmd,
            serial_text=text,
            parsed=parsed,
            started_mono=started_mono,
            utc_started_at=utc_started_at,
            runner_exit_code=rc,
            child_exit_code=child_rc,
            stopped_by_runner=stopped_by_runner,
        )

    if not parsed["ok"]:
        for line in parsed["fail_lines"]:
            print(line, file=sys.stderr)
        for err in parsed["errors"]:
            print(f"FAIL: aarch64 systest cpus={cpus} {err}", file=sys.stderr)
        if parsed["total"] is None:
            # No [TEST] END summary: the leg was cut off before the guest
            # finished the suite.  Name the budget, the elapsed time and
            # the last case the guest reached, so a truncated run is not
            # mistaken for a guest defect.
            elapsed = time.monotonic() - started_mono
            last_case = parsed.get("last_case") or "n/a"
            print(
                f"FAIL: aarch64 systest cpus={cpus} TRUNCATED after "
                f"{elapsed:.0f}s (budget {timeout}s, last case: {last_case})",
                file=sys.stderr,
            )
            print("\n".join(text.splitlines()[-30:]), file=sys.stderr)
        return 1, parsed

    print(
        f"PASS: aarch64 systest cpus={cpus} total={parsed['total']} "
        f"passed={parsed['passed']} failed={parsed['failed']} skipped={parsed['skipped']}"
    )
    return 0, parsed


def parse_args(argv: Optional[list[str]] = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Run OS01 systest on aarch64 QEMU")
    ap.add_argument("--image", required=True)
    ap.add_argument("--firmware", required=True)
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("--gic-version", type=int, choices=(2, 3), default=2)
    ap.add_argument("--cpus", type=int, nargs="+", default=[1])
    ap.add_argument("--memory", type=int, default=512)
    ap.add_argument("--timeout", type=int, default=DEFAULT_TIMEOUT_S)
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--profile", default="aarch64-clang")
    return ap.parse_args(argv)


def main(
    argv: Optional[list[str]] = None,
    *,
    runner_fn: Optional[Callable[..., tuple[str, list[str], Optional[int], bool]]] = None,
) -> int:
    args = parse_args(argv)
    for cpu in args.cpus:
        if cpu < 1:
            print(f"FAIL: invalid --cpus value {cpu}", file=sys.stderr)
            return 2

    for cpu in args.cpus:
        rc, _ = run_once(
            image=args.image,
            firmware=args.firmware,
            qemu=args.qemu,
            cpus=cpu,
            memory=args.memory,
            timeout=args.timeout,
            build_dir=args.build_dir,
            profile=args.profile,
            gic_version=args.gic_version,
            runner_fn=runner_fn,
        )
        if rc != 0:
            return rc

    if len(args.cpus) > 1:
        print(f"PASS: aarch64 systest matrix cpus={args.cpus}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
