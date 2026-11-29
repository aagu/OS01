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
            image="aarch64-uefi.img",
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


if __name__ == "__main__":
    unittest.main()
