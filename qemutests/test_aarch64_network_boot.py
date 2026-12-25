#!/usr/bin/env python3
"""Harness guard tests for qemutests/aarch64_network_boot.py."""

import sys
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_aarch64_network_boot",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_runners.unit"],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import aarch64_network_boot as runner  # noqa: E402

BOOT_HEAD = "\n".join([
    "[0.100] kernel: boot",
    "init-created pid=1",
    "init: phase SYSINIT",
    "",
])

SHELL_TAIL = "\n".join([
    "BusyBox v1.36.1 (2026-12-05 00:00:00 UTC) built-in shell (ash)",
    "# /bin/aarch64_net_boot_probe on 40001; echo aarch64-net-boot-exit=$?",
    "",
])

ON_NET = "\n".join([
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003a00 MAC 52:54:00:12:34:56 irq=77 "
    "trigger=edge irq_mode=irq rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

ON_TAIL = "\n".join([
    "aarch64-net-boot: PASS mode=on",
    "aarch64-net-boot-exit=0",
    "",
])

OFF_NET = "\n".join([
    "net: no network devices registered, skipping stack start",
    "",
])

OFF_TAIL = "\n".join([
    "aarch64-net-boot: PASS mode=off",
    "aarch64-net-boot-exit=0",
    "",
])

GOOD_HOST = {
    "port": 40001,
    "accepted": True,
    "received": "OS01-A64-REQUEST\n",
    "sent": "OS01-A64-REPLY\n",
    "guest_closed": True,
    "error": None,
}


def on_serial(net=ON_NET, tail=ON_TAIL, head=BOOT_HEAD, shell=SHELL_TAIL):
    return head + net + shell + tail


def off_serial(net=OFF_NET, tail=OFF_TAIL, head=BOOT_HEAD, shell=SHELL_TAIL):
    return head + net + shell + tail


class TestValidateSerial(unittest.TestCase):
    def test_on_positive(self):
        self.assertEqual([], runner.validate_serial(on_serial(), "on"))

    def test_off_positive(self):
        self.assertEqual([], runner.validate_serial(off_serial(), "off"))

    def test_on_wrong_order(self):
        reordered = "\n".join([
            "net: eth0 netif up",
            "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
            "virtio-net-mmio: eth0 @ 0xa003a00 MAC 52:54:00:12:34:56 irq=77 "
            "trigger=edge irq_mode=irq rxq=64 txq=64",
            "net: eth0 dhcp_start rc=0",
            "net: stack online with 1 active adapter(s)",
            "",
        ])
        errors = runner.validate_serial(on_serial(net=reordered), "on")
        self.assertTrue(any("must precede" in err for err in errors), errors)

    def test_on_missing_pass_marker(self):
        errors = runner.validate_serial(on_serial(tail="aarch64-net-boot-exit=0\n"), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)

    def test_on_duplicate_pass_marker(self):
        tail = ON_TAIL + "aarch64-net-boot: PASS mode=on\n"
        errors = runner.validate_serial(on_serial(tail=tail), "on")
        self.assertTrue(any("duplicate" in err for err in errors), errors)

    def test_on_nonzero_dhcp(self):
        net = ON_NET.replace("net: eth0 dhcp_start rc=0", "net: eth0 dhcp_start rc=-1")
        errors = runner.validate_serial(on_serial(net=net), "on")
        self.assertTrue(any("non-zero DHCP" in err for err in errors), errors)

    def test_on_wrong_mode_marker(self):
        errors = runner.validate_serial(on_serial(tail=OFF_TAIL), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)
        self.assertTrue(any("mode=off" in err for err in errors), errors)

    def test_on_probe_echo_is_not_a_marker(self):
        echo = '# echo "aarch64-net-boot: PASS mode=on"\n'
        errors = runner.validate_serial(on_serial(tail=echo + "aarch64-net-boot-exit=0\n"), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)

    def test_on_fatal_line(self):
        errors = runner.validate_serial(
            on_serial(head=BOOT_HEAD + "kernel panic: trapped\n"), "on")
        self.assertTrue(any("fatal" in err for err in errors), errors)

    def test_on_missing_exit_marker(self):
        errors = runner.validate_serial(
            on_serial(tail="aarch64-net-boot: PASS mode=on\n"), "on")
        self.assertTrue(any("aarch64-net-boot-exit=0" in err for err in errors), errors)

    def test_on_nonzero_exit_marker(self):
        tail = "aarch64-net-boot: PASS mode=on\naarch64-net-boot-exit=1\n"
        errors = runner.validate_serial(on_serial(tail=tail), "on")
        self.assertTrue(any("non-zero probe exit" in err for err in errors), errors)

    def test_on_no_device_skip_is_rejected(self):
        net = ON_NET + OFF_NET
        errors = runner.validate_serial(on_serial(net=net), "on")
        self.assertTrue(any("no-device stack skip" in err for err in errors), errors)

    def test_off_rejects_network_evidence(self):
        errors = runner.validate_serial(off_serial(net=ON_NET), "off")
        self.assertTrue(any("unexpected network evidence" in err for err in errors), errors)

    def test_off_missing_skip_marker(self):
        errors = runner.validate_serial(off_serial(net=""), "off")
        self.assertTrue(any("no network devices registered" in err for err in errors), errors)


class TestHostEvidence(unittest.TestCase):
    def test_on_requires_host_record(self):
        errors = runner.validate_run(on_serial(), "on", None)
        self.assertTrue(any("host TCP exchange record" in err for err in errors), errors)

    def test_on_with_good_host_record_passes(self):
        self.assertEqual([], runner.validate_run(on_serial(), "on", GOOD_HOST))

    def test_on_rejects_wrong_request(self):
        record = dict(GOOD_HOST, received="OS01-A64-REQUEST")
        errors = runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host received" in err for err in errors), errors)

    def test_on_rejects_wrong_reply(self):
        record = dict(GOOD_HOST, sent="OS01-A64-REPLY")
        errors = runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host sent" in err for err in errors), errors)

    def test_on_rejects_unaccepted_connection(self):
        record = dict(GOOD_HOST, accepted=False, received="", sent="")
        errors = runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("never accepted" in err for err in errors), errors)

    def test_on_rejects_service_error(self):
        record = dict(GOOD_HOST, error="OSError('boom')")
        errors = runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host service failure" in err for err in errors), errors)

    def test_off_ignores_host_record(self):
        self.assertEqual([], runner.validate_run(off_serial(), "off", None))


if __name__ == "__main__":
    unittest.main()
