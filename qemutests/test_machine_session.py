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
    "scenarios": ["test_framework.harness.core"],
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


    def test_aarch64_gic_version_3(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_aa = MachineProfile(
                arch="aarch64",
                firmware="QEMU_EFI.fd",
                image="os01-aa.img",
                cpus=2,
                gic_version=3,
            )
            cmd = MachineSession(p_aa, run_dir=td).build_command()
            self.assertIn("virt,gic-version=3,acpi=off", cmd)

    def test_serial_wait_and_observe(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.serial_log.write_text("booting...\nREADY\n", encoding="utf-8")
            text, timed_out = s.wait_serial(lambda t: "READY" in t, timeout=0.5)
            self.assertFalse(timed_out)
            self.assertIn("READY", text)
            self.assertEqual(s.text, text)
            obs = s.observe_serial(0.02)
            self.assertIn("READY", obs)
            _, timed_out2 = s.wait_serial(lambda t: "NEVER" in t, timeout=0.05, poll_interval=0.01)
            self.assertTrue(timed_out2)
            self.assertTrue(s.timed_out)

    def test_stop_tracks_runner_owned_stop(self) -> None:
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            s.proc = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(10)"])
            s.stop()
            self.assertTrue(s.stopped_by_runner)
            self.assertIsNotNone(s.returncode)

            s2 = MachineSession(p, run_dir=td)
            s2.proc = subprocess.Popen([sys.executable, "-c", "import sys; sys.exit(0)"])
            s2.proc.wait(timeout=5.0)
            s2.stop()
            self.assertFalse(s2.stopped_by_runner)
            self.assertEqual(s2.returncode, 0)

    def test_write_serial_and_wait_shutdown(self) -> None:
        import subprocess
        import sys
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="aarch64", firmware="QEMU_EFI.fd", image="os01-aa.img", serial_stdin=True)
            s = MachineSession(p, run_dir=td)
            out_file = Path(td) / "got.bin"
            s.proc = subprocess.Popen(
                [sys.executable, "-c", f"import sys; open({str(out_file)!r}, 'wb').write(sys.stdin.buffer.read(4))"],
                stdin=subprocess.PIPE,
            )
            s.write_serial(b"COW!")
            self.assertTrue(s.wait_shutdown(timeout=3.0))
            s.stop()
            self.assertEqual(out_file.read_bytes(), b"COW!")

    def test_check_disk_fsck_delegates_to_active_image(self) -> None:
        from unittest import mock
        with tempfile.TemporaryDirectory() as td:
            p = MachineProfile(arch="x86_64", firmware="OVMF.fd", image="os01.img")
            s = MachineSession(p, run_dir=td)
            scratch = Path(td) / "scratch.img"
            scratch.write_bytes(b"dummy")
            s._active_image = str(scratch)
            with mock.patch("qemutests.harness.machine.check_ext2_fsck", return_value=(True, "clean")) as m_fsck:
                ok, out = s.check_disk_fsck()
            self.assertTrue(ok)
            self.assertEqual(out, "clean")
            m_fsck.assert_called_once_with(str(scratch))
            s.cleanup_scratch()
            self.assertFalse(scratch.exists())


    def test_x86_serial_stdin_uses_stdio_and_machine_override(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            mp = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=2,
                serial_stdin=True,
                machine="pc",
            )
            ms = MachineSession(mp, run_dir=Path(td), timeout_s=45.0)
            cmd = ms.build_command()
            idx = cmd.index("-serial")
            self.assertEqual(cmd[idx + 1], "stdio")
            self.assertIn("pc", cmd)
            self.assertEqual(ms.timeout_s, 45.0)

    def test_no_shutdown_false_and_aarch64_machine_override(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ms_x86 = MachineSession(
                MachineProfile(
                    arch="x86_64", firmware="/tmp/OVMF.fd", image="/tmp/disk.img",
                    no_shutdown=False,
                ),
                run_dir=td,
            )
            self.assertNotIn("-no-shutdown", ms_x86.build_command())

            ms_a64 = MachineSession(
                MachineProfile(
                    arch="aarch64", firmware="/tmp/QEMU_EFI.fd", image="/tmp/disk.img",
                    machine="virt,acpi=on,gic-version=3", no_shutdown=False,
                ),
                run_dir=td,
            )
            cmd_a64 = ms_a64.build_command()
            self.assertIn("virt,acpi=on,gic-version=3", cmd_a64)
            self.assertNotIn("-no-shutdown", cmd_a64)

if __name__ == "__main__":
    unittest.main()
