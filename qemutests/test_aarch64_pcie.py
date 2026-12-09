#!/usr/bin/env python3
"""Harness guard tests for qemutests/aarch64_pcie_test.py."""

import subprocess
import sys
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_aarch64_pcie",
    "layer": "harness",
    "subsystem": "drivers",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [
        "drivers.pci.ecam_virt_lspci",
        "drivers.pci.no_ecam_graceful_fallback",
        "drivers.usb.aarch64.devfs",
    ],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import aarch64_pcie_test as runner  # noqa: E402


class TestAarch64PcieRunner(unittest.TestCase):
    def test_self_test_function(self) -> None:
        runner.self_test()

    def test_script_mode_self_test_cli(self) -> None:
        res = subprocess.run(
            [sys.executable, str(_ROOT / "qemutests" / "aarch64_pcie_test.py"), "--self-test"],
            cwd=_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, f"stderr:\n{res.stderr}\nstdout:\n{res.stdout}")
        self.assertIn("self-test passed", res.stdout)

    def test_usb_devfs_topology_attaches_xhci_and_hid_devices(self) -> None:
        import argparse

        args = argparse.Namespace(
            qemu="qemu-system-aarch64",
            firmware="QEMU_EFI.fd",
            image="disk.img",
            cpus=1,
            ram_mib=512,
        )
        joined = " ".join(runner.qemu_command(args, "/tmp/virt.dtb", False, usb_devices=True))
        self.assertIn("qemu-xhci,id=xhci", joined)
        self.assertIn("usb-kbd,bus=xhci.0", joined)
        self.assertIn("usb-mouse,bus=xhci.0", joined)

    def test_usb_devfs_checker_rejects_missing_devfs_namespace(self) -> None:
        """The reported symptom (no /dev/usb on aarch64) must fail the checker."""
        failures = runner.check_usb_devfs(
            "\n".join([
                "subsys: init  device-boot ... ok",
                "lsusb: cannot open /dev/usb",
                "__LSUSB_RC=1__",
            ])
        )
        self.assertTrue(failures)
        self.assertTrue(any("usb_devfs" in f or "cannot open /dev/usb" in f for f in failures),
                        f"unexpected failures: {failures}")

    def test_proc_devices_inspect_ecam_and_no_ecam(self) -> None:
        ecam_proc = "\n".join([
            "Version: 1",
            "summary buses=4 devices=3 bound=1 failed=0 unbound=2 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x10000000..0x10ffffff size=0x1000000 flags=0x0 name=bar0",
        ])
        self.assertEqual(runner.check_proc_devices_inspect(ecam_proc, expect_ecam=True), [])
        self.assertTrue(runner.check_proc_devices_inspect(ecam_proc.replace("size=0x1000000", "size=0x2000"), expect_ecam=True))
        no_ecam_proc = "\n".join([
            "Version: 1",
            "summary buses=3 devices=1 bound=1 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])
        self.assertEqual(runner.check_proc_devices_inspect(no_ecam_proc, expect_ecam=False), [])
        self.assertTrue(runner.check_proc_devices_inspect(ecam_proc, expect_ecam=False))

    def test_proc_devices_capture_and_negative_cases(self) -> None:
        good_ecam_body = "\n".join([
            "Version: 1",
            "summary buses=4 devices=2 bound=2 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x10000000..0x10ffffff size=0x1000000 flags=0x0 name=bar0",
        ])
        good_no_ecam_body = "\n".join([
            "Version: 1",
            "summary buses=3 devices=1 bound=1 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])

        def wrap_log(body: str, rc: int = 0) -> str:
            return "\n".join([
                "echo __PROC_DEVICES''_BEGIN__",
                "__PROC_DEVICES_BEGIN__",
                body,
                "cat /proc/devices; echo __PROC_DEVICES''_RC=$?__",
                f"__PROC_DEVICES_RC={rc}__",
            ])

        self.assertEqual(runner.check_proc_devices_capture(wrap_log(good_ecam_body), expect_ecam=True), [])
        self.assertEqual(runner.check_proc_devices_capture(wrap_log(good_no_ecam_body), expect_ecam=False), [])

        # Missing markers
        self.assertTrue(runner.check_proc_devices_capture(good_ecam_body, expect_ecam=True))
        # Echoed command only
        echo_only = "\n".join([
            "echo __PROC_DEVICES_BEGIN__; cat /proc/devices; echo __PROC_DEVICES_RC=0__",
        ])
        self.assertTrue(runner.check_proc_devices_capture(echo_only, expect_ecam=True))
        # Non-zero exit code
        self.assertTrue(runner.check_proc_devices_capture(wrap_log(good_ecam_body, rc=1), expect_ecam=True))
        # Wrong root disk
        self.assertTrue(runner.check_proc_devices_capture(
            wrap_log(good_ecam_body.replace("disk=hda part=hda2", "disk=sda part=sda2")),
            expect_ecam=True))
        # Missing virtio_blk0 device line
        self.assertTrue(runner.check_proc_devices_capture(
            wrap_log(good_ecam_body.replace(
                "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0\n",
                "")),
            expect_ecam=True))
        # Resource moved under another device
        moved_res = "\n".join([
            "Version: 1",
            "summary buses=4 devices=2 bound=2 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])
        self.assertTrue(runner.check_proc_devices_capture(wrap_log(moved_res), expect_ecam=True))
        # Wrong MMIO resource size
        self.assertTrue(runner.check_proc_devices_capture(
            wrap_log(good_ecam_body.replace("0x0a003e00..0x0a003fff size=0x200", "0x0a003e00..0x0a0041ff size=0x400")),
            expect_ecam=True))


if __name__ == "__main__":
    unittest.main()
