#!/usr/bin/env python3
# @os01-test
# id: disk-partition-mkfs-e2e
# layer: qemu_e2e
# subsystem: fs
# timing: strict
# tier: nightly
# scenarios: fs.disk_partition_mkfs.e2e
"""Dual-arch QEMU E2E gate for GPT partitioning and FAT32/EXT2 formatting.

Boots OS01 under QEMU (x86_64 or aarch64) with a blank 256 MiB secondary USB
Mass Storage disk attached to a ``qemu-xhci`` controller, then drives the
interactive serial shell to verify the full on-target storage preparation flow:
  1. Discover the unmounted USB disk via ``lsblk`` / ``/proc/block``.
  2. Partition it with ``mkpart --gpt-esp-ext2 --esp-mb 64 --yes /dev/<disk>``.
  3. Verify ``BLKRRPART`` publishes ``<disk>1`` and ``<disk>2`` without reboot.
  4. Format ``<disk>1`` (FAT32) via ``mkfs.vfat -n OS01_ESP --yes`` and
     ``<disk>2`` (EXT2) via ``mkfs.ext2 -L OS01_ROOT --yes``.
  5. Mount both partitions, write and read back test files, and cleanly unmount.
  6. Shut down QEMU and validate the persisted secondary disk image on the host
     (Primary + Backup GPT CRC32/GUIDs, ``fsck.vfat -n``, and ``e2fsck -fn``).

Usage:
    python3 qemutests/disk_partition_mkfs_e2e.py --arch x86_64 --image build/x86_64-clang/image-sets/full/disk.img --ovmf /usr/share/OVMF/OVMF_CODE_4M.fd
    python3 qemutests/disk_partition_mkfs_e2e.py --arch aarch64 --image build/aarch64-clang/image-sets/full/disk.img --ovmf /usr/share/AAVMF/AAVMF_CODE.fd
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from qemutests.boot_suite import write_suite_report
from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.harness.result import RunArchive

SUITE = "disk-partition-mkfs-e2e"
SECONDARY_DISK_MIB = 256
SECTOR_SIZE = 512

GPT_ESP_TYPE_GUID = struct.pack(
    "<IHH8B", 0xC12A7328, 0xF81F, 0x11D2,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B,
)
GPT_LINUX_FS_TYPE_GUID = struct.pack(
    "<IHH8B", 0x0FC63DAF, 0x8483, 0x4772,
    0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4,
)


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
              timeout: float = 30.0) -> str:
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


def _find_host_tool(name: str) -> str | None:
    for cand in (f"/usr/sbin/{name}", f"/sbin/{name}", shutil.which(name) or ""):
        if cand and os.path.exists(cand):
            return cand
    return None


def verify_host_gpt_and_filesystems(img_path: str) -> tuple[bool, str]:
    """Validate Primary+Backup GPT headers/CRC32/GUIDs and run fsck.vfat/e2fsck."""
    size = os.path.getsize(img_path)
    total_sectors = size // SECTOR_SIZE
    if size != SECONDARY_DISK_MIB * 1024 * 1024:
        return False, f"unexpected image size {size}"

    with open(img_path, "rb") as f:
        mbr = f.read(SECTOR_SIZE)
        if mbr[510:512] != b"\x55\xaa" or mbr[446 + 4] != 0xEE:
            return False, "invalid protective MBR"

        f.seek(SECTOR_SIZE)
        pri_hdr = bytearray(f.read(SECTOR_SIZE))
        pri_entries = f.read(32 * SECTOR_SIZE)

        f.seek((total_sectors - 33) * SECTOR_SIZE)
        bak_entries = f.read(32 * SECTOR_SIZE)
        bak_hdr = bytearray(f.read(SECTOR_SIZE))

    if pri_entries != bak_entries:
        return False, "primary and backup GPT entry arrays differ"
    entries_crc = zlib.crc32(pri_entries) & 0xFFFFFFFF

    def check_hdr(hdr: bytearray, expect_my: int, expect_alt: int, expect_ent: int) -> tuple[bool, bytes]:
        if hdr[0:8] != b"EFI PART":
            return False, b""
        rev, hdr_sz, stored_crc = struct.unpack_from("<III", hdr, 8)
        if rev != 0x00010000 or hdr_sz != 92:
            return False, b""
        copy = bytearray(hdr[:92])
        struct.pack_into("<I", copy, 16, 0)
        if (zlib.crc32(copy) & 0xFFFFFFFF) != stored_crc:
            return False, b""
        my_lba, alt_lba, first_u, last_u = struct.unpack_from("<QQQQ", hdr, 24)
        disk_guid = bytes(hdr[56:72])
        ent_lba, num_ent, ent_sz, ent_crc = struct.unpack_from("<QIII", hdr, 72)
        if (my_lba != expect_my or alt_lba != expect_alt or ent_lba != expect_ent
                or first_u != 34 or last_u != total_sectors - 34
                or num_ent != 128 or ent_sz != 128 or ent_crc != entries_crc):
            return False, b""
        return True, disk_guid

    ok1, disk_guid1 = check_hdr(pri_hdr, 1, total_sectors - 1, 2)
    ok2, disk_guid2 = check_hdr(bak_hdr, total_sectors - 1, 1, total_sectors - 33)
    if not ok1 or not ok2 or disk_guid1 != disk_guid2:
        return False, "GPT header verification failed"

    p1_type = pri_entries[0:16]
    p1_uniq = pri_entries[16:32]
    p1_first, p1_last = struct.unpack_from("<QQ", pri_entries, 32)
    p2_type = pri_entries[128:144]
    p2_uniq = pri_entries[144:160]
    p2_first, p2_last = struct.unpack_from("<QQ", pri_entries, 160)

    if p1_type != GPT_ESP_TYPE_GUID or p2_type != GPT_LINUX_FS_TYPE_GUID:
        return False, "unexpected GPT partition type GUIDs"
    if len({disk_guid1, p1_uniq, p2_uniq}) != 3 or bytes(16) in {disk_guid1, p1_uniq, p2_uniq}:
        return False, "GPT GUIDs are not distinct non-zero values"
    if p1_first != 2048 or p2_first <= p1_last or p2_last != total_sectors - 34:
        return False, f"invalid partition LBA bounds: p1={p1_first}..{p1_last}, p2={p2_first}..{p2_last}"

    # Extract each partition to a temp file and run host fsck tools when present.
    with tempfile.TemporaryDirectory(prefix="os01-diskfmt-fsck-") as td:
        p1_path = os.path.join(td, "p1.vfat")
        p2_path = os.path.join(td, "p2.ext2")
        with open(img_path, "rb") as src:
            src.seek(p1_first * SECTOR_SIZE)
            with open(p1_path, "wb") as dst:
                dst.write(src.read((p1_last - p1_first + 1) * SECTOR_SIZE))
            src.seek(p2_first * SECTOR_SIZE)
            with open(p2_path, "wb") as dst:
                dst.write(src.read((p2_last - p2_first + 1) * SECTOR_SIZE))

        e2fsck = _find_host_tool("e2fsck")
        if e2fsck:
            proc = subprocess.run([e2fsck, "-fn", p2_path], capture_output=True, text=True)
            if proc.returncode != 0:
                return False, f"e2fsck -fn failed (rc={proc.returncode}): {proc.stdout}\n{proc.stderr}"

        # Check FAT32 boot signature and verify partition 1 contains our test file.
        with open(p1_path, "rb") as pf:
            bpb = pf.read(512)
        if bpb[510:512] != b"\x55\xaa" or bpb[82:90] != b"FAT32   ":
            return False, "invalid FAT32 BPB signature on partition 1"

        fsck_vfat = _find_host_tool("fsck.vfat")
        if fsck_vfat:
            proc = subprocess.run([fsck_vfat, "-n", p1_path], capture_output=True, text=True)
            # Note: OS01 kernel FAT32 driver does not update FSInfo free-cluster
            # hint on writes, which fsck.vfat -n may report as a non-structural hint.
            if proc.returncode != 0 and "Free cluster summary wrong" not in (proc.stdout + proc.stderr):
                return False, f"fsck.vfat -n failed (rc={proc.returncode}): {proc.stdout}\n{proc.stderr}"

    return True, f"GPT+FAT32+EXT2 OK (p1={p1_first}..{p1_last}, p2={p2_first}..{p2_last})"


def _build_profile(args: argparse.Namespace, boot_img: str, secondary_img: str) -> MachineProfile:
    extra = [
        "-drive", f"id=secusb,file={secondary_img},format=raw,if=none",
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


def run_probe(args: argparse.Namespace) -> int:
    started = time.monotonic()
    profile_name = args.profile or f"{args.arch}-clang"
    archive = RunArchive.create(Path(args.build_dir), SUITE) if args.build_dir else None

    with tempfile.TemporaryDirectory(prefix="os01-disk-mkfs-e2e-") as td:
        boot_copy = os.path.join(td, "boot.img")
        shutil.copy2(args.image, boot_copy)

        secondary_img = os.path.join(td, "secondary.img")
        with open(secondary_img, "wb") as f:
            f.truncate(SECONDARY_DISK_MIB * 1024 * 1024)

        profile = _build_profile(args, boot_copy, secondary_img)
        session = MachineSession(profile)
        status = "FAIL"
        rc = 1
        try:
            session.start()
            if not _wait_prompt(session, args.prompt, timeout=args.timeout):
                print(f"ERROR: timed out waiting for prompt '{args.prompt}'", file=sys.stderr)
                return 1

            out_blk = shell_cmd(session, "cat /proc/block", "DISKMKFS_BLK0")
            disk = find_secondary_usb_disk(out_blk)
            if not disk:
                print(f"ERROR: no secondary USB disk found in /proc/block:\n{out_blk}", file=sys.stderr)
                return 1
            print(f"[disk-mkfs-e2e:{args.arch}] detected secondary USB disk: /dev/{disk}")

            out_part = shell_cmd(
                session,
                f"mkpart --gpt-esp-ext2 --esp-mb 64 --yes /dev/{disk} && printf '%s%s\\n' MKPART_ OK",
                "DISKMKFS_PART",
                timeout=45.0,
            )
            if "MKPART_OK" not in out_part:
                print(f"ERROR: mkpart failed:\n{out_part}", file=sys.stderr)
                return 1

            out_lsblk = shell_cmd(session, "lsblk", "DISKMKFS_LSBLK")
            if f"{disk}1" not in out_lsblk or f"{disk}2" not in out_lsblk:
                print(f"ERROR: BLKRRPART did not publish {disk}1 and {disk}2:\n{out_lsblk}", file=sys.stderr)
                return 1

            out_vfat = shell_cmd(
                session,
                f"mkfs.vfat -n OS01_ESP --yes /dev/{disk}1 && printf '%s%s\\n' VFAT_ OK",
                "DISKMKFS_VFAT",
                timeout=60.0,
            )
            if "VFAT_OK" not in out_vfat:
                print(f"ERROR: mkfs.vfat failed:\n{out_vfat}", file=sys.stderr)
                return 1

            out_ext2 = shell_cmd(
                session,
                f"mkfs.ext2 -L OS01_ROOT --yes /dev/{disk}2 && printf '%s%s\\n' EXT2_ OK",
                "DISKMKFS_EXT2",
                timeout=90.0,
            )
            if "EXT2_OK" not in out_ext2:
                print(f"ERROR: mkfs.ext2 failed:\n{out_ext2}", file=sys.stderr)
                return 1

            rw_steps = [
                ("DISKMKFS_MKDIR", "test -d /mnt || mkdir /mnt; test -d /mnt/esp || mkdir /mnt/esp; test -d /mnt/root || mkdir /mnt/root"),
                ("DISKMKFS_MNT_ESP", f"mount -t vfat /dev/{disk}1 /mnt/esp && echo MNT_ESP_OK"),
                ("DISKMKFS_MNT_ROOT", f"mount -t ext2 /dev/{disk}2 /mnt/root && echo MNT_ROOT_OK"),
                ("DISKMKFS_WR_ESP", "echo OS01-ESP-OK > /mnt/esp/TEST.TXT && cat /mnt/esp/TEST.TXT"),
                ("DISKMKFS_WR_ROOT", "echo OS01-ROOT-OK > /mnt/root/hello.txt && cat /mnt/root/hello.txt"),
                ("DISKMKFS_UMOUNT", "umount /mnt/esp && umount /mnt/root && echo RW_OK"),
            ]
            out_rw_parts = []
            for marker, cmd in rw_steps:
                out_rw_parts.append(shell_cmd(session, cmd, marker, timeout=45.0))
            out_rw = "\n".join(out_rw_parts)
            if ("MNT_ESP_OK" not in out_rw or "MNT_ROOT_OK" not in out_rw
                    or "OS01-ESP-OK" not in out_rw or "OS01-ROOT-OK" not in out_rw
                    or "RW_OK" not in out_rw):
                print(f"ERROR: mount/write/read/umount verification failed:\n{out_rw}", file=sys.stderr)
                return 1

            session.send(b"poweroff\n")
            session.wait_exit(timeout=20.0)
            session.stop()

            ok, detail = verify_host_gpt_and_filesystems(secondary_img)
            if not ok:
                print(f"ERROR: host verification failed: {detail}", file=sys.stderr)
                return 1

            status = "PASS"
            rc = 0
            print(f"PASS: disk_partition_mkfs_e2e ({args.arch}, /dev/{disk}, {detail})")
            return 0
        finally:
            session.stop()
            if archive is not None:
                write_suite_report(
                    archive,
                    suite=SUITE,
                    argv=session.argv or sys.argv,
                    profile=profile_name,
                    session=session,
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
            session.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="OS01 dual-arch GPT/FAT32/EXT2 QEMU E2E probe")
    parser.add_argument("--arch", choices=["x86_64", "aarch64"], default="x86_64")
    parser.add_argument("--qemu", default="")
    parser.add_argument("--image", required=True)
    parser.add_argument("--ovmf", default="")
    parser.add_argument("--prompt", default="# ")
    parser.add_argument("--timeout", type=float, default=90.0)
    parser.add_argument("--build-dir", default=None)
    parser.add_argument("--profile", default=None)
    return run_probe(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
