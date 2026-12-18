"""Unit tests for qemutests.harness.machine."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.harness.proto_v2 import format_v2_frame

TEST_MANIFEST = {
    "id": "test_machine_session",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}


class TestMachineSession(unittest.TestCase):
    def test_build_command_x86_and_aarch64(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_x86 = MachineProfile(
                arch="x86_64",
                firmware="OVMF.fd",
                image="os01.img",
                cpus=2,
                pvpanic=True,
                fw_cfg_test="ktest.fault=ahci_dma",
            )
            s_x86 = MachineSession(p_x86, run_dir=td)
            cmd = s_x86.build_command()
            self.assertIn("-qmp", cmd)
            self.assertIn("pvpanic", cmd)
            self.assertIn("name=opt/os01/test,string=ktest.fault=ahci_dma", cmd)
            self.assertTrue(any("isa-debugcon" in a for a in cmd))
            self.assertFalse(any("iobase=0x2f8" in a for a in cmd))

            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                cpus=2,
                modern_virtio_mmio=True,
                fw_cfg_test="ktest.suite=all",
            )
            s_aa = MachineSession(p_aa, run_dir=td)
            cmd_aa = s_aa.build_command()
            self.assertIn("virtio-mmio.force-legacy=false", cmd_aa)
            self.assertIn("virtio-serial-device", cmd_aa)
            self.assertIn("name=opt/os01/test,string=ktest.suite=all", cmd_aa)

    def test_build_command_interactive_both_archs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_x86 = MachineProfile(
                arch="x86_64",
                firmware="OVMF.fd",
                image="os01.img",
                interactive=True,
            )
            s_x86 = MachineSession(p_x86, run_dir=td)
            cmd = s_x86.build_command()
            self.assertTrue(any("isa-debugcon" in a for a in cmd))
            self.assertTrue(any("iobase=0x2f8,irq=3,chardev=testctl" in a for a in cmd))
            self.assertTrue(any(f"socket,id=testctl,path={s_x86.testctl_socket}" in a for a in cmd))

            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                interactive=True,
            )
            s_aa = MachineSession(p_aa, run_dir=td)
            cmd_aa = s_aa.build_command()
            self.assertTrue(any("virtconsole,chardev=testchan" in a for a in cmd_aa))
            self.assertTrue(
                any(
                    f"socket,id=testchan,path={s_aa.testctl_socket},server=on,wait=off,logfile={s_aa.testchan_log}" in a
                    for a in cmd_aa
                )
            )

    def test_wait_for_event_and_finish(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.testchan_log.write_bytes(
                format_v2_frame(0, {"ev": "start", "suite": "wm"})
                + format_v2_frame(1, {"ev": "output", "id": "wm_ready", "stream": "stdout", "chunk": 0, "data": "wm ok\n"})
                + format_v2_frame(2, {"ev": "pass", "id": "wm_ready"})
                + format_v2_frame(3, {"ev": "end"})
            )
            ev = s.wait_for_event("pass", case_id="wm_ready", timeout=1.0)
            self.assertIsNotNone(ev)
            ev_end = s.wait_for_event("end", timeout=0.2)
            self.assertIsNotNone(ev_end)
            self.assertEqual(s.get_step_output("wm_ready"), "wm ok\n")
            res = s.finish_testchan()
            self.assertTrue(res.ok)
            self.assertEqual(res.suite, "wm")


if __name__ == "__main__":
    unittest.main()
