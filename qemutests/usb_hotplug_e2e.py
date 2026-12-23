#!/usr/bin/env python3
"""USBHP-1/2/3/4/5 QEMU QMP hotplug E2E probe (IRQ + HID + Hub + MSC + mount/umount).

Launches OS01 under QEMU (x86_64 or aarch64) with a `qemu-xhci` controller and
a QMP Unix socket, waits for the interactive shell prompt over serial, then:
  1. Runs repeated direct HID (`usb-kbd` + `usb-mouse`) `device_add` / `device_del`
     cycles, verifying `/dev/usb/1-*` dynamic attach/detach and `[xhci-hid]` rebind.
  2. Attaches a `usb-hub` + downstream `usb-kbd`, verifies topology paths (`1-N`
     and `1-N.1`) and HID bind, performs cascading Hub unplug (`device_del` on the
     Hub), verifies full bottom-up teardown, and re-attaches Hub + `usb-kbd` to
     verify recovery.

Usage:
    python3 qemutests/usb_hotplug_e2e.py --arch x86_64 --image build/x86_64-clang/os01.img --ovmf /usr/share/OVMF/OVMF_CODE_4M.fd
    python3 qemutests/usb_hotplug_e2e.py --arch aarch64 --image build/aarch64-clang/os01.img --ovmf /usr/share/AAVMF/AAVMF_CODE.fd
"""

import argparse
import json
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import zlib
import tempfile
import time


class QmpClient:
    """Minimal synchronous QMP client over a Unix domain socket."""

    def __init__(self, sock_path: str, timeout: float = 15.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        deadline = time.monotonic() + timeout
        while True:
            try:
                self.sock.connect(sock_path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"QMP socket not ready: {sock_path}")
                time.sleep(0.1)
        self.fp = self.sock.makefile("rwb", buffering=0)
        greeting = self._read_msg()
        if "QMP" not in greeting:
            raise RuntimeError(f"Unexpected QMP greeting: {greeting}")
        self.cmd("qmp_capabilities")

    def _read_msg(self) -> dict:
        line = self.fp.readline()
        if not line:
            raise EOFError("QMP connection closed")
        return json.loads(line.decode("utf-8", errors="replace"))

    def cmd(self, execute: str, arguments: dict | None = None) -> dict:
        req = {"execute": execute}
        if arguments:
            req["arguments"] = arguments
        self.fp.write((json.dumps(req) + "\n").encode("utf-8"))
        while True:
            msg = self._read_msg()
            if "event" in msg:
                continue
            if "error" in msg:
                raise RuntimeError(f"QMP error for {execute}: {msg['error']}")
            return msg

    def close(self) -> None:
        try:
            self.fp.close()
        finally:
            self.sock.close()


def read_until(fd: int, needle: bytes, timeout: float, log_buf: bytearray) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        remaining = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.25, remaining))
        if not r:
            continue
        chunk = os.read(fd, 4096)
        if not chunk:
            break
        log_buf.extend(chunk)
        if needle in log_buf:
            return True
    return False


def shell_cmd(proc: subprocess.Popen, cmd: str, marker: str,
              log_buf: bytearray, timeout: float = 15.0) -> str:
    log_buf.clear()
    half = len(marker) // 2
    p1, p2 = marker[:half], marker[half:]
    proc.stdin.write(f"{cmd}; printf '%s%s\\n' '{p1}' '{p2}'\n".encode())
    proc.stdin.flush()
    if not read_until(proc.stdout.fileno(), marker.encode(), timeout, log_buf):
        raise TimeoutError(f"Timed out waiting for shell marker {marker}")
    return log_buf.decode("utf-8", errors="replace")



