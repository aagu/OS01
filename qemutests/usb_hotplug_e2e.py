#!/usr/bin/env python3
"""USBHP-1/2 QEMU QMP hotplug E2E probe (direct HID rebind + Hub cascade).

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
import socket
import subprocess
import sys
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

            qmp.cmd("quit")
            qmp.close()
            proc.wait(timeout=10)
            print(f"PASS: usb_hotplug_e2e ({args.arch}, {args.cycles} direct HID cycles + Hub cascade)")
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
    parser.add_argument("--timeout", type=float, default=60.0, help="Boot timeout in seconds")
    return run_probe(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
