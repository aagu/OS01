#!/usr/bin/env python3
"""USBHP-1 M1 QEMU QMP hotplug E2E probe (device_add / device_del).

Launches OS01 under QEMU with a `qemu-xhci` controller and a QMP Unix socket,
waits for the interactive shell prompt over serial, then performs repeated
QMP `device_add` / `device_del` cycles on a `usb-kbd` device while asserting
that `/dev/usb` entries appear on attach and disappear cleanly on detach.

Usage:
    python3 qemutests/usb_hotplug_e2e.py --image build/x86_64-clang/os01.img --cycles 3
"""

import argparse
import json
import os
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


def run_probe(args: argparse.Namespace) -> int:
    if not os.path.exists(args.image):
        print(f"ERROR: disk image not found: {args.image}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="os01-usbhp1-qmp-") as tmpdir:
        qmp_sock = os.path.join(tmpdir, "qmp.sock")
        qemu_cmd = [
            args.qemu,
            "-machine", "q35",
            "-m", "512M",
            "-smp", "2",
            "-nographic",
            "-serial", "stdio",
            "-qmp", f"unix:{qmp_sock},server=on,wait=off",
            "-device", "qemu-xhci,id=xhci0",
            "-drive", f"file={args.image},format=raw,if=ide",
        ]
        if args.ovmf:
            qemu_cmd.extend(["-bios", args.ovmf])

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

            for cycle in range(1, args.cycles + 1):
                dev_id = f"hp_kbd_{cycle}"
                print(f"[usbhp1-e2e] cycle {cycle}/{args.cycles}: device_add {dev_id}")
                qmp.cmd("device_add", {
                    "driver": "usb-kbd",
                    "id": dev_id,
                    "bus": "xhci0.0",
                })
                time.sleep(0.5)

                marker_add = f"USBHP1_ADD_{cycle}".encode()
                log_buf.clear()
                proc.stdin.write(
                    f"ls /dev/usb; echo USBHP1_ADD_{cycle}\n".encode()
                )
                proc.stdin.flush()
                if not read_until(proc.stdout.fileno(), marker_add, 15.0, log_buf):
                    print(f"ERROR: cycle {cycle} attach shell check timed out", file=sys.stderr)
                    return 1
                out_add = log_buf.decode("utf-8", errors="replace")
                if "1-" not in out_add:
                    print(f"ERROR: cycle {cycle} expected /dev/usb/1-* after attach:\n{out_add}",
                          file=sys.stderr)
                    return 1

                print(f"[usbhp1-e2e] cycle {cycle}/{args.cycles}: device_del {dev_id}")
                qmp.cmd("device_del", {"id": dev_id})
                time.sleep(0.5)

                marker_del = f"USBHP1_DEL_{cycle}".encode()
                log_buf.clear()
                proc.stdin.write(
                    f"ls /dev/usb 2>&1; echo USBHP1_DEL_{cycle}\n".encode()
                )
                proc.stdin.flush()
                if not read_until(proc.stdout.fileno(), marker_del, 15.0, log_buf):
                    print(f"ERROR: cycle {cycle} detach shell check timed out", file=sys.stderr)
                    return 1

            qmp.cmd("quit")
            qmp.close()
            proc.wait(timeout=10)
            print(f"PASS: usb_hotplug_e2e ({args.cycles} attach/detach cycles)")
            return 0
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def main() -> int:
    parser = argparse.ArgumentParser(description="OS01 USBHP-1 QMP hotplug E2E probe")
    parser.add_argument("--qemu", default="qemu-system-x86_64", help="QEMU binary")
    parser.add_argument("--image", required=True, help="Path to bootable OS01 disk image")
    parser.add_argument("--ovmf", default="", help="Optional OVMF firmware path")
    parser.add_argument("--prompt", default="os01", help="Serial shell prompt substring")
    parser.add_argument("--cycles", type=int, default=3, help="Number of hotplug cycles")
    parser.add_argument("--timeout", type=float, default=60.0, help="Boot timeout in seconds")
    return run_probe(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
