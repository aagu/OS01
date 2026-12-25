"""Four-CPU ARCH-6 acceptance through MachineSession + testd (@OS01EV v=2).

The userspace-test image boots testd; this runner injects an ephemeral
``/etc/test.plan`` running ``/bin/test_arch6_fsstress`` and gates on:

  * percpu evidence from the kernel serial console (exactly one 4-CPU
    boot record),
  * twelve unique worker results followed by one final parent PASS in
    the step's captured stdout,
  * the testd step ``pass`` plus the suite ``end`` event on the
    @OS01EV v=2 stream.

Any FAIL or panic, malformed worker set or wrong CPU evidence fails
closed.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import os
import re
import sys
import tempfile
import time
from pathlib import Path
from typing import Callable, Optional

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402

FS_NAMES = ("ext2", "tmpfs", "vfat")
STEP_ID = "arch6-fsstress"
PERCPU_RE = re.compile(r"percpu: (\d+) CPU\(s\) registered")
WORKER_RE = re.compile(
    r"\[arch6-fsstress\] (ext2|tmpfs|vfat) worker(\d+) (PASS|FAIL)(?=$|\s|\()",
    re.MULTILINE,
)
FINAL_RE = re.compile(r"\[arch6-fsstress\] PASS\r?$", re.MULTILINE)
TERMINAL_RE = re.compile(r"\[arch6-fsstress\] (?:PASS|FAIL)\b")


@dataclass
class FsStressResult:
    passed: bool = False
    workers: dict = field(default_factory=dict)
    errors: list[str] = field(default_factory=list)


def parse_fsstress_log(log: str, expected_smp: int = 4,
                       expected_workers: int = 4) -> FsStressResult:
    result = FsStressResult()
    text = str(log)
    if "kernel panic" in text.lower() or "panic:" in text.lower():
        result.errors.append("Kernel panic detected")
    if re.search(r"\[arch6-fsstress\][^\n]*\bFAIL\b", text):
        result.errors.append("Failure marker detected")
    cpus = PERCPU_RE.findall(text)
    if len(cpus) != 1 or int(cpus[0]) != expected_smp:
        result.errors.append(f"Expected one {expected_smp}-CPU boot record, saw {cpus}")

    expected = {(fs, worker) for fs in FS_NAMES
                for worker in range(1, expected_workers + 1)}
    last_worker_end = 0
    for match in WORKER_RE.finditer(text):
        fs, worker, outcome = match.group(1), int(match.group(2)), match.group(3)
        key = fs, worker
        last_worker_end = match.end()
        if key not in expected:
            result.errors.append(f"Unexpected worker: {key}")
        elif key in result.workers:
            result.errors.append(f"Duplicate worker: {key}")
        else:
            result.workers[key] = outcome == "PASS"
    if set(result.workers) != expected or not all(result.workers.values()):
        result.errors.append("Required twelve-worker PASS set is incomplete")
    final = list(FINAL_RE.finditer(text))
    if len(final) != 1 or final[0].start() < last_worker_end:
        result.errors.append("Expected one final parent PASS after all worker results")
    result.passed = not result.errors
    return result


def resolve_smp(smp: Optional[str], qemu_smp: Optional[str]) -> str:
    if smp != "4":
        raise ValueError(f"SUITE=arch6-fsstress requires SMP=4, got {smp!r}")
    if qemu_smp not in (None, "", "4"):
        raise ValueError(f"QEMU_SMP={qemu_smp!r} conflicts with SMP=4")
    return "4"


ARCH6_FSSTRESS_PLAN = (
    f"suite={STEP_ID}\n"
    "step id=" + STEP_ID + " timeout={timeout} cmd=/bin/test_arch6_fsstress\n"
)


def run_arch6_fsstress(
    *,
    image_path: str,
    firmware_path: str,
    smp: int = 4,
    timeout: int = 180,
    session_factory: Optional[Callable] = None,
) -> FsStressResult:
    try:
        resolve_smp(str(smp), None)
    except ValueError as error:
        result = FsStressResult()
        result.errors.append(str(error))
        return result

    result = FsStressResult()
    image_p = Path(image_path).resolve()
    fw_p = Path(firmware_path).resolve()
    if not image_p.exists():
        result.errors.append(f"Image not found: {image_p}")
        return result
    if not fw_p.exists():
        result.errors.append(f"Firmware not found: {fw_p}")
        return result

    factory = session_factory or MachineSession
    with tempfile.TemporaryDirectory(prefix="os01-arch6-") as tmp:
        run_dir = Path(tmp)
        profile = MachineProfile(
            arch="x86_64",
            firmware=str(fw_p),
            image=str(image_p),
            cpus=smp,
            memory="512",
            snapshot=True,
            pvpanic=True,
            plan_text=ARCH6_FSSTRESS_PLAN.format(timeout=max(1, int(timeout))),
            extra_qemu_args=["-no-reboot", "-no-shutdown"],
        )
        sess = factory(profile, run_dir=run_dir)
        try:
            sess.start()
            end_ev = sess.wait_for_event("end", timeout=float(timeout))
            # Observation window: a post-completion kernel panic must still
            # fail the run, so give the serial console 1s to settle before
            # the evidence read (mirrors the legacy observe(1.0) contract).
            time.sleep(1.0)
            v2 = sess.finish_testchan()
            step_out = sess.get_step_output(STEP_ID)
            serial_path = Path(getattr(sess, "serial_log", ""))
            serial_text = serial_path.read_text(errors="replace") if serial_path.is_file() else ""
            parsed = parse_fsstress_log(serial_text + step_out)
            result.workers = parsed.workers
            result.errors.extend(parsed.errors)
            if end_ev is None:
                result.errors.append("Timed out waiting for testd v2 END event")
            if v2.failure_class:
                result.errors.append(f"v2 failure_class={v2.failure_class}")
            for perr in v2.errors:
                result.errors.append(f"v2 {perr.kind}: {perr.detail}")
            if STEP_ID not in v2.passed:
                result.errors.append("Missing testd step pass event for arch6-fsstress")
            result.passed = not result.errors
            if not result.passed:
                sess.capture_failure("; ".join(result.errors[:3]))
        except Exception as exc:
            sess.capture_failure(f"runner_error:{exc}")
            result.errors.append(f"QEMU execution error: {exc}")
            result.passed = False
        finally:
            sess.stop()

    return result


def test_arch6_fsstress(tester) -> bool:
    """Entry point for qemutests/run_test.py dispatch."""
    image = getattr(tester, "disk_img", None)
    firmware = getattr(tester, "firmware", None)
    smp = int(getattr(tester, "_effective_smp", None) or 4)

    if not image or not firmware:
        print("[arch6-fsstress] ERROR: missing disk_img or firmware in tester", file=sys.stderr)
        return False

    print(f"[arch6-fsstress] Running MachineSession v2 test (SMP={smp}, image={image})...")
    started = time.monotonic()
    res = run_arch6_fsstress(
        image_path=str(image),
        firmware_path=str(firmware),
        smp=smp,
        timeout=int(getattr(tester, "timeout", 180)),
    )
    build_dir = getattr(tester, "build_dir", None) or os.environ.get("OS01_BUILD_DIR")
    if build_dir:
        try:
            from qemutests.boot_suite import write_suite_report
            from qemutests.harness.result import RunArchive
            archive = RunArchive.create(Path(build_dir), "arch6-fsstress")
            write_suite_report(
                archive,
                suite="arch6-fsstress",
                argv=sys.argv,
                profile=os.environ.get("OS01_PROFILE", "x86_64-clang"),
                session=None,
                started_monotonic=started,
                status="PASS" if res.passed else "FAIL",
                runner_exit_code=0 if res.passed else 1,
                errors=list(res.errors),
                cpu=smp,
                memory_mib=512,
                firmware=str(firmware),
                image=str(image),
                failure_class=None if res.passed else "arch6_fsstress_fail",
                proto_version=2,
                warn_only=True,
            )
        except Exception as exc:  # noqa: BLE001
            print(f"[arch6-fsstress] warning: failed to write RunReport: {exc}", file=sys.stderr)
    if res.passed:
        print("[arch6-fsstress] All 12 worker results and final parent PASS verified")
        return True
    for error in res.errors:
        print(f"[arch6-fsstress] FAIL: {error}", file=sys.stderr)
    return False
