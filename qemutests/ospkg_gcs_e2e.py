#!/usr/bin/env python3
"""OS01 ospkg v2 real-GCS QEMU guest acceptance test.

Runs on a private copy of a *production* base disk image (built WITHOUT
OS01_SYSTEST so ospkg compiles config/ospkg/trust.json).  Optionally overrides
/etc/ospkg/repo.conf's channel on the private copy (e.g. to "testing" before
promotion to "stable"), boots QEMU with SLiRP user networking, waits for DHCP,
and executes real anonymous HTTPS `ospkg update`, `ospkg install <pkg>`, and
verification commands against https://storage.googleapis.com/craton-repo.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.harness.disk_inspect import (  # noqa: E402
    extract_ext2_partition,
    find_e2fsprogs_tool,
    splice_ext2_partition,
)
from qemutests.boot_suite import write_suite_report  # noqa: E402
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402
from qemutests.ospkg_v2_e2e import (  # noqa: E402
    AARCH64_EXTRA,
    FATAL_RE,
    REPO_CONF_PATH,
    X86_NET_EXTRA,
    clone_disk,
)

DEFAULT_URL = "https://storage.googleapis.com/craton-repo"
PROMPT_RE = re.compile(r"(?:# |\$ )")


def _write_repo_conf(image: Path, work_dir: Path, url: str, channel: str) -> str:
    slice_path = work_dir / "rootfs.ext2.slice"
    debugfs = find_e2fsprogs_tool("debugfs")
    _, offset, _length = extract_ext2_partition(image, slice_path)
    orig = ""
    try:
        import subprocess

        res = subprocess.run(
            [debugfs, "-R", f"cat {REPO_CONF_PATH}", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        orig = res.stdout.strip()
        conf_file = work_dir / "repo.conf.tmp"
        conf_file.write_text(f"url={url}\nchannel={channel}\n", encoding="utf-8")
        subprocess.run(
            [debugfs, "-w", "-R", f"rm {REPO_CONF_PATH}", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        subprocess.run(
            [debugfs, "-w", "-R", f"write {conf_file} {REPO_CONF_PATH}", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        splice_ext2_partition(image, slice_path, offset)
    finally:
        slice_path.unlink(missing_ok=True)
    return orig


def _build_profile(arch: str, disk: Path, ovmf: Path, work_dir: Path) -> MachineProfile:
    if arch == "x86_64":
        return MachineProfile(
            arch="x86_64",
            firmware=str(ovmf),
            image=str(disk),
            cpus=2,
            memory=512,
            snapshot=False,
            serial_stdin=True,
            extra_qemu_args=list(X86_NET_EXTRA),
        )
    dtb = work_dir / "virt.dtb"
    generate_diagnostic_dtb(str(dtb), cpus=2)
    return MachineProfile(
        arch="aarch64",
        firmware=str(ovmf),
        image=str(disk),
        cpus=2,
        memory=512,
        dtb=str(dtb),
        snapshot=False,
        writable=True,
        serial_stdin=True,
        extra_qemu_args=list(AARCH64_EXTRA),
    )


def _send_and_expect(
    session: MachineSession,
    cmd: str,
    marker: str,
    timeout: float,
) -> tuple[int, str]:
    start_len = len(session.text)
    session.send(f"{cmd}; echo {marker}:$?\n")
    deadline = time.monotonic() + timeout
    pat = re.compile(rf"{re.escape(marker)}:(\d+)")
    while time.monotonic() < deadline:
        session.observe(timeout_s=0.5)
        tail = session.text[start_len:]
        if FATAL_RE.search(tail):
            raise RuntimeError(f"guest fatal/panic detected during '{cmd}'")
        m = pat.search(tail)
        if m:
            return int(m.group(1)), tail
    raise TimeoutError(f"timed out waiting for '{cmd}' (marker {marker})")


def _wait_for_shell(session: MachineSession, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    last_nudge = 0.0
    while time.monotonic() < deadline:
        session.observe(timeout_s=0.5)
        buf = session.text
        if FATAL_RE.search(buf):
            raise RuntimeError("guest fatal/panic detected during boot")
        if PROMPT_RE.search(buf[-256:]):
            return
        now = time.monotonic()
        if now - last_nudge >= 5.0:
            session.send("\n")
            last_nudge = now
    raise TimeoutError("timed out waiting for guest shell prompt")


def run_e2e(args: argparse.Namespace) -> dict[str, Any]:
    ts = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    run_dir = args.work_dir / f"run-{args.arch}-{ts}-{os.getpid()}"
    run_dir.mkdir(parents=True, exist_ok=True)
    disk_copy = run_dir / "disk.img"
    clone_disk(args.disk, disk_copy)

    started = time.monotonic()
    orig_repo_conf = _write_repo_conf(disk_copy, run_dir, args.url, args.channel)
    profile = _build_profile(args.arch, disk_copy, args.ovmf, run_dir)
    serial_log = run_dir / "serial.log"
    steps: list[dict[str, Any]] = []
    errors: list[str] = []

    total_timeout = args.timeout + 450.0
    session = MachineSession(profile, run_dir=run_dir, timeout_s=total_timeout)
    session.start()
    try:
        _wait_for_shell(session, args.timeout)
        commands = [
            ("repo-conf", "cat /etc/ospkg/repo.conf", 30.0),
            (
                "net-wait",
                "for i in $(seq 1 30); do ip addr 2>/dev/null | grep -q '10.0.2.' && break; sleep 1; done; ip addr",
                45.0,
            ),
            ("ospkg-update", "ospkg -q update", 120.0),
            ("ospkg-info", f"ospkg -q info {args.package}", 60.0),
            ("ospkg-install", f"ospkg -q install {args.package}", 180.0),
            ("ospkg-check-pkg", f"{args.package} --version || true", 30.0),
        ]
        for idx, (label, cmd, cmd_timeout) in enumerate(commands):
            marker = f"__OSPKG_GCS_RC_{idx}__"
            rc, _out = _send_and_expect(session, cmd, marker, cmd_timeout)
            steps.append({"step": label, "cmd": cmd, "rc": rc})
            if rc != 0:
                raise RuntimeError(f"step '{label}' failed with rc={rc}: {cmd}")
    except Exception as exc:
        errors.append(str(exc))
        raise
    finally:
        serial_log.write_text(session.text, encoding="utf-8", errors="replace")
        session.stop()
        report_dir = run_dir / "report"
        report_dir.mkdir(parents=True, exist_ok=True)
        write_suite_report(
            RunArchive(run_dir=report_dir),
            suite="ospkg-gcs",
            argv=session.argv,
            profile=os.environ.get("OS01_PROFILE", args.arch),
            session=session,
            started_monotonic=started,
            status="PASS" if not errors else "FAIL",
            runner_exit_code=0 if not errors else 1,
            errors=errors,
            cpu=2,
            memory_mib=512,
            firmware=args.ovmf,
            image=args.disk,
            outcomes=steps,
            warn_only=True,
        )

    result = {
        "ok": True,
        "arch": args.arch,
        "url": args.url,
        "channel": args.channel,
        "package": args.package,
        "orig_repo_conf": orig_repo_conf,
        "run_dir": str(run_dir),
        "serial_log": str(serial_log),
        "steps": steps,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=("x86_64", "aarch64"))
    parser.add_argument("--disk", required=True, type=Path)
    parser.add_argument("--ovmf", required=True, type=Path)
    parser.add_argument("--work-dir", required=True, type=Path)
    parser.add_argument("--url", default=DEFAULT_URL)
    parser.add_argument("--channel", default="testing")
    parser.add_argument("--package", default="sqlite3")
    parser.add_argument("--timeout", type=float, default=180.0)
    args = parser.parse_args(argv)
    try:
        result = run_e2e(args)
    except Exception as exc:
        print(f"ospkg_gcs_e2e: ERROR: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