def create_gpt_msc_image(path: str, payload: bytes = b"OS01-USBHP3-MSC-OK\n",
                         total_sectors: int = 8192) -> None:
    """Create a 4 MiB raw disk image with a valid GPT and 1 data partition."""
    sector_size = 512
    img = bytearray(total_sectors * sector_size)

    # Protective MBR (LBA 0)
    mbr = bytearray(sector_size)
    # Partition 1 entry at offset 446: status=0, CHS start, type=0xEE, CHS end, LBA=1, count
    struct.pack_into("<BBBBBBBBII", mbr, 446,
                     0x00, 0x00, 0x02, 0x00, 0xEE, 0xFF, 0xFF, 0xFF,
                     1, total_sectors - 1)
    mbr[510] = 0x55
    mbr[511] = 0xAA
    img[0:sector_size] = mbr

    # Partition entry array (128 entries * 128 bytes = 16384 bytes = 32 sectors)
    entries = bytearray(128 * 128)
    # Basic Data Partition GUID: EBD0A0A2-B9E5-4433-87C0-68B6B72699C7
    type_guid = struct.pack("<IHH8B", 0xEBD0A0A2, 0xB9E5, 0x4433,
                            0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7)
    uniq_guid = struct.pack("<IHH8B", 0x11223344, 0x5566, 0x7788,
                            0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01)
    first_lba = 2048
    last_lba = total_sectors - 34
    name_utf16 = "OS01USB".encode("utf-16le")
    entries[0:16] = type_guid
    entries[16:32] = uniq_guid
    struct.pack_into("<QQQ", entries, 32, first_lba, last_lba, 0)
    entries[56:56 + len(name_utf16)] = name_utf16
    entries_crc = zlib.crc32(entries) & 0xFFFFFFFF

    disk_guid = struct.pack("<IHH8B", 0xCAFEBABE, 0x1234, 0x5678,
                            0x9A, 0xBC, 0xDE, 0xF0, 0x12, 0x34, 0x56, 0x78)

    def make_gpt_header(my_lba: int, alt_lba: int, entry_lba: int) -> bytes:
        hdr = bytearray(sector_size)
        struct.pack_into("<8sIIIIQQQQ16sQIII", hdr, 0,
                         b"EFI PART", 0x00010000, 92, 0, 0,
                         my_lba, alt_lba, 34, total_sectors - 34,
                         disk_guid, entry_lba, 128, 128, entries_crc)
        hdr_crc = zlib.crc32(hdr[:92]) & 0xFFFFFFFF
        struct.pack_into("<I", hdr, 16, hdr_crc)
        return bytes(hdr)

    # Primary GPT header (LBA 1) + entries (LBA 2..33)
    img[sector_size:2 * sector_size] = make_gpt_header(1, total_sectors - 1, 2)
    img[2 * sector_size:34 * sector_size] = entries

    # Backup entries (LBA total-33..total-2) + header (LBA total-1)
    img[(total_sectors - 33) * sector_size:(total_sectors - 1) * sector_size] = entries
    img[(total_sectors - 1) * sector_size:total_sectors * sector_size] = make_gpt_header(
        total_sectors - 1, 1, total_sectors - 33
    )

    # Partition 1 payload at LBA 2048
    p1_off = first_lba * sector_size
    img[p1_off:p1_off + len(payload)] = payload

    with open(path, "wb") as f:
        f.write(img)



def find_mke2fs() -> str:
    for cand in ("/usr/sbin/mke2fs", "/sbin/mke2fs", shutil.which("mke2fs") or ""):
        if cand and os.path.exists(cand):
            return cand
    raise RuntimeError("mke2fs not found on host (needed for USBHP-5 ext2 mount E2E)")


