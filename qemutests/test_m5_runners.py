"""Unit tests for Milestone M5 AArch64 runners migrated to MachineSession + schema v2."""
from __future__ import annotations

import json
import sys
import tempfile
import time
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock

from qemutests.harness.machine import MachineProfile, MachineSession

TEST_MANIFEST = {
    "id": "test_m5_runners",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}

M5_RUNNERS = [
    "qemutests/aarch64_ap_scheduler.py",
    "qemutests/aarch64_boot_logo.py",
    "qemutests/aarch64_gic_spi.py",
    "qemutests/aarch64_m1_matrix.py",
    "qemutests/aarch64_m3_probe.py",
    "qemutests/aarch64_network_boot.py",
    "qemutests/aarch64_sched_tick.py",
    "qemutests/aarch64_scheduler.py",
    "qemutests/aarch64_serror.py",
    "qemutests/aarch64_sync_fault.py",
    "qemutests/aarch64_uefi_smp.py",
    "qemutests/aarch64_usb_boot.py",
]


class TestM5RunnerHygiene(unittest.TestCase):
    def test_m5_runners_do_not_import_process_session_or_touch_private_proc(self) -> None:
        for rel in M5_RUNNERS:
            text = Path(rel).read_text(encoding="utf-8")
            self.assertNotIn("from qemutests.harness.process import", text, rel)
            self.assertNotIn("import qemutests.harness.process", text, rel)
            self.assertNotIn("._proc", text, rel)
            self.assertIn("MachineSession", text, rel)


class TestM5RealMachineSessionSmoke(unittest.TestCase):
    def test_aarch64_profile_real_session_wait_for_and_stop(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            prof = MachineProfile(
                arch="aarch64",
                firmware="/tmp/AAVMF.fd",
                image="/tmp/disk.img",
                cpus=2,
                memory=512,
                gic_version=2,
            )
            code = (
                "import sys, time; "
                "sys.stdout.write('A64_READY\\n'); sys.stdout.flush(); "
                "time.sleep(10)"
            )
            sess = MachineSession(
                prof,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                matched = sess.wait_for(lambda t: "A64_READY" in t)
                self.assertTrue(matched)
                self.assertFalse(sess.timed_out)
                sess.observe(0.05)
                self.assertIsNone(sess.returncode)
                sess.stop()
                self.assertTrue(sess.stopped_by_runner)
                self.assertIn("A64_READY", sess.text)
            finally:
                sess.close()

    def test_aarch64_profile_real_session_serial_stdin_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            prof = MachineProfile(
                arch="aarch64",
                firmware="/tmp/AAVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                memory=512,
                serial_stdin=True,
            )
            code = (
                "import sys; "
                "line = sys.stdin.readline(); "
                "sys.stdout.write('A64_ECHO:' + line); sys.stdout.flush()"
            )
            sess = MachineSession(
                prof,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                sess.send(b"ping-m5\n")
                deadline = time.monotonic() + 2.0
                while "A64_ECHO:ping-m5" not in sess.text and time.monotonic() < deadline:
                    sess.observe(0.05)
                self.assertIn("A64_ECHO:ping-m5", sess.text)
            finally:
                sess.close()


class TestM5SchemaV2Reports(unittest.TestCase):
    def test_aarch64_serror_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_serror as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            elf = td_path / "kernel.elf"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")
            elf.write_bytes(b"elf")

            fake_session = mock.MagicMock()
            fake_session.text = "UEFI: booting OS01\n"
            fake_session.timed_out = True
            fake_session.stopped_by_runner = False
            fake_session.returncode = None
            fake_session.qmp = None

            args = Namespace(
                origin="el1h",
                firmware=str(fw),
                image=str(img),
                elf=str(elf),
                qemu="qemu-system-aarch64",
                log_dir=str(td_path / "logs"),
                build_dir=None,
                profile="aarch64-clang",
                timeout=5.0,
            )
            with mock.patch.object(runner, "verify_image_kernel_sha256", return_value="abc"), \
                 mock.patch.object(
                     runner, "read_serror_elf_symbols",
                     return_value=(0xFFFF000040081234, 0xFFFF000040082000, 0x10),
                 ), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                rc = runner.run_case(args, build_dir=None, profile="aarch64-clang")

            self.assertEqual(rc, 1)
            report_path = td_path / "logs" / "el1h" / "result.json"
            self.assertTrue(report_path.is_file())
            report = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-serror-el1h")
            self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_network_boot_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_network_boot as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")

            fake_session = mock.MagicMock()
            fake_session.text = "UEFI: booting\n"
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None

            args = Namespace(
                qemu="qemu-system-aarch64",
                firmware=str(fw),
                image=str(img),
                log_dir=str(td_path / "logs"),
                profile="aarch64-clang",
            )
            with mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                errors, _ = runner.run_mode("off", args, td_path / "logs", runner._sha256(img))

            self.assertTrue(errors)
            report_path = td_path / "logs" / "mode-off" / "result.json"
            self.assertTrue(report_path.is_file())
            report = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-network-boot-off")
            self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_ap_scheduler_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_ap_scheduler as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            elf = td_path / "kernel.elf"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")
            elf.write_bytes(b"elf")
            paths = {"firmware": str(fw), "image": str(img), "elf": str(elf)}

            fake_session = mock.MagicMock()
            fake_session.text = ""
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None

            args = Namespace(
                qemu="qemu-system-aarch64",
                log_dir=str(td_path / "logs"),
                build_dir=None,
                profile="aarch64-clang",
                phase="ap",
            )
            with mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")):
                rc_fatal = runner.run_fatal_boot(args, paths, session_factory=lambda **kw: fake_session)
                rc_pos, _ = runner.run_positive_boot(args, paths, 2, 1, session_factory=lambda **kw: fake_session)

            self.assertEqual(rc_fatal, 1)
            self.assertEqual(rc_pos, 1)
            for sub in ("fatal-owner-cpus-2", "positive-cpus-2-run-1"):
                report_path = td_path / "logs" / sub / "result.json"
                self.assertTrue(report_path.is_file(), sub)
                report = json.loads(report_path.read_text(encoding="utf-8"))
                self.assertEqual(report["schema_version"], 2)
                self.assertEqual(report["suite"], "aarch64-ap-sched")
                self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_usb_boot_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_usb_boot as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            build_dir = td_path / "build"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")

            fake_session = mock.MagicMock()
            fake_session.text = ""
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None
            fake_session.wait_for.return_value = False

            with mock.patch.object(runner, "_prepare_wrong_esp_image", return_value="00000000-0000-0000-0000-000000000000"), \
                 mock.patch.object(runner, "_make_decoy_image"), \
                 mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                rc = runner._run_one_case(
                    "wrong-esp-type",
                    qemu="qemu-system-aarch64",
                    firmware=fw,
                    image=img,
                    build_dir=build_dir,
                    timeout=5.0,
                    profile="aarch64-clang",
                )

            self.assertEqual(rc, 1)
            reports = list(build_dir.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            report = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-usb-boot-wrong-esp-type")
            self.assertEqual(report["status"], "TIMEOUT")


if __name__ == "__main__":
    unittest.main()
