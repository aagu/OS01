"""Unit tests for M3 QEMU runners migrated from raw subprocess to MachineSession."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from qemutests import (
    aarch64_acpi_e2e,
    fb_pixel_verify,
    usb_hotplug_e2e,
    x86_64_acpi_e2e,
)
from qemutests.harness.machine import MachineSession
from qemutests.harness.qmp import QmpError

ROOT = Path(__file__).resolve().parents[1]

TEST_MANIFEST = {
    "id": "test_m3_runners",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}


class _FakeQmp:
    def __init__(self, fail_exc: Exception | None = None) -> None:
        self.commands: list[tuple[str, dict | None]] = []
        self._fail_exc = fail_exc

    def execute(self, command: str, arguments: dict | None = None):
        self.commands.append((command, arguments))
        if self._fail_exc is not None:
            raise self._fail_exc
        return {}

    def cmd(self, name: str, args: dict | None = None):
        return self.execute(name, args)

    def quit(self) -> None:
        self.commands.append(("quit", None))


class _FakeMachineSession:
    def __init__(self, profile, run_dir=None, *, timeout_s=None,
                 initial_text="", on_send=None, on_qmp=None) -> None:
        self.profile = profile
        self.run_dir = Path(run_dir) if run_dir else Path(tempfile.mkdtemp())
        self.testchan_log = self.run_dir / "testchan.log"
        self.serial_log = self.run_dir / "serial.log"
        self.argv = MachineSession(profile, run_dir=self.run_dir).build_command()
        self.text = initial_text
        self.returncode = None
        self.stopped_by_runner = False
        self.proc = None
        self.sent: list[bytes] = []
        self._on_send = on_send
        self.qmp = _FakeQmp()
        if on_qmp is not None:
            orig_exec = self.qmp.execute
            def _hook(command, arguments=None):
                res = orig_exec(command, arguments)
                on_qmp(self, command, arguments)
                return res
            self.qmp.execute = _hook

    def build_command(self) -> list[str]:
        return list(self.argv)

    def start(self) -> None:
        pass

    def send(self, data: bytes) -> None:
        self.sent.append(data)
        if self._on_send is not None:
            self._on_send(self, data)

    def wait_exit(self, timeout: float = 5.0) -> int | None:
        return self.returncode

    def stop(self) -> None:
        if self.returncode is None:
            self.stopped_by_runner = True
            self.returncode = 0

    def close(self) -> None:
        pass


class M3RunnerMigrationTests(unittest.TestCase):
    def test_help_parses_for_all_m3_runners(self) -> None:
        for script in (
            "qemutests/x86_64_acpi_e2e.py",
            "qemutests/aarch64_acpi_e2e.py",
            "qemutests/usb_hotplug_e2e.py",
            "qemutests/fb_pixel_verify.py",
            "qemutests/aarch64_lma_layout.py",
        ):
            proc = subprocess.run(
                [sys.executable, script, "--help"],
                cwd=str(ROOT), capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"{script} --help failed:\n{proc.stderr}")

    def test_x86_acpi_power_button_uses_machine_session_and_writes_v2(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            build = Path(td) / "build"
            base_text = "\n".join(x86_64_acpi_e2e.REQUIRED_MARKERS) + "\n# \n"

            def on_qmp(sess, cmd, _args):
                if cmd == "system_powerdown":
                    sess.text += "\n".join(x86_64_acpi_e2e.POWER_BUTTON_EVENT_MARKERS) + "\n"
                    sess.returncode = 0

            orig = x86_64_acpi_e2e.MachineSession
            x86_64_acpi_e2e.MachineSession = lambda p, run_dir=None, timeout_s=None: _FakeMachineSession(
                p, run_dir=run_dir, timeout_s=timeout_s, initial_text=base_text, on_qmp=on_qmp,
            )
            try:
                args = SimpleNamespace(
                    qemu="qemu-system-x86_64", firmware="/tmp/OVMF.fd", image="/tmp/disk.img",
                    smp=2, memory=512, timeout=5.0, poweroff=False, test_power_button=True,
                    log_file="", build_dir=str(build), profile="x86_64-clang",
                )
                rc = x86_64_acpi_e2e.run_e2e(args)
            finally:
                x86_64_acpi_e2e.MachineSession = orig

            self.assertEqual(rc, 0)
            reports = list(build.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            data = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertEqual(data["status"], "PASS")
            self.assertNotIn("-no-shutdown", data["argv"])

    def test_aarch64_acpi_profile_and_v2_report(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fw = Path(td) / "QEMU_EFI.fd"
            fw.write_bytes(b"\x00" * 64)
            build = Path(td) / "build"
            base_text = "\n".join(aarch64_acpi_e2e.REQUIRED_MARKERS) + "\n"

            orig = aarch64_acpi_e2e.MachineSession
            aarch64_acpi_e2e.MachineSession = lambda p, run_dir=None, timeout_s=None: _FakeMachineSession(
                p, run_dir=run_dir, timeout_s=timeout_s, initial_text=base_text,
            )
            try:
                args = SimpleNamespace(
                    qemu="qemu-system-aarch64", firmware=str(fw), image="/tmp/disk.img",
                    gic_version="3", smp=2, memory=512, timeout=5, poweroff=False,
                    log_file="", build_dir=str(build), profile="aarch64-clang",
                )
                rc = aarch64_acpi_e2e.run_e2e(args)
            finally:
                aarch64_acpi_e2e.MachineSession = orig

            self.assertEqual(rc, 0)
            reports = list(build.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            data = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertIn("virt,acpi=on,gic-version=3", data["argv"])
            self.assertNotIn("-no-shutdown", data["argv"])

    def test_usb_hotplug_profiles_and_shell_cmd(self) -> None:
        for arch in ("x86_64", "aarch64"):
            args = SimpleNamespace(arch=arch, qemu="", image="/tmp/disk.img", ovmf="/tmp/fw.fd")
            prof = usb_hotplug_e2e._build_profile(args)
            self.assertEqual(prof.arch, arch)
            self.assertTrue(prof.serial_stdin)
            self.assertIn("qemu-xhci,id=xhci0,p2=4,p3=4", prof.extra_qemu_args)

        def on_send(sess, _data):
            sess.text += "ok-line\nUSBHP_TEST_MARK\n"

        fake = _FakeMachineSession(
            usb_hotplug_e2e._build_profile(
                SimpleNamespace(arch="x86_64", qemu="", image="/tmp/disk.img", ovmf="/tmp/fw.fd")
            ),
            on_send=on_send,
        )
        out = usb_hotplug_e2e.shell_cmd(fake, "echo hi", "USBHP_TEST_MARK", timeout=2.0)
        self.assertIn("ok-line", out)

    def test_fb_pixel_verify_qmp_error_handling(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            qmp = _FakeQmp(fail_exc=QmpError("screendump failed"))
            res = fb_pixel_verify.dump_and_compare(
                qmp, td, "full", "20261225", fb_pixel_verify.expected_full, tries=1, delay=0.0,
            )
            self.assertIn("error", res)


if __name__ == "__main__":
    unittest.main()