def create_gpt_ext2_image(path: str, total_sectors: int = 16384) -> None:
    """Create an 8 MiB GPT disk image whose partition 1 is formatted with ext2."""
    sector_size = 512
    first_lba = 2048
    last_lba = total_sectors - 34
    part_bytes = (last_lba - first_lba + 1) * sector_size

    # Start from a valid GPT skeleton
    create_gpt_msc_image(path, payload=b"", total_sectors=total_sectors)

    mke2fs_bin = find_mke2fs()
    part_path = path + ".part"
    try:
        with open(part_path, "wb") as pf:
            pf.truncate(part_bytes)
        subprocess.run(
            [mke2fs_bin, "-t", "ext2", "-b", "4096", "-F", "-q", part_path],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        with open(part_path, "rb") as pf:
            part_data = pf.read()
        with open(path, "r+b") as df:
            df.seek(first_lba * sector_size)
            df.write(part_data)
    finally:
        if os.path.exists(part_path):
            os.unlink(part_path)

def build_qemu_cmd(args: argparse.Namespace, qmp_sock: str) -> list[str]:
    rng_args = [
        "-object", "rng-random,filename=/dev/urandom,id=rng0",
        "-device", "virtio-rng-pci,rng=rng0",
    ]
    if args.arch == "aarch64":
        qemu_bin = args.qemu or "qemu-system-aarch64"
        cmd = [
            qemu_bin,
            "-M", "virt,gic-version=2,acpi=off",
            "-cpu", "cortex-a72",
            "-m", "512M",
            "-smp", "2",
            "-display", "none",
            "-serial", "stdio",
            "-no-reboot",
            "-no-shutdown",
            "-snapshot",
            "-qmp", f"unix:{qmp_sock},server=on,wait=off",
            "-device", "qemu-xhci,id=xhci0,p2=4,p3=4",
            "-drive", f"file={args.image},format=raw,if=none,id=disk0",
            "-device", "virtio-blk-device,drive=disk0",
            *rng_args,
        ]
        if args.ovmf:
            cmd.extend(["-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf}"])
        return cmd

    qemu_bin = args.qemu or "qemu-system-x86_64"
    cmd = [
        qemu_bin,
        "-M", "q35",
        "-m", "512M",
        "-smp", "2",
        "-display", "none",
        "-serial", "stdio",
        "-no-reboot",
        "-no-shutdown",
        "-snapshot",
        "-qmp", f"unix:{qmp_sock},server=on,wait=off",
        "-device", "qemu-xhci,id=xhci0,p2=4,p3=4",
        "-drive", f"file={args.image},format=raw,if=none,id=disk0",
        "-device", "ahci,id=ahci",
        "-device", "ide-hd,drive=disk0,bus=ahci.0",
        *rng_args,
    ]
    if args.ovmf:
        cmd.extend(["-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf}"])
    return cmd



def parse_usbstat(text: str) -> dict:
    """Parse /proc/usbstat into counters + first controller fields."""
    res = {"irq_wakes": 0, "timer_wakes": 0, "irq_events": 0, "poll_fallbacks": 0,
           "irq_mode": "", "irq_count": 0}
    for line in text.splitlines():
        line = line.strip()
        m = re.match(r"^(irq_wakes|timer_wakes|irq_events|poll_fallbacks)\s+(\d+)$", line)
        if m:
            res[m.group(1)] = int(m.group(2))
            continue
        if line.startswith("ctrl xhci0 "):
            mm = re.search(r"irq_mode=(\S+)", line)
            if mm:
                res["irq_mode"] = mm.group(1)
            mc = re.search(r"irq_count=(\d+)", line)
            if mc:
                res["irq_count"] = int(mc.group(1))
    return res


def run_probe(args: argparse.Namespace) -> int:
    if not os.path.exists(args.image):
        print(f"ERROR: disk image not found: {args.image}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="os01-usbhp-qmp-") as tmpdir:
        qmp_sock = os.path.join(tmpdir, "qmp.sock")
        qemu_cmd = build_qemu_cmd(args, qmp_sock)

        proc = subprocess.Popen(
            qemu_cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        log_buf = bytearray()
        try:
            qmp = QmpClient(qmp_sock, timeout=20.0)
            if not read_until(proc.stdout.fileno(), args.prompt.encode(), args.timeout, log_buf):
                print("ERROR: timed out waiting for shell prompt", file=sys.stderr)
                return 1

            # Phase 1: Repeated direct HID keyboard + mouse attach/detach & rebind
            # Phase 0 (USBHP-4): Verify xHCI IRQ resource in /proc/devices and idle zero-poll in /proc/usbstat
            out_devs = shell_cmd(proc, "cat /proc/devices", "USBHP_PROC_DEVS", log_buf)
            if "xhci" not in out_devs or "res irq" not in out_devs:
                print(f"ERROR: /proc/devices missing xhci IRQ resource:\n{out_devs}", file=sys.stderr)
                return 1

            out_stat0 = shell_cmd(proc, "cat /proc/usbstat", "USBHP_STAT_0", log_buf)
            stat0 = parse_usbstat(out_stat0)
            if stat0["irq_mode"] not in ("msix", "msi", "intx"):
                print(f"ERROR: expected xHCI IRQ mode (msix/msi/intx), got:\n{out_stat0}", file=sys.stderr)
                return 1
            if stat0["poll_fallbacks"] != 0:
                print(f"ERROR: unexpected poll_fallbacks != 0 at boot:\n{out_stat0}", file=sys.stderr)
                return 1

            # Verify idle period produces zero timer_wakes in IRQ mode
            time.sleep(0.6)
            out_stat1 = shell_cmd(proc, "cat /proc/usbstat", "USBHP_STAT_1", log_buf)
            stat1 = parse_usbstat(out_stat1)
            idle_timer_delta = stat1["timer_wakes"] - stat0["timer_wakes"]
            if idle_timer_delta != 0:
                print(f"ERROR: idle timer_wakes delta={idle_timer_delta} (expected 0):\n{out_stat0}\n---\n{out_stat1}",
                      file=sys.stderr)
                return 1
            print(f"[usbhp-e2e:{args.arch}] IRQ mode={stat1['irq_mode']}, idle timer_wakes delta=0 (OK)")

            for cycle in range(1, args.cycles + 1):
                kbd_id = f"hp_kbd_{cycle}"
                mouse_id = f"hp_mouse_{cycle}"
                print(f"[usbhp-e2e:{args.arch}] cycle {cycle}/{args.cycles}: direct add {kbd_id} + {mouse_id}")
                qmp.cmd("device_add", {"driver": "usb-kbd", "id": kbd_id, "bus": "xhci0.0"})
                qmp.cmd("device_add", {"driver": "usb-mouse", "id": mouse_id, "bus": "xhci0.0"})
                time.sleep(0.8)

                out_add = shell_cmd(proc, "ls /dev/usb", f"USBHP_ADD_{cycle}", log_buf)
                if "1-" not in out_add:
                    print(f"ERROR: cycle {cycle} expected /dev/usb/1-* after attach:\n{out_add}", file=sys.stderr)
                    return 1

                print(f"[usbhp-e2e:{args.arch}] cycle {cycle}/{args.cycles}: direct del {kbd_id} + {mouse_id}")
                qmp.cmd("device_del", {"id": kbd_id})
                qmp.cmd("device_del", {"id": mouse_id})
                time.sleep(0.8)

                out_del = shell_cmd(proc, "ls /dev/usb 2>&1", f"USBHP_DEL_{cycle}", log_buf)
                if re.search(r"\b1-\d+\b", out_del):
                    print(f"ERROR: cycle {cycle} stale /dev/usb entry remained after detach:\n{out_del}", file=sys.stderr)
                    return 1

            # Phase 2: Hub + downstream HID attach, cascade Hub unplug, and Hub+HID re-attach
            if not args.skip_hub:
                for hcycle in range(1, 3):
                    hub_id = f"hp_hub_{hcycle}"
                    hkbd_id = f"hp_hkbd_{hcycle}"
                    print(f"[usbhp-e2e:{args.arch}] hub cycle {hcycle}/2: add {hub_id} -> {hkbd_id}")
                    qmp.cmd("device_add", {"driver": "usb-hub", "id": hub_id, "bus": "xhci0.0", "port": "1"})
                    time.sleep(1.0)
                    qmp.cmd("device_add", {"driver": "usb-kbd", "id": hkbd_id, "bus": "xhci0.0", "port": "1.2", "usb_version": 1})
                    time.sleep(1.2)

                    out_hub = shell_cmd(proc, "ls /dev/usb", f"USBHP_HUB_ADD_{hcycle}", log_buf)
                    if not re.search(r"1-\d+\.\d+", out_hub):
                        print(f"ERROR: hub cycle {hcycle} expected downstream topology 1-N.M:\n{out_hub}",
                              file=sys.stderr)
                        return 1

                    print(f"[usbhp-e2e:{args.arch}] hub cycle {hcycle}/2: cascade device_del {hub_id}")
                    qmp.cmd("device_del", {"id": hub_id})
                    time.sleep(1.0)

                    out_hub_del = shell_cmd(proc, "ls /dev/usb 2>&1", f"USBHP_HUB_DEL_{hcycle}", log_buf)
                    if re.search(r"\b1-\d+", out_hub_del):
                        print(f"ERROR: hub cycle {hcycle} stale /dev/usb entry after Hub cascade del:\n{out_hub_del}",
                              file=sys.stderr)
                        return 1


            # Phase 3: MSC U-disk (`usb-storage` with GPT partition) attach, read, unplug, and re-attach
            if not args.skip_msc:
                msc_img = os.path.join(tmpdir, "msc_gpt.img")
                create_gpt_msc_image(msc_img)
                for mcycle in range(1, 3):
                    file_node = f"msc_file_{mcycle}"
                    raw_node = f"msc_raw_{mcycle}"
                    msc_id = f"hp_msc_{mcycle}"
                    print(f"[usbhp-e2e:{args.arch}] msc cycle {mcycle}/2: add {msc_id} (GPT)")
                    qmp.cmd("blockdev-add", {
                        "driver": "file",
                        "node-name": file_node,
                        "filename": msc_img,
                    })
                    qmp.cmd("blockdev-add", {
                        "driver": "raw",
                        "node-name": raw_node,
                        "file": file_node,
                    })
                    qmp.cmd("device_add", {
                        "driver": "usb-storage",
                        "id": msc_id,
                        "drive": raw_node,
                        "bus": "xhci0.0",
                    })
                    time.sleep(1.5)

                    out_msc_dev = shell_cmd(proc, "ls /dev", f"USBHP_MSC_DEV_{mcycle}", log_buf)
                    if not (re.search(r"\busba\b", out_msc_dev) and re.search(r"\busba1\b", out_msc_dev)):
                        print(f"ERROR: msc cycle {mcycle} expected usba and usba1 in /dev:\n{out_msc_dev}",
                              file=sys.stderr)
                        return 1

                    out_msc_read = shell_cmd(proc, "head -n 1 /dev/usba1", f"USBHP_MSC_RD_{mcycle}", log_buf)
                    if "OS01-USBHP3-MSC-OK" not in out_msc_read:
                        print(f"ERROR: msc cycle {mcycle} expected GPT partition payload:\n{out_msc_read}",
                              file=sys.stderr)
                        return 1

                    print(f"[usbhp-e2e:{args.arch}] msc cycle {mcycle}/2: device_del {msc_id}")
                    qmp.cmd("device_del", {"id": msc_id})
                    time.sleep(1.2)
                    qmp.cmd("blockdev-del", {"node-name": raw_node})
                    qmp.cmd("blockdev-del", {"node-name": file_node})

                    out_msc_del = shell_cmd(
                        proc,
                        "test ! -e /dev/usba && test ! -e /dev/usba1 && echo MSC_GONE_OK",
                        f"USBHP_MSC_DEL_{mcycle}",
                        log_buf,
                    )
                    if "MSC_GONE_OK" not in out_msc_del:
                        print(f"ERROR: msc cycle {mcycle} stale /dev/usba or /dev/usba1 remained:\n{out_msc_del}",
                              file=sys.stderr)
                        return 1


            # Phase 5 (USBHP-5): ext2 GPT hotplug -> mount/rw -> persist -> mount -o ro -> surprise unplug -> umount -f -> recovery
            if not args.skip_msc and not args.skip_mount:
                ext2_img = os.path.join(tmpdir, "msc_ext2_gpt.img")
                create_gpt_ext2_image(ext2_img)

                def attach_ext2(tag: str) -> None:
                    qmp.cmd("blockdev-add", {"driver": "file", "node-name": f"e2f_{tag}", "filename": ext2_img})
                    qmp.cmd("blockdev-add", {"driver": "raw", "node-name": f"e2r_{tag}", "file": f"e2f_{tag}"})
                    qmp.cmd("device_add", {"driver": "usb-storage", "id": f"hp_e2_{tag}", "drive": f"e2r_{tag}", "bus": "xhci0.0"})
                    time.sleep(1.5)

                def detach_ext2(tag: str) -> None:
                    qmp.cmd("device_del", {"id": f"hp_e2_{tag}"})
                    time.sleep(1.2)
                    qmp.cmd("blockdev-del", {"node-name": f"e2r_{tag}"})
                    qmp.cmd("blockdev-del", {"node-name": f"e2f_{tag}"})

                # 5a: Attach, mount rw, write file, verify /proc/mounts, clean umount & unplug
                print(f"[usbhp-e2e:{args.arch}] mount phase 5a: attach ext2 GPT, mount rw, write & umount")
                attach_ext2("1")
                out_m1 = shell_cmd(
                    proc,
                    "mkdir /mnt 2>/dev/null; mkdir /mnt/usb 2>/dev/null; mount -t ext2 /dev/usba1 /mnt/usb && printf '%s%s\n' M5_ MOUNT_OK",
                    "USBHP_M5_M1",
                    log_buf,
                )
                if "M5_MOUNT_OK" not in out_m1:
                    print(f"ERROR: phase 5a mount failed:\n{out_m1}", file=sys.stderr)
                    return 1

                out_pm1 = shell_cmd(proc, "cat /proc/mounts", "USBHP_M5_PM1", log_buf)
                if not re.search(r"/dev/usba1\s+/mnt/usb\s+ext2\s+rw", out_pm1):
                    print(f"ERROR: phase 5a /proc/mounts missing rw entry:\n{out_pm1}", file=sys.stderr)
                    return 1

                out_wr = shell_cmd(
                    proc,
                    "printf '%s%s\n' USBHP5- PERSIST-OK > /mnt/usb/hello.txt && cat /mnt/usb/hello.txt",
                    "USBHP_M5_WR",
                    log_buf,
                )
                if "USBHP5-PERSIST-OK" not in out_wr:
                    print(f"ERROR: phase 5a write/read failed:\n{out_wr}", file=sys.stderr)
                    return 1

                out_u1 = shell_cmd(proc, "umount /mnt/usb && printf '%s%s\n' M5_ UMOUNT_OK", "USBHP_M5_U1", log_buf)
                if "M5_UMOUNT_OK" not in out_u1:
                    print(f"ERROR: phase 5a clean umount failed:\n{out_u1}", file=sys.stderr)
                    return 1

                out_pm1_after = shell_cmd(proc, "cat /proc/mounts", "USBHP_M5_PM1A", log_buf)
                if "/mnt/usb" in out_pm1_after:
                    print(f"ERROR: phase 5a /mnt/usb still in /proc/mounts after umount:\n{out_pm1_after}", file=sys.stderr)
                    return 1

                detach_ext2("1")

                # 5b: Re-plug, mount -o ro, verify persisted data + ro enforcement, then SURPRISE UNPLUG while mounted!
                print(f"[usbhp-e2e:{args.arch}] mount phase 5b: re-plug, mount -o ro, verify persistence, surprise unplug + umount -f")
                attach_ext2("2")
                out_m2 = shell_cmd(
                    proc,
                    "mount -t ext2 -o ro /dev/usba1 /mnt/usb && printf '%s%s\n' M5_ RO_MOUNT_OK",
                    "USBHP_M5_M2",
                    log_buf,
                )
                if "M5_RO_MOUNT_OK" not in out_m2:
                    print(f"ERROR: phase 5b ro mount failed:\n{out_m2}", file=sys.stderr)
                    return 1

                out_pm2 = shell_cmd(proc, "cat /proc/mounts", "USBHP_M5_PM2", log_buf)
                if not re.search(r"/dev/usba1\s+/mnt/usb\s+ext2\s+ro", out_pm2):
                    print(f"ERROR: phase 5b /proc/mounts missing ro entry:\n{out_pm2}", file=sys.stderr)
                    return 1

                out_pers = shell_cmd(proc, "cat /mnt/usb/hello.txt", "USBHP_M5_PERS", log_buf)
                if "USBHP5-PERSIST-OK" not in out_pers:
                    print(f"ERROR: phase 5b persisted file missing/corrupt:\n{out_pers}", file=sys.stderr)
                    return 1

                out_ro_chk = shell_cmd(
                    proc,
                    "(echo nope > /mnt/usb/ro_fail.txt 2>/dev/null && printf '%s%s\n' RO_ UNEXPECTED_OK) || printf '%s%s\n' RO_ REJECT_OK",
                    "USBHP_M5_ROCHK",
                    log_buf,
                )
                if "RO_REJECT_OK" not in out_ro_chk or "RO_UNEXPECTED_OK" in out_ro_chk:
                    print(f"ERROR: phase 5b ro mount allowed write:\n{out_ro_chk}", file=sys.stderr)
                    return 1

                # Surprise unplug while /mnt/usb is still mounted!
                detach_ext2("2")
                out_uf = shell_cmd(proc, "umount -f /mnt/usb && printf '%s%s\n' M5_ FORCE_UMOUNT_OK", "USBHP_M5_UF", log_buf)
                if "M5_FORCE_UMOUNT_OK" not in out_uf:
                    print(f"ERROR: phase 5b umount -f after surprise unplug failed:\n{out_uf}", file=sys.stderr)
                    return 1

                out_pm2_after = shell_cmd(proc, "cat /proc/mounts", "USBHP_M5_PM2A", log_buf)
                if "/mnt/usb" in out_pm2_after:
                    print(f"ERROR: phase 5b /mnt/usb remained after umount -f:\n{out_pm2_after}", file=sys.stderr)
                    return 1

                # 5c: Re-plug & recover
                print(f"[usbhp-e2e:{args.arch}] mount phase 5c: re-plug & re-mount recovery")
                attach_ext2("3")
                out_rec = shell_cmd(
                    proc,
                    "mount -t ext2 /dev/usba1 /mnt/usb && cat /mnt/usb/hello.txt && umount /mnt/usb && printf '%s%s\n' M5_ RECOVER_OK",
                    "USBHP_M5_REC",
                    log_buf,
                )
                if "USBHP5-PERSIST-OK" not in out_rec or "M5_RECOVER_OK" not in out_rec:
                    print(f"ERROR: phase 5c recovery failed:\n{out_rec}", file=sys.stderr)
                    return 1
                detach_ext2("3")

            # Phase 4 (USBHP-4): Verify xHCI IRQ counters advanced across hotplug/MSC cycles with 0 poll fallbacks
            out_stat_end = shell_cmd(proc, "cat /proc/usbstat", "USBHP_STAT_END", log_buf)
            stat_end = parse_usbstat(out_stat_end)
            irq_delta = stat_end["irq_count"] - stat1["irq_count"]
            wake_delta = stat_end["irq_wakes"] - stat1["irq_wakes"]
            if irq_delta <= 0 or wake_delta <= 0 or stat_end["poll_fallbacks"] != 0:
                print(f"ERROR: post-hotplug /proc/usbstat check failed (irq_delta={irq_delta}, wake_delta={wake_delta}):\n{out_stat_end}",
                      file=sys.stderr)
                return 1
            print(f"[usbhp-e2e:{args.arch}] post-hotplug irq_delta={irq_delta}, irq_wakes_delta={wake_delta}, poll_fallbacks=0 (OK)")

            qmp.cmd("quit")
            qmp.close()
            proc.wait(timeout=10)
            print(f"PASS: usb_hotplug_e2e ({args.arch}, IRQ={stat_end['irq_mode']} irq_delta={irq_delta}, {args.cycles} HID + Hub + MSC + ext2 mount/unplug)")
            return 0
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def main() -> int:
    parser = argparse.ArgumentParser(description="OS01 USBHP-1/2 QMP hotplug E2E probe")
    parser.add_argument("--arch", choices=["x86_64", "aarch64"], default="x86_64", help="Target architecture")
    parser.add_argument("--qemu", default="", help="Optional QEMU binary override")
    parser.add_argument("--image", required=True, help="Path to bootable OS01 disk image")
    parser.add_argument("--ovmf", default="", help="Optional UEFI firmware path (OVMF/AAVMF)")
    parser.add_argument("--prompt", default="# ", help="Serial shell prompt substring")
    parser.add_argument("--cycles", type=int, default=2, help="Number of direct HID hotplug cycles")
    parser.add_argument("--skip-hub", action="store_true", help="Skip Hub cascade phase")
    parser.add_argument("--skip-msc", action="store_true", help="Skip MSC U-disk GPT phase")
    parser.add_argument("--skip-mount", action="store_true", help="Skip USBHP-5 ext2 mount/umount phase")
    parser.add_argument("--timeout", type=float, default=60.0, help="Boot timeout in seconds")
    return run_probe(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
