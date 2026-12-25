#!/usr/bin/env python3
# @os01-test
# id: init-backoff
# layer: qemu_e2e
# subsystem: sched
# timing: strict
# tier: nightly
# scenarios: [sched.init.backoff_e2e]
"""QEMU E2E test for PID 1 service restart throttling & backoff reset."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
os.environ.setdefault("OVMF_FIRMWARE", str(ROOT / "build" / "x86_64-clang" / "firmware" / "OVMF.fd"))
sys.path.insert(0, str(ROOT / "qemutests"))

from run_test import TestRunner
from test_resolution_switcher import parse_gpt_rootfs_offset

FLAP_CMD = "/bin/busybox sh /etc/flap.sh"

FLAP_SCRIPT = """#!/bin/sh
if [ -f /tmp/flap_stable ]; then
    /bin/busybox rm -f /tmp/flap_stable
    echo FLAP_STABLE_START
    /bin/busybox sleep 3
    echo FLAP_STABLE_EXIT
else
    echo FLAP_CRASH
fi
"""

INITTAB_CONTENT = f""":sysinit:/bin/busybox mkdir -p /tmp
tty1:respawn:/bin/terminal
:respawn:{FLAP_CMD}
"""


def prepare_image(src_img: Path, dst_img: Path) -> None:
    shutil.copyfile(src_img, dst_img)
    offset, size = parse_gpt_rootfs_offset(dst_img)

    with tempfile.TemporaryDirectory(prefix="init-backoff-") as td:
        td_path = Path(td)
        rootfs = td_path / "rootfs.img"
        flap_sh = td_path / "flap.sh"
        inittab = td_path / "inittab"
        flap_sh.write_text(FLAP_SCRIPT, encoding="utf-8")
        inittab.write_text(INITTAB_CONTENT, encoding="utf-8")

        with open(dst_img, "rb") as fp:
            fp.seek(offset)
            rootfs.write_bytes(fp.read(size))

        cmds = [
            "rm /etc/inittab",
            f"write {inittab} /etc/inittab",
            "set_inode_field /etc/inittab mode 0100644",
            "rm /etc/flap.sh",
            f"write {flap_sh} /etc/flap.sh",
            "set_inode_field /etc/flap.sh mode 0100755",
        ]
        for cmd in cmds:
            res = subprocess.run(
                ["debugfs", "-w", "-R", cmd, str(rootfs)],
                capture_output=True, text=True,
            )
            if res.returncode != 0 and not cmd.startswith("rm "):
                raise RuntimeError(f"debugfs {cmd!r} failed: {res.stderr}")

        with open(dst_img, "r+b") as fp:
            fp.seek(offset)
            fp.write(rootfs.read_bytes())


def main() -> int:
    src_img = ROOT / "build" / "x86_64-clang" / "image" / "disk.img"
    if not src_img.is_file():
        print(f"FAIL: missing image {src_img}")
        return 1

    with tempfile.TemporaryDirectory(prefix="qemu-init-backoff-") as td:
        tmp_img = Path(td) / "disk.img"
        prepare_image(src_img, tmp_img)

        tester = TestRunner(disk_img=str(tmp_img), timeout=90, snapshot=True)
        try:
            tester.start_qemu(serial_stdio=True, snapshot=True)

            # Observe 5 consecutive short-lived exits and their restart timestamps
            # live as they arrive from boot.
            throttle_pat = re.compile(
                r"init: throttling '/bin/busybox sh /etc/flap\.sh' for (\d+) ms \(short_exits=(\d+)\)"
            )
            start_pat = re.compile(
                r"init: started pid \d+: '/bin/busybox sh /etc/flap\.sh' \(respawn\)"
            )

            delays = []
            start_times = []
            deadline = time.monotonic() + 30.0
            while time.monotonic() < deadline and (len(delays) < 5 or len(start_times) < 5):
                tester.process.wait_for(
                    lambda s: len(throttle_pat.findall(s)) > len(delays)
                    or len(start_pat.findall(s)) > len(start_times),
                )
                text = tester.process.text
                cur_starts = list(start_pat.finditer(text))
                while len(start_times) < len(cur_starts):
                    start_times.append(time.monotonic())
                cur_throttles = list(throttle_pat.finditer(text))
                if len(cur_throttles) > len(delays):
                    for m in cur_throttles[len(delays):]:
                        delays.append((int(m.group(1)), int(m.group(2))))

            # Wait for normal shell prompt to be ready alongside flapping service.
            if "# " not in tester.process.text and not tester.read_until("# ", timeout=10):
                print(f"FAIL: normal shell prompt did not appear (delays={delays}, starts={len(start_times)})")
                print("--- serial tail ---")
                print(tester.process.text[-1500:])
                return 1

            if len(delays) < 5:
                print(f"FAIL: expected 5 throttles, got {delays}")
                print("--- serial tail ---")
                print(tester.process.text[-2000:])
                return 1

            expected_delays = [(200, 1), (400, 2), (800, 3), (1600, 4), (1600, 5)]
            if delays[:5] != expected_delays:
                print(f"FAIL: unexpected backoff sequence {delays[:5]} != {expected_delays}")
                return 1

            # Verify wall-clock span across 5 starts reflects 200+400+800+1600=3000ms backoff
            # (without throttling, 5 restarts at 100ms poll would finish in ~0.5s).
            if len(start_times) >= 5:
                span = start_times[4] - start_times[0]
                if span < 2.2:
                    print(f"FAIL: wall-clock span too short for backoff: span={span:.2f}s")
                    return 1

            # Verify normal service stays responsive and PID 1 reaps children.
            tester.process.send(b"echo NORMAL_ALIVE\n")
            if not tester.read_until("NORMAL_ALIVE", timeout=5):
                print("FAIL: normal shell unresponsive during throttling")
                return 1
            tester.process.send(b"/bin/busybox sh -c 'echo CHILD_OK'\n")
            if not tester.read_until("CHILD_OK", timeout=5):
                print("FAIL: child spawn/reap failed during throttling")
                return 1

            # Trigger one stable run (>2s) and verify backoff resets back to 200 ms.
            mark_idx = len(tester.process.text)
            tester.process.send(b"echo 1 > /tmp/flap_stable\n")
            if not tester.read_until("FLAP_STABLE_EXIT", timeout=15):
                print("FAIL: stable run did not complete")
                print("--- serial tail ---")
                print(tester.process.text[-1500:])
                return 1
            if ("init: reset backoff for '/bin/busybox sh /etc/flap.sh'" not in tester.process.text[mark_idx:] and
                    not tester.read_until("init: reset backoff for '/bin/busybox sh /etc/flap.sh'")):
                print("FAIL: init did not log backoff reset")
                print("--- serial since mark_idx ---")
                print(tester.process.text[mark_idx:][:2000])
                return 1
            if ("init: throttling '/bin/busybox sh /etc/flap.sh' for 200 ms (short_exits=1)" not in tester.process.text[mark_idx:] and
                    not tester.read_until("init: throttling '/bin/busybox sh /etc/flap.sh' for 200 ms (short_exits=1)")):
                print("FAIL: backoff did not restart from 200 ms after reset")
                return 1

            print("PASS: PID 1 restart throttling, cap, normal-service responsiveness, and reset verified in QEMU")
            return 0
        finally:
            tester.cleanup()


if __name__ == "__main__":
    sys.exit(main())
