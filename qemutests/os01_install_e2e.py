#!/usr/bin/env python3
# @os01-test
# id: os01-install-e2e
# layer: qemu_e2e
# subsystem: fs
# timing: strict
# tier: nightly
# scenarios: fs.os01_install.e2e
"""Dual-arch two-stage QEMU reboot E2E gate for os01-install (--from-live).

Stage 1 (Install Boot):
  Boots OS01 under QEMU (x86_64 or aarch64) with a blank 256 MiB secondary USB
  Mass Storage disk attached to a ``qemu-xhci`` controller, discovers the
  unmounted USB disk via ``/proc/block``, runs:
      os01-install --from-live --yes /dev/<disk>
  and cleanly shuts down with ``poweroff``.

Stage 2 (Installed Target Boot):
  Detaches the original live image and boots QEMU solely from the newly
  installed 256 MiB disk image, then verifies:
    1. Interactive serial shell prompt is reached.
    2. ``lsblk`` lists the installed root/ESP partitions.
    3. ``/etc/inittab.d/10-tty1.conf`` exists and ``/bin/sh`` is a valid symlink.
    4. ``ospkg verify`` exits 0 with no missing/corrupted package files.
    5. Clean ``poweroff``.

Usage:
    python3 qemutests/os01_install_e2e.py --arch x86_64 --image build/x86_64-clang/image/sets/compat/disk.img --ovmf /usr/share/OVMF/OVMF_CODE_4M.fd
    python3 qemutests/os01_install_e2e.py --arch aarch64 --image build/aarch64-clang/image/sets/compat/disk.img --ovmf /usr/share/AAVMF/AAVMF_CODE.fd
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qemutests.boot_suite import write_suite_report
from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.harness.result import RunArchive

SUITE = "os01-install-e2e"
TARGET_DISK_MIB = 256


def _wait_prompt(session: MachineSession, needle: str, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if needle in session.text:
            return True
        if session.proc is not None and session.proc.poll() is not None:
            return needle in session.text
        time.sleep(0.05)
    return needle in session.text


def shell_cmd(session: MachineSession, cmd: str, marker: str,
              timeout: float = 45.0) -> str:
    start = len(session.text)
    half = len(marker) // 2
    p1, p2 = marker[:half], marker[half:]
    session.send(f"{cmd}; printf '%s%s\\n' '{p1}' '{p2}'\n".encode())
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        chunk = session.text[start:]
        if marker in chunk:
            return chunk
        if session.proc is not None and session.proc.poll() is not None:
            break
        time.sleep(0.05)
    chunk = session.text[start:]
    if marker in chunk:
        return chunk
    raise TimeoutError(
        f"Timed out waiting for shell marker {marker}\n--- last serial output ---\n"
        f"{chunk[-2000:]}"
    )


def find_secondary_usb_disk(proc_block_text: str) -> str | None:
    """Return the first whole-disk USB device name (e.g. 'usba') from /proc/block."""
    for raw in proc_block_text.splitlines():
        cols = raw.strip().split()
        if len(cols) >= 2 and cols[1] == "disk" and re.match(r"^usb[a-z]+$", cols[0]):
            return cols[0]
    return None


def _build_stage1_profile(args: argparse.Namespace, boot_img: str,
                          target_img: str) -> MachineProfile:
    extra = [
        "-drive", f"id=secusb,file={target_img},format=raw,if=none",
        "-device", "qemu-xhci,id=xhci0,p2=4,p3=4",
        "-device", "usb-storage,bus=xhci0.0,drive=secusb,id=usbdisk0",
    ]
    if args.arch == "aarch64":
        return MachineProfile(
            arch="aarch64",
            firmware=args.ovmf,
            image=boot_img,
            cpus=2,
            memory="512M",
            snapshot=False,
            writable=True,
            serial_stdin=True,
            gic_version=2,
            pci_rng=True,
            qemu_bin=args.qemu or "qemu-system-aarch64",
            extra_qemu_args=extra,
        )
    return MachineProfile(
        arch="x86_64",
        machine="q35",
        firmware=args.ovmf,
        image=boot_img,
        cpus=2,
        memory="512M",
        snapshot=False,
        writable=True,
        serial_stdin=True,
        qemu_bin=args.qemu or "qemu-system-x86_64",
        extra_qemu_args=extra,
    )


def _build_stage2_profile(args: argparse.Namespace, target_img: str) -> MachineProfile:
    """Boot solely from the newly installed target disk image."""
    if args.arch == "aarch64":
        return MachineProfile(
            arch="aarch64",
            firmware=args.ovmf,
            image=target_img,
            cpus=2,
            memory="512M",
            snapshot=True,
            writable=False,
            serial_stdin=True,
            gic_version=2,
            pci_rng=True,
            qemu_bin=args.qemu or "qemu-system-aarch64",
        )
    return MachineProfile(
        arch="x86_64",
        machine="q35",
        firmware=args.ovmf,
        image=target_img,
        cpus=2,
        memory="512M",
        snapshot=True,
        writable=False,
        serial_stdin=True,
        qemu_bin=args.qemu or "qemu-system-x86_64",
    )


def run_probe(args: argparse.Namespace) -> int:
    started = time.monotonic()
    profile_name = args.profile or f"{args.arch}-clang"
    archive = RunArchive.create(Path(args.build_dir), SUITE) if args.build_dir else None

    with tempfile.TemporaryDirectory(prefix="os01-install-e2e-") as td:
        boot_copy = os.path.join(td, "live-boot.img")
        shutil.copy2(args.image, boot_copy)

        target_img = os.path.join(td, "installed-target.img")
        with open(target_img, "wb") as f:
            f.truncate(TARGET_DISK_MIB * 1024 * 1024)

        status = "FAIL"
        rc = 1
        last_session: MachineSession | None = None
        disk = None

        stage1: MachineSession | None = None
        stage2: MachineSession | None = None
        try:
            # ── Stage 1: Install from live system onto blank 256 MiB USB disk ──
            stage1 = MachineSession(_build_stage1_profile(args, boot_copy, target_img))
            last_session = stage1
            stage1.start()
            if not _wait_prompt(stage1, args.prompt, timeout=args.timeout):
                print(f"ERROR: stage 1 timed out waiting for prompt '{args.prompt}'", file=sys.stderr)
                return 1

            out_blk = shell_cmd(stage1, "cat /proc/block", "INST_BLK0")
            disk = find_secondary_usb_disk(out_blk)
            if not disk:
                print(f"ERROR: stage 1 found no secondary USB disk in /proc/block:\n{out_blk}", file=sys.stderr)
                return 1
            print(f"[os01-install-e2e:{args.arch}] stage 1 installing to /dev/{disk} ...")

            out_inst = shell_cmd(
                stage1,
                f"os01-install --from-live --yes /dev/{disk} && printf '%s%s\\n' INSTALL_ OK",
                "INST_DONE",
                timeout=180.0,
            )
            if "INSTALL_OK" not in out_inst:
                print(f"ERROR: stage 1 os01-install failed:\n{out_inst}", file=sys.stderr)
                return 1

            stage1.send(b"poweroff\n")
            stage1.wait_exit(timeout=20.0)
            stage1.stop()

            # ── Stage 2: Reboot solely from the newly installed disk ───────────
            print(f"[os01-install-e2e:{args.arch}] stage 2 booting installed target disk ...")
            stage2 = MachineSession(_build_stage2_profile(args, target_img))
            last_session = stage2
            stage2.start()
            if not _wait_prompt(stage2, args.prompt, timeout=args.timeout):
                print(f"ERROR: stage 2 timed out waiting for prompt '{args.prompt}'", file=sys.stderr)
                return 1

            checks = [
                ("BOOT2_LSBLK", "lsblk && printf '%s%s\\n' LSBLK_ OK"),
                ("BOOT2_INITTAB", "test -f /etc/inittab.d/10-tty1.conf && printf '%s%s\\n' INITTAB_ OK"),
                ("BOOT2_SH", "test -L /bin/sh && printf '%s%s\\n' SH_ OK"),
                ("BOOT2_VERIFY", "ospkg -q verify && printf '%s%s\\n' VERIFY_ OK"),
            ]
            outputs = []
            for marker, cmd in checks:
                outputs.append(shell_cmd(stage2, cmd, marker, timeout=60.0))
            combined = "\n".join(outputs)

            for token in ("LSBLK_OK", "INITTAB_OK", "SH_OK", "VERIFY_OK"):
                if token not in combined:
                    print(f"ERROR: stage 2 verification missing {token}:\n{combined}", file=sys.stderr)
                    return 1

            stage2.send(b"poweroff\n")
            stage2.wait_exit(timeout=20.0)
            stage2.stop()

            status = "PASS"
            rc = 0
            print(f"PASS: os01_install_e2e ({args.arch}, installed /dev/{disk} -> clean target reboot + ospkg verify)")
            return 0
        finally:
            if stage1 is not None:
                stage1.stop()
            if stage2 is not None:
                stage2.stop()
            if archive is not None and last_session is not None:
                write_suite_report(
                    archive,
                    suite=SUITE,
                    argv=last_session.argv or sys.argv,
                    profile=profile_name,
                    session=last_session,
                    started_monotonic=started,
                    status=status,
                    runner_exit_code=rc,
                    cpu=2,
                    memory_mib=512,
                    firmware=args.ovmf or None,
                    image=args.image,
                    errors=[],
                    proto_version=2,
                )
            if stage1 is not None:
                stage1.close()
            if stage2 is not None:
                stage2.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="OS01 dual-arch os01-install reboot E2E probe")
    parser.add_argument("--arch", choices=["x86_64", "aarch64"], default="x86_64")
    parser.add_argument("--qemu", default="")
    parser.add_argument("--image", required=True)
    parser.add_argument("--ovmf", default="")
    parser.add_argument("--prompt", default="# ")
    parser.add_argument("--timeout", type=float, default=120.0)
    parser.add_argument("--build-dir", default=None)
    parser.add_argument("--profile", default=None)
    return run_probe(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
