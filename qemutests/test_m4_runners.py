"""Unit tests for Milestone M4 x86_64/common runners migrated to MachineSession + schema v2."""
from __future__ import annotations

import json
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from qemutests.harness.machine import MachineProfile, MachineSession

TEST_MANIFEST = {
    "id": "test_m4_runners",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}


class TestM4MachineSessionExtensions(unittest.TestCase):
    def test_profile_forwards_usb_and_storage_fields(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/usb.img",
                cpus=2,
                memory=512,
                snapshot=False,
                serial_stdin=True,
                storage="usb",
                usb_speed="2.0",
                usb_readonly=False,
                usb_hub=True,
                usb_input="hub",
            )
            sess = MachineSession(p, run_dir=tmp)
            cmd = sess.build_command()
            self.assertIn("usb-hub,bus=xhci.0,port=1", cmd)
            self.assertIn("usb-kbd,id=kbd,bus=xhci.0,port=1.3,usb_version=1", cmd)
            self.assertIn("file=/tmp/usb.img,format=raw,if=none,id=usbdisk", cmd)

    def test_argv_override_early_exit_skips_qmp_wait_and_polls_returncode(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                serial_stdin=True,
            )
            started = time.monotonic()
            sess = MachineSession(
                p,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", "import sys; sys.exit(7)"],
                qmp_timeout=5.0,
            )
            try:
                sess.start()
                sess.observe(timeout_s=0.2)
                self.assertEqual(sess.returncode, 7)
                self.assertLess(time.monotonic() - started, 2.0)
            finally:
                sess.close()

    def test_send_str_and_observe_timeout_s_alias(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                serial_stdin=True,
            )
            code = "import sys; line = sys.stdin.readline(); sys.stdout.write('ECHO:' + line); sys.stdout.flush()"
            sess = MachineSession(
                p,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                sess.send("hello-m4\n")
                deadline = time.monotonic() + 2.0
                while "ECHO:hello-m4" not in sess.text and time.monotonic() < deadline:
                    sess.observe(timeout_s=0.05)
                self.assertIn("ECHO:hello-m4", sess.text)
            finally:
                sess.close()


class TestM4RunnerMigrations(unittest.TestCase):
    def test_ospkg_gcs_profile_builders(self) -> None:
        from qemutests import ospkg_gcs_e2e as gcs

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            prof_x86 = gcs._build_profile("x86_64", t / "disk.img", t / "OVMF.fd", t)
            self.assertIsInstance(prof_x86, MachineProfile)
            self.assertEqual(prof_x86.arch, "x86_64")
            self.assertTrue(prof_x86.serial_stdin)
            self.assertFalse(prof_x86.snapshot)

            with mock.patch.object(gcs, "generate_diagnostic_dtb") as gen_dtb:
                prof_arm = gcs._build_profile("aarch64", t / "disk.img", t / "AAVMF.fd", t)
                gen_dtb.assert_called_once()
            self.assertEqual(prof_arm.arch, "aarch64")
            self.assertTrue(prof_arm.writable)
            self.assertTrue(prof_arm.serial_stdin)

    def test_ospkg_v2_guest_wraps_machine_session(self) -> None:
        from qemutests import ospkg_v2_e2e as v2

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            prof = MachineProfile(
                arch="x86_64",
                firmware=str(t / "OVMF.fd"),
                image=str(t / "disk.img"),
                cpus=1,
                snapshot=False,
                serial_stdin=True,
            )
            guest = v2.Guest(prof, t / "boot", 30.0, "x86_64")
            self.assertIsInstance(guest.sess, MachineSession)

    def test_doom_runner_writes_schema_v2_result_json(self) -> None:
        from qemutests.doom_test import DoomRunner
        from qemutests.test_doom_runner import FakeProcessSession, FakeQMP

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            img = t / "disk.img"
            fw = t / "OVMF.fd"
            img.write_bytes(b"\x00" * 64)
            fw.write_bytes(b"\x00" * 64)
            out_dir = t / "out"

            def make_sess(**kw):
                return FakeProcessSession(
                    output_lines=["/ # ", "[doom-diag] v=1 nonce=BAD pid=1 seq=1 type=ready"],
                    **kw,
                )

            runner = DoomRunner(
                image=img,
                firmware=fw,
                smp=1,
                timeout=5.0,
                output_dir=out_dir,
                session_factory=make_sess,
                qmp_factory=FakeQMP,
            )
            rc = runner.run()
            self.assertEqual(rc, 1)
            report = json.loads((out_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "doom")
            self.assertEqual(report["status"], "FAIL")

    def test_m4_runners_do_not_import_process_session(self) -> None:
        runners = [
            "qemutests/doom_test.py",
            "qemutests/gui_test.py",
            "qemutests/monitor_test.py",
            "qemutests/terminal_present_test.py",
            "qemutests/usb_boot.py",
            "qemutests/usb_hid.py",
            "qemutests/ospkg_v2_e2e.py",
            "qemutests/ospkg_gcs_e2e.py",
        ]
        for rel in runners:
            text = Path(rel).read_text(encoding="utf-8")
            self.assertNotIn("from qemutests.harness.process import", text, rel)
            self.assertNotIn("import qemutests.harness.process", text, rel)


if __name__ == "__main__":
    unittest.main()
