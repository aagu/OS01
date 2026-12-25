"""Shared boot-suite report writer and case-loop runner."""

from __future__ import annotations

import hashlib
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Iterable

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

try:
    from qemutests.harness.result import (
        RUN_REPORT_SCHEMA_VERSION_V2,
        RunArchive,
        RunReport,
    )
except ImportError:  # pragma: no cover
    RUN_REPORT_SCHEMA_VERSION_V2 = 2
    RunArchive = None  # type: ignore[assignment]
    RunReport = None  # type: ignore[assignment]


def file_sha256(path: str | Path | None) -> str | None:
    if path is None:
        return None
    try:
        h = hashlib.sha256()
        with open(path, "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 20), b""):
                h.update(chunk)
        return h.hexdigest()
    except (OSError, TypeError):
        return None


def git_revision() -> tuple[str, bool]:
    rev, dirty = "unknown", False
    try:
        r = subprocess.run(["git", "rev-parse", "HEAD"], cwd=_ROOT,
                           capture_output=True, text=True, timeout=5)
        if r.returncode == 0 and r.stdout.strip():
            rev = r.stdout.strip()
        d = subprocess.run(["git", "status", "--porcelain"], cwd=_ROOT,
                           capture_output=True, text=True, timeout=5)
        if d.returncode == 0:
            dirty = bool(d.stdout.strip())
    except (OSError, subprocess.TimeoutExpired):
        pass
    return rev, dirty


def write_suite_report(
    archive,
    *,
    suite: str,
    argv: Iterable[str],
    profile: str,
    session: Any,
    started_monotonic: float,
    status: str,
    runner_exit_code: int,
    errors: Iterable[str],
    cpu: int = 1,
    memory_mib: int = 512,
    firmware: str | Path | None = None,
    image: str | Path | None = None,
    firmware_sha256_before: str | None = None,
    image_sha256_before: str | None = None,
    firmware_sha256_after: str | None = None,
    image_sha256_after: str | None = None,
    stopped_by_runner: bool | None = None,
    extra: dict[str, Any] | None = None,
    warn_only: bool = False,
    declared_ids: Any = None,
    observed_ids: Any = None,
    count_unit: str = "suite",
    outcomes: list[dict[str, Any]] | None = None,
    stdout_log: str | None = None,
    stderr_log: str | None = None,
    child_exit_code: int | None = None,
    skip_git: bool = False,
    schema_version: int = RUN_REPORT_SCHEMA_VERSION_V2,
    testchan_log: str | None = None,
    forensics_json: str | None = None,
    failure_class: str | None = None,
    proto_version: int | None = None,
) -> bool:
    """Persist a suite-unit RunReport (defaults to schema_version=2)."""
    if archive is None or RunReport is None:
        return True
    try:
        rev, dirty = ("unknown", False) if skip_git else git_revision()
        final_outcomes = outcomes
        if final_outcomes is None:
            final_outcomes = [{"errors": list(errors)}]
            if extra:
                final_outcomes[0].update(extra)
        fw_path = str(Path(firmware).resolve()) if firmware else None
        img_path = str(Path(image).resolve()) if image else None
        resolved_testchan = testchan_log
        if resolved_testchan is None:
            candidate_tc = archive.run_dir / "testchan.log"
            if candidate_tc.is_file():
                resolved_testchan = str(candidate_tc)
        resolved_forensics = forensics_json
        if resolved_forensics is None:
            candidate_for = archive.run_dir / "forensics.json"
            if candidate_for.is_file():
                resolved_forensics = str(candidate_for)
        resolved_proto = proto_version
        if resolved_proto is None and resolved_testchan is not None:
            resolved_proto = 2
        report = RunReport(
            schema_version=schema_version,
            run_id=archive.run_dir.name,
            git_revision=rev,
            git_dirty=dirty,
            profile=profile,
            suite=suite,
            request=None,
            declared_ids=declared_ids,
            observed_ids=observed_ids,
            argv=list(argv),
            cpu_count=int(cpu),
            memory_mib=int(memory_mib),
            tool_versions={},
            firmware_path=fw_path,
            firmware_sha256_before=firmware_sha256_before,
            firmware_sha256_after=(
                firmware_sha256_after if firmware_sha256_after is not None else file_sha256(firmware)
            ),
            image_path=img_path,
            image_sha256_before=image_sha256_before,
            image_sha256_after=(
                image_sha256_after if image_sha256_after is not None else file_sha256(image)
            ),
            utc_started_at=datetime.now(timezone.utc).isoformat(),
            duration_s=max(0.0, time.monotonic() - started_monotonic),
            runner_exit_code=runner_exit_code,
            child_exit_code=(
                child_exit_code
                if child_exit_code is not None
                else (getattr(session, "returncode", None) if session is not None else None)
            ),
            stopped_by_runner=(
                bool(stopped_by_runner)
                if stopped_by_runner is not None
                else bool(session is not None and getattr(session, "stopped_by_runner", False))
            ),
            status=status,
            count_unit=count_unit,
            outcomes=final_outcomes,
            stdout_log=stdout_log or str(archive.run_dir / "stdout.log"),
            stderr_log=stderr_log or str(archive.run_dir / "stderr.log"),
            testchan_log=resolved_testchan,
            forensics_json=resolved_forensics,
            failure_class=failure_class,
            proto_version=resolved_proto,
        )
        archive.write(report)
        return True
    except Exception as exc:  # noqa: BLE001
        level = "warning" if warn_only else "ERROR"
        print(f"[{suite}] {level}: failed to write RunReport: {exc}",
              file=sys.stderr)
        return warn_only


def run_cases(
    cases: Iterable[Any],
    runner_fn: Callable[[Any], int],
    report_dir: str | Path | None = None,
    *,
    suite: str = "boot-suite",
    profile: str = "x86_64-clang",
    cpu: int = 1,
) -> int:
    """Run ``runner_fn`` over ``cases`` and optionally write a suite RunReport."""
    started = time.monotonic()
    errors: list[str] = []
    worst_rc = 0
    for case in cases:
        rc = int(runner_fn(case))
        if rc != 0:
            errors.append(f"case {case!r} exited with code {rc}")
            if rc == 2 or worst_rc == 0:
                worst_rc = rc

    status = "PASS" if worst_rc == 0 else ("ERROR" if worst_rc == 2 else "FAIL")
    if report_dir is not None and RunArchive is not None and RunReport is not None:
        rdir = Path(report_dir)
        rdir.mkdir(parents=True, exist_ok=True)
        archive = RunArchive(run_dir=rdir)
        write_suite_report(
            archive,
            suite=suite,
            argv=[],
            profile=profile,
            session=None,
            started_monotonic=started,
            status=status,
            runner_exit_code=worst_rc,
            errors=errors,
            cpu=cpu,
        )
    return worst_rc
